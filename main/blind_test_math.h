#ifndef BLIND_TEST_MATH_H
#define BLIND_TEST_MATH_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline uint32_t blind_test_clamp_u32_ms(int64_t delta_ms) {
  if (delta_ms <= 0) {
    return 0U;
  }
  if (delta_ms > (int64_t)UINT32_MAX) {
    return UINT32_MAX;
  }
  return (uint32_t)delta_ms;
}

static inline uint32_t blind_test_sat_add_u32(uint32_t a, uint32_t b) {
  return (UINT32_MAX - a < b) ? UINT32_MAX : (a + b);
}

static inline bool blind_test_is_valid_preset_pair(uint8_t preset_a,
                                                   uint8_t preset_b) {
  return (preset_a >= 1U && preset_a <= 3U && preset_b >= 1U &&
          preset_b <= 3U && preset_a != preset_b);
}

/**
 * @brief Run-length-bounded draw for Timed A/B: allows repeats up to
 *        @p max_consecutive so transitions stay unpredictable while preventing
 *        lopsided starvation (e.g. 6:0) on short listening runs.
 */
static inline uint8_t blind_test_pick_balanced_preset(
    uint8_t preset_a, uint8_t preset_b, uint8_t random_bit,
    uint8_t max_consecutive, uint8_t *inout_last_picked,
    uint8_t *inout_consecutive_count) {
  uint8_t chosen = ((random_bit & 1U) == 0U) ? preset_a : preset_b;
  if (inout_last_picked != NULL && inout_consecutive_count != NULL) {
    if (*inout_last_picked != 0U &&
        *inout_consecutive_count >= max_consecutive &&
        chosen == *inout_last_picked) {
      chosen = (*inout_last_picked == preset_a) ? preset_b : preset_a;
    }
    if (chosen == *inout_last_picked) {
      (*inout_consecutive_count)++;
    } else {
      *inout_last_picked = chosen;
      *inout_consecutive_count = 1U;
    }
  }
  return chosen;
}

/**
 * @brief Compute exact one-sided upper-tail binomial p-value P(X >= k | n, 0.5)
 *        in log-space so large trial counts never overflow IEEE-754 double.
 */
static inline double blind_test_compute_abx_p_value(uint16_t n, uint16_t k) {
  if (k == 0U) {
    return 1.0;
  }
  if (k > n) {
    return 0.0;
  }

  const double ln2 = 0.69314718055994530942;
  double ln_pmf = -(double)n * ln2;
  double tail_sum = 0.0;

  for (uint32_t i = 1U; i <= (uint32_t)n; i++) {
    ln_pmf += log((double)((uint32_t)n - i + 1U) / (double)i);
    if (i >= (uint32_t)k) {
      tail_sum += exp(ln_pmf);
    }
  }

  if (!isfinite(tail_sum) || tail_sum > 1.0) {
    return 1.0;
  }
  if (tail_sum < 0.0) {
    return 0.0;
  }
  return tail_sum;
}

#endif  // BLIND_TEST_MATH_H
