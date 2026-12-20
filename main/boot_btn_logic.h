#ifndef BOOT_BTN_LOGIC_H
#define BOOT_BTN_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Physical BOOT button (GPIO 0, active-low) timing thresholds */
#define BOOT_BTN_DEBOUNCE_US (50LL * 1000LL)    /* 50 ms continuous LOW debounce */
#define BOOT_BTN_RESET_HOLD_US (5000LL * 1000LL) /* 5.0 s continuous hold */

typedef struct {
  bool tracking;
  bool debounced;
  bool reset_latched;
  int64_t press_start_us;
} boot_btn_sm_t;

typedef struct {
  bool debounced_press_down;
  bool hold_5s_triggered;
  bool short_press_release;
  bool tracking_ended;
} boot_btn_actions_t;

/**
 * @brief Advance the active-low BOOT button (GPIO 0) state machine by one sample.
 *
 * - Ignores pulses shorter than BOOT_BTN_DEBOUNCE_US (50 ms) while still
 *   reporting tracking_ended on release so callers can re-arm wakeups / Eco.
 * - Emits debounced_press_down once when held >= 50 ms.
 * - Emits hold_5s_triggered once when held >= 5 s and latches reset_latched so
 *   the subsequent release suppresses short_press_release.
 * - Emits short_press_release on release after [50 ms, 5 s) when not latched.
 */
static inline boot_btn_actions_t boot_btn_sm_step(boot_btn_sm_t *sm,
                                                  bool is_low,
                                                  int64_t now_us) {
  boot_btn_actions_t act = {0};
  if (sm == NULL) {
    return act;
  }
  if (is_low) {
    if (!sm->tracking) {
      sm->tracking = true;
      sm->debounced = false;
      sm->reset_latched = false;
      sm->press_start_us = now_us;
    }
    int64_t held_us = now_us - sm->press_start_us;
    if (!sm->debounced && held_us >= BOOT_BTN_DEBOUNCE_US) {
      sm->debounced = true;
      act.debounced_press_down = true;
    }
    if (sm->debounced && !sm->reset_latched &&
        held_us >= BOOT_BTN_RESET_HOLD_US) {
      sm->reset_latched = true;
      act.hold_5s_triggered = true;
    }
  } else {
    if (sm->tracking) {
      int64_t held_us = now_us - sm->press_start_us;
      if (sm->debounced && !sm->reset_latched &&
          held_us >= BOOT_BTN_DEBOUNCE_US && held_us < BOOT_BTN_RESET_HOLD_US) {
        act.short_press_release = true;
      }
      act.tracking_ended = true;
    }
    sm->tracking = false;
    sm->debounced = false;
    sm->reset_latched = false;
    sm->press_start_us = 0;
  }
  return act;
}

#endif  // BOOT_BTN_LOGIC_H
