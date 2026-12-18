import { describe, it, expect } from 'vitest';
import { previewValue } from '../src/data/format';
import type { Widget } from '../src/model/config';

describe('preview with device-resolved values (FR-27)', () => {
  const dyn = (over: Partial<Widget> = {}): Widget => ({
    id: 'w1', x: 0, y: 0, w: 10, h: 10, role: 'dynamic', ...over,
  });

  /* The whole point of the endpoint: when the device has a real reading, the preview shows THAT
   * string rather than the placeholder, because the device produced it with the same formatter
   * that draws the glass. */
  it('shows the device value when one is available', () => {
    const w = dyn({ format: { fallback: '--' } });
    expect(previewValue(w, { w1: '58.0°F' }).text).toBe('58.0°F');
  });

  /* With nothing from the device the placeholder is shown — which is what the panel itself shows
   * before its first successful fetch, so the two agree either way. */
  it('falls back to the placeholder with no device value', () => {
    const w = dyn({ format: { fallback: '--', suffix: '°F' } });
    expect(previewValue(w, {}).text).toBe('--°F');
    expect(previewValue(w, { other: '58.0°F' }).text).toBe('--°F');
  });

  /* A widget with no id cannot be matched to a device value at all. */
  it('falls back for a widget with no id', () => {
    const w: Widget = { id: '', x: 0, y: 0, w: 10, h: 10, role: 'dynamic', format: { fallback: '--' } };
    expect(previewValue(w, { w1: '58.0°F' }).text).toBe('--');
  });

  const cold = dyn({
    format: { decimals: 0, suffix: '°F' },
    alerts: [
      { op: 'lte', threshold: 20, level: 'severe' },
      { op: 'lte', threshold: 32, level: 'advisory' },
    ],
  });

  it.each([
    [0, '0°F', 'severe'],
    [20, '20°F', 'severe'],
    [20.1, '20°F', 'advisory'],
    [27.4, '27°F', 'advisory'],
    [32, '32°F', 'advisory'],
    [32.1, '32°F', 'none'],
  ] as const)('formats %s independently of its raw threshold result', (value, text, level) => {
    expect(previewValue(cold, { w1: { text: String(value), value } })).toEqual({ text, level });
  });

  it.each([-1, 7, Infinity, NaN])('uses one decimal for invalid precision %s during an alert', decimals => {
    const w = { ...cold, format: { decimals, suffix: '°F' } };
    expect(previewValue(w, { w1: { text: '27°F', value: 27.42 } }))
      .toEqual({ text: '27.4°F', level: 'advisory' });
  });

  it('applies the firmware rule limit to live and simulated markers', () => {
    const advisory = { op: 'lte', threshold: 32, level: 'advisory' } as const;
    const w = dyn({ alerts: [...Array(6).fill(advisory), { ...advisory, level: 'severe' }] });
    for (const simulate of [false, true]) {
      expect(previewValue(w, { w1: { text: '25', value: 25 } }, simulate).level).toBe('advisory');
    }
  });

  it('simulates the strongest marker without replacing the reading', () => {
    expect(previewValue(cold, { w1: { text: '65°F', value: 65 } }, true))
      .toEqual({ text: '65°F', level: 'severe' });
    expect(previewValue(cold, {}, true)).toEqual({ text: '--°F', level: 'severe' });
  });

  it('never infers a numeric value or an alert from text, a fallback or a missing reading', () => {
    for (const text of ['off', 'severe', '12', '--']) {
      expect(previewValue(cold, { w1: { text } })).toEqual({ text, level: 'none' });
    }
    expect(previewValue(cold)).toEqual({ text: '--°F', level: 'none' });
    expect(previewValue({ role: 'static' }, {}, true)).toEqual({ text: '', level: 'none' });
  });

  /* An empty string from the device is a REAL value (the alert bar ships with "" so quiet
   * weather leaves it blank), not a missing one — so it must not be replaced by the fallback. */
  it('treats an empty device value as a real value, not a miss', () => {
    const w = dyn({ format: { fallback: '--' } });
    expect(previewValue(w, { w1: '' }).text).toBe('');
  });

  /* A static widget draws no value, as on the device. */
  it('gives a static widget no text even with a device value', () => {
    expect(previewValue({ id: 'w1', role: 'static' }, { w1: '58.0°F' }).text).toBe('');
  });

  /* ---- re-formatting a live reading locally (the "editor doesn't show updated values" fix) ----
   *
   * The device formats `text` with the STORED decimals/prefix/suffix, so echoing it means a format
   * edit shows nothing until the config is saved and the panel has redrawn — the reported symptom.
   * When the device also reports the raw reading and flags that `text` is that number's rendering,
   * the app re-formats locally and the new format appears at once.
   */
  it('re-formats a live reading with the EDITED format, without waiting for a save', () => {
    const w = dyn({ format: { decimals: 0, suffix: '°F' } });
    /* The device drew "72.5°F" with the old format (1 decimal, no prefix); the user has since set 0
     * decimals. The box must show the new formatting immediately. */
    expect(previewValue(w, { w1: { text: '72.5°F', value: 72.5 } }).text).toBe('72°F');
  });

  it('applies an edited prefix and suffix to the live reading', () => {
    const w = dyn({ format: { decimals: 1, prefix: 'layers ', suffix: ' units' } });
    expect(previewValue(w, { w1: { text: '0.5', value: 0.5 } }).text).toBe('layers 0.5 units');
  });

  /* THE DIGITS MUST BE printf's, NOT toFixed's. 72.5 at zero decimals is an exact tie: printf
   * rounds half-to-EVEN and draws "72", while toFixed rounds half-away-from-zero and gives "73".
   * The preview would then contradict the glass for an ordinary weather reading — the exact
   * preview-is-a-confident-lie failure NFR-4 exists to prevent. */
  it('rounds a tie the way the device does (half-to-even, not toFixed)', () => {
    const w = dyn({ format: { decimals: 0 } });
    expect(previewValue(w, { w1: { text: '72.5', value: 72.5 } }).text).toBe('72');
    expect(previewValue(w, { w1: { text: '73.5', value: 73.5 } }).text).toBe('74');
  });

  /* A TEXT READING IS ECHOED, NEVER RE-FORMATTED. The device reports no `value` for one (a
   * condition word, a binary sensor's "on"/"off"), and re-format would put a number over a word the
   * panel shows. Same for an icon code and for an alert word, which is exactly why the device
   * reports WHICH branch it took rather than letting the app infer it from the string. */
  it('echoes a text reading rather than inventing a number', () => {
    const w = dyn({ format: { decimals: 0, suffix: '°F' } });
    expect(previewValue(w, { w1: { text: 'Clouds' } }).text).toBe('Clouds');
    expect(previewValue(w, { w1: { text: 'off' } }).text).toBe('off');
  });

  /* A LIVE VALUE THAT HAPPENS TO BE ZERO MUST STILL ROUND-TRIP: `value: 0` is a real reading (0 °F
   * is plausible weather), so a re-format gated on truthiness instead of presence would drop it. */
  it('re-formats a zero reading', () => {
    const w = dyn({ format: { decimals: 1, suffix: '°F' } });
    expect(previewValue(w, { w1: { text: '0.0°F', value: 0 } }).text).toBe('0.0°F');
    const w2 = dyn({ format: { decimals: 0, prefix: '[' } });
    expect(previewValue(w2, { w1: { text: '0.0', value: 0 } }).text).toBe('[0');
  });

  /* An OLDER DEVICE, or a test, that supplies only the string: echo it. The re-format is an
   * improvement, never a requirement — a device that does not report the raw reading must keep
   * working exactly as before. */
  it('echoes a bare string from a device that reports no raw reading', () => {
    const w = dyn({ format: { decimals: 0, suffix: '°F' } });
    expect(previewValue(w, { w1: '58.0°F' }).text).toBe('58.0°F');
  });
});
