#include <string.h>

#include "boot_btn_logic.h"
#include "power_logic.h"
#include "test_harness.h"
#include "wifi_ps_logic.h"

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

static void test_rtc_cooldown_guard_integrity_and_en_reset_survival(void) {
  power_rtc_guard_t inv, idle, relay_on, cooldown, bad_magic, bad_xor, bad_bit;

  memset(&inv, 0x00, sizeof(inv));
  TEST_ASSERT(!power_rtc_guard_is_valid(&inv));

  power_rtc_guard_store(&idle, false, false);
  TEST_ASSERT(power_rtc_guard_is_valid(&idle));

  power_rtc_guard_store(&relay_on, true, false);
  TEST_ASSERT(power_rtc_guard_is_valid(&relay_on));

  power_rtc_guard_store(&cooldown, false, true);
  TEST_ASSERT(power_rtc_guard_is_valid(&cooldown));

  /* Corrupt guard variants: bad magic, bad XOR, unknown flag bit */
  bad_magic = idle;
  bad_magic.magic ^= 1UL;
  TEST_ASSERT(!power_rtc_guard_is_valid(&bad_magic));

  bad_xor = idle;
  bad_xor.flags_xor = 0x12345678UL;
  TEST_ASSERT(!power_rtc_guard_is_valid(&bad_xor));

  bad_bit = idle;
  bad_bit.flags = 0x04UL;
  bad_bit.flags_xor = bad_bit.flags ^ POWER_RTC_XOR_KEY;
  TEST_ASSERT(!power_rtc_guard_is_valid(&bad_bit));

  /* T1 truth table: boot enforces 45 s cooldown unless an intact guard proves
   * the relay was off with no cooldown pending and the reset was not abnormal. */
  TEST_ASSERT(power_boot_cooldown_required(&inv, &inv, false));
  TEST_ASSERT(power_boot_cooldown_required(&idle, &idle, true));
  TEST_ASSERT(power_boot_cooldown_required(&inv, &inv, true));
  TEST_ASSERT(!power_boot_cooldown_required(&idle, &inv, false));
  TEST_ASSERT(!power_boot_cooldown_required(&inv, &idle, false));
  TEST_ASSERT(!power_boot_cooldown_required(&idle, &idle, false));
  TEST_ASSERT(power_boot_cooldown_required(&idle, &relay_on, false));
  TEST_ASSERT(power_boot_cooldown_required(&relay_on, &idle, false));
  TEST_ASSERT(power_boot_cooldown_required(&idle, &cooldown, false));
  TEST_ASSERT(power_boot_cooldown_required(&cooldown, &idle, false));
  TEST_ASSERT(power_boot_cooldown_required(&relay_on, &inv, false));
  TEST_ASSERT(power_boot_cooldown_required(&inv, &relay_on, false));
  TEST_ASSERT(power_boot_cooldown_required(&cooldown, &inv, false));
  TEST_ASSERT(power_boot_cooldown_required(&inv, &cooldown, false));
  TEST_ASSERT(power_boot_cooldown_required(&relay_on, &bad_magic, false));
  TEST_ASSERT(power_boot_cooldown_required(&bad_magic, &relay_on, false));
  TEST_ASSERT(power_boot_cooldown_required(&cooldown, &cooldown, false));
  TEST_ASSERT(power_boot_cooldown_required(&bad_magic, &inv, false));
  TEST_ASSERT(power_boot_cooldown_required(&bad_xor, &inv, false));
  TEST_ASSERT(power_boot_cooldown_required(&bad_bit, &inv, false));
}

static void test_vbus_fault_blanking_debounce_and_relay_gating(void) {
  power_vbus_fault_state_t st;
  power_vbus_fault_init(&st);

  /* While relay is OFF (U4/U9 unpowered), low GPIO 13 must never fault */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, false, true, 100, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT(!st.active);

  /* Relay turns ON at t=1000: inrush faults during 250 ms blanking are ignored */
  for (int64_t t = 1000; t < 1250; t += 25) {
    TEST_ASSERT_EQ_INT(
        power_vbus_fault_step(&st, true, true, t, 250U, 3U),
        POWER_VBUS_FAULT_EVENT_NONE);
    TEST_ASSERT(!st.active);
  }

  /* Post-blanking 2-sample glitch must NOT assert a fault */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 1250, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 1275, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, false, 1300, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT(!st.active);

  /* 3 consecutive post-blanking fault samples assert fault once */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 1325, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 1350, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 1375, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_ASSERTED);
  TEST_ASSERT(st.active);

  /* Sustained fault emits no duplicate assert events; 1-sample clear glitch
   * does not clear active fault. */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 1400, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, false, 1425, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 1450, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT(st.active);

  /* 3 consecutive non-fault samples clear fault cleanly while relay stays ON */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, false, 1475, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, false, 1500, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, false, 1525, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_CLEARED);
  TEST_ASSERT(!st.active);

  /* Re-assert fault, then de-energize relay -> immediate CLEARED edge and
   * fresh blanking window on next relay turn-on. */
  for (int i = 0; i < 3; i++) {
    (void)power_vbus_fault_step(&st, true, true, 1550 + i * 25, 250U, 3U);
  }
  TEST_ASSERT(st.active);

  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, false, true, 1650, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_CLEARED);
  TEST_ASSERT(!st.active);

  /* Second relay-off step emits NONE (no duplicate clear) */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, false, true, 1675, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);

  /* Re-energizing at t=2000 re-arms full 250 ms blanking window */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 2000, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 2100, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step(&st, true, true, 2249, 250U, 3U),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT(!st.active);
}

static void test_vbus_fault_latched_shutoff_and_vbus_enable_gate(void) {
  /* Exhaustive check of GPIO 21 (/VBUS_EN) enable gate */
  TEST_ASSERT(power_vbus_should_enable(true, false, false));
  TEST_ASSERT(!power_vbus_should_enable(false, false, false));
  TEST_ASSERT(!power_vbus_should_enable(true, true, false));
  TEST_ASSERT(!power_vbus_should_enable(true, false, true));
  TEST_ASSERT(!power_vbus_should_enable(true, true, true));
  TEST_ASSERT(!power_vbus_should_enable(false, true, false));
  TEST_ASSERT(!power_vbus_should_enable(false, false, true));
  TEST_ASSERT(!power_vbus_should_enable(false, true, true));

  power_vbus_fault_state_t st;
  power_vbus_fault_init(&st);

  /* Amp turns ON at t=1000; blanking re-armed at t=1050 (e.g. after VBUS cycle) */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, false, 1000, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  power_vbus_fault_rearm_blanking(&st, 1050);

  /* Fault at t=1275 (< 1050 + 250) is still blanked */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1275, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT(!st.active);

  /* 3 consecutive samples after t=1300 assert and latch the fault */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1300, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1325, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1350, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_ASSERTED);
  TEST_ASSERT(st.active);

  /* Once GPIO 21 is driven LOW, U9 releases /VBUS_FLT_N back HIGH (raw=false).
   * In latched mode, the fault MUST stay active while relay_on remains true so
   * GPIO 21 cannot oscillate back on! */
  for (int i = 0; i < 10; i++) {
    TEST_ASSERT_EQ_INT(
        power_vbus_fault_step_ex(&st, true, false, 1375 + i * 25, 250U, 3U, true),
        POWER_VBUS_FAULT_EVENT_NONE);
    TEST_ASSERT(st.active);
    TEST_ASSERT(!power_vbus_should_enable(true, st.active, false));
  }

  /* Turning relay OFF clears the latch cleanly */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, false, false, 1700, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_CLEARED);
  TEST_ASSERT(!st.active);
}

