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

/**
 * @brief Encode active-low GPIO levels for the 3 trigger inputs into a 3-bit mask.
 *        Bit i is set when levels[i] == 0. Returns 0 for NULL.
 */
static inline uint8_t power_trigger_mask_from_levels(const int levels[3]) {
  if (levels == NULL) {
    return 0U;
  }
  uint8_t mask = 0U;
  for (size_t i = 0U; i < 3U; i++) {
    if (levels[i] == 0) {
      mask |= (uint8_t)(1U << i);
    }
  }
  return mask;
}

/* Integrity-checked noinit state proving that amplifier output was OFF with no
 * cooldown pending across clean software or EN/RTS resets; cold power-on
 * (invalid guards) or any active flag enforces the 3 s VBUS settle cooldown. */
#define POWER_RTC_MAGIC 0x55414350UL
#define POWER_RTC_XOR_KEY 0xA55AA55AUL
#define POWER_RTC_FLAG_RELAY_ON (1UL << 0)
#define POWER_RTC_FLAG_COOLDOWN (1UL << 1)
#define POWER_RTC_VALID_FLAGS_MASK \
  (POWER_RTC_FLAG_RELAY_ON | POWER_RTC_FLAG_COOLDOWN)

typedef struct {
  uint32_t magic;
  uint32_t flags;
  uint32_t flags_xor;
} power_rtc_guard_t;

static inline void power_rtc_guard_store(power_rtc_guard_t *guard,
                                         bool relay_on,
                                         bool cooldown_active) {
  if (guard == NULL) {
    return;
  }
  uint32_t flags = (relay_on ? POWER_RTC_FLAG_RELAY_ON : 0UL) |
                   (cooldown_active ? POWER_RTC_FLAG_COOLDOWN : 0UL);
  guard->magic = POWER_RTC_MAGIC;
  guard->flags = flags;
  guard->flags_xor = flags ^ POWER_RTC_XOR_KEY;
}

static inline bool power_rtc_guard_is_valid(const power_rtc_guard_t *guard) {
  if (guard == NULL) {
    return false;
  }
  if (guard->magic != POWER_RTC_MAGIC) {
    return false;
  }
  if ((guard->flags & ~POWER_RTC_VALID_FLAGS_MASK) != 0UL) {
    return false;
  }
  return guard->flags_xor == (guard->flags ^ POWER_RTC_XOR_KEY);
}

static inline bool power_boot_cooldown_required(
    const power_rtc_guard_t *rtc_guard, const power_rtc_guard_t *dram_guard,
    bool abnormal_reset) {
  if (abnormal_reset) {
    return true;
  }
  bool rtc_valid = power_rtc_guard_is_valid(rtc_guard);
  bool dram_valid = power_rtc_guard_is_valid(dram_guard);
  if (!rtc_valid && !dram_valid) {
    return true;
  }
  if (rtc_valid && (rtc_guard->flags & POWER_RTC_VALID_FLAGS_MASK) != 0UL) {
    return true;
  }
  if (dram_valid && (dram_guard->flags & POWER_RTC_VALID_FLAGS_MASK) != 0UL) {
    return true;
  }
  return false;
}

/**
 * @brief Discrete edge events emitted by the USB VBUS fault debouncer.
 */
typedef enum {
  POWER_VBUS_FAULT_EVENT_NONE = 0,
  POWER_VBUS_FAULT_EVENT_ASSERTED = 1,
  POWER_VBUS_FAULT_EVENT_CLEARED = 2,
} power_vbus_fault_event_t;

/**
 * @brief State for U9 (TPS2553DBVR) active-low VBUS fault blanking & debounce.
 */
typedef struct {
  bool active;
  bool candidate;
  bool relay_was_on;
  uint8_t stable_samples;
  int64_t relay_on_since_ms;
} power_vbus_fault_state_t;

static inline void power_vbus_fault_init(power_vbus_fault_state_t *st) {
  if (st == NULL) {
    return;
  }
  st->active = false;
  st->candidate = false;
  st->relay_was_on = false;
  st->stable_samples = 0U;
  st->relay_on_since_ms = 0;
}

/**
 * @brief Re-arm the post-enable blanking window (e.g. after a USB VBUS power-cycle).
 */
static inline void power_vbus_fault_rearm_blanking(power_vbus_fault_state_t *st,
                                                   int64_t now_ms) {
  if (st == NULL) {
    return;
  }
  st->relay_on_since_ms = now_ms;
  st->candidate = false;
  st->stable_samples = 0U;
}

