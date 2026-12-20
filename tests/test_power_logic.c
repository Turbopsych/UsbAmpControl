#include <string.h>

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
  TEST_ASSERT(power_vbus_should_enable(true, false, false, true));
  TEST_ASSERT(!power_vbus_should_enable(false, false, false, true));
  TEST_ASSERT(!power_vbus_should_enable(true, true, false, true));
  TEST_ASSERT(!power_vbus_should_enable(true, false, true, true));
  TEST_ASSERT(!power_vbus_should_enable(true, false, false, false));

  power_vbus_fault_state_t st;
  power_vbus_fault_init(&st);

  /* Relay turns ON at t=1000; blanking re-armed at t=1050 (after 50 ms stagger) */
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
    TEST_ASSERT(!power_vbus_should_enable(true, st.active, false, true));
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
  TEST_MAIN_END("test_power_logic");
}