static void test_standby_wakeup_expected_levels_and_race_abort(void) {
  int expected[3] = {0, 0, 0};
  const int all_high[3] = {1, 1, 1};
  const int p2_low[3] = {1, 0, 1};
  const int p1_low[3] = {0, 1, 1};

  /* AUTO mode with debounced_trigger == 0 and all pins HIGH -> arms {1,1,1} */
  TEST_ASSERT(power_compute_standby_expected_levels(true, 0U, all_high,
                                                    all_high, expected));
  TEST_ASSERT_EQ_INT(expected[0], 1);
  TEST_ASSERT_EQ_INT(expected[1], 1);
  TEST_ASSERT_EQ_INT(expected[2], 1);

  /* AUTO mode: trigger asserts LOW between sampling and arming -> MUST abort */
  TEST_ASSERT(!power_compute_standby_expected_levels(true, 0U, all_high, p2_low,
                                                     expected));
  TEST_ASSERT_EQ_INT(expected[0], 1);
  TEST_ASSERT_EQ_INT(expected[1], 1);
  TEST_ASSERT_EQ_INT(expected[2], 1);

  /* AUTO mode with non-zero debounced trigger -> MUST refuse standby */
  TEST_ASSERT(!power_compute_standby_expected_levels(true, 1U, all_high,
                                                     all_high, expected));

  /* FORCE_OFF mode with a steady held trigger (P2 LOW) -> arms {1,0,1} */
  TEST_ASSERT(
      power_compute_standby_expected_levels(false, 2U, p2_low, p2_low, expected));
  TEST_ASSERT_EQ_INT(expected[0], 1);
  TEST_ASSERT_EQ_INT(expected[1], 0);
  TEST_ASSERT_EQ_INT(expected[2], 1);

  /* FORCE_OFF mode: trigger changes between sampling and arming -> MUST abort */
  TEST_ASSERT(!power_compute_standby_expected_levels(false, 2U, p2_low,
                                                     all_high, expected));
  TEST_ASSERT(!power_compute_standby_expected_levels(false, 0U, all_high,
                                                     p1_low, expected));
}

static void test_stored_power_mode_mapping(void) {
  TEST_ASSERT_EQ_INT(power_mode_from_stored_byte(0U), 0);
  TEST_ASSERT_EQ_INT(power_mode_from_stored_byte(1U), 1);
  TEST_ASSERT_EQ_INT(power_mode_from_stored_byte(2U), 2);
  TEST_ASSERT_EQ_INT(power_mode_from_stored_byte(3U), 0);
  TEST_ASSERT_EQ_INT(power_mode_from_stored_byte(255U), 0);
}

static void test_wifi_ps_policy_table(void) {
  /* Setup AP active: always NONE regardless of standby or client activity */
  TEST_ASSERT_EQ_INT(wifi_select_ps_policy(true, true, true),
                     WIFI_PS_POLICY_NONE);
  TEST_ASSERT_EQ_INT(wifi_select_ps_policy(true, true, false),
                     WIFI_PS_POLICY_NONE);
  TEST_ASSERT_EQ_INT(wifi_select_ps_policy(true, false, true),
                     WIFI_PS_POLICY_NONE);
  TEST_ASSERT_EQ_INT(wifi_select_ps_policy(true, false, false),
                     WIFI_PS_POLICY_NONE);

  /* STA, amp in standby: MIN_MODEM while client active, MAX_MODEM when idle */
  TEST_ASSERT_EQ_INT(wifi_select_ps_policy(false, true, true),
                     WIFI_PS_POLICY_MIN_MODEM);
  TEST_ASSERT_EQ_INT(wifi_select_ps_policy(false, true, false),
                     WIFI_PS_POLICY_MAX_MODEM);

  /* STA, amp active: NONE while client active, MIN_MODEM when idle */
  TEST_ASSERT_EQ_INT(wifi_select_ps_policy(false, false, true),
                     WIFI_PS_POLICY_NONE);
  TEST_ASSERT_EQ_INT(wifi_select_ps_policy(false, false, false),
                     WIFI_PS_POLICY_MIN_MODEM);
}