/**
 * @brief Advance the VBUS fault monitor by one poll sample.
 *
 * Evaluates faults only while @p relay_on is true, applies a post-enable
 * @p blanking_ms window to ignore VBUS startup inrush, and requires
 * @p required_samples consecutive matching samples to assert (or clear when
 * @p latch_until_relay_off is false). When @p latch_until_relay_off is true
 * (GPIO 21 latched shutoff), once asserted the fault stays latched
 * while @p relay_on remains true — preventing hiccup oscillation after U9.EN
 * is driven low and U9 releases /VBUS_FLT_N back high — and clears only when
 * @p relay_on becomes false.
 */
static inline power_vbus_fault_event_t power_vbus_fault_step_ex(
    power_vbus_fault_state_t *st, bool relay_on, bool raw_fault_active,
    int64_t now_ms, uint32_t blanking_ms, uint8_t required_samples,
    bool latch_until_relay_off) {
  if (st == NULL) {
    return POWER_VBUS_FAULT_EVENT_NONE;
  }
  if (!relay_on) {
    bool was_active = st->active;
    st->active = false;
    st->candidate = false;
    st->relay_was_on = false;
    st->stable_samples = 0U;
    st->relay_on_since_ms = 0;
    return was_active ? POWER_VBUS_FAULT_EVENT_CLEARED
                      : POWER_VBUS_FAULT_EVENT_NONE;
  }

  if (!st->relay_was_on) {
    st->relay_was_on = true;
    st->relay_on_since_ms = now_ms;
    st->candidate = false;
    st->stable_samples = 0U;
  }

  if (latch_until_relay_off && st->active) {
    return POWER_VBUS_FAULT_EVENT_NONE;
  }

  if (blanking_ms > 0U &&
      (now_ms - st->relay_on_since_ms) < (int64_t)blanking_ms) {
    st->candidate = false;
    st->stable_samples = 0U;
    return POWER_VBUS_FAULT_EVENT_NONE;
  }

  uint8_t needed = (required_samples == 0U) ? 1U : required_samples;
  if (raw_fault_active == st->candidate) {
    if (st->stable_samples < needed) {
      st->stable_samples++;
    }
  } else {
    st->candidate = raw_fault_active;
    st->stable_samples = 1U;
  }

  if (st->stable_samples >= needed && st->active != st->candidate) {
    st->active = st->candidate;
    return st->active ? POWER_VBUS_FAULT_EVENT_ASSERTED
                      : POWER_VBUS_FAULT_EVENT_CLEARED;
  }
  return POWER_VBUS_FAULT_EVENT_NONE;
}

/**
 * @brief Non-latching convenience wrapper preserving original API semantics.
 */
static inline power_vbus_fault_event_t power_vbus_fault_step(
    power_vbus_fault_state_t *st, bool relay_on, bool raw_fault_active,
    int64_t now_ms, uint32_t blanking_ms, uint8_t required_samples) {
  return power_vbus_fault_step_ex(st, relay_on, raw_fault_active, now_ms,
                                  blanking_ms, required_samples, false);
}

/**
 * @brief Determine whether GPIO 21 (U9 /VBUS_EN) should be driven HIGH.
 */
static inline bool power_vbus_should_enable(bool amp_on, bool fault_latched,
                                            bool host_inhibit) {
  return amp_on && !fault_latched && !host_inhibit;
}

/**
 * @brief Compute expected GPIO levels for standby Light Sleep wakeup arming
 *        and verify that no 12V trigger pin changed since sampling.
 *
 * - In AUTO mode (with debounced_trigger == 0), all three active-low trigger
 *   pins must be idle HIGH (1). If any pin currently reads LOW (0), standby
 *   parking must abort immediately so the trigger is processed without hanging.
 * - In FORCE_OFF mode, expected levels match the last sampled levels; if any
 *   pin changed between sampling and arming, abort standby parking and rescan.
 */
static inline bool power_compute_standby_expected_levels(
    bool auto_mode, uint8_t debounced_trigger, const int sampled_levels[3],
    const int current_levels[3], int out_expected_levels[3]) {
  if (sampled_levels == NULL || current_levels == NULL ||
      out_expected_levels == NULL) {
    return false;
  }

  if (auto_mode) {
    if (debounced_trigger != 0U) {
      return false;
    }
    for (size_t i = 0; i < 3U; i++) {
      out_expected_levels[i] = 1;
      if (current_levels[i] == 0) {
        return false;
      }
    }
    return true;
  }

  for (size_t i = 0; i < 3U; i++) {
    int expected = (sampled_levels[i] == 0) ? 0 : 1;
    int current = (current_levels[i] == 0) ? 0 : 1;
    out_expected_levels[i] = expected;
    if (current != expected) {
      return false;
    }
  }
  return true;
}

