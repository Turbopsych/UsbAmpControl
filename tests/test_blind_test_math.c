#include "blind_test_math.h"
#include "test_harness.h"

static void test_abx_binomial_p_values(void) {
  /* Degenerate / boundary cases */
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(0U, 0U), 1.0, 1e-12);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(0U, 1U), 0.0, 1e-12);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(0U, 5U), 0.0, 1e-12);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(10U, 0U), 1.0, 1e-12);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(5U, 6U), 0.0, 1e-12);

  /* Exact analytical values:
   * n=5, k=5 -> (1/2)^5 = 0.03125 (minimum trial count for p <= 0.05)
   * n=5, k=4 -> (5 + 1) / 32 = 0.1875
   * n=10, k=10 -> (1/2)^10 = 1/1024 = 0.0009765625
   * n=10, k=9 -> (10 + 1) / 1024 = 0.0107421875
   * n=6, k=1 -> 1 - (1/64) = 63/64 = 0.984375 */
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(5U, 5U), 0.03125, 1e-12);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(5U, 4U), 0.1875, 1e-12);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(10U, 10U), 1.0 / 1024.0,
                   1e-12);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(10U, 9U), 11.0 / 1024.0,
                   1e-12);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(6U, 1U), 63.0 / 64.0, 1e-12);

  /* Standard 16-trial ABX significance thresholds (2^16 = 65536):
   * 11/16 -> 6885/65536 = 0.1050567626953125 (> 0.05, not significant)
   * 12/16 -> 2517/65536 = 0.0384063720703125 (<= 0.05, significant)
   * 13/16 ->  697/65536 = 0.0106353759765625 (<= 0.05, significant) */
  double p_11_16 = blind_test_compute_abx_p_value(16U, 11U);
  double p_12_16 = blind_test_compute_abx_p_value(16U, 12U);
  double p_13_16 = blind_test_compute_abx_p_value(16U, 13U);
  TEST_ASSERT_NEAR(p_11_16, 6885.0 / 65536.0, 1e-12);
  TEST_ASSERT_NEAR(p_12_16, 2517.0 / 65536.0, 1e-12);
  TEST_ASSERT_NEAR(p_13_16, 697.0 / 65536.0, 1e-12);
  TEST_ASSERT(p_11_16 > 0.05 && p_12_16 <= 0.05 && p_13_16 <= 0.05);

  /* Exact symmetry identity for odd n: P(X >= (n+1)/2 | n, 0.5) == 0.5 */
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(9U, 5U), 0.5, 1e-12);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(99U, 50U), 0.5, 1e-11);

  /* Large trial count (n = 100) overflow safety & strict monotonicity */
  double prev = 1.0;
  for (uint16_t k = 1U; k <= 100U; k++) {
    double p = blind_test_compute_abx_p_value(100U, k);
    TEST_ASSERT(isfinite(p) && p > 0.0 && p <= prev);
    prev = p;
  }
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(100U, 50U), 0.539794618693,
                   1e-9);
  /* k = n = 100 must not underflow to 0.0 and must match 2^-100 */
  double p_100_100 = blind_test_compute_abx_p_value(100U, 100U);
  double expected_2_neg100 = pow(0.5, 100.0);
  TEST_ASSERT(isfinite(p_100_100) && p_100_100 > 0.0);
  TEST_ASSERT(fabs(p_100_100 - expected_2_neg100) <= expected_2_neg100 * 1e-9);

  /* UINT16_MAX termination & numerical stability (no uint16_t loop wrap) */
  double p_max_all = blind_test_compute_abx_p_value(UINT16_MAX, UINT16_MAX);
  TEST_ASSERT(isfinite(p_max_all) && p_max_all >= 0.0 && p_max_all < 1e-12);
  double p_max_mid = blind_test_compute_abx_p_value(UINT16_MAX, 32768U);
  TEST_ASSERT(isfinite(p_max_mid));
  TEST_ASSERT_NEAR(p_max_mid, 0.5, 1e-7);
  TEST_ASSERT_NEAR(blind_test_compute_abx_p_value(UINT16_MAX, 1U), 1.0, 1e-9);
}

