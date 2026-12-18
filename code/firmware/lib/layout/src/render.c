#include "render.h"
#include "alerts.h"
#include "fonts.h"
#include "weather_icons.h"
#include <string.h>

/* Horizontal offset of the text within its box, for 'L'/'C'/'R'. */
static int offset_h(char a, int box_w, int text_w)
{
    if (a == 'C') return (box_w - text_w) / 2;
    if (a == 'R') return box_w - text_w;
    return 0;                       /* 'L' and anything unrecognised */
}

/* Vertical offset of the line box within its box, for 'T'/'M'/'B'. */
static int offset_v(char a, int box_h, int line_h)
{
    if (a == 'M') return (box_h - line_h) / 2;
    if (a == 'B') return box_h - line_h;
    return 0;                       /* 'T' and anything unrecognised */
}

typedef struct { int x, y, w, h; } rect_t;
typedef struct {
    rect_t ink, group;
    int number_x;
    value_field_t label;
} alert_layout_t;

/* Scale only active readings to 15/16, between the coarse atlas sizes.
 * Map ink forward so even a one-pixel stroke survives. */
static int reduced(int d) { return (d * 15 + 8) / 16; }

/* Stamp one glyph, clipped to the field box, painting only INK.
 *
 * White pixels are deliberately skipped rather than written: the static layer underneath
 * carries the chrome, and a solid-white glyph box would punch a rectangle out of it. This
 * is the `transparent_white = 1` behaviour render.h promises.
 *
 * Clipping to the box (not just to the panel) is what stops an over-long reading from
 * overwriting the surrounding static art — a field that overflows is truncated, not
 * allowed to scribble across the layout.
 *
 * AN UPSCALED FACE DRAWS EACH SOURCE PIXEL AS A k x k BLOCK. `bits`, `w` and `h` describe the
 * BASE face's bitmap (every metric from fonts.c is in base pixels — see font_scale() in
 * fonts.h), and every set source bit is painted across the whole k x k block. This is exact for
 * a 1 bpp glyph — there is no grey to interpolate — and it is the same technique
 * draw_line_scaled() in provscreen.c already uses. The block is clipped per DESTINATION pixel,
 * so a scaled glyph that overflows its box is truncated cleanly rather than writing outside it. */
static void blit_glyph_clipped(canvas_t *c, int gx, int gy,
                               const uint8_t *bits, int w, int h, int k,
                               const value_field_t *f, const alert_layout_t *a)
{
    if (!bits) return;              /* blank glyph (space): nothing to draw */
    if (k < 1) k = 1;

    const int pitch = (w + 7) / 8;
    const int x0 = f->x, x1 = f->x + f->w;
    const int y0 = f->y, y1 = f->y + f->h;

    for (int sy = 0; sy < h; sy++) {
        const uint8_t *row = bits + (size_t)sy * pitch;
        for (int sx = 0; sx < w; sx++) {
            if (!((row[sx >> 3] >> (7 - (sx & 7))) & 1)) continue;   /* white: leave it */
            const int bx = gx + sx * k;
            const int by = gy + sy * k;
            for (int dy = 0; dy < k; dy++) {
                const int py = a ? a->group.y + reduced(by + dy - a->ink.y) : by + dy;
                if (py < y0 || py >= y1) continue;
                for (int dx = 0; dx < k; dx++) {
                    const int px = a ? a->number_x + reduced(bx + dx - a->ink.x) : bx + dx;
                    if (px < x0 || px >= x1) continue;
                    canvas_set_px(c, px, py, 1);
                }
            }
        }
    }
}

/* Draw a weather icon into its box, painting only ink over the static layer.
 *
 * THE ICON IS SCALED TO FIT ITS BOX rather than drawn at a fixed size: the box is what the user
 * drew, and an icon larger than its box would spill over the surrounding chrome while one much
 * smaller would look stranded. The aspect ratio is preserved by using the smaller of the two box
 * dimensions, and the result is centred per the box's own alignment.
 *
 * ONLY NEAREST-NEIGHBOUR SAMPLING IS USED, because the source is 1 bpp. There is no grey to
 * interpolate: scaling a 1-bit icon with any smoother filter would either blur it into grey
 * (which the panel cannot show) or, at the downscale ratios involved, drop the thin strokes that
 * make a snowflake a snowflake. */