static void test_crash_lockout_boot_table(void) {
  power_crash_guard_t inv, g;
  uint8_t streak = 99U;
  bool lockout = true;

  memset(&inv, 0x00, sizeof(inv));
  TEST_ASSERT(!power_crash_guard_is_valid(&inv));

  /* invalid, not a crash -> 0, no */
  power_crash_evaluate_boot(&inv, &inv, false, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 0);
  TEST_ASSERT(!lockout);

  /* invalid, crash -> 1, no */
  power_crash_evaluate_boot(&inv, &inv, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 1);
  TEST_ASSERT(!lockout);

  /* streak 1, no lockout, crash -> 2, no */
  power_crash_guard_store(&g, 1U, false);
  TEST_ASSERT(power_crash_guard_is_valid(&g));
  power_crash_evaluate_boot(&g, &inv, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 2);
  TEST_ASSERT(!lockout);

  /* streak 2, no lockout, crash -> 3, yes (also verify DRAM fallback) */
  power_crash_guard_store(&g, 2U, false);
  power_crash_evaluate_boot(&inv, &g, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 3);
  TEST_ASSERT(lockout);

  /* streak 3, lockout, crash -> 4, yes */
  power_crash_guard_store(&g, 3U, true);
  power_crash_evaluate_boot(&g, &g, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 4);
  TEST_ASSERT(lockout);

  /* streak 255, lockout, crash -> 255, yes (saturating) */
  power_crash_guard_store(&g, 255U, true);
  power_crash_evaluate_boot(&g, &g, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 255);
  TEST_ASSERT(lockout);

  /* any (streak 3, lockout), not a crash -> 0, no */
  power_crash_guard_store(&g, 3U, true);
  power_crash_evaluate_boot(&g, &g, false, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 0);
  TEST_ASSERT(!lockout);

  /* corrupted guard -> treated as invalid (streak 0 -> 1 on crash) */
  g.word_xor ^= 1UL;
  TEST_ASSERT(!power_crash_guard_is_valid(&g));
  power_crash_evaluate_boot(&g, &inv, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 1);
  TEST_ASSERT(!lockout);

  /* Both RTC and DRAM guards valid but disagreeing: merge conservatively
   * (max streak, OR lockout) so mid-update resets never undercount. */
  power_crash_guard_t rtc_g, dram_g;

  /* RTC cleared (0, no), DRAM still at (2, no) -> max=2, +1=3, lockout=yes */
  power_crash_guard_store(&rtc_g, 0U, false);
  power_crash_guard_store(&dram_g, 2U, false);
  power_crash_evaluate_boot(&rtc_g, &dram_g, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 3);
  TEST_ASSERT(lockout);

  /* Symmetric: RTC at (2, no), DRAM at (0, no) -> max=2, +1=3, lockout=yes */
  power_crash_guard_store(&rtc_g, 2U, false);
  power_crash_guard_store(&dram_g, 0U, false);
  power_crash_evaluate_boot(&rtc_g, &dram_g, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 3);
  TEST_ASSERT(lockout);

  /* Lockout set only in DRAM (0, yes) while RTC is (1, no) -> max=1, +1=2, lockout=yes */
  power_crash_guard_store(&rtc_g, 1U, false);
  power_crash_guard_store(&dram_g, 0U, true);
  power_crash_evaluate_boot(&rtc_g, &dram_g, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 2);
  TEST_ASSERT(lockout);

  /* Lockout set only in RTC (0, yes) while DRAM is (2, no) -> max=2, +1=3, lockout=yes */
  power_crash_guard_store(&rtc_g, 0U, true);
  power_crash_guard_store(&dram_g, 2U, false);
  power_crash_evaluate_boot(&rtc_g, &dram_g, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 3);
  TEST_ASSERT(lockout);

  /* Non-crash reset clears even when both guards are valid and disagree */
  power_crash_guard_store(&rtc_g, 0U, false);
  power_crash_guard_store(&dram_g, 3U, true);
  power_crash_evaluate_boot(&rtc_g, &dram_g, false, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 0);
  TEST_ASSERT(!lockout);
}

static void test_trigger_mask_from_levels_and_debounce(void) {
  const int l_none[3] = {1, 1, 1};
  const int l_t1[3] = {0, 1, 1};
  const int l_t2[3] = {1, 0, 1};
  const int l_t3[3] = {1, 1, 0};
  const int l_all[3] = {0, 0, 0};

  TEST_ASSERT_EQ_INT(power_trigger_mask_from_levels(l_none), 0);
  TEST_ASSERT_EQ_INT(power_trigger_mask_from_levels(l_t1), 1);
  TEST_ASSERT_EQ_INT(power_trigger_mask_from_levels(l_t2), 2);
  TEST_ASSERT_EQ_INT(power_trigger_mask_from_levels(l_t3), 4);
  TEST_ASSERT_EQ_INT(power_trigger_mask_from_levels(l_all), 7);
  TEST_ASSERT_EQ_INT(power_trigger_mask_from_levels(NULL), 0);

  uint8_t debounced = 0U;
  uint8_t candidate = 0U;
  uint8_t stable = 3U;

  TEST_ASSERT_EQ_INT(
      power_debounce_step(3U, 3U, &debounced, &candidate, &stable), 0);
  TEST_ASSERT_EQ_INT(
      power_debounce_step(3U, 3U, &debounced, &candidate, &stable), 0);
  TEST_ASSERT_EQ_INT(
      power_debounce_step(3U, 3U, &debounced, &candidate, &stable), 3);
}

