#include <string.h>
#include <stdio.h>
#include <math.h>
#include "unity.h"
#include "ha.h"

void setUp(void) {}
void tearDown(void) {}

static void test_numeric_states_parse(void)
{
    double v = 0;
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, ha_classify_state("68.4", &v));
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 68.4, v);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, ha_classify_state("-3", &v));
    TEST_ASSERT_FLOAT_WITHIN(1e-6, -3.0, v);
}

/* HA states are strings and may be unavailable/unknown — never cast blindly (FR-5b). */
static void test_unavailable_and_junk_are_rejected(void)
{
    double v = 0;
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state("unavailable", &v));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state("unknown", &v));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state(NULL, &v));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state("12abc", &v));
}

/* An HTTP body arrives with a trailing newline. Without trimming, the LAST entity of
 * every single response would read as unavailable. */
static void test_trailing_newline_does_not_break_the_last_value(void)
{
    double v = 0;
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, ha_classify_state("68.4\n", &v));
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 68.4, v);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, ha_classify_state(" 41.2 ", &v));
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 41.2, v);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state("\n", &v));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state("   ", &v));
}

/* strtod accepts "inf"/"nan" and would turn them into a plausible-looking reading.
 * A non-finite number must never reach the screen. */
static void test_non_finite_is_rejected(void)
{
    double v = 0;
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state("inf", &v));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state("-inf", &v));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state("nan", &v));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state("1e999", &v));
}

/* A NON-NUMERIC state is a REAL READING for a widget that draws words.
 *
 * A binary_sensor reports "on"/"off", a lock "locked", a climate "heat". The numeric classifier
 * rejected all of these as UNAVAILABLE, so the widget printed its fallback and the user saw "--"
 * for a sensor that was working. Verified against the bench: binary_sensor.64b708cfe0fc_door_open
 * returns "off". */
static void test_text_states_are_readable_not_unavailable(void)
{
    datasrc_value_t v;
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, ha_classify_state_text("off", &v));
    TEST_ASSERT_EQUAL_INT(0, v.is_numeric);          /* so no threshold rule fires on it */
    TEST_ASSERT_EQUAL_STRING("off", v.text);

    TEST_ASSERT_EQUAL_INT(DATASRC_OK, ha_classify_state_text("on", &v));
    TEST_ASSERT_EQUAL_STRING("on", v.text);
    TEST_ASSERT_EQUAL_STRING("locked", (ha_classify_state_text("locked", &v), v.text));
    TEST_ASSERT_EQUAL_STRING("heat", (ha_classify_state_text("heat", &v), v.text));

    /* Trimming applies to text too — a trailing newline must not become part of the word. */
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, ha_classify_state_text("off\n", &v));
    TEST_ASSERT_EQUAL_STRING("off", v.text);
}

/* A number stays NUMERIC through the text-preserving classifier, so a threshold rule on a
 * temperature entity still works. */
static void test_text_classifier_keeps_numbers_numeric(void)
{
    datasrc_value_t v;
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, ha_classify_state_text("73.22", &v));
    TEST_ASSERT_EQUAL_INT(1, v.is_numeric);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 73.22, v.value);
}

/* "unavailable"/"unknown" are STILL a failure with NO text: printing the word "unavailable" on the
 * glass would look like a reading, when the widget's own fallback is the honest answer. */
static void test_unavailable_is_not_a_text_reading(void)
{
    datasrc_value_t v;
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state_text("unavailable", &v));
    TEST_ASSERT_EQUAL_STRING("", v.text);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state_text("unknown", &v));
    TEST_ASSERT_EQUAL_STRING("", v.text);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state_text(NULL, &v));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state_text("", &v));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, ha_classify_state_text("   ", &v));
}

/* The text-preserving line parser keeps a word in its own slot, alongside a number in another,
 * and marks both OK — a mixed page must not lose either. */