/**
 * @brief Map a persisted NVS mode byte (0=AUTO, 1=FORCE_ON, 2=FORCE_OFF) to a
 *        valid mode value, defaulting any out-of-range byte to 0 (AUTO).
 */
static inline uint8_t power_mode_from_stored_byte(uint8_t raw) {
  return (raw <= 2U) ? raw : 0U;
}

/* Integrity-checked noinit crash-streak counter for amplifier output lockout
 * after repeated consecutive crash resets (threshold: 3). */
#define POWER_CRASH_MAGIC 0x5541434CUL
#define POWER_CRASH_XOR_KEY 0x5AA5A55AUL
#define POWER_CRASH_LOCKOUT_THRESHOLD 3U
#define POWER_CRASH_WORD_LOCKOUT_BIT (1UL << 8)
#define POWER_CRASH_WORD_VALID_MASK (0xFFUL | POWER_CRASH_WORD_LOCKOUT_BIT)

typedef struct {
  uint32_t magic;
  uint32_t word;
  uint32_t word_xor;
} power_crash_guard_t;

static inline void power_crash_guard_store(power_crash_guard_t *guard,
                                           uint8_t streak, bool lockout) {
  if (guard == NULL) {
    return;
  }
  uint32_t word = (uint32_t)streak | (lockout ? POWER_CRASH_WORD_LOCKOUT_BIT : 0UL);
  guard->magic = POWER_CRASH_MAGIC;
  guard->word = word;
  guard->word_xor = word ^ POWER_CRASH_XOR_KEY;
}

static inline bool power_crash_guard_is_valid(const power_crash_guard_t *guard) {
  if (guard == NULL) {
    return false;
  }
  if (guard->magic != POWER_CRASH_MAGIC) {
    return false;
  }
  if ((guard->word & ~POWER_CRASH_WORD_VALID_MASK) != 0UL) {
    return false;
  }
  return guard->word_xor == (guard->word ^ POWER_CRASH_XOR_KEY);
}

static inline void power_crash_evaluate_boot(
    const power_crash_guard_t *rtc_guard, const power_crash_guard_t *dram_guard,
    bool crash_reset, uint8_t *out_streak, bool *out_lockout) {
  uint8_t stored_streak = 0U;
  bool stored_lockout = false;

  if (power_crash_guard_is_valid(rtc_guard)) {
    stored_streak = (uint8_t)(rtc_guard->word & 0xFFUL);
    stored_lockout = (rtc_guard->word & POWER_CRASH_WORD_LOCKOUT_BIT) != 0UL;
  }
  if (power_crash_guard_is_valid(dram_guard)) {
    uint8_t dram_streak = (uint8_t)(dram_guard->word & 0xFFUL);
    bool dram_lockout =
        (dram_guard->word & POWER_CRASH_WORD_LOCKOUT_BIT) != 0UL;
    if (dram_streak > stored_streak) {
      stored_streak = dram_streak;
    }
    stored_lockout = stored_lockout || dram_lockout;
  }

  uint8_t next_streak = 0U;
  bool next_lockout = false;
  if (crash_reset) {
    next_streak = (stored_streak < 255U) ? (uint8_t)(stored_streak + 1U) : 255U;
    next_lockout =
        stored_lockout || (next_streak >= POWER_CRASH_LOCKOUT_THRESHOLD);
  }

  if (out_streak != NULL) {
    *out_streak = next_streak;
  }
  if (out_lockout != NULL) {
    *out_lockout = next_lockout;
  }
}

/**
 * @brief State for sending Hypex USB standby (OUT 0x08 0x00) to Master + linked
 *        Slave speakers and waiting for clean USB detach before cutting VBUS.
 *
 * On relay-less hardware, if a shutdown is requested while USB is still waking
 * or settling (POWERING_ON), the state machine first waits in !standby_sent
 * (holding VBUS HIGH up to ready_deadline_ms) so OUT 0x08 0x00 can be sent as
 * soon as USB settles, then transitions via power_usb_shutdown_mark_sent() to
 * wait for USB detach + post-detach settle before cutting VBUS.
 */
typedef struct {
  bool active;
  bool standby_sent;
  bool detach_seen;
  int64_t ready_deadline_ms;
  int64_t deadline_ms;
  int64_t settle_end_ms;
} power_usb_shutdown_t;