static void test_boot_btn_sm_step_lifecycle_and_edges(void) {
  /* NULL state pointer is safe and emits no actions */
  boot_btn_actions_t null_act = boot_btn_sm_step(NULL, true, 100000LL);
  TEST_ASSERT(!null_act.debounced_press_down);
  TEST_ASSERT(!null_act.hold_5s_triggered);
  TEST_ASSERT(!null_act.short_press_release);
  TEST_ASSERT(!null_act.tracking_ended);

  boot_btn_sm_t sm = {0};

  /* Idle HIGH emits nothing */
  boot_btn_actions_t act = boot_btn_sm_step(&sm, false, 0LL);
  TEST_ASSERT(!act.debounced_press_down && !act.hold_5s_triggered &&
              !act.short_press_release && !act.tracking_ended);
  TEST_ASSERT(!sm.tracking);

  /* < 50 ms glitch: begins tracking, never debounces, emits tracking_ended
   * (without short_press_release) on release so Eco Sleep can retry */
  act = boot_btn_sm_step(&sm, true, 1000000LL);
  TEST_ASSERT(sm.tracking && !sm.debounced && !sm.reset_latched);
  TEST_ASSERT(!act.debounced_press_down && !act.hold_5s_triggered &&
              !act.short_press_release && !act.tracking_ended);

  act = boot_btn_sm_step(&sm, true, 1000000LL + BOOT_BTN_DEBOUNCE_US - 1LL);
  TEST_ASSERT(sm.tracking && !sm.debounced);
  TEST_ASSERT(!act.debounced_press_down && !act.hold_5s_triggered &&
              !act.short_press_release && !act.tracking_ended);

  act = boot_btn_sm_step(&sm, false, 1000000LL + BOOT_BTN_DEBOUNCE_US - 1LL);
  TEST_ASSERT(!sm.tracking && !sm.debounced && !sm.reset_latched);
  TEST_ASSERT(!act.debounced_press_down && !act.hold_5s_triggered &&
              !act.short_press_release && act.tracking_ended);

  /* Exact 50 ms down -> debounced_press_down fires once; short-press release
   * emits short_press_release + tracking_ended */
  act = boot_btn_sm_step(&sm, true, 2000000LL);
  TEST_ASSERT(sm.tracking && !sm.debounced);
  TEST_ASSERT(!act.debounced_press_down);

  act = boot_btn_sm_step(&sm, true, 2000000LL + BOOT_BTN_DEBOUNCE_US);
  TEST_ASSERT(sm.tracking && sm.debounced && !sm.reset_latched);
  TEST_ASSERT(act.debounced_press_down && !act.hold_5s_triggered &&
              !act.short_press_release && !act.tracking_ended);

  /* Subsequent polls while held do not re-emit debounced_press_down */
  act = boot_btn_sm_step(&sm, true, 2100000LL);
  TEST_ASSERT(!act.debounced_press_down && !act.hold_5s_triggered &&
              !act.short_press_release && !act.tracking_ended);

  /* Release before 5 s -> short_press_release + tracking_ended */
  act = boot_btn_sm_step(&sm, false, 2000000LL + BOOT_BTN_RESET_HOLD_US - 1LL);
  TEST_ASSERT(!sm.tracking && !sm.debounced && !sm.reset_latched);
  TEST_ASSERT(!act.debounced_press_down && !act.hold_5s_triggered &&
              act.short_press_release && act.tracking_ended);

  /* >= 5 s hold -> hold_5s_triggered fires once and release suppresses
   * short_press_release */
  (void)boot_btn_sm_step(&sm, true, 10000000LL);
  act = boot_btn_sm_step(&sm, true, 10000000LL + BOOT_BTN_DEBOUNCE_US);
  TEST_ASSERT(act.debounced_press_down && !act.hold_5s_triggered);

  act = boot_btn_sm_step(&sm, true, 10000000LL + BOOT_BTN_RESET_HOLD_US - 1LL);
  TEST_ASSERT(!act.hold_5s_triggered && !sm.reset_latched);

  act = boot_btn_sm_step(&sm, true, 10000000LL + BOOT_BTN_RESET_HOLD_US);
  TEST_ASSERT(!act.debounced_press_down && act.hold_5s_triggered &&
              !act.short_press_release && !act.tracking_ended);
  TEST_ASSERT(sm.reset_latched);

  /* Continuing to hold past 5 s must not re-fire hold_5s_triggered */
  act = boot_btn_sm_step(&sm, true, 10000000LL + BOOT_BTN_RESET_HOLD_US + 500000LL);
  TEST_ASSERT(!act.hold_5s_triggered && !act.debounced_press_down);

  /* Releasing after 5 s hold suppresses short_press_release, ends tracking */
  act = boot_btn_sm_step(&sm, false, 10000000LL + BOOT_BTN_RESET_HOLD_US + 1000000LL);
  TEST_ASSERT(!act.debounced_press_down && !act.hold_5s_triggered &&
              !act.short_press_release && act.tracking_ended);
  TEST_ASSERT(!sm.tracking && !sm.debounced && !sm.reset_latched);

  /* Release at >= 5 s without prior 5 s poll also suppresses short press */
  (void)boot_btn_sm_step(&sm, true, 20000000LL);
  act = boot_btn_sm_step(&sm, true, 20000000LL + BOOT_BTN_DEBOUNCE_US);
  TEST_ASSERT(act.debounced_press_down);
  act = boot_btn_sm_step(&sm, false, 20000000LL + BOOT_BTN_RESET_HOLD_US);
  TEST_ASSERT(!act.short_press_release && act.tracking_ended);

  /* Clean state allows normal short press immediately afterwards */
  (void)boot_btn_sm_step(&sm, true, 30000000LL);
  act = boot_btn_sm_step(&sm, true, 30000000LL + BOOT_BTN_DEBOUNCE_US);
  TEST_ASSERT(act.debounced_press_down);
  act = boot_btn_sm_step(&sm, false, 30000000LL + BOOT_BTN_DEBOUNCE_US + 10000LL);
  TEST_ASSERT(act.short_press_release && act.tracking_ended);
}

static void test_vbus_fault_rearm_blanking_edge_cases(void) {
  /* NULL pointer safety */
  power_vbus_fault_init(NULL);
  power_vbus_fault_rearm_blanking(NULL, 1000);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(NULL, true, true, 1000, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);

  power_vbus_fault_state_t st;
  power_vbus_fault_init(&st);

  /* Turn relay ON at t=1000, accumulate 2 of 3 fault samples mid-debounce */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, false, 1000, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1250, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1275, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT(!st.active);
  TEST_ASSERT_EQ_INT(st.stable_samples, 2);

  /* Rearm blanking mid-debounce at t=1280: clears partial debounce count */
  power_vbus_fault_rearm_blanking(&st, 1280);
  TEST_ASSERT(!st.candidate);
  TEST_ASSERT_EQ_INT(st.stable_samples, 0);
  TEST_ASSERT_EQ_INT(st.relay_on_since_ms, 1280);

  /* Exact boundary: t = 1280 + 250 - 1 = 1529 is still blanked */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1529, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(st.stable_samples, 0);
  TEST_ASSERT(!st.active);

  /* Exact boundary: t = 1280 + 250 = 1530 is NOT blanked (sample 1 of 3) */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1530, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(st.stable_samples, 1);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1555, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 1580, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_ASSERTED);
  TEST_ASSERT(st.active);

  /* Rearming blanking while already latched must NOT clear active latch */
  power_vbus_fault_rearm_blanking(&st, 2000);
  TEST_ASSERT(st.active);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, false, 2025, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT(st.active);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, false, 2500, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT(st.active);

  /* Relay OFF clears latch */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, false, false, 2600, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_CLEARED);
  TEST_ASSERT(!st.active);

  /* Negative elapsed (now_ms < relay_on_since_ms) stays blanked */
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, false, 5000, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  power_vbus_fault_rearm_blanking(&st, 5000);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 4900, 250U, 3U, true),
      POWER_VBUS_FAULT_EVENT_NONE);
  TEST_ASSERT_EQ_INT(st.stable_samples, 0);
  TEST_ASSERT(!st.active);

  /* blanking_ms == 0 disables blanking immediately (even when elapsed <= 0) */
  power_vbus_fault_rearm_blanking(&st, 5000);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 4900, 0U, 1U, true),
      POWER_VBUS_FAULT_EVENT_ASSERTED);
  TEST_ASSERT(st.active);

  /* required_samples == 0 behaves as 1 sample */
  (void)power_vbus_fault_step_ex(&st, false, false, 5100, 0U, 0U, true);
  TEST_ASSERT_EQ_INT(
      power_vbus_fault_step_ex(&st, true, true, 5200, 0U, 0U, true),
      POWER_VBUS_FAULT_EVENT_ASSERTED);
  TEST_ASSERT(st.active);
}