static void test_text_line_parser_mixes_words_and_numbers(void)
{
    datasrc_value_t out[3];
    const int n = ha_parse_template_line_text("off|73.2|unknown", out, 3);
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, out[0].status);
    TEST_ASSERT_EQUAL_INT(0, out[0].is_numeric);
    TEST_ASSERT_EQUAL_STRING("off", out[0].text);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, out[1].status);
    TEST_ASSERT_EQUAL_INT(1, out[1].is_numeric);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 73.2, out[1].value);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, out[2].status);

    /* A short line leaves the remainder unavailable, not zero — the same rule as the numeric
     * parser, so a shorter response cannot make a later widget show an invented value. */
    datasrc_value_t few[4];
    TEST_ASSERT_EQUAL_INT(1, ha_parse_template_line_text("on", few, 4));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, few[1].status);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, few[3].status);
}

/* Empty states occupy a slot. Dropping one assigns every later sensor to the
 * preceding widget, including text states next to temperature readings. */
static void test_empty_ha_slots_preserve_entity_order(void)
{
    TEST_ASSERT_TRUE(ha_template_line_matches("|65||off|", 5));
    TEST_ASSERT_FALSE(ha_template_line_matches("open|closed|27", 2));
    TEST_ASSERT_FALSE(ha_template_line_matches("65", 2));
    TEST_ASSERT_FALSE(ha_template_line_matches(NULL, 1));
    datasrc_value_t out[5];
    TEST_ASSERT_EQUAL_INT(5, ha_parse_template_line_text("|65||off|", out, 5));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, out[0].status);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, out[1].status);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 65, out[1].value);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, out[2].status);
    TEST_ASSERT_EQUAL_STRING("off", out[3].text);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, out[4].status);

    double values[3];
    datasrc_status_t status[3];
    TEST_ASSERT_EQUAL_INT(3, ha_parse_template_line("65||27", values, status, 3));
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, status[1]);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, status[2]);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 27, values[2]);
}

static void test_template_line_parses_in_order(void)
{
    double v[3]; datasrc_status_t s[3];
    int n = ha_parse_template_line("68.4|41.2|unavailable", v, s, 3);
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, s[0]); TEST_ASSERT_FLOAT_WITHIN(1e-6, 68.4, v[0]);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, s[1]); TEST_ASSERT_FLOAT_WITHIN(1e-6, 41.2, v[1]);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, s[2]);
}

/* A short response must leave the remaining slots UNAVAILABLE, never zero. */
static void test_short_line_marks_remainder_unavailable(void)
{
    double v[3]; datasrc_status_t s[3];
    int n = ha_parse_template_line("68.4", v, s, 3);
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, s[1]);
    TEST_ASSERT_EQUAL_INT(DATASRC_ERR_UNAVAILABLE, s[2]);
}

/* A whole rendered body, with the newline HA actually sends. */
static void test_realistic_body_parses(void)
{
    double v[3]; datasrc_status_t s[3];
    int n = ha_parse_template_line("68.4|41.2|5.2\n", v, s, 3);
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, s[0]);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, s[1]);
    TEST_ASSERT_EQUAL_INT(DATASRC_OK, s[2]);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 5.2, v[2]);
}

static void test_template_body_is_built_from_entities(void)
{
    char b[256]; b[0] = '\0'; int len = 0;
    len = ha_template_add_entity(b, sizeof(b), len, "sensor.upstairs_hallway_temperature");
    len = ha_template_add_entity(b, sizeof(b), len, "sensor.64b708cfe0fc_sensor_2_temperature_f");
    TEST_ASSERT_GREATER_THAN_INT(0, len);
    TEST_ASSERT_EQUAL_STRING(
        "{{ states('sensor.upstairs_hallway_temperature') }}|"
        "{{ states('sensor.64b708cfe0fc_sensor_2_temperature_f') }}", b);
}

static void test_template_overflow_is_refused(void)
{
    char b[16]; b[0] = '\0';
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0,
                                                     "sensor.a_very_long_entity_name"));
}

/* The entity id is a trust boundary: it can be typed into the config UI and is then
 * interpolated into a Jinja template. An id containing a quote would be template
 * injection on the user's HA instance, not merely a bad request. */