typedef enum {
  POWER_USB_SHUTDOWN_PENDING = 0,       /**< Waiting for detach or settle */
  POWER_USB_SHUTDOWN_DONE_DETACHED = 1, /**< USB detached & settled */
  POWER_USB_SHUTDOWN_DONE_TIMEOUT = 2,  /**< Detach safety deadline reached */
  POWER_USB_SHUTDOWN_WAIT_READY = 3,    /**< Holding VBUS waiting for USB ready + settle */
  POWER_USB_SHUTDOWN_READY_TIMEOUT = 4, /**< Ready-wait deadline reached before standby could be sent */
} power_usb_shutdown_result_t;

static inline void power_usb_shutdown_reset(power_usb_shutdown_t *st) {
  if (st == NULL) {
    return;
  }
  st->active = false;
  st->standby_sent = false;
  st->detach_seen = false;
  st->ready_deadline_ms = 0;
  st->deadline_ms = 0;
  st->settle_end_ms = 0;
}

static inline void power_usb_shutdown_start(power_usb_shutdown_t *st,
                                            int64_t now_ms,
                                            uint32_t timeout_ms) {
  if (st == NULL) {
    return;
  }
  st->active = true;
  st->standby_sent = true;
  st->detach_seen = false;
  st->ready_deadline_ms = 0;
  st->deadline_ms = now_ms + (int64_t)timeout_ms;
  st->settle_end_ms = 0;
}

static inline void power_usb_shutdown_start_wait_ready(power_usb_shutdown_t *st,
                                                       int64_t now_ms,
                                                       uint32_t ready_timeout_ms) {
  if (st == NULL) {
    return;
  }
  st->active = true;
  st->standby_sent = false;
  st->detach_seen = false;
  st->ready_deadline_ms = now_ms + (int64_t)ready_timeout_ms;
  st->deadline_ms = 0;
  st->settle_end_ms = 0;
}

static inline void power_usb_shutdown_mark_sent(power_usb_shutdown_t *st,
                                                int64_t now_ms,
                                                uint32_t detach_timeout_ms) {
  power_usb_shutdown_start(st, now_ms, detach_timeout_ms);
}

static inline power_usb_shutdown_result_t power_usb_shutdown_step(
    power_usb_shutdown_t *st, bool usb_connected, int64_t now_ms,
    uint32_t post_detach_settle_ms) {
  if (st == NULL || !st->active) {
    return POWER_USB_SHUTDOWN_DONE_DETACHED;
  }
  if (!st->standby_sent) {
    if (now_ms >= st->ready_deadline_ms) {
      power_usb_shutdown_reset(st);
      return POWER_USB_SHUTDOWN_READY_TIMEOUT;
    }
    return POWER_USB_SHUTDOWN_WAIT_READY;
  }
  if (!usb_connected) {
    if (!st->detach_seen) {
      st->detach_seen = true;
      st->settle_end_ms = now_ms + (int64_t)post_detach_settle_ms;
    }
    if (now_ms >= st->settle_end_ms) {
      power_usb_shutdown_reset(st);
      return POWER_USB_SHUTDOWN_DONE_DETACHED;
    }
  } else {
    st->detach_seen = false;
    st->settle_end_ms = 0;
  }
  if (now_ms >= st->deadline_ms) {
    power_usb_shutdown_reset(st);
    return POWER_USB_SHUTDOWN_DONE_TIMEOUT;
  }
  return POWER_USB_SHUTDOWN_PENDING;
}

/**
 * @brief Gate for deferring a wake-time 12V-trigger preset switch until
 *        DSP3-213 finishes its post-wake input-source & Master->Slave init.
 *
 * On every USB ready rising edge (initial wake or post-recovery reconnect),
 * holds trigger preset dispatch for @p settle_ms. Once elapsed, subsequent
 * trigger preset switches while already awake dispatch with 0 ms added delay.
 */
typedef struct {
  bool usb_was_ready;
  int64_t ready_since_ms;
} power_wake_preset_gate_t;

static inline void power_wake_preset_gate_reset(
    power_wake_preset_gate_t *gate) {
  if (gate == NULL) {
    return;
  }
  gate->usb_was_ready = false;
  gate->ready_since_ms = 0;
}

static inline bool power_wake_preset_gate_step(power_wake_preset_gate_t *gate,
                                               bool amp_on, bool usb_ready,
                                               int64_t now_ms,
                                               uint32_t settle_ms) {
  if (gate == NULL) {
    return false;
  }
  if (!amp_on || !usb_ready) {
    power_wake_preset_gate_reset(gate);
    return false;
  }
  if (!gate->usb_was_ready) {
    gate->usb_was_ready = true;
    gate->ready_since_ms = now_ms;
  }
  return (now_ms - gate->ready_since_ms) >= (int64_t)settle_ms;
}