static void test_crash_guard_validation_and_manual_clear_sequence(void) {
  power_crash_guard_t g, rtc_g, dram_g;
  uint8_t streak = 0U;
  bool lockout = false;

  /* NULL safety */
  TEST_ASSERT(!power_crash_guard_is_valid(NULL));
  power_crash_guard_store(NULL, 1U, true);
  power_crash_evaluate_boot(NULL, NULL, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 1);
  TEST_ASSERT(!lockout);
  power_crash_evaluate_boot(NULL, NULL, false, NULL, NULL);

  /* Bad magic rejected even when word & XOR are valid */
  power_crash_guard_store(&g, 2U, false);
  TEST_ASSERT(power_crash_guard_is_valid(&g));
  g.magic ^= 0x80000000UL;
  TEST_ASSERT(!power_crash_guard_is_valid(&g));

  /* Unknown high bit rejected even when XOR matches the corrupted word */
  power_crash_guard_store(&g, 1U, true);
  g.word |= (1UL << 9);
  g.word_xor = g.word ^ POWER_CRASH_XOR_KEY;
  TEST_ASSERT(!power_crash_guard_is_valid(&g));

  power_crash_guard_store(&g, 0U, false);
  g.word |= (1UL << 31);
  g.word_xor = g.word ^ POWER_CRASH_XOR_KEY;
  TEST_ASSERT(!power_crash_guard_is_valid(&g));

  /* Full manual-clear sequence:
   * 3 consecutive crashes -> lockout; manual clear sets (2, false) -> 1 more
   * crash immediately re-locks at (3, true); manual clear + clean reboot
   * resets to (0, false). */
  memset(&rtc_g, 0, sizeof(rtc_g));
  memset(&dram_g, 0, sizeof(dram_g));

  for (uint8_t expected = 1U; expected <= 3U; expected++) {
    power_crash_evaluate_boot(&rtc_g, &dram_g, true, &streak, &lockout);
    TEST_ASSERT_EQ_INT(streak, expected);
    TEST_ASSERT_EQ_INT(lockout ? 1 : 0, (expected >= 3U) ? 1 : 0);
    power_crash_guard_store(&rtc_g, streak, lockout);
    power_crash_guard_store(&dram_g, streak, lockout);
  }

  /* Manual clear persists (streak=2, lockout=false) */
  power_crash_guard_store(&rtc_g, 2U, false);
  power_crash_guard_store(&dram_g, 2U, false);
  TEST_ASSERT(power_crash_guard_is_valid(&rtc_g));
  TEST_ASSERT(power_crash_guard_is_valid(&dram_g));

  /* Next single crash immediately re-triggers lockout */
  power_crash_evaluate_boot(&rtc_g, &dram_g, true, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 3);
  TEST_ASSERT(lockout);
  power_crash_guard_store(&rtc_g, streak, lockout);
  power_crash_guard_store(&dram_g, streak, lockout);

  /* Manual clear again, followed by clean non-crash reboot -> fully cleared */
  power_crash_guard_store(&rtc_g, 2U, false);
  power_crash_guard_store(&dram_g, 2U, false);
  power_crash_evaluate_boot(&rtc_g, &dram_g, false, &streak, &lockout);
  TEST_ASSERT_EQ_INT(streak, 0);
  TEST_ASSERT(!lockout);
}

static void test_debounce_step_edge_cases(void) {
  uint8_t debounced = 2U;
  uint8_t candidate = 2U;
  uint8_t stable = 3U;

  /* NULL pointer safety (any of the 3 inout pointers NULL returns 0) */
  TEST_ASSERT_EQ_INT(power_debounce_step(1U, 3U, NULL, &candidate, &stable), 0);
  TEST_ASSERT_EQ_INT(power_debounce_step(1U, 3U, &debounced, NULL, &stable), 0);
  TEST_ASSERT_EQ_INT(power_debounce_step(1U, 3U, &debounced, &candidate, NULL),
                     0);
  TEST_ASSERT_EQ_INT(debounced, 2);

  /* required_samples == 1 transitions immediately on every raw change */
  debounced = 0U;
  candidate = 0U;
  stable = 0U;
  TEST_ASSERT_EQ_INT(power_debounce_step(2U, 1U, &debounced, &candidate, &stable),
                     2);
  TEST_ASSERT_EQ_INT(stable, 1);
  TEST_ASSERT_EQ_INT(power_debounce_step(3U, 1U, &debounced, &candidate, &stable),
                     3);
  TEST_ASSERT_EQ_INT(stable, 1);
  TEST_ASSERT_EQ_INT(power_debounce_step(0U, 1U, &debounced, &candidate, &stable),
                     0);
  TEST_ASSERT_EQ_INT(stable, 1);

  /* required_samples == 0 transitions immediately without underflow/stuck */
  debounced = 0U;
  candidate = 0U;
  stable = 0U;
  TEST_ASSERT_EQ_INT(power_debounce_step(1U, 0U, &debounced, &candidate, &stable),
                     1);
  TEST_ASSERT_EQ_INT(power_debounce_step(1U, 0U, &debounced, &candidate, &stable),
                     1);
  TEST_ASSERT_EQ_INT(power_debounce_step(0U, 0U, &debounced, &candidate, &stable),
                     0);

  /* Saturation: stable_samples clamps at required_samples and never wraps */
  debounced = 0U;
  candidate = 0U;
  stable = 0U;
  for (int i = 0; i < 300; i++) {
    (void)power_debounce_step(1U, 3U, &debounced, &candidate, &stable);
  }
  TEST_ASSERT_EQ_INT(debounced, 1);
  TEST_ASSERT_EQ_INT(stable, 3);
}