static void test_entity_id_validation_rejects_injection_and_junk(void)
{
    char b[512]; b[0] = '\0';
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0,
        "sensor.x') }}{{ 7 }}{{ states('sensor.y"));
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0, "sensor.'"));
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0, "noseparator"));
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0, "sensor."));
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0, ".leading"));
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0, "sensor.UpperCase"));
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0, "sensor.with space"));
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0, ""));
    TEST_ASSERT_EQUAL_INT(-1, ha_template_add_entity(b, sizeof(b), 0, NULL));
    /* The real thing still works, including a leading digit in the object_id. */
    TEST_ASSERT_GREATER_THAN_INT(0, ha_template_add_entity(b, sizeof(b), 0,
                                                           "sensor.64b708cfe0fc_sensor_2"));
}

/* The picker's search term is interpolated into a Jinja template, so it is a trust boundary:
 * anything Jinja would interpret must be rejected, not escaped. */
static void test_search_query_rejects_injection_metacharacters(void)
{
    TEST_ASSERT_EQUAL_INT(1, ha_search_query_valid("hallway"));
    TEST_ASSERT_EQUAL_INT(1, ha_search_query_valid("upstairs_hallway_temperature"));
    TEST_ASSERT_EQUAL_INT(1, ha_search_query_valid("sensor.64b708cfe0fc"));

    /* Jinja/JSON metacharacters: a quote would close the string literal and let the rest be
     * template code; braces delimit Jinja blocks; '%' opens a statement. */
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("'"));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("x' or '1"));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("{{ 7 }}"));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("{% if true %}"));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("a\"b"));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("a&b"));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("a=b"));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("has space"));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("Upper"));
    /* '-' is outside HA's entity-id grammar, so it cannot match an id and is refused rather
     * than passed through to a template that would treat it as literal text. */
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid("temp-2"));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid(""));
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid(NULL));

    /* Over-long input is refused rather than truncated into a different match. */
    char big[80];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    TEST_ASSERT_EQUAL_INT(0, ha_search_query_valid(big));
}

/* The picker's response is a TOTAL-COUNT line, then 'id|name' per line. The tail row has NO
 * trailing newline (the template's last row), and that row must not be dropped — the same
 * off-by-one the state parser was fixed for. */
static void test_entity_list_parses_all_rows_including_the_last(void)
{
    const char *body =
        "3\n"
        "sensor.upstairs_hallway_temperature|Upstairs Hallway Temperature\n"
        "sensor.upstairs_hallway_humidity|Upstairs Hallway Humidity\n"
        "climate.upstairs_hallway|Upstairs Hallway";
    ha_entity_t rows[8];
    int total = -1;
    const int n = ha_parse_entity_list(body, rows, 8, &total);
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_INT(3, total);
    TEST_ASSERT_EQUAL_STRING("sensor.upstairs_hallway_temperature", rows[0].id);
    TEST_ASSERT_EQUAL_STRING("Upstairs Hallway Temperature", rows[0].name);
    TEST_ASSERT_EQUAL_STRING("climate.upstairs_hallway", rows[2].id);
    TEST_ASSERT_EQUAL_STRING("Upstairs Hallway", rows[2].name);
}

/* The declared total counts matches the row cap dropped, so a clipped list does not read as
 * complete. The count line must not itself be mistaken for a row. */
static void test_entity_list_reports_the_declared_total_not_the_row_count(void)
{
    const char *body = "57\nsensor.a|A\nsensor.b|B\n";
    ha_entity_t rows[8];
    int total = 0;
    const int n = ha_parse_entity_list(body, rows, 8, &total);
    TEST_ASSERT_EQUAL_INT(2, n);       /* only two rows were sent */
    TEST_ASSERT_EQUAL_INT(57, total);  /* but 57 matched */
    TEST_ASSERT_EQUAL_STRING("sensor.a", rows[0].id);
}

/* A body with NO leading count (an older template) still parses, with the count falling back to
 * the row count rather than reading the first row as a number. */
