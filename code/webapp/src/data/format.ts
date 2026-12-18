/**
 * Value formatting for the panel (FR-23).
 *
 * The device renders whatever string it is handed, so this is where a number becomes the exact
 * text that appears on the glass. That makes it worth being strict about: a wrong fallback or a
 * stray "NaN" is not a cosmetic bug, it is what the user reads off the wall.
 */

import { MAX_ALERT_RULES_PER_WIDGET, type AlertLevel, type AlertRule, type Format } from '../model/config';
import { evaluateAlerts, SEVERITY, worstLevel } from '../alerts/rules';

export interface Reading {
  value: number;
  /** 'ok' when the value is real; anything else means it could not be read. */
  status: string;
}

/**
 * A reading the DEVICE resolved, as the editor needs it (see previewValue).
 *
 * `text` is exactly what the panel draws. `value` is present ONLY when the device reported that
 * `text` is that number's plain rendering, in which case the app may re-format it locally so a
 * format edit shows up without a save and a repaint.
 */
export interface LiveValue {
  text: string;
  value?: number;
}

/** The default shown when there is no reading, matching the firmware's "--". */
export const DEFAULT_FALLBACK = '--';

/**
 * Format a number to `decimals` places EXACTLY as the firmware's `snprintf("%.*f")` does.
 *
 * WHY NOT `toFixed`. The device draws this string through C's printf, and the two languages round
 * a HALF DIFFERENTLY: printf rounds half-to-EVEN (the FPU's default mode), while toFixed rounds
 * half-away-from-zero. They disagree on every exact tie — and a tie is not exotic here, it is the
 * common case for a weather reading: 72.5 °F at zero decimals is exactly a tie, printf draws "72"
 * and toFixed gives "73". The preview would then contradict the glass for a whole class of ordinary
 * readings, which is the preview-is-a-confident-lie failure NFR-4 exists to prevent.
 *
 * WHY NOT SCALE BY 10^d AND ROUND. That is the obvious implementation and it is wrong: `0.05 * 10`
 * is exactly 0.5 in binary floating point, so a value that is ACTUALLY a hair above 0.05 loses the
 * distinction and rounds DOWN where printf rounds up. Measured against printf over 161
 * (value, decimals) pairs, the scaling version mismatched 9 — every one a value sitting just off a
 * boundary, which is precisely where a weather reading tends to land.
 *
 * SO THE ARITHMETIC IS EXACT. A double is a mantissa and a power of two, so its value times 10^d is
 * an exact RATIONAL, and rounding that to an integer with BigInt reproduces the FPU's result
 * without any intermediate rounding of its own. The comparison test against the C reference (161
 * pairs, including the tie and near-tie cases) is what keeps the two implementations honest.
 */
export function fixedToEven(value: number, decimals: number): string {
  const d = Math.max(0, Math.min(6, Math.trunc(decimals)));
  if (!Number.isFinite(value)) return '';

  /* NEGATIVE ZERO IS STILL NEGATIVE TO PRINTF. `-0.0 < 0` is FALSE, so a sign test alone missed
   * it and `printf("%.1f", -0.0)` writes "-0.0" while this wrote "0.0". Object.is is the only way
   * to see a -0 in JavaScript, and it is needed here rather than in a nice-to-have: the value
   * itself is what the device stores, and the two renderings must be identical strings. */
  const neg = value < 0 || Object.is(value, -0);
  const v = Math.abs(value);
  if (v === 0) {
    const z = d === 0 ? '0' : `0.${'0'.repeat(d)}`;
    return neg ? `-${z}` : z;
  }

  /* Decompose the double: value = mantissa * 2^exponent, exactly. */
  const buf = new DataView(new ArrayBuffer(8));
  buf.setFloat64(0, v);
  const hi = buf.getUint32(0);
  const lo = buf.getUint32(4);
  const expBits = (hi >>> 20) & 0x7ff;
  const frac = (BigInt(hi & 0xfffff) << 32n) | BigInt(lo);
  let mant: bigint;
  let exp: number;
  if (expBits === 0) {
    /* Subnormal: no implicit leading 1. */
    mant = frac;
    exp = -1074;
  } else {
    mant = frac | (1n << 52n);
    exp = expBits - 1075;
  }

  /* Round v * 10^d to an integer, half-to-even — the same decision printf's FPU makes. */
  const pow10 = 10n ** BigInt(d);
  let q: bigint;
  if (exp >= 0) {
    q = mant * (1n << BigInt(exp)) * pow10;    /* already an integer: no rounding at all */
  } else {
    const num = mant * pow10;
    const den = 1n << BigInt(-exp);
    q = num / den;
    const rem = num % den;
    const twice = rem * 2n;
    if (twice > den) q += 1n;
    else if (twice === den && q % 2n !== 0n) q += 1n;
  }

  const digits = q.toString();
  let body: string;
  if (d === 0) {
    body = digits;
  } else {
    const padded = digits.padStart(d + 1, '0');
    body = `${padded.slice(0, -d)}.${padded.slice(-d)}`;
  }
  /* PRINTF KEEPS THE SIGN ON A NEGATIVE VALUE THAT ROUNDS TO ZERO — it writes "-0" and "-0.0",
   * verified on hardware-adjacent ground truth: `printf("%.1f", -0.05)` is "-0.1" and
   * `printf("%.0f", -0.5)` is "-0". A -0.4 °F reading is real (it is below freezing, not calm), so
   * the sign carries information and the preview must not drop it. The ONLY case with no sign is a
   * true +0.0, which `neg` already excludes. */
  return neg ? `-${body}` : body;
}