static void test_standby_levels_and_rtc_guard_edge_cases(void) {
  int expected[3] = {-1, -1, -1};
  const int all_high[3] = {1, 1, 1};
  const int truthy_high[3] = {2, 5, 1};
  const int truthy_p2_low[3] = {4, 0, 7};
  const int all_low[3] = {0, 0, 0};
  const int p1_low[3] = {0, 1, 1};
  const int p3_low[3] = {1, 1, 0};

  /* NULL pointer guards */
  TEST_ASSERT(!power_compute_standby_expected_levels(true, 0U, NULL, all_high,
                                                     expected));
  TEST_ASSERT(!power_compute_standby_expected_levels(true, 0U, all_high, NULL,
                                                     expected));
  TEST_ASSERT(!power_compute_standby_expected_levels(true, 0U, all_high,
                                                     all_high, NULL));

  /* AUTO mode rejects any single asserted pin (P1 or P3 as well as P2) */
  TEST_ASSERT(!power_compute_standby_expected_levels(true, 0U, all_high, p1_low,
                                                     expected));
  TEST_ASSERT(!power_compute_standby_expected_levels(true, 0U, all_high, p3_low,
                                                     expected));
  TEST_ASSERT(power_compute_standby_expected_levels(true, 0U, all_high,
                                                    truthy_high, expected));
  TEST_ASSERT_EQ_INT(expected[0], 1);
  TEST_ASSERT_EQ_INT(expected[1], 1);
  TEST_ASSERT_EQ_INT(expected[2], 1);

  /* FORCE_OFF normalizes non-zero truthy pin readings to 1 and handles all-low */
  TEST_ASSERT(power_compute_standby_expected_levels(false, 2U, truthy_p2_low,
                                                    truthy_p2_low, expected));
  TEST_ASSERT_EQ_INT(expected[0], 1);
  TEST_ASSERT_EQ_INT(expected[1], 0);
  TEST_ASSERT_EQ_INT(expected[2], 1);

  TEST_ASSERT(power_compute_standby_expected_levels(false, 1U, all_low, all_low,
                                                    expected));
  TEST_ASSERT_EQ_INT(expected[0], 0);
  TEST_ASSERT_EQ_INT(expected[1], 0);
  TEST_ASSERT_EQ_INT(expected[2], 0);

  TEST_ASSERT(!power_compute_standby_expected_levels(false, 3U, p3_low, all_high,
                                                     expected));

  /* power_rtc_guard_t NULL & dual-flag edge cases */
  TEST_ASSERT(!power_rtc_guard_is_valid(NULL));
  power_rtc_guard_store(NULL, true, true);

  power_rtc_guard_t idle, both;
  power_rtc_guard_store(&idle, false, false);
  power_rtc_guard_store(&both, true, true);
  TEST_ASSERT(power_rtc_guard_is_valid(&both));
  TEST_ASSERT_EQ_INT((int)both.flags,
                     (int)(POWER_RTC_FLAG_RELAY_ON | POWER_RTC_FLAG_COOLDOWN));

  TEST_ASSERT(power_boot_cooldown_required(NULL, NULL, false));
  TEST_ASSERT(!power_boot_cooldown_required(&idle, NULL, false));
  TEST_ASSERT(!power_boot_cooldown_required(NULL, &idle, false));
  TEST_ASSERT(power_boot_cooldown_required(&idle, NULL, true));
  TEST_ASSERT(power_boot_cooldown_required(&both, &idle, false));
  TEST_ASSERT(power_boot_cooldown_required(&idle, &both, false));
}

static void test_usb_standby_shutdown_sequence(void) {
  /* NULL and inactive guards */
  power_usb_shutdown_reset(NULL);
  power_usb_shutdown_start(NULL, 0, 2000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(NULL, true, 0, 150U),
                     POWER_USB_SHUTDOWN_DONE_DETACHED);

  power_usb_shutdown_t st;
  power_usb_shutdown_reset(&st);
  TEST_ASSERT(!st.active);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 1000, 150U),
                     POWER_USB_SHUTDOWN_DONE_DETACHED);

  /* Normal flow: USB detaches at +500 ms, settles 150 ms -> DONE_DETACHED at +650 ms */
  power_usb_shutdown_start(&st, 1000, 2000U);
  TEST_ASSERT(st.active);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 1000, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 1475, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT(!st.detach_seen);

  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 1500, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT(st.detach_seen);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 1625, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 1650, 150U),
                     POWER_USB_SHUTDOWN_DONE_DETACHED);
  TEST_ASSERT(!st.active);

  /* Safety timeout: USB never detaches -> DONE_TIMEOUT at hard 2000 ms cap */
  power_usb_shutdown_start(&st, 5000, 2000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 6975, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 7000, 150U),
                     POWER_USB_SHUTDOWN_DONE_TIMEOUT);
  TEST_ASSERT(!st.active);

  /* Late detach near deadline (at +1950 ms) is still bounded by hard +2000 ms cap */
  power_usb_shutdown_start(&st, 8000, 2000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 9950, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 10000, 150U),
                     POWER_USB_SHUTDOWN_DONE_TIMEOUT);
  TEST_ASSERT(!st.active);

  /* Zero post-detach settle completes immediately on first detached sample */
  power_usb_shutdown_start(&st, 12000, 2000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 12000, 0U),
                     POWER_USB_SHUTDOWN_DONE_DETACHED);
  TEST_ASSERT(!st.active);

  /* USB bounce (false -> true -> false) resets settle window */
  power_usb_shutdown_start(&st, 20000, 2000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 20500, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT(st.detach_seen);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 20550, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT(!st.detach_seen);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 20700, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT(st.detach_seen);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 20825, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 20850, 150U),
                     POWER_USB_SHUTDOWN_DONE_DETACHED);
  TEST_ASSERT(!st.active);

  /* Exact tie settle_end_ms == deadline_ms reports DONE_DETACHED */
  power_usb_shutdown_start(&st, 30000, 2000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 31850, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 32000, 150U),
                     POWER_USB_SHUTDOWN_DONE_DETACHED);
  TEST_ASSERT(!st.active);

  /* Re-starting mid-settle resets detach_seen cleanly */
  power_usb_shutdown_start(&st, 40000, 2000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 40200, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT(st.detach_seen);
  power_usb_shutdown_start(&st, 40250, 2000U);
  TEST_ASSERT(!st.detach_seen);

  /* Zero timeout with USB still connected times out immediately */
  power_usb_shutdown_start(&st, 50000, 0U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 50000, 150U),
                     POWER_USB_SHUTDOWN_DONE_TIMEOUT);
  TEST_ASSERT(!st.active);
}