static void test_balanced_ab_run_length_cap(void) {
  uint8_t last = 0U;
  uint8_t run = 0U;

  /* 3 consecutive 0-bits with max_consecutive = 2 -> A, A, forced B, then A */
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 3U, 0U, 2U, &last, &run), 1);
  TEST_ASSERT_EQ_INT(run, 1);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 3U, 0U, 2U, &last, &run), 1);
  TEST_ASSERT_EQ_INT(run, 2);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 3U, 0U, 2U, &last, &run), 3);
  TEST_ASSERT_EQ_INT(run, 1);

  /* 3 consecutive 1-bits -> second 3, then forced 1 */
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 3U, 1U, 2U, &last, &run), 3);
  TEST_ASSERT_EQ_INT(run, 2);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 3U, 1U, 2U, &last, &run), 1);
  TEST_ASSERT_EQ_INT(run, 1);

  /* max_consecutive = 1 strictly alternates on constant random_bit */
  last = 0U;
  run = 0U;
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 2U, 0U, 1U, &last, &run), 1);
  TEST_ASSERT_EQ_INT(run, 1);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 2U, 0U, 1U, &last, &run), 2);
  TEST_ASSERT_EQ_INT(run, 1);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 2U, 0U, 1U, &last, &run), 1);
  TEST_ASSERT_EQ_INT(run, 1);

  /* max_consecutive = 0 also forces alternation after initial pick */
  last = 0U;
  run = 0U;
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(2U, 3U, 1U, 0U, &last, &run), 3);
  TEST_ASSERT_EQ_INT(run, 1);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(2U, 3U, 1U, 0U, &last, &run), 2);
  TEST_ASSERT_EQ_INT(run, 1);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(2U, 3U, 1U, 0U, &last, &run), 3);
  TEST_ASSERT_EQ_INT(run, 1);

  /* Upper bits of random_bit must be ignored (0xFE -> LSB 0, 0xFF -> LSB 1) */
  last = 0U;
  run = 0U;
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 3U, 0xFEU, 2U, &last, &run), 1);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 3U, 0xFFU, 2U, &last, &run), 3);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 3U, 0xFEU, 2U, NULL, NULL), 1);
  TEST_ASSERT_EQ_INT(
      blind_test_pick_balanced_preset(1U, 3U, 0xFFU, 2U, NULL, NULL), 3);
}

static void test_preset_pair_and_saturating_timers(void) {
  TEST_ASSERT(blind_test_is_valid_preset_pair(1U, 2U));
  TEST_ASSERT(blind_test_is_valid_preset_pair(3U, 1U));
  TEST_ASSERT(!blind_test_is_valid_preset_pair(2U, 2U));
  TEST_ASSERT(!blind_test_is_valid_preset_pair(0U, 1U));
  TEST_ASSERT(!blind_test_is_valid_preset_pair(1U, 4U));

  TEST_ASSERT(blind_test_clamp_u32_ms(INT64_MIN) == 0U);
  TEST_ASSERT_EQ_INT(blind_test_clamp_u32_ms(-50LL), 0);
  TEST_ASSERT(blind_test_clamp_u32_ms(0LL) == 0U);
  TEST_ASSERT_EQ_INT(blind_test_clamp_u32_ms(12345LL), 12345);
  TEST_ASSERT(blind_test_clamp_u32_ms((int64_t)UINT32_MAX) == UINT32_MAX);
  TEST_ASSERT(blind_test_clamp_u32_ms((int64_t)UINT32_MAX + 999LL) ==
              UINT32_MAX);
  TEST_ASSERT(blind_test_clamp_u32_ms(INT64_MAX) == UINT32_MAX);

  TEST_ASSERT(blind_test_sat_add_u32(0U, 0U) == 0U);
  TEST_ASSERT(blind_test_sat_add_u32(100U, 250U) == 350U);
  TEST_ASSERT(blind_test_sat_add_u32(UINT32_MAX, 0U) == UINT32_MAX);
  TEST_ASSERT(blind_test_sat_add_u32(0U, UINT32_MAX) == UINT32_MAX);
  TEST_ASSERT(blind_test_sat_add_u32(UINT32_MAX - 10U, 25U) == UINT32_MAX);
  TEST_ASSERT(blind_test_sat_add_u32(UINT32_MAX, UINT32_MAX) == UINT32_MAX);
}

int main(void) {
  RUN_TEST(test_abx_binomial_p_values);
  RUN_TEST(test_balanced_ab_run_length_cap);
  RUN_TEST(test_preset_pair_and_saturating_timers);
  TEST_MAIN_END("test_blind_test_math");
}
