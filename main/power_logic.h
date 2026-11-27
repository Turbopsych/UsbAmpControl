#ifndef POWER_LOGIC_H
#define POWER_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Priority-encode the 3 active-low 12V trigger inputs (Preset 1 > 2 > 3)
 *        and report whether multiple triggers are simultaneously asserted.
 */
static inline uint8_t power_encode_trigger_priority(bool p1_active,
                                                    bool p2_active,
                                                    bool p3_active,
                                                    bool *out_multi_active) {
  unsigned active_count =
      (p1_active ? 1U : 0U) + (p2_active ? 1U : 0U) + (p3_active ? 1U : 0U);
  if (out_multi_active != NULL) {
    *out_multi_active = (active_count > 1U);
  }
  if (p1_active) {
    return 1U;
  }
  if (p2_active) {
    return 2U;
  }
  if (p3_active) {
    return 3U;
  }
  return 0U;
}

/**
 * @brief Advance the multi-sample trigger debouncer by one sample and return
 *        the settled debounced trigger preset (0..3).
 */
static inline uint8_t power_debounce_step(uint8_t raw_trigger,
                                          uint8_t required_samples,
                                          uint8_t *inout_debounced,
                                          uint8_t *inout_candidate,
                                          uint8_t *inout_stable_samples) {
  if (inout_debounced == NULL || inout_candidate == NULL ||
      inout_stable_samples == NULL) {
    return 0U;
  }
  if (raw_trigger == *inout_candidate) {
    if (*inout_stable_samples < required_samples) {
      (*inout_stable_samples)++;
    }
    if (*inout_stable_samples >= required_samples) {
      *inout_debounced = *inout_candidate;
    }
  } else {
    *inout_candidate = raw_trigger;
    *inout_stable_samples = 1U;
    if (required_samples <= 1U) {
      *inout_debounced = raw_trigger;
    }
  }
  return *inout_debounced;
}

#endif  // POWER_LOGIC_H
