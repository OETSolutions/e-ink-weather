/**
 * The 1 bpp renderer, mirroring the firmware's lib/layout/src/render.c (NFR-4).
 *
 * WHY THIS MUST MATCH EXACTLY: the config app shows a live preview of the panel, and the
 * device composes the real frame with different code in a different language. If the two
 * disagree — a bearing off by one, a different baseline rule, a glyph placed by its ink box
 * instead of its baseline — the preview is a confident lie, and the user only finds out by
 * looking at the glass. The golden-image test in test/render.test.ts locks the two together.
 *
 * The composition order is the firmware's: blit the static layer, then stamp each field's
 * value on top. Values are painted as INK ONLY (never white), so a glyph box cannot punch a
 * rectangle out of the static art underneath it.
 */

import {
  type Bitmap, getPx, PANEL_WIDTH, PANEL_HEIGHT,
  createBitmap,
  setPx,
} from './bitmap';
import type { AlertLevel } from '../model/config';
import { FACES, type Face, type Glyph } from './atlas-data';
import { faceIdForPx } from './face';
import type { StaticImage } from './image';
import { WEATHER_ICONS } from './weather-icons-data';
import { weatherIconIndex, WeatherIcon } from './weather-icons';

/** A box on the static layer holding one dynamic value. Mirrors value_field_t.
 *
 * `kind` mirrors the firmware's `value_field_t.kind`: 't' means the value is TEXT to set in
 * `fontId`; 'i' means the value is an OpenWeatherMap icon CODE to be drawn as a picture. It
 * travels with the box rather than with the widget because the renderer is handed fields and
 * values only — it never sees a binding. */
export interface ValueField {
  x: number;
  y: number;
  w: number;
  h: number;
  /** 'L' | 'C' | 'R' */
  alignH: string;
  /** 'T' | 'M' | 'B' */
  alignV: string;
  /** 0 = body, 1 = value. Mirrors font_id_t. */
  fontId: number;
  /** 't' text (default), 'i' weather icon. */
  kind?: 't' | 'i';
  alertLevel?: AlertLevel;
}

/**
 * Decode a string into codepoints, ONE CHARACTER AT A TIME.
 *
 * `for (const ch of s)` already iterates by codepoint in JS, so this is mostly a convenience —
 * but it is the counterpart of the firmware's utf8_next(), and the two must agree about where
 * a character ends. The degree sign is U+00B0; a byte-wise walk would fail to find its glyph
 * and the renderer would draw NOTHING for "68.4°F", leaving a blank where a temperature
 * belongs. */
function codepoints(s: string): number[] {
  const out: number[] = [];
  for (const ch of s) out.push(ch.codePointAt(0) ?? 0);
  return out;
}

/**
 * Look up a glyph by CODEPOINT.
 *
 * ASCII comes from the dense table indexed by (codepoint - firstChar). Anything else — the
 * degree sign is the only one this project needs — comes from the face's `extra` map, which
 * holds the handful of named non-ASCII glyphs rather than the ~80 mostly-empty slots that
 * covering U+00B0 as a contiguous range would require. */
function glyphFor(face: Face, cp: number): Glyph | undefined {
  if (cp >= face.firstChar && cp < face.firstChar + face.glyphs.length) {
    return face.glyphs[cp - face.firstChar];
  }
  return face.extra.get(cp);
}

/**
 * The block-scale factor of a face: 1 for a rasterised face, k >= 2 for an upscaled one. Mirrors
 * font_scale() in the firmware's fonts.c. Every glyph and metric the face reports must be
 * multiplied by this before it is drawn or laid out, or the pen and the ink would disagree; the
 * value is 1 for the whole rasterised ladder, so this is the identity there.
 */
function faceScale(face: Face): number {
  return face.upscale >= 1 ? face.upscale : 1;
}

/** Advance width in pixels, in the face's DRAWN space (so scaled for an upscaled face).
 *  Returns 0 for a character with no glyph, like font_advance(). */
export function fontAdvance(fontId: number, ch: string): number {
  const face = FACES[fontId];
  if (!face) return 0;
  const cps = codepoints(ch);
  if (cps.length === 0) return 0;
  return (glyphFor(face, cps[0]!)?.advance ?? 0) * faceScale(face);
}

