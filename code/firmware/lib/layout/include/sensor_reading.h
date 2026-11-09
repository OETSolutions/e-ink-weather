#pragma once

/* HW-1's operating-range guard: what the panel temperature register actually tells us,
 * and what the firmware is entitled to DO about it.
 *
 * WHY THIS EXISTS AS A PURE, HOST-TESTED FUNCTION. The range rule (thermal_guard.h) is a
 * datasheet fact and was already tested. What broke on hardware was the reasoning around
 * it, which lived as `static` variables inside app_refresh.c where no host test could
 * reach it: on 2026-11-09 the panel stopped drawing for 4.6 hours while every other
 * subsystem stayed healthy and the whole suite was green. That judgement is extracted here
 * so it can be tested without a panel.
 *
 * THE HARDWARE FACT THIS ENCODES. The SSD2677's 0x40 TSC register on this unit does not
 * report live ambient temperature. It returns a CONSTANT, measured at -15 degC on
 * 2026-09-18 and observed again on 2026-11-09, and the evidence that it is the register
 * and not the transport is in thermal_guard.h (REV reads back correctly on the same path).
 *
 * THE CONSEQUENCE, WHICH IS THE WHOLE POINT. "Outside 0..50 degC" on THIS part is not
 * evidence of a cold room — it is the signature of a dead sensor. The old wrapper inverted
 * that: it called a stuck reading "valid" and handed it to the range check, so a constant
 * -15 was classified TOO_COLD and every render was suppressed. That directly contradicts
 * thermal_guard.h, which requires an unusable sensor to be UNKNOWN and an UNKNOWN render
 * to PROCEED.
 *
 * SO THERE IS NO "BLOCK THE RENDER" CLASSIFICATION. That is a deliberate, documented trade, not
 * an oversight. The two failure modes are not symmetric:
 *   - refusing to draw is a TOTAL functional failure of a device whose only job is to
 *     display a number — observed, 4.6 h, and invisible remotely because the web UI keeps
 *     reporting fresh values;
 *   - drawing marginally outside the datasheet range risks ghosting on one refresh, which
 *     the next full refresh clears.
 * A wall-mounted indoor display is realistically far inside 0..50 degC, so the second is
 * speculative while the first has already happened. Fail open.
 *
 * HW-1 asks the firmware to "surface a warning state rather than render garbage". Surfacing
 * is therefore still this function's job: it names the fault so the caller can record it in
 * /api/status (FR-33) instead of failing silently. thermal_check() remains the range rule
 * and stays tested for the day a board has a sensor worth obeying. */

typedef enum {
    /* A reading inside the panel's documented 0..50 degC range. Nothing to report. */
    SENSOR_LIVE = 0,
    /* A reading arrived but is outside that range. On this part this is the stuck
     * register's signature; it is reported, never acted on by suppressing the render. */
    SENSOR_OUT_OF_RANGE,
    /* The transport failed — SPI timeout, panel asleep, no answer. Reported, never acted on. */
    SENSOR_ABSENT,
} sensor_status_t;

/* Classify one reading. `read_ok` is the transport result (0 = the read failed); `temp_c`
 * is only meaningful when `read_ok` is nonzero.
 *
 * Never fails and never returns a value that should stop a render — see the argument above.
 * A caller MUST still draw on any result. */
sensor_status_t sensor_assess(int read_ok, int temp_c);

/* Whether this classification is worth recording as a fault (anything but SENSOR_LIVE). */
int sensor_status_is_fault(sensor_status_t s);

/* A short, stable status string for /api/status and the log. Never NULL.
 * Deliberately constant strings rather than formatted text: this value is pushed into the
 * fixed-size error ring, so it must not vary in length with the reading. */
const char *sensor_status_reason(sensor_status_t s);
