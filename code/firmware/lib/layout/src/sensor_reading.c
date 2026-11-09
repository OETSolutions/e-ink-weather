#include "sensor_reading.h"
#include "thermal_guard.h"

sensor_status_t sensor_assess(int read_ok, int temp_c)
{
    /* The transport failed: no value exists to judge. Kept distinct from out-of-range
     * because they point at different hardware — a timeout means the panel did not answer
     * (loose FPC, asleep, unpowered), while out-of-range means it answered with nonsense. */
    if (!read_ok) return SENSOR_ABSENT;

    /* THE RANGE RULE, APPLIED THE CORRECT WAY ROUND.
     *
     * thermal_check() is the single authority on what a temperature MEANS: OK, TOO_COLD,
     * TOO_HOT, or UNKNOWN for a missing/failed/sentinel value. This function does not
     * re-derive any of that — it only decides what the caller may DO about each verdict,
     * which is the part the old wrapper got wrong.
     *
     * Asking with temp_valid=1 is intentional: a value DID arrive, so this is not the
     * unreadable case, and thermal_check is entitled to judge it. Its UNKNOWN answer then
     * covers the documented sentinel (<= -128), which is a failed read and not a real
     * measurement. TOO_COLD/TOO_HOT on this part is the dead register's constant, so those
     * map to OUT_OF_RANGE — reported, and the render proceeds. */
    const thermal_state_t th = thermal_check(temp_c, 1);

    switch (th) {
    case THERMAL_OK:   return SENSOR_LIVE;
    case THERMAL_UNKNOWN: return SENSOR_ABSENT;   /* failed read, per thermal_check's rules */
    case THERMAL_TOO_COLD:
    case THERMAL_TOO_HOT:
    default:               return SENSOR_OUT_OF_RANGE;
    }
}

int sensor_status_is_fault(sensor_status_t s) { return s != SENSOR_LIVE; }

const char *sensor_status_reason(sensor_status_t s)
{
    switch (s) {
    case SENSOR_LIVE:         return "panel temperature readable";
    case SENSOR_OUT_OF_RANGE: return "thermal: panel sensor out of range; rendering";
    case SENSOR_ABSENT:       return "thermal: panel sensor unreadable; rendering";
    }
    return "thermal: panel sensor state unknown; rendering";
}