static void draw_icon(canvas_t *c, const value_field_t *f, const char *code)
{
    const int idx = weather_icon_index(code);
    if (idx < 0 || idx >= WEATHER_ICON_COUNT) return;
    const weather_icon_t *ic = &weather_icons[idx];
    if (!ic->bits || ic->w <= 0 || ic->h <= 0) return;

    const int box = (f->w < f->h) ? f->w : f->h;
    if (box <= 0) return;
    const int side = box;                 /* square icons: the set is drawn square */
    const int off_x = f->x + offset_h(f->align_h, f->w, side);
    const int off_y = f->y + offset_v(f->align_v, f->h, side);

    const int src_pitch = (ic->w + 7) / 8;
    for (int dy = 0; dy < side; dy++) {
        const int sy = (int)((long)dy * ic->h / side);
        if (sy < 0 || sy >= ic->h) continue;
        const int py = off_y + dy;
        if (py < f->y || py >= f->y + f->h) continue;   /* clip to the box */
        for (int dx = 0; dx < side; dx++) {
            const int sx = (int)((long)dx * ic->w / side);
            if (sx < 0 || sx >= ic->w) continue;
            if (!((ic->bits[(size_t)sy * src_pitch + (sx >> 3)] >> (7 - (sx & 7))) & 1)) continue;
            const int px = off_x + dx;
            if (px < f->x || px >= f->x + f->w) continue;
            canvas_set_px(c, px, py, 1);
        }
    }
}

typedef struct { int x, baseline, k; } text_layout_t;

static int layout_text(const value_field_t *f, const char *s, text_layout_t *t)
{
    int w, h;
    if (font_measure(f->font_id, s, &w, &h)) return 0;
    /* Atlas metrics are in base pixels, including on upscaled faces. */
    t->k = font_scale(f->font_id);
    t->x = f->x + offset_h(f->align_h, f->w, w * t->k);
    t->baseline = f->y + offset_v(f->align_v, f->h, h * t->k) + font_ascent(f->font_id) * t->k;
    return 1;
}

static void draw_field(canvas_t *c, const value_field_t *f, const char *s, const alert_layout_t *a)
{
    if (!s || !*s) return;          /* nothing to show: leave the static layer intact */

    /* An icon box draws a PICTURE from the value, not the string itself: the value is the OWM
     * icon code ("04n"), and a code rendered as text would put "04n" on the glass. */
    if (f->kind == VALUE_KIND_ICON) {
        draw_icon(c, f, s);
        return;
    }

    text_layout_t t;
    if (!layout_text(f, s, &t)) return;
    font_id_t font = (font_id_t)f->font_id;
    int pen_x = t.x;
    const int k = t.k, baseline = t.baseline;

    /* Walk by UTF-8 CHARACTER and use the CODEPOINT API.
     *
     * Stepping one byte at a time and passing the lead byte to the char-based API could never
     * find a multi-byte glyph: the char API is one byte, so it would read the NEXT byte in
     * memory looking for a continuation and fail. The degree sign (U+00B0) is two bytes, and
     * "68.4°F" would have drawn as "68.4" with the unit silently missing. */
    const char *p = s;
    while (*p) {
        const unsigned cp = font_utf8_next(&p);

        const uint8_t *bits = NULL;
        int w = 0, h = 0, bx = 0, by = 0;
        if (font_glyph_cp(font, cp, &bits, &w, &h) != 0) break;
        if (font_bearing_cp(font, cp, &bx, &by) != 0) break;
        blit_glyph_clipped(c, pen_x + bx * k, baseline + by * k, bits, w, h, k, f, a);
        pen_x += font_advance_cp(font, cp) * k;
    }
}

/* Use the actual glyph bounds. The atlas line box includes leading and
 * descender space, which can exceed the entire widget on the larger faces. */
