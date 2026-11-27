#include "hypex_codec.h"
#include "test_harness.h"

static void test_device_info_fa253_and_fa251(void) {
  /* Verified FA253 (3-way) IN 0x06 report: fw 5.18, 3 ch, 2 analog, digital=1 */
  uint8_t fa253_info[64] = {0};
  fa253_info[0] = HYPEX_REPORT_ID_DEVICE_INFO;
  fa253_info[1] = 18U;
  fa253_info[2] = 5U;
  fa253_info[5] = 3U;
  fa253_info[13] = 2U;
  fa253_info[14] = 0x81U;

  uint8_t fw_maj = 0, fw_min = 0, ch = 0, mask = 0;
  TEST_ASSERT(hypex_parse_device_info(fa253_info, 64U, &fw_maj, &fw_min, &ch,
                                      &mask));
  TEST_ASSERT_EQ_INT(fw_maj, 5);
  TEST_ASSERT_EQ_INT(fw_min, 18);
  TEST_ASSERT_EQ_INT(ch, 3);
  TEST_ASSERT_EQ_INT(mask, HYPEX_SOURCE_MASK_MULTIWAY); /* 0xF7 */

  /* Verified FA251 (1-way sub) IN 0x06 report: fw 5.17, 1 ch, 3 analog, digital=0 */
  uint8_t fa251_info[64] = {0};
  fa251_info[0] = HYPEX_REPORT_ID_DEVICE_INFO;
  fa251_info[1] = 17U;
  fa251_info[2] = 5U;
  fa251_info[5] = 1U;
  fa251_info[13] = 3U;
  fa251_info[14] = 0x80U;

  TEST_ASSERT(hypex_parse_device_info(fa251_info, 64U, &fw_maj, &fw_min, &ch,
                                      &mask));
  TEST_ASSERT_EQ_INT(fw_maj, 5);
  TEST_ASSERT_EQ_INT(fw_min, 17);
  TEST_ASSERT_EQ_INT(ch, 1);
  TEST_ASSERT_EQ_INT(mask, HYPEX_SOURCE_MASK_1WAY); /* 0x0F */

  /* Truncated or wrong report ID must fail safely */
  TEST_ASSERT(!hypex_parse_device_info(fa253_info, 15U, NULL, NULL, &ch, &mask));
  fa253_info[0] = 0x05U;
  TEST_ASSERT(!hypex_parse_device_info(fa253_info, 64U, NULL, NULL, &ch, &mask));
}