/** Match parse_format() in widgets.c, including hand-edited layouts. */
export function displayDecimals(decimals?: number): number {
  const n = typeof decimals === 'number' ? Math.trunc(decimals) : 1;
  return n >= 0 && n <= 6 ? n : 1;
}

/**
 * Format a reading for display.
 *
 * A NON-FINITE OR UNAVAILABLE READING NEVER RENDERS AS A NUMBER. `NaN.toFixed(1)` is the
 * string "NaN" and a failed fetch often parses to 0 — both would be displayed as if they were
 * real readings, and 0°F is entirely plausible weather. The fallback is the only honest thing
 * to show, and it matches what the firmware draws (`fmt_temp` in app_refresh.c).
 */
export function formatValue(v: Reading, f?: Format): string {
  const fallback = f?.fallback ?? DEFAULT_FALLBACK;

  if (!v || v.status !== 'ok') return fallback;
  if (!Number.isFinite(v.value)) return fallback;

  const decimals = f?.decimals ?? 1;
  if (!Number.isFinite(decimals) || decimals < 0 || decimals > 6) return fallback;

  const body = fixedToEven(v.value, decimals);
  return `${f?.prefix ?? ''}${body}${f?.suffix ?? ''}`;
}

/**
 * Format a value that has no reading yet — used for the editor's placeholder, so a preview
 * shows the same dashes the device would rather than a made-up number.
 */
export function formatPlaceholder(f?: Format): string {
  return `${f?.prefix ?? ''}${f?.fallback ?? DEFAULT_FALLBACK}${f?.suffix ?? ''}`;
}

export interface PreviewValue {
  text: string;
  level: AlertLevel;
}

/** Use the unrounded reading for thresholds and the edited format for the text.
 * The preview toggle simulates the strongest configured marker, including on
 * cold-only rules. Simulating an alert never invents a temperature. */
export function previewValue(
  w: { id?: string; role?: string; format?: Format; alerts?: AlertRule[] },
  live: Record<string, LiveValue | string> = {},
  simulate = false,
): PreviewValue {
  if (w.role !== 'dynamic') return { text: '', level: 'none' };
  const entry = w.id && Object.prototype.hasOwnProperty.call(live, w.id) ? live[w.id] : undefined;
  const value = typeof entry === 'object' ? entry.value : undefined;
  // Imported layouts can exceed the editor's cap. Mirror parse_rules() by
  // counting only usable rules toward the firmware's fixed array.
  const rules = Array.isArray(w.alerts)
    ? w.alerts.filter(r => Number.isFinite(r?.threshold) && SEVERITY[r.level] > 0)
      .slice(0, MAX_ALERT_RULES_PER_WIDGET)
    : [];
  const level = simulate
    ? worstLevel(rules.map(rule => rule.level))
    : evaluateAlerts(rules, value ?? NaN);
  if (value !== undefined) {
    const format = { ...w.format, decimals: displayDecimals(w.format?.decimals) };
    return { text: formatValue({ status: 'ok', value }, format), level };
  }
  // Empty text is a valid reading, e.g. a quiet official weather alert bar.
  const text = typeof entry === 'string' ? entry : entry?.text ?? formatPlaceholder(w.format);
  return { text, level };
}