static int ink_bounds(const value_field_t *f, const char *s, rect_t *ink)
{
    if (!s || !*s) return 0;
    if (f->kind == VALUE_KIND_ICON) {
        *ink = (rect_t){ f->x, f->y, f->w, f->h };
        return 1;
    }
    text_layout_t t;
    if (!layout_text(f, s, &t)) return 0;
    int right = 0, bottom = 0, found = 0;
    while (*s) {
        const unsigned cp = font_utf8_next(&s);
        const uint8_t *bits;
        int w, h, bx, by;
        if (font_glyph_cp(f->font_id, cp, &bits, &w, &h) ||
            font_bearing_cp(f->font_id, cp, &bx, &by)) return 0;
        if (w && h) {
            const int x = t.x + bx * t.k, y = t.baseline + by * t.k;
            if (!found || x < ink->x) ink->x = x;
            if (!found || y < ink->y) ink->y = y;
            if (!found || x + w * t.k > right) right = x + w * t.k;
            if (!found || y + h * t.k > bottom) bottom = y + h * t.k;
            found = 1;
        }
        t.x += font_advance_cp(f->font_id, cp) * t.k;
    }
    if (!found) return 0;
    ink->w = right - ink->x;
    ink->h = bottom - ink->y;
    return 1;
}

static int clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* Centre the label under the digits, keeping the pair close to the original
 * reading's centre. If a smaller label can't fit, leave the reading alone. */
static const char *alert_layout(const value_field_t *f, const char *s, alert_layout_t *a)
{
    static const char *const names[] = { NULL, "Advisory", "Warning", "Severe" };
    if (!f->alert_level || f->alert_level > ALERT_SEVERE ||
        f->kind == VALUE_KIND_ICON || !ink_bounds(f, s, &a->ink)) return NULL;
    const char *name = names[f->alert_level];
    const int nw = reduced(a->ink.w - 1) + 1, nh = reduced(a->ink.h - 1) + 1;
    const int gap = nh >= 60 ? 4 : 2;
    for (int font = font_px(f->font_id) >= 64 ? FONT_20 : FONT_16; font >= FONT_16; --font) {
        int w, h;
        if (font_measure(font, name, &w, &h)) continue;
        const int width = nw > w ? nw : w, height = nh + gap + h;
        if (width > f->w || height > f->h) continue;
        const int x = clamp(a->ink.x + (a->ink.w - width) / 2, f->x, f->x + f->w - width);
        const int y = clamp(a->ink.y + (a->ink.h - height) / 2, f->y, f->y + f->h - height);
        if (x < 0 || y < 0 || x + width > EPD_WIDTH || y + height > EPD_HEIGHT) continue;
        a->group = (rect_t){ x, y, width, height };
        a->number_x = x + (width - nw) / 2;
        a->label = (value_field_t){ .x=x + (width - w) / 2, .y=y + nh + gap,
                                    .w=w, .h=h, .font_id=font };
        return name;
    }
    return NULL;
}

static int overlaps(rect_t a, rect_t b)
{
    return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
}

/* Check both possible positions of each neighbour. A blocked neighbour will
 * revert to full size. Read across band boundaries so every band reaches the
 * same decision, even when only one row of the label touches artwork. */
static int group_clear(rect_t g, render_read_fn read, void *ctx, const value_field_t *fields,
                       const char *const *values, int n, int self)
{
    const int left = g.x < 3 ? 0 : g.x - 3, top = g.y < 3 ? 0 : g.y - 3;
    const int right = clamp(g.x + g.w + 3, 0, EPD_WIDTH);
    const int bottom = clamp(g.y + g.h + 3, 0, EPD_HEIGHT);
    const rect_t area = { left, top, right - left, bottom - top };
    for (int j = 0; j < n; ++j) {
        const value_field_t *f = &fields[j];
        if (j == self || !overlaps(area, (rect_t){ f->x, f->y, f->w, f->h })) continue;
        rect_t ink;
        if (ink_bounds(f, values[j], &ink) && overlaps(area, ink)) return 0;
        alert_layout_t other;
        if (alert_layout(f, values[j], &other) && overlaps(area, other.group)) return 0;
    }
    uint8_t row[EPD_PITCH];
    const int bytes = (right + 7) / 8 - left / 8;
    for (int y = top; y < bottom; ++y) {
        if (read(ctx, y * EPD_PITCH + left / 8, row, bytes)) return -1;
        /* Ignore pixels outside the margin in the first and last packed bytes. */
        row[0] |= (uint8_t)~(0xffu >> (left & 7));
        if (right & 7) row[bytes - 1] |= 0xffu >> (right & 7);
        for (int b = 0; b < bytes; ++b) if (row[b] != 0xff) return 0;
    }
    return 1;
}