static void test_settings_packet_sanitization_and_preservation(void) {
  uint8_t raw_in05[64];
  for (size_t i = 0; i < 64U; i++) {
    raw_in05[i] = (uint8_t)(0xA0U + (uint8_t)i);
  }
  /* Display/dim bytes on FA251 (0xF6 0x01) and upper subwoofer flags (0x80) */
  raw_in05[2] = PRESET_2;
  raw_in05[3] = 0x0CU; /* -500 centi-dB = 0xFE0C */
  raw_in05[4] = 0xFEU;
  raw_in05[6] = 0x25U; /* Unmuted, lower system bits set */
  raw_in05[12] = 0x91U; /* 0x80 sub flag | 0x10 EQ on | SOURCE_XLR (1) */
  raw_in05[13] = 0x83U; /* 0x80 sub flag | EQ off | SOURCE_HIGH_LEVEL (3) */
  raw_in05[14] = 0x92U; /* 0x80 sub flag | 0x10 EQ on | SOURCE_RCA (2) */
  raw_in05[35] = 0xF6U;
  raw_in05[36] = 0x01U;

  uint8_t out_pkt[64];
  hypex_build_settings_packet(raw_in05, out_pkt);

  TEST_ASSERT_EQ_INT(out_pkt[0], HYPEX_REPORT_ID_STATE);
  /* Scratch/read-only indices must be zeroed */
  const size_t zero_indices[] = {1U, 5U, 23U, 26U, 32U, 33U, 34U};
  for (size_t i = 0; i < sizeof(zero_indices) / sizeof(zero_indices[0]); i++) {
    TEST_ASSERT_EQ_INT(out_pkt[zero_indices[i]], 0x00);
  }
  /* Telemetry tail [44..63] must be zeroed */
  for (size_t i = HYPEX_SETTINGS_PAYLOAD_LEN; i < HYPEX_PACKET_SIZE; i++) {
    TEST_ASSERT_EQ_INT(out_pkt[i], 0x00);
  }
  /* Display dim config and upper subwoofer flags must stay intact */
  TEST_ASSERT_EQ_INT(out_pkt[35], 0xF6);
  TEST_ASSERT_EQ_INT(out_pkt[36], 0x01);
  TEST_ASSERT_EQ_INT(out_pkt[12], 0x91);
  TEST_ASSERT_EQ_INT(out_pkt[13], 0x83);
  TEST_ASSERT_EQ_INT(out_pkt[14], 0x92);

  /* Preset switch MUST preserve current volume (-500 centi-dB) */
  control_action_t cmd_preset = {.action = ACTION_SET_PRESET, .value = PRESET_3};
  hypex_apply_command_to_packet(out_pkt, cmd_preset);
  TEST_ASSERT_EQ_INT(out_pkt[2], PRESET_3);
  TEST_ASSERT_EQ_INT(hypex_decode_volume(out_pkt), -500);

  /* Source & EQ edits on FA251 MUST preserve upper 0x80 subwoofer flag */
  control_action_t cmd_src = {.action = ACTION_SET_SOURCE_P2,
                              .value = SOURCE_XLR};
  hypex_apply_command_to_packet(out_pkt, cmd_src);
  TEST_ASSERT_EQ_INT(out_pkt[13], 0x81);

  control_action_t cmd_eq = {.action = ACTION_SET_EQ_P2, .value = 1};
  hypex_apply_command_to_packet(out_pkt, cmd_eq);
  TEST_ASSERT_EQ_INT(out_pkt[13], 0x91);

  /* Mute toggle MUST preserve lower bits [0..6] of byte[6] */
  control_action_t cmd_mute = {.action = ACTION_SET_MUTE, .value = 1};
  hypex_apply_command_to_packet(out_pkt, cmd_mute);
  TEST_ASSERT_EQ_INT(out_pkt[6], 0xA5);
  cmd_mute.value = 0;
  hypex_apply_command_to_packet(out_pkt, cmd_mute);
  TEST_ASSERT_EQ_INT(out_pkt[6], 0x25);
}

static void test_volume_centi_db_bounds_and_signed_codec(void) {
  uint8_t pkt[64] = {0};
  const int16_t exact_cases[] = {-9900, -4550, -1, 0, 1, 600, 1800};
  for (size_t i = 0; i < sizeof(exact_cases) / sizeof(exact_cases[0]); i++) {
    hypex_encode_volume(pkt, exact_cases[i]);
    TEST_ASSERT_EQ_INT(hypex_decode_volume(pkt), exact_cases[i]);
  }

  /* Out-of-range inputs clamp safely without signed int16 wraparound */
  hypex_encode_volume(pkt, -15000);
  TEST_ASSERT_EQ_INT(hypex_decode_volume(pkt), HYPEX_VOLUME_MIN_CENTI_DB);

  hypex_encode_volume(pkt, 12000);
  TEST_ASSERT_EQ_INT(hypex_decode_volume(pkt), HYPEX_VOLUME_MAX_CENTI_DB);
}

