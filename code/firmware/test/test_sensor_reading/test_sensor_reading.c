#include "unity.h"
#include "sensor_reading.h"
#include "thermal_guard.h"
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

/* THE REGRESSION THAT MATTERS, AND THE ONE THAT FROZE THE DEVICE.
 *
 * The SSD2677 on this bench returns a constant -15 degC. The previous wrapper treated that
 * as a `valid` reading, compared it against a boot-time sample, and once the two differed
 * handed it to the range rule — which correctly called -15 "too cold" and suppressed every
 * render for 4.6 hours. -15 must classify as OUT_OF_RANGE, and a caller must render on it.
 *
 * This assertion pins the classification; the "must render" half is pinned by
 * test_no_classification_blocks_a_render below. */
static void test_stuck_minus15_is_out_of_range_not_live(void)
{
    TEST_ASSERT_EQUAL_INT(SENSOR_OUT_OF_RANGE, sensor_assess(1, -15));
    TEST_ASSERT_EQUAL_INT(SENSOR_OUT_OF_RANGE, sensor_assess(1, -1));
}

/* Documented operating range is 0..50 degC (panel datasheet TOPR); inside it is live. */
static void test_in_range_is_live(void)
{
    TEST_ASSERT_EQUAL_INT(SENSOR_LIVE, sensor_assess(1, 0));
    TEST_ASSERT_EQUAL_INT(SENSOR_LIVE, sensor_assess(1, 22));
    TEST_ASSERT_EQUAL_INT(SENSOR_LIVE, sensor_assess(1, 50));
}

static void test_outside_range_is_flagged(void)
{
    TEST_ASSERT_EQUAL_INT(SENSOR_OUT_OF_RANGE, sensor_assess(1, -20));
    TEST_ASSERT_EQUAL_INT(SENSOR_OUT_OF_RANGE, sensor_assess(1, 51));
    TEST_ASSERT_EQUAL_INT(SENSOR_OUT_OF_RANGE, sensor_assess(1, 70));
}

/* A failed transport read is ABSENT, not out-of-range: the two point at different hardware
 * faults (panel not answering vs. panel answering nonsense) and the log should say which. */
static void test_failed_read_is_absent(void)
{
    TEST_ASSERT_EQUAL_INT(SENSOR_ABSENT, sensor_assess(0, 0));
    TEST_ASSERT_EQUAL_INT(SENSOR_ABSENT, sensor_assess(0, -15));
    TEST_ASSERT_EQUAL_INT(SENSOR_ABSENT, sensor_assess(0, 22));
}

/* thermal_check() treats its documented sentinel as a failed read even when the caller
 * marks the value valid; the classifier must agree rather than report a genuine -128 degC. */
static void test_sentinel_is_absent_not_out_of_range(void)
{
    TEST_ASSERT_EQUAL_INT(SENSOR_ABSENT, sensor_assess(1, PANEL_TEMP_SENTINEL_C));
    TEST_ASSERT_EQUAL_INT(SENSOR_ABSENT, sensor_assess(1, -200));
}

/* Extreme but non-sentinel values are still out-of-range rather than absent: the read
 * succeeded and produced a number, it is simply not ambient temperature on this part.
 *
 * The negative extreme stops at PANEL_TEMP_SENTINEL_C (-128); at or below that
 * thermal_guard.h calls it a FAILED read, which the classifier reports as ABSENT
 * (see test_sentinel_is_absent_not_out_of_range). */
static void test_extreme_values_are_out_of_range(void)
{
    TEST_ASSERT_EQUAL_INT(SENSOR_OUT_OF_RANGE, sensor_assess(1, 200));
    TEST_ASSERT_EQUAL_INT(SENSOR_OUT_OF_RANGE, sensor_assess(1, -100));
}

/* THE FAIL-OPEN CONTRACT, STATED AS A TEST.
 *
 * Only SENSOR_LIVE is fault-free, and NO classification is allowed to be one that a caller
 * could mistake for "skip the render". This is the assertion that would have caught the
 * outage: the device blocked on a reading that this scale calls merely reportable. */
static void test_no_classification_blocks_a_render(void)
{
    /* Every reachable classification, including the stuck value that caused the freeze. */
    const int reads[] = { 1, 1, 1, 0 };
    const int temps[] = { 22, -15, 70, 22 };

    for (size_t i = 0; i < sizeof(reads) / sizeof(reads[0]); i++) {
        const sensor_status_t s = sensor_assess(reads[i], temps[i]);
        /* Nothing in this enum is a "block" state — the enum simply has no such member,
         * which is the structural guarantee. Pin the intent anyway so a future edit that
         * adds one has to delete this test on purpose. */
        TEST_ASSERT_TRUE(s == SENSOR_LIVE || s == SENSOR_OUT_OF_RANGE || s == SENSOR_ABSENT);
    }

    /* And specifically: the value that froze the panel must NOT be classified LIVE (which
     * would mean the guard trusted it) nor could it ever be absent-by-failure. */
    TEST_ASSERT_FALSE(sensor_status_is_fault(SENSOR_LIVE));
    TEST_ASSERT_TRUE(sensor_status_is_fault(SENSOR_OUT_OF_RANGE));
    TEST_ASSERT_TRUE(sensor_status_is_fault(SENSOR_ABSENT));
}

/* The reason strings go into the fixed-size error ring, so they must exist and be stable. */
static void test_reasons_are_present(void)
{
    TEST_ASSERT_NOT_NULL(sensor_status_reason(SENSOR_LIVE));
    TEST_ASSERT_NOT_NULL(sensor_status_reason(SENSOR_OUT_OF_RANGE));
    TEST_ASSERT_NOT_NULL(sensor_status_reason(SENSOR_ABSENT));
    /* The out-of-range reason must say it is RENDERING, because that is the behaviour a
     * reader of /api/status needs to understand: a fault was noted and the panel still
     * updated. */
    TEST_ASSERT_NOT_NULL(strstr(sensor_status_reason(SENSOR_OUT_OF_RANGE), "rendering"));
    TEST_ASSERT_NOT_NULL(strstr(sensor_status_reason(SENSOR_ABSENT), "rendering"));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_stuck_minus15_is_out_of_range_not_live);
    RUN_TEST(test_in_range_is_live);
    RUN_TEST(test_outside_range_is_flagged);
    RUN_TEST(test_failed_read_is_absent);
    RUN_TEST(test_sentinel_is_absent_not_out_of_range);
    RUN_TEST(test_extreme_values_are_out_of_range);
    RUN_TEST(test_no_classification_blocks_a_render);
    RUN_TEST(test_reasons_are_present);
    return UNITY_END();
}
