#include "power_logic.h"
#include "test_harness.h"

static void test_trigger_priority_truth_table(void) {
  /* Exhaustive check of all 8 optocoupler input combinations (Preset 1 > 2 > 3) */
  const struct {
    bool p1, p2, p3;
    uint8_t expected_preset;
    bool expected_multi;
  } k_cases[8] = {
      {false, false, false, 0U, false},
      {false, false, true, 3U, false},
      {false, true, false, 2U, false},
      {false, true, true, 2U, true},
      {true, false, false, 1U, false},
      {true, false, true, 1U, true},
      {true, true, false, 1U, true},
      {true, true, true, 1U, true},
  };

  for (size_t i = 0; i < 8U; i++) {
    bool multi = false;
    uint8_t got = power_encode_trigger_priority(k_cases[i].p1, k_cases[i].p2,
                                                k_cases[i].p3, &multi);
    TEST_ASSERT_EQ_INT(got, k_cases[i].expected_preset);
    TEST_ASSERT_EQ_INT(multi ? 1 : 0, k_cases[i].expected_multi ? 1 : 0);
  }
}

static void test_debounce_glitch_rejection_and_1_to_3_fallback(void) {
  uint8_t debounced = 0U;
  uint8_t candidate = 0U;
  uint8_t stable = 3U;

  /* Single-sample EMI glitch on Trigger 2 must NOT change debounced output */
  TEST_ASSERT_EQ_INT(power_debounce_step(2U, 3U, &debounced, &candidate, &stable),
                     0);
  TEST_ASSERT_EQ_INT(power_debounce_step(0U, 3U, &debounced, &candidate, &stable),
                     0);

  /* Trigger 1 + Trigger 3 asserted simultaneously -> priority encodes to 1 */
  uint8_t raw_1_and_3 = power_encode_trigger_priority(true, false, true, NULL);
  TEST_ASSERT_EQ_INT(raw_1_and_3, 1);
  TEST_ASSERT_EQ_INT(
      power_debounce_step(raw_1_and_3, 3U, &debounced, &candidate, &stable), 0);
  TEST_ASSERT_EQ_INT(
      power_debounce_step(raw_1_and_3, 3U, &debounced, &candidate, &stable), 0);
  TEST_ASSERT_EQ_INT(
      power_debounce_step(raw_1_and_3, 3U, &debounced, &candidate, &stable), 1);

  /* Trigger 1 drops while Trigger 3 remains held -> falls back cleanly to 3 */
  uint8_t raw_only_3 = power_encode_trigger_priority(false, false, true, NULL);
  TEST_ASSERT_EQ_INT(raw_only_3, 3);
  TEST_ASSERT_EQ_INT(
      power_debounce_step(raw_only_3, 3U, &debounced, &candidate, &stable), 1);
  TEST_ASSERT_EQ_INT(
      power_debounce_step(raw_only_3, 3U, &debounced, &candidate, &stable), 1);
  TEST_ASSERT_EQ_INT(
      power_debounce_step(raw_only_3, 3U, &debounced, &candidate, &stable), 3);

  /* Trigger 3 drops -> settles back to 0 */
  for (int i = 0; i < 2; i++) {
    TEST_ASSERT_EQ_INT(
        power_debounce_step(0U, 3U, &debounced, &candidate, &stable), 3);
  }
  TEST_ASSERT_EQ_INT(
      power_debounce_step(0U, 3U, &debounced, &candidate, &stable), 0);
}

int main(void) {
  RUN_TEST(test_trigger_priority_truth_table);
  RUN_TEST(test_debounce_glitch_rejection_and_1_to_3_fallback);
  TEST_MAIN_END("test_power_logic");
}