static void test_entity_list_without_a_count_line_still_works(void)
{
    const char *body = "sensor.one|One\nsensor.two|Two";
    ha_entity_t rows[8];
    int total = -1;
    const int n = ha_parse_entity_list(body, rows, 8, &total);
    TEST_ASSERT_EQUAL_INT(2, n);
    TEST_ASSERT_EQUAL_INT(2, total);
    TEST_ASSERT_EQUAL_STRING("sensor.one", rows[0].id);
}

/* A real automation id is longer than 64 chars and MUST survive: with a 64-char cap it was
 * dropped by the length guard, so it never appeared in the picker while the response's own total
 * said there were more matches than rows. Seen on the bench. */
static void test_entity_list_keeps_a_long_valid_id(void)
{
    const char *long_id =
        "automation.turn_on_family_room_vent_fan_when_upstairs_hallway_cooling";
    TEST_ASSERT_GREATER_THAN_INT(64, (int)strlen(long_id));
    char body[256];
    snprintf(body, sizeof(body), "1\n%s|Fan\n", long_id);
    ha_entity_t rows[4];
    int total = 0;
    const int n = ha_parse_entity_list(body, rows, 4, &total);
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_STRING(long_id, rows[0].id);
}

/* A friendly_name over the name buffer is TRUNCATED, not allowed to overrun. */
static void test_entity_list_truncates_an_over_long_name(void)
{
    char body[512];
    char big[200];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    snprintf(body, sizeof(body), "1\nsensor.a|%s\n", big);
    ha_entity_t rows[4];
    int total = 0;
    const int n = ha_parse_entity_list(body, rows, 4, &total);
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_STRING("sensor.a", rows[0].id);
    /* Truncated to fit the buffer, NUL included, and not the 199 characters sent. */
    TEST_ASSERT_EQUAL_INT((int)sizeof(rows[0].name) - 1, (int)strlen(rows[0].name));
}

/* A row with no '|' is still a usable id; the name falls back to the id. And junk rows that are
 * not valid entity ids are filtered, so a stray token cannot appear in the picker. */
static void test_entity_list_tolerates_missing_name_and_filters_junk(void)
{
    const char *body = "2\nsensor.lonely\nnot an entity\nsensor.named|Friendly\n";
    ha_entity_t rows[8];
    int total = 0;
    const int n = ha_parse_entity_list(body, rows, 8, &total);
    TEST_ASSERT_EQUAL_INT(2, n);
    TEST_ASSERT_EQUAL_INT(2, total);      /* junk was not counted as a row */
    TEST_ASSERT_EQUAL_STRING("sensor.lonely", rows[0].id);
    TEST_ASSERT_EQUAL_STRING("sensor.lonely", rows[0].name);
    TEST_ASSERT_EQUAL_STRING("sensor.named", rows[1].id);
}

/* When more rows match than the caller can hold, `total` still reports the real count so the
 * app can say the list was clipped instead of presenting a short list as complete. */
static void test_entity_list_reports_truncation(void)
{
    char body[512] = {0};
    strcpy(body, "10\n");
    for (int i = 0; i < 10; i++) {
        char line[48];
        snprintf(line, sizeof(line), "sensor.e%d|N%d\n", i, i);
        strcat(body, line);
    }
    ha_entity_t rows[3];
    int total = 0;
    const int n = ha_parse_entity_list(body, rows, 3, &total);
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_INT(10, total);
    TEST_ASSERT_GREATER_THAN_INT(n, total);   /* what makes `truncated` meaningful */
}

static void test_entity_list_empty_and_bad_args(void)
{
    ha_entity_t rows[4];
    int total = -1;
    TEST_ASSERT_EQUAL_INT(0, ha_parse_entity_list("", rows, 4, &total));
    TEST_ASSERT_EQUAL_INT(0, total);
    TEST_ASSERT_EQUAL_INT(0, ha_parse_entity_list(NULL, rows, 4, &total));
    TEST_ASSERT_EQUAL_INT(0, ha_parse_entity_list("sensor.a", rows, 0, &total));
}