/**
 * Measure a string: the sum of advances, and the face's LINE HEIGHT (not the tallest glyph's
 * ink height).
 *
 * The height is constant per face on purpose — the firmware's comment explains why, and the
 * consequence of getting it wrong is visible: a line's height would depend on which
 * characters happen to be in it, so a temperature would shift vertically as its digits
 * changed between refreshes.
 *
 * ALL METRICS ARE IN THE FACE'S DRAWN PIXELS, already multiplied by its block-scale factor.
 * fonts.c reports the BASE metrics (so a glyph's w/h matches the bitmap it points at) and the
 * firmware renderer scales them; this mirrors that exactly, so the preview and the panel agree.
 * The factor is 1 for every rasterised face, so this is the identity for all of them.
 *
 * Returns null when a character has no glyph, matching font_measure()'s failure. The caller
 * then draws nothing rather than guessing a width.
 */
export function fontMeasure(fontId: number, s: string): { w: number; h: number } | null {
  const face = FACES[fontId];
  if (!face) return null;
  const k = faceScale(face);
  let w = 0;
  for (const cp of codepoints(s)) {
    const g = glyphFor(face, cp);
    if (!g) return null;   /* no glyph: fail rather than guess a width, like font_measure() */
    w += g.advance;
  }
  return { w: w * k, h: face.lineHeight * k };
}

/** Horizontal offset of the text within its box. Unrecognised align falls back to 'L'. */
function offsetH(a: string, boxW: number, textW: number): number {
  // Match C integer division for oversized text with odd overflow.
  if (a === 'C') return Math.trunc((boxW - textW) / 2);
  if (a === 'R') return boxW - textW;
  return 0;
}

/** Vertical offset of the line box within its box. Unrecognised falls back to 'T'. */
function offsetV(a: string, boxH: number, lineH: number): number {
  if (a === 'M') return Math.trunc((boxH - lineH) / 2);
  if (a === 'B') return boxH - lineH;
  return 0;
}

/**
 * Stamp one glyph, clipped to the field box, painting only ink. Mirrors blit_glyph_clipped().
 *
 * CLIPPING TO THE BOX, not just to the panel, is what stops an over-long reading from
 * scribbling across the surrounding layout — a field that overflows is truncated.
 *
 * AN UPSCALED FACE DRAWS EACH SOURCE PIXEL AS A k x k BLOCK. `g.w`/`g.h` describe the BASE
 * bitmap (every metric from atlas-data is in base pixels — see faceScale), and each set source
 * bit is painted across the whole k x k block. Exact for 1 bpp, and the same technique the
 * firmware uses, so the preview cannot disagree with the panel (NFR-4). The block is clipped per
 * DESTINATION pixel, so a scaled glyph that overflows its box is truncated cleanly.
 */
function blitGlyphClipped(
  dst: Bitmap,
  gx: number,
  gy: number,
  face: Face,
  g: Glyph,
  k: number,
  f: ValueField,
  a?: AlertLayout,
): void {
  if (g.w === 0 || g.h === 0) return; /* blank glyph (space): nothing to draw */
  const pitch = (g.w + 7) >> 3;
  const x0 = f.x;
  const x1 = f.x + f.w;
  const y0 = f.y;
  const y1 = f.y + f.h;

  for (let sy = 0; sy < g.h; sy++) {
    const row = g.off + sy * pitch;
    for (let sx = 0; sx < g.w; sx++) {
      const byte = face.bits[row + (sx >> 3)];
      if (byte === undefined) continue;
      /* Atlas bit SET means ink; a clear bit is background and must be skipped, or the glyph
       * box would punch a white rectangle through the static layer beneath it. */
      if ((byte & (0x80 >> (sx & 7))) === 0) continue;
      const bx = gx + sx * k;
      const by = gy + sy * k;
      for (let dy = 0; dy < k; dy++) {
        const py = a ? a.group.y + reduced(by + dy - a.ink.y) : by + dy;
        if (py < y0 || py >= y1) continue;
        for (let dx = 0; dx < k; dx++) {
          const px = a ? a.numberX + reduced(bx + dx - a.ink.x) : bx + dx;
          if (px < x0 || px >= x1) continue;
          setPx(dst, px, py, true);
        }
      }
    }
  }
}