static void test_usb_standby_wait_ready_sequence(void) {
  /* NULL guards */
  power_usb_shutdown_start_wait_ready(NULL, 0, 4000U);
  power_usb_shutdown_mark_sent(NULL, 0, 2000U);

  power_usb_shutdown_t st;
  power_usb_shutdown_reset(&st);

  /* 1. Start waiting for USB ready during POWERING_ON (7000 ms cap).
   *    Must return WAIT_READY regardless of usb_connected (still settling)
   *    until standby is sent or ready_deadline_ms expires. */
  power_usb_shutdown_start_wait_ready(&st, 1000, 7000U);
  TEST_ASSERT(st.active);
  TEST_ASSERT(!st.standby_sent);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 1000, 150U),
                     POWER_USB_SHUTDOWN_WAIT_READY);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 4500, 150U),
                     POWER_USB_SHUTDOWN_WAIT_READY);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 7975, 150U),
                     POWER_USB_SHUTDOWN_WAIT_READY);

  /* 2. USB settles at t=5600 (e.g. after cold-boot recovery) -> mark_sent()
   *    transitions cleanly to detach wait with a fresh 2000 ms deadline, then
   *    detaches & settles cleanly. */
  power_usb_shutdown_start_wait_ready(&st, 1000, 7000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 3200, 150U),
                     POWER_USB_SHUTDOWN_WAIT_READY);
  power_usb_shutdown_mark_sent(&st, 5600, 2000U);
  TEST_ASSERT(st.active);
  TEST_ASSERT(st.standby_sent);
  TEST_ASSERT(!st.detach_seen);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 5800, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 6000, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 6150, 150U),
                     POWER_USB_SHUTDOWN_DONE_DETACHED);
  TEST_ASSERT(!st.active);

  /* 3. Ready wait expires at exact ready_deadline_ms -> READY_TIMEOUT */
  power_usb_shutdown_start_wait_ready(&st, 10000, 7000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 16975, 150U),
                     POWER_USB_SHUTDOWN_WAIT_READY);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 17000, 150U),
                     POWER_USB_SHUTDOWN_READY_TIMEOUT);
  TEST_ASSERT(!st.active);
  TEST_ASSERT(!st.standby_sent);

  /* 4. Ready wait with zero timeout expires immediately */
  power_usb_shutdown_start_wait_ready(&st, 20000, 0U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, false, 20000, 150U),
                     POWER_USB_SHUTDOWN_READY_TIMEOUT);
  TEST_ASSERT(!st.active);

  /* 5. Canceling WAIT_READY via reset() (e.g. Force On re-selected) clears cleanly */
  power_usb_shutdown_start_wait_ready(&st, 30000, 4000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 31000, 150U),
                     POWER_USB_SHUTDOWN_WAIT_READY);
  power_usb_shutdown_reset(&st);
  TEST_ASSERT(!st.active);
  TEST_ASSERT(!st.standby_sent);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 31025, 150U),
                     POWER_USB_SHUTDOWN_DONE_DETACHED);

  /* 6. mark_sent() followed by missing USB detach still enforces detach timeout */
  power_usb_shutdown_start_wait_ready(&st, 40000, 4000U);
  power_usb_shutdown_mark_sent(&st, 41500, 2000U);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 43475, 150U),
                     POWER_USB_SHUTDOWN_PENDING);
  TEST_ASSERT_EQ_INT(power_usb_shutdown_step(&st, true, 43500, 150U),
                     POWER_USB_SHUTDOWN_DONE_TIMEOUT);
  TEST_ASSERT(!st.active);
}

static void test_wake_preset_settle_gate(void) {
  /* NULL guard */
  power_wake_preset_gate_reset(NULL);
  TEST_ASSERT(!power_wake_preset_gate_step(NULL, true, true, 1000, 1000U));

  power_wake_preset_gate_t gate;
  power_wake_preset_gate_reset(&gate);

  /* Amp off or USB not ready keeps gate closed and reset */
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, false, false, 1000, 1000U));
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, true, false, 1500, 1000U));
  TEST_ASSERT(!gate.usb_was_ready);

  /* USB ready rising edge latches ready_since_ms and holds for settle_ms */
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, true, true, 1800, 1000U));
  TEST_ASSERT(gate.usb_was_ready);
  TEST_ASSERT_EQ_INT((int)gate.ready_since_ms, 1800);
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, true, true, 2775, 1000U));
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, true, true, 2799, 1000U));

  /* Exact boundary (elapsed == settle_ms) opens gate; subsequent awake switches
   * stay open immediately with 0 ms added delay. */
  TEST_ASSERT(power_wake_preset_gate_step(&gate, true, true, 2800, 1000U));
  TEST_ASSERT(power_wake_preset_gate_step(&gate, true, true, 5000, 1000U));

  /* USB drop (e.g. cold-boot stale-address recovery) resets gate and enforces a
   * fresh settle window on reconnect. */
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, true, false, 5200, 1000U));
  TEST_ASSERT(!gate.usb_was_ready);
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, true, true, 7000, 1000U));
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, true, true, 7999, 1000U));
  TEST_ASSERT(power_wake_preset_gate_step(&gate, true, true, 8000, 1000U));

  /* Amp shutdown / off resets gate cleanly */
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, false, true, 9000, 1000U));
  TEST_ASSERT(!gate.usb_was_ready);

  /* Zero settle opens immediately on rising edge; negative elapsed stays closed */
  TEST_ASSERT(power_wake_preset_gate_step(&gate, true, true, 10000, 0U));
  TEST_ASSERT(!power_wake_preset_gate_step(&gate, true, true, 9999, 1000U));
}