/**
 * @brief Confirmed delivery state machine for 12V-trigger preset switches.
 *
 * Keeps a pending trigger preset armed until the DSP's confirmed IN 0x05 state
 * reports @c active_preset == @c target_preset. If USB disconnects or resets
 * (e.g. cold-boot ~2.6 s address-0 recovery) after enqueueing ACTION_SET_PRESET
 * but before DSP confirmation, clears @c dispatched while preserving
 * @c target_preset so it re-dispatches automatically once USB recovers and
 * settles. Once confirmed, clears @c target_preset so subsequent manual Web UI
 * or IR preset changes are never overridden.
 */
typedef struct {
  uint8_t target_preset;    /**< 0 = none, 1..3 = desired trigger preset */
  bool dispatched;          /**< True while awaiting DSP IN 0x05 confirmation */
  int64_t dispatched_at_ms; /**< Timestamp of most recent enqueue */
  uint8_t attempts;         /**< Enqueue attempts made for this trigger event */
} power_preset_delivery_t;

typedef enum {
  POWER_PRESET_ACTION_NONE = 0,       /**< Wait (nothing to do this tick) */
  POWER_PRESET_ACTION_SEND = 1,       /**< Enqueue ACTION_SET_PRESET */
  POWER_PRESET_ACTION_CONFIRMED = 2,  /**< DSP active_preset matches target */
  POWER_PRESET_ACTION_DROP_BLIND = 3, /**< Blind test active; dropped */
  POWER_PRESET_ACTION_GIVE_UP = 4,    /**< Max attempts exhausted; dropped */
} power_preset_action_t;

static inline void power_preset_delivery_reset(power_preset_delivery_t *st) {
  if (st == NULL) {
    return;
  }
  st->target_preset = 0U;
  st->dispatched = false;
  st->dispatched_at_ms = 0;
  st->attempts = 0U;
}

static inline void power_preset_delivery_arm(power_preset_delivery_t *st,
                                             uint8_t preset) {
  if (st == NULL) {
    return;
  }
  if (preset < 1U || preset > 3U) {
    power_preset_delivery_reset(st);
    return;
  }
  st->target_preset = preset;
  st->dispatched = false;
  st->dispatched_at_ms = 0;
  st->attempts = 0U;
}

static inline void power_preset_delivery_mark_sent(power_preset_delivery_t *st,
                                                   int64_t now_ms) {
  if (st == NULL || st->target_preset == 0U) {
    return;
  }
  st->dispatched = true;
  st->dispatched_at_ms = now_ms;
  if (st->attempts < 255U) {
    st->attempts++;
  }
}

static inline power_preset_action_t power_preset_delivery_step(
    power_preset_delivery_t *st, bool amp_active, bool usb_ready,
    bool wake_preset_ready, bool blind_test_active, uint8_t active_preset,
    int64_t now_ms, uint32_t confirm_timeout_ms, uint8_t max_attempts) {
  if (st == NULL || st->target_preset == 0U) {
    return POWER_PRESET_ACTION_NONE;
  }
  if (!amp_active) {
    power_preset_delivery_reset(st);
    return POWER_PRESET_ACTION_NONE;
  }
  if (blind_test_active) {
    power_preset_delivery_reset(st);
    return POWER_PRESET_ACTION_DROP_BLIND;
  }
  if (!usb_ready) {
    /* USB dropped/reset before confirmation: clear in-flight flag but keep
     * target_preset armed so it retries cleanly after USB reconnects. */
    st->dispatched = false;
    st->dispatched_at_ms = 0;
    return POWER_PRESET_ACTION_NONE;
  }
  if (active_preset == st->target_preset &&
      (st->dispatched || wake_preset_ready)) {
    power_preset_delivery_reset(st);
    return POWER_PRESET_ACTION_CONFIRMED;
  }
  if (!wake_preset_ready) {
    return POWER_PRESET_ACTION_NONE;
  }
  if (st->dispatched) {
    if ((now_ms - st->dispatched_at_ms) < (int64_t)confirm_timeout_ms) {
      return POWER_PRESET_ACTION_NONE;
    }
    st->dispatched = false;
  }
  if (st->attempts >= max_attempts) {
    power_preset_delivery_reset(st);
    return POWER_PRESET_ACTION_GIVE_UP;
  }
  return POWER_PRESET_ACTION_SEND;
}

#endif  // POWER_LOGIC_H