/**
 * Draw a weather icon into its box, painting only ink. Mirrors draw_icon() in render.c.
 *
 * Scaled to fit the box with NEAREST-NEIGHBOUR sampling: the source is 1 bpp, so there is no
 * grey to interpolate, and any smoother filter would blur the thin strokes that make a snowflake
 * a snowflake. Aspect ratio is preserved by using the smaller box dimension.
 */
function drawIcon(dst: Bitmap, f: ValueField, code: string | undefined): void {
  const idx = weatherIconIndex(code);
  if (idx === WeatherIcon.UNKNOWN) return;
  const ic = WEATHER_ICONS[idx];
  if (!ic) return;

  const side = Math.min(f.w, f.h);
  if (side <= 0) return;
  const offX = f.x + offsetH(f.alignH, f.w, side);
  const offY = f.y + offsetV(f.alignV, f.h, side);
  const srcPitch = (ic.w + 7) >> 3;

  for (let dy = 0; dy < side; dy++) {
    const sy = Math.floor((dy * ic.h) / side);
    if (sy < 0 || sy >= ic.h) continue;
    const py = offY + dy;
    if (py < f.y || py >= f.y + f.h) continue;
    for (let dx = 0; dx < side; dx++) {
      const sx = Math.floor((dx * ic.w) / side);
      if (sx < 0 || sx >= ic.w) continue;
      if ((ic.bits[sy * srcPitch + (sx >> 3)]! & (0x80 >> (sx & 7))) === 0) continue;
      const px = offX + dx;
      if (px < f.x || px >= f.x + f.w) continue;
      setPx(dst, px, py, true);
    }
  }
}

function textLayout(f: ValueField, s: string) {
  const face = FACES[f.fontId];
  if (!face) throw new Error(`unknown font id ${f.fontId} for text ${JSON.stringify(s)}`);
  const m = fontMeasure(f.fontId, s);
  if (!m) return;
  const k = faceScale(face);
  const x = f.x + offsetH(f.alignH, f.w, m.w);
  const baseline = f.y + offsetV(f.alignV, f.h, m.h) + face.ascent * k;
  return { face, k, x, baseline };
}

/** Draw one field's value. Mirrors draw_field(). */
function drawField(dst: Bitmap, f: ValueField, s: string | undefined, a?: AlertLayout): void {
  if (!s) return; /* nothing to show: leave the static layer intact */

  /* An icon box draws a PICTURE from the value, not the string itself: the value is the OWM
   * icon code, and rendering it as text would put "04n" on the glass. */
  if (f.kind === 'i') {
    drawIcon(dst, f, s);
    return;
  }

  const t = textLayout(f, s);
  if (!t) return;
  const { face, k, baseline } = t;
  let penX = t.x;
  for (const cp of codepoints(s)) {
    const g = glyphFor(face, cp);
    if (!g) break;
    blitGlyphClipped(dst, penX + g.bx * k, baseline + g.by * k, face, g, k, f, a);
    penX += g.advance * k;
  }
}

type Rect = Pick<ValueField, 'x' | 'y' | 'w' | 'h'>;
interface AlertLayout {
  ink: Rect;
  group: Rect;
  numberX: number;
  label: ValueField;
  text: string;
}

/** Match render.c's 15/16 reduction, retaining even single-pixel strokes. */
const reduced = (d: number) => Math.trunc((d * 15 + 8) / 16);
const clamp = (v: number, lo: number, hi: number) => Math.max(lo, Math.min(hi, v));

function inkBounds(f: ValueField, s?: string): Rect | undefined {
  if (!s) return;
  if (f.kind === 'i') return f;
  const t = textLayout(f, s);
  if (!t) return;
  let x = Infinity, y = Infinity, right = -Infinity, bottom = -Infinity;
  let pen = t.x;
  for (const cp of codepoints(s)) {
    const g = glyphFor(t.face, cp)!;
    if (g.w && g.h) {
      x = Math.min(x, pen + g.bx * t.k);
      y = Math.min(y, t.baseline + g.by * t.k);
      right = Math.max(right, pen + (g.bx + g.w) * t.k);
      bottom = Math.max(bottom, t.baseline + (g.by + g.h) * t.k);
    }
    pen += g.advance * t.k;
  }
  if (Number.isFinite(x)) return { x, y, w: right - x, h: bottom - y };
}