static void test_preset_delivery_confirmation_and_recovery(void) {
  /* NULL & invalid preset guards */
  power_preset_delivery_reset(NULL);
  power_preset_delivery_arm(NULL, 1U);
  power_preset_delivery_mark_sent(NULL, 1000);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(NULL, true, true, true, false, 1U, 1000, 1500U,
                                 4U),
      POWER_PRESET_ACTION_NONE);

  power_preset_delivery_t st;
  power_preset_delivery_reset(&st);
  power_preset_delivery_arm(&st, 0U);
  TEST_ASSERT_EQ_INT(st.target_preset, 0U);
  power_preset_delivery_arm(&st, 4U);
  TEST_ASSERT_EQ_INT(st.target_preset, 0U);

  /* Cold-boot wake on P1 with Trigger 3 active -> USB resets at ~2.6 s right
   * after attempt 1 is enqueued -> reconnects -> retries -> confirms P3. */
  power_preset_delivery_arm(&st, 3U);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, false, false, false, 0U, 1000,
                                 1500U, 4U),
      POWER_PRESET_ACTION_NONE);
  /* USB ready at 1900 ms, still inside 1000 ms wake settle gate */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, false, false, 1U, 2500, 1500U,
                                 4U),
      POWER_PRESET_ACTION_NONE);
  /* Gate opens at 2900 ms -> Attempt 1 sent */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 1U, 2900, 1500U,
                                 4U),
      POWER_PRESET_ACTION_SEND);
  power_preset_delivery_mark_sent(&st, 2900);
  TEST_ASSERT(st.dispatched);
  TEST_ASSERT_EQ_INT(st.attempts, 1U);
  /* While awaiting confirmation before timeout -> NONE */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 1U, 3000, 1500U,
                                 4U),
      POWER_PRESET_ACTION_NONE);
  /* Cold-boot USB address-0 reset drops USB -> dispatched clears, target stays 3 */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, false, false, false, 0U, 3100,
                                 1500U, 4U),
      POWER_PRESET_ACTION_NONE);
  TEST_ASSERT(!st.dispatched);
  TEST_ASSERT_EQ_INT(st.target_preset, 3U);
  TEST_ASSERT_EQ_INT(st.attempts, 1U);
  /* Reconnects at 5000 ms (still settling) -> NONE */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, false, false, 1U, 5500, 1500U,
                                 4U),
      POWER_PRESET_ACTION_NONE);
  /* Reconnect settles at 6000 ms -> Attempt 2 sent */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 1U, 6000, 1500U,
                                 4U),
      POWER_PRESET_ACTION_SEND);
  power_preset_delivery_mark_sent(&st, 6000);
  TEST_ASSERT_EQ_INT(st.attempts, 2U);
  /* DSP confirms Preset 3 at 6140 ms -> CONFIRMED & cleared (future manual
   * switches will never be overridden) */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 3U, 6140, 1500U,
                                 4U),
      POWER_PRESET_ACTION_CONFIRMED);
  TEST_ASSERT_EQ_INT(st.target_preset, 0U);
  TEST_ASSERT(!st.dispatched);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 1U, 7000, 1500U,
                                 4U),
      POWER_PRESET_ACTION_NONE);

  /* Already on target preset on wake -> waits for settle, then CONFIRMED with
   * 0 sends (no redundant OUT 0x05). */
  power_preset_delivery_arm(&st, 2U);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, false, false, 2U, 8000, 1500U,
                                 4U),
      POWER_PRESET_ACTION_NONE);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 2U, 9000, 1500U,
                                 4U),
      POWER_PRESET_ACTION_CONFIRMED);
  TEST_ASSERT_EQ_INT(st.target_preset, 0U);
  TEST_ASSERT_EQ_INT(st.attempts, 0U);

  /* Confirm-timeout retry without USB drop up to max_attempts, then GIVE_UP */
  power_preset_delivery_arm(&st, 1U);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 3U, 10000, 1500U,
                                 2U),
      POWER_PRESET_ACTION_SEND);
  power_preset_delivery_mark_sent(&st, 10000);
  /* Boundary: elapsed == 1499 ms still waits; negative elapsed still waits */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 3U, 9999, 1500U,
                                 2U),
      POWER_PRESET_ACTION_NONE);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 3U, 11499, 1500U,
                                 2U),
      POWER_PRESET_ACTION_NONE);
  /* Exact boundary: elapsed == 1500 ms triggers retry 2 */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 3U, 11500, 1500U,
                                 2U),
      POWER_PRESET_ACTION_SEND);
  power_preset_delivery_mark_sent(&st, 11500);
  TEST_ASSERT_EQ_INT(st.attempts, 2U);
  /* After attempt 2 times out, max_attempts (2) is exhausted -> GIVE_UP */
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 3U, 13000, 1500U,
                                 2U),
      POWER_PRESET_ACTION_GIVE_UP);
  TEST_ASSERT_EQ_INT(st.target_preset, 0U);

  /* Blind test active drops pending preset even while awaiting confirmation */
  power_preset_delivery_arm(&st, 3U);
  power_preset_delivery_mark_sent(&st, 14000);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, true, 1U, 14100, 1500U,
                                 4U),
      POWER_PRESET_ACTION_DROP_BLIND);
  TEST_ASSERT_EQ_INT(st.target_preset, 0U);

  /* Amp off / shutdown resets delivery state cleanly */
  power_preset_delivery_arm(&st, 3U);
  power_preset_delivery_mark_sent(&st, 15000);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, false, true, true, false, 1U, 15100,
                                 1500U, 4U),
      POWER_PRESET_ACTION_NONE);
  TEST_ASSERT_EQ_INT(st.target_preset, 0U);
  TEST_ASSERT(!st.dispatched);

  /* Mid-flight re-arming with a new trigger resets dispatched & attempts */
  power_preset_delivery_arm(&st, 3U);
  power_preset_delivery_mark_sent(&st, 16000);
  TEST_ASSERT_EQ_INT(st.attempts, 1U);
  power_preset_delivery_arm(&st, 2U);
  TEST_ASSERT_EQ_INT(st.target_preset, 2U);
  TEST_ASSERT(!st.dispatched);
  TEST_ASSERT_EQ_INT(st.attempts, 0U);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 1U, 16100, 1500U,
                                 4U),
      POWER_PRESET_ACTION_SEND);

  /* USB drop after exhausting max_attempts gives up on reconnect if unconfirmed */
  power_preset_delivery_arm(&st, 3U);
  power_preset_delivery_mark_sent(&st, 17000);
  power_preset_delivery_mark_sent(&st, 18500);
  TEST_ASSERT_EQ_INT(st.attempts, 2U);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, false, false, false, 0U, 18600,
                                 1500U, 2U),
      POWER_PRESET_ACTION_NONE);
  TEST_ASSERT(!st.dispatched);
  TEST_ASSERT_EQ_INT(st.attempts, 2U);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 1U, 21000, 1500U,
                                 2U),
      POWER_PRESET_ACTION_GIVE_UP);
  TEST_ASSERT_EQ_INT(st.target_preset, 0U);

  /* USB drop after an attempt that actually took effect still confirms post-reconnect */
  power_preset_delivery_arm(&st, 3U);
  power_preset_delivery_mark_sent(&st, 22000);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, false, false, false, 0U, 22100,
                                 1500U, 2U),
      POWER_PRESET_ACTION_NONE);
  TEST_ASSERT(!st.dispatched);
  TEST_ASSERT_EQ_INT(st.attempts, 1U);
  TEST_ASSERT_EQ_INT(
      power_preset_delivery_step(&st, true, true, true, false, 3U, 24000, 1500U,
                                 2U),
      POWER_PRESET_ACTION_CONFIRMED);
  TEST_ASSERT_EQ_INT(st.target_preset, 0U);
}

int main(void) {
  RUN_TEST(test_trigger_priority_truth_table);
  RUN_TEST(test_debounce_glitch_rejection_and_1_to_3_fallback);
  RUN_TEST(test_rtc_cooldown_guard_integrity_and_en_reset_survival);
  RUN_TEST(test_vbus_fault_blanking_debounce_and_relay_gating);
  RUN_TEST(test_vbus_fault_latched_shutoff_and_vbus_enable_gate);
  RUN_TEST(test_standby_wakeup_expected_levels_and_race_abort);
  RUN_TEST(test_stored_power_mode_mapping);
  RUN_TEST(test_wifi_ps_policy_table);
  RUN_TEST(test_crash_lockout_boot_table);
  RUN_TEST(test_trigger_mask_from_levels_and_debounce);
  RUN_TEST(test_boot_btn_sm_step_lifecycle_and_edges);
  RUN_TEST(test_vbus_fault_rearm_blanking_edge_cases);
  RUN_TEST(test_crash_guard_validation_and_manual_clear_sequence);
  RUN_TEST(test_debounce_step_edge_cases);
  RUN_TEST(test_standby_levels_and_rtc_guard_edge_cases);
  RUN_TEST(test_usb_standby_shutdown_sequence);
  RUN_TEST(test_usb_standby_wait_ready_sequence);
  RUN_TEST(test_wake_preset_settle_gate);
  RUN_TEST(test_preset_delivery_confirmation_and_recovery);
  TEST_MAIN_END("test_power_logic");
}