static void test_state_decode_and_command_validation(void) {
  uint8_t pkt[64] = {0};
  pkt[0] = HYPEX_REPORT_ID_STATE;
  pkt[2] = PRESET_1;
  hypex_encode_volume(pkt, -1250); /* -12.50 dB */
  pkt[6] = 0x80U;
  pkt[12] = 0x14U; /* EQ on + SPDIF */
  pkt[13] = 0x01U; /* EQ off + XLR */
  pkt[14] = 0x16U; /* EQ on + OPT */
  pkt[50] = SOURCE_OPT;

  usb_amp_state_t st = {0};
  hypex_decode_state_report(pkt, &st);
  TEST_ASSERT_EQ_INT(st.preset, PRESET_1);
  TEST_ASSERT_EQ_INT(st.volume_centi_db, -1250);
  TEST_ASSERT_NEAR(st.volume_db, -12.50, 1e-5);
  TEST_ASSERT(st.is_muted);
  TEST_ASSERT_EQ_INT(st.current_source, SOURCE_OPT);
  TEST_ASSERT_EQ_INT(st.preset_source[0], SOURCE_SPDIF);
  TEST_ASSERT_EQ_INT(st.preset_source[1], SOURCE_XLR);
  TEST_ASSERT_EQ_INT(st.preset_source[2], SOURCE_OPT);
  TEST_ASSERT(st.is_eq_on[0]);
  TEST_ASSERT(!st.is_eq_on[1]);
  TEST_ASSERT(st.is_eq_on[2]);

  /* Source validation differentiates FA251 (1-way) vs FA253 (multi-way) */
  control_action_t cmd = {.action = ACTION_SET_SOURCE_P1,
                          .value = SOURCE_HIGH_LEVEL};
  TEST_ASSERT_EQ_INT(hypex_validate_command(&cmd, HYPEX_SOURCE_MASK_1WAY),
                     HYPEX_CMD_OK);
  TEST_ASSERT_EQ_INT(hypex_validate_command(&cmd, HYPEX_SOURCE_MASK_MULTIWAY),
                     HYPEX_CMD_ERR_SOURCE);

  cmd.value = SOURCE_SPDIF;
  TEST_ASSERT_EQ_INT(hypex_validate_command(&cmd, HYPEX_SOURCE_MASK_MULTIWAY),
                     HYPEX_CMD_OK);
  TEST_ASSERT_EQ_INT(hypex_validate_command(&cmd, HYPEX_SOURCE_MASK_1WAY),
                     HYPEX_CMD_ERR_SOURCE);

  /* Boolean normalization */
  control_action_t eq_cmd = {.action = ACTION_SET_EQ_P3, .value = 42};
  TEST_ASSERT_EQ_INT(hypex_validate_command(&eq_cmd, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_OK);
  TEST_ASSERT_EQ_INT(eq_cmd.value, 1);
}

static void test_blind_test_side_channel_diff_suppression(void) {
  uint8_t a[64] = {0};
  uint8_t b[64] = {0};
  a[2] = PRESET_1;
  b[2] = PRESET_2;
  a[12] = 0x01U;
  b[12] = 0x14U;
  a[50] = SOURCE_XLR;
  b[50] = SOURCE_SPDIF;

  /* Unmasked: preset/source/EQ differences trigger state broadcast */
  TEST_ASSERT(hypex_exported_fields_differ(a, b, false));
  /* Masked (Blind AB/ABX active): preset/source/EQ differences MUST NOT leak */
  TEST_ASSERT(!hypex_exported_fields_differ(a, b, true));

  /* Volume and mute changes MUST still broadcast even while masked */
  hypex_encode_volume(b, -300);
  TEST_ASSERT(hypex_exported_fields_differ(a, b, true));
}

int main(void) {
  RUN_TEST(test_device_info_fa253_and_fa251);
  RUN_TEST(test_settings_packet_sanitization_and_preservation);
  RUN_TEST(test_volume_centi_db_bounds_and_signed_codec);
  RUN_TEST(test_state_decode_and_command_validation);
  RUN_TEST(test_blind_test_side_channel_diff_suppression);
  TEST_MAIN_END("test_hypex_codec");
}