static int draw_fields(canvas_t *c, render_read_fn read, void *ctx,
                       const value_field_t *fields, const char *const *values, int n)
{
    for (int i = 0; i < n; ++i) {
        const value_field_t *f = &fields[i];
        if (f->y >= c->y_off + c->h || f->y + f->h <= c->y_off) continue;
        alert_layout_t a;
        const char *name = alert_layout(f, values[i], &a);
        const int show = name ? group_clear(a.group, read, ctx, fields, values, n, i) : 0;
        if (show < 0) return -1;
        draw_field(c, f, values[i], show ? &a : NULL);
        if (show) draw_field(c, &a.label, name, NULL);
    }
    return 0;
}

int render_compose_stream(canvas_t *c, render_read_fn read, void *ctx,
                          const value_field_t *fields, const char *const *values,
                          int n_fields)
{
    if (!c || !c->px || !read) return -1;
    if (n_fields < 0) return -1;
    if (n_fields > 0 && (!fields || !values)) return -1;

    /* The static layer IS the base image: the web app already drew all the chrome, labels
     * and units at full panel resolution (FR-1). Copy it in fixed windows so the caller
     * never needs the whole 78,200 bytes resident. */
    uint8_t window[RENDER_CHUNK];
    for (size_t off = 0; off < EPD_FB_BYTES; off += sizeof(window)) {
        size_t n = sizeof(window);
        if (off + n > EPD_FB_BYTES) n = EPD_FB_BYTES - off;
        if (read(ctx, off, window, n) != 0) return -1;
        memcpy(c->px + off, window, n);
    }

    return draw_fields(c, read, ctx, fields, values, n_fields);
}

int render_compose_band(canvas_t *c, render_read_fn read, void *ctx,
                        const value_field_t *fields, const char *const *values,
                        int n_fields)
{
    if (!c || !c->px || !read) return -1;
    if (c->h <= 0) return -1;                       /* canvas_init_band with nothing to hold */
    if (n_fields < 0) return -1;
    if (n_fields > 0 && (!fields || !values)) return -1;

    /* Copy the static layer ONE BAND at a time, straight from the caller's reader. Reading the
     * whole 78,200-byte layer and slicing it here would defeat the point: the caller would need a
     * full-frame buffer to read into, which is the memory this function exists to avoid. */
    uint8_t window[RENDER_CHUNK];
    const size_t row_bytes = (size_t)c->h * EPD_PITCH;
    for (size_t off = 0; off < row_bytes; off += sizeof(window)) {
        size_t n = sizeof(window);
        if (off + n > row_bytes) n = row_bytes - off;
        /* The reader serves the WHOLE panel, so the band's first row is at panel offset
         * y_off * EPD_PITCH. A reader that assumed offset 0 would copy the top of the picture into
         * every band, which is exactly the kind of mistake that looks like a renderer bug. */
        if (read(ctx, (size_t)c->y_off * EPD_PITCH + off, window, n) != 0) return -1;
        memcpy(c->px + off, window, n);
    }

    /* Layout uses panel coordinates even when a band contains just part of a label. */
    return draw_fields(c, read, ctx, fields, values, n_fields);
}

/* Adapter so the in-memory path shares one implementation with the streaming path. */
static int mem_reader(void *ctx, size_t offset, uint8_t *dst, size_t len)
{
    memcpy(dst, (const uint8_t *)ctx + offset, len);
    return 0;
}

int render_compose(canvas_t *c, const uint8_t *static_layer,
                   const value_field_t *fields, const char *const *values,
                   int n_fields)
{
    if (!static_layer) return -1;
    return render_compose_stream(c, mem_reader, (void *)(uintptr_t)static_layer,
                                 fields, values, n_fields);
}