/* ---------------------------------------------------------------- fetch retry policy ---
 *
 * THE DEFECT THESE PIN: a transient failure of the ONE template request took out every HA widget
 * for a whole tick. Measured 2026-10-20 on the bench, the HA host silently dropped the device's
 * SYNs (no SYN-ACK, no RST) and roughly one tick in four rendered "--" — and the firmware, which
 * retried nothing, turned a momentary drop into 180 s of a wrong reading. */

/* No response at all is the class this retry exists for: DNS, a connect timeout, or a SYN the
 * far end dropped. A second attempt costs nothing and is very likely to succeed. */
static void test_no_response_is_retried(void)
{
    TEST_ASSERT_EQUAL_INT(1, ha_fetch_should_retry(0, 1, 2, 0));
}

/* The server ANSWERED. A 401 for a bad token or a 400 for a rejected template comes back
 * identically a second later, so retrying only spends the tick's time. This is the half that
 * makes the retry safe rather than merely persistent. */
static void test_a_server_rejection_is_not_retried(void)
{
    TEST_ASSERT_EQUAL_INT(0, ha_fetch_should_retry(401, 1, 2, 0));
    TEST_ASSERT_EQUAL_INT(0, ha_fetch_should_retry(400, 1, 2, 0));
    TEST_ASSERT_EQUAL_INT(0, ha_fetch_should_retry(404, 1, 2, 0));
    TEST_ASSERT_EQUAL_INT(0, ha_fetch_should_retry(500, 1, 2, 0));
}

/* A clipped body is a 200 the buffer could not hold; the same request overflows the same way. */
static void test_a_clipped_body_is_not_retried(void)
{
    TEST_ASSERT_EQUAL_INT(0, ha_fetch_should_retry(200, 1, 2, 1));
}

/* The budget is enforced by this rule, not only by the caller's loop. */
static void test_the_attempt_budget_is_exhausted(void)
{
    TEST_ASSERT_EQUAL_INT(0, ha_fetch_should_retry(0, 2, 2, 0));
    TEST_ASSERT_EQUAL_INT(1, ha_fetch_should_retry(0, 1, 2, 0));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_numeric_states_parse);
    RUN_TEST(test_unavailable_and_junk_are_rejected);
    RUN_TEST(test_trailing_newline_does_not_break_the_last_value);
    RUN_TEST(test_non_finite_is_rejected);
    RUN_TEST(test_text_states_are_readable_not_unavailable);
    RUN_TEST(test_text_classifier_keeps_numbers_numeric);
    RUN_TEST(test_unavailable_is_not_a_text_reading);
    RUN_TEST(test_text_line_parser_mixes_words_and_numbers);
    RUN_TEST(test_empty_ha_slots_preserve_entity_order);
    RUN_TEST(test_template_line_parses_in_order);
    RUN_TEST(test_short_line_marks_remainder_unavailable);
    RUN_TEST(test_realistic_body_parses);
    RUN_TEST(test_template_body_is_built_from_entities);
    RUN_TEST(test_template_overflow_is_refused);
    RUN_TEST(test_entity_id_validation_rejects_injection_and_junk);
    RUN_TEST(test_search_query_rejects_injection_metacharacters);
    RUN_TEST(test_entity_list_parses_all_rows_including_the_last);
    RUN_TEST(test_entity_list_reports_the_declared_total_not_the_row_count);
    RUN_TEST(test_entity_list_without_a_count_line_still_works);
    RUN_TEST(test_entity_list_keeps_a_long_valid_id);
    RUN_TEST(test_entity_list_truncates_an_over_long_name);
    RUN_TEST(test_entity_list_tolerates_missing_name_and_filters_junk);
    RUN_TEST(test_entity_list_reports_truncation);
    RUN_TEST(test_entity_list_empty_and_bad_args);
    RUN_TEST(test_no_response_is_retried);
    RUN_TEST(test_a_server_rejection_is_not_retried);
    RUN_TEST(test_a_clipped_body_is_not_retried);
    RUN_TEST(test_the_attempt_budget_is_exhausted);
    return UNITY_END();
}