/** Centre the label beneath the visible digits, excluding font padding. */
function alertLayout(f: ValueField, s?: string): AlertLayout | undefined {
  if (!s || !f.alertLevel || f.alertLevel === 'none' || f.kind === 'i') return;
  const ink = inkBounds(f, s);
  if (!ink) return;
  const text = { advisory: 'Advisory', warning: 'Warning', severe: 'Severe' }[f.alertLevel];
  const nw = reduced(ink.w - 1) + 1, nh = reduced(ink.h - 1) + 1;
  const gap = nh >= 60 ? 4 : 2;
  for (const size of FACES[f.fontId]!.px >= 64 ? [20, 16] : [16]) {
    const fontId = faceIdForPx(size);
    const { w, h } = fontMeasure(fontId, text)!;
    const width = Math.max(nw, w), height = nh + gap + h;
    if (width > f.w || height > f.h) continue;
    const x = clamp(ink.x + Math.trunc((ink.w - width) / 2), f.x, f.x + f.w - width);
    const y = clamp(ink.y + Math.trunc((ink.h - height) / 2), f.y, f.y + f.h - height);
    if (x < 0 || y < 0 || x + width > PANEL_WIDTH || y + height > PANEL_HEIGHT) continue;
    const group = { x, y, w: width, h: height };
    const numberX = x + Math.trunc((width - nw) / 2);
    const label = { x: x + Math.trunc((width - w) / 2), y: y + nh + gap,
      w, h, fontId, alignH: 'L', alignV: 'T' };
    return { ink, group, numberX, label, text };
  }
}

function overlaps(a: Rect, b: Rect): boolean {
  return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
}

/** Check both possible positions of each neighbour, including its full-size fallback. */
function groupClear(b: Bitmap, g: Rect, fields: ValueField[], values: (string | undefined)[],
                    layouts: (AlertLayout | undefined)[], self: number): boolean {
  const area = { x: g.x - 3, y: g.y - 3, w: g.w + 6, h: g.h + 6 };
  for (const [i, f] of fields.entries()) {
    if (i === self || !overlaps(area, f)) continue;
    const ink = inkBounds(f, values[i]);
    if (ink && overlaps(area, ink)) return false;
    const other = layouts[i];
    if (other && overlaps(area, other.group)) return false;
  }
  for (let y = area.y; y < area.y + area.h; y++) {
    for (let x = area.x; x < area.x + area.w; x++) {
      if (getPx(b, x, y)) return false;
    }
  }
  return true;
}

/**
 * Compose a page: the static layer, then the values stamped into their boxes.
 *
 * `fields` and `values` are parallel, exactly like render_compose(). A missing value (or one
 * the caller could not resolve) is skipped rather than drawn as empty — the firmware behaves
 * the same way, so a failed fetch leaves the static art intact rather than blanking it.
 */
export function renderPage(
  staticLayer: Uint8Array,
  fields: ValueField[],
  values: (string | undefined)[],
): Bitmap {
  const b = createBitmap();
  b.data.set(staticLayer.subarray(0, b.data.length));
  // Match widgets.c before computing label positions and checking collisions.
  fields = fields.map(f => {
    const x = clamp(Math.trunc(f.x), 0, PANEL_WIDTH);
    const y = clamp(Math.trunc(f.y), 0, PANEL_HEIGHT);
    return { ...f, x, y, w: clamp(Math.trunc(f.w), 0, PANEL_WIDTH - x),
      h: clamp(Math.trunc(f.h), 0, PANEL_HEIGHT - y) };
  });
  const layouts = fields.map((f, i) => alertLayout(f, values[i]));
  const visible = layouts.map((a, i) => a && groupClear(b, a.group, fields, values, layouts, i));
  fields.forEach((f, i) => {
    const a = visible[i] ? layouts[i] : undefined;
    drawField(b, f, values[i], a);
    if (a) drawField(b, a.label, a.text);
  });
  return b;
}

/* ------------------------------------------------------------------ static layer ---- */

/** Labels and chrome the web app bakes into the static layer.
 *
 * `font` is a PIXEL SIZE, not a face index, and that distinction is load-bearing. The fixture
 * and the presets used to carry a bare face index, which was stable only while the panel had
 * exactly two faces: index 0 meant "the body face". When the ladder grew, index 0 became the
 * 16 px face, and every label authored as 0 silently shrank — the fixture, the preset and the
 * golden all disagreed with what the author meant, and the mismatch showed up as a byte
 * difference hundreds of pixels from the cause. A pixel size means the same thing forever, and
 * the ladder resolves it in ONE place (faceIdForPx). */
export interface StaticLabel {
  x: number;
  y: number;
  text: string;
  /** Pixel size; resolved to a ladder face by buildStaticLayer. */
  font: number;
}

/** A divider: full width, inset by `inset` on each side. */
export interface StaticRule {
  y: number;
  thickness: number;
  inset: number;
}

/** Draw a string as a value field — the same path the device uses for a dynamic value, and
 *  the one the firmware's own golden generator uses to bake labels. */
export function drawText(
  b: Bitmap,
  x: number,
  y: number,
  text: string,
  fontId: number,
  w = 500,
  h = 40,
): void {
  drawField(b, { x, y, w, h, alignH: 'L', alignV: 'T', fontId }, text);
}

/**
 * Build the static layer: white, with labels and rules. Mirrors golden_build_static_layer()
 * from the firmware's tools/golden/default_layout.h — deliberately, because the golden test
 * compares this exact image against the device's.
 *
 * A LABEL'S CLIP BOX IS THE REST OF THE PANEL, not a fixed 500x40. A label is ONE LINE of text
 * with no width or height of its own (see model/config.ts), and its pen origin is its (x, y); the
 * box exists only to CLIP the glyphs. A fixed 500x40 box was silently too small the moment the
 * font ladder grew past the 40 px face (line height 49): a heading set at 48 px or larger was cut
 * off at 40 px tall, and any heading wider than 500 px lost its tail — the reported "resizing
 * header text above 40 cuts off". Sizing the box from the label's own origin to the panel edge
 * gives the origin the renderer needs while never clipping a glyph the panel could show; the
 * canvas still bounds ink to the panel, which is the only clip a label should ever hit.
 */
export function buildStaticLayer(labels: StaticLabel[], rules: StaticRule[], images: StaticImage[] = []): Bitmap {
  const b = createBitmap();
  /* A PICTURE IS INK, SO THE ORDER DOES NOT MATTER — and that is a property worth stating rather
   * than leaving implicit. Every element here (a picture, a heading, a divider) only ever SETS
   * ink; none paints white. So a picture and a heading that overlap both survive, whichever is
   * drawn first, and the user can put a caption on a picture without losing either. Painting the
   * pictures first is simply the order that reads naturally. */
  for (const im of images) blitInk(b, im);
  for (const l of labels) {
    drawText(b, l.x, l.y, l.text, faceIdForPx(l.font), b.width - l.x, b.height - l.y);
  }
  for (const r of rules) {
    for (let t = 0; t < r.thickness; t++) {
      for (let x = r.inset; x < b.width - r.inset; x++) {
        setPx(b, x, r.y + t, true);
      }
    }
  }
  return b;
}

/**
 * Blit a 1 bpp ink patch onto the layer, in the ATLAS convention (a set source bit is ink).
 *
 * DELIBERATELY THE SAME OPERATION AS blitMasked() FOR GLYPHS: an image is stamped as ink onto
 * whatever is underneath, and a white source pixel is TRANSPARENT rather than white — so a picture
 * cannot punch a white rectangle through a divider it overlaps. That matters because the user can
 * drag an image box over a rule.
 *
 * Coordinates are whole pixels by the time they get here (clampPlacement rounds), and setPx floors
 * anyway, so a patch can never land on a half pixel and vanish.
 */
export function blitInk(dst: Bitmap, im: StaticImage): void {
  for (let sy = 0; sy < im.h; sy++) {
    const row = sy * im.pitch;
    for (let sx = 0; sx < im.w; sx++) {
      const byte = im.ink[row + (sx >> 3)];
      if (byte === undefined) continue;
      if ((byte & (0x80 >> (sx & 7))) === 0) continue; /* source clear = white = transparent */
      setPx(dst, im.x + sx, im.y + sy, true);
    }
  }
}
