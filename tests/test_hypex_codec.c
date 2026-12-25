#include <string.h>

#include "hypex_codec.h"
#include "test_harness.h"

static void test_device_info_fa253_fa251_and_legacy_fw(void) {
  /* Hardware-verified FA253 (3-way) IN 0x06 report:
   * product=0x12 (18), fw 5.6 build 50 (0x32), 3 ch, 2 analog, digital=1,
   * fir_capable=1, bundle 5.83 (05 00 53 00) */
  uint8_t fa253_info[64] = {0};
  fa253_info[0] = HYPEX_REPORT_ID_DEVICE_INFO;
  fa253_info[1] = 0x12U;
  fa253_info[2] = 5U;
  fa253_info[3] = 6U;
  fa253_info[4] = 0x32U;
  fa253_info[5] = 3U;
  fa253_info[13] = 2U;
  fa253_info[14] = 0x81U;
  fa253_info[15] = 5U;
  fa253_info[16] = 0U;
  fa253_info[17] = 83U;
  fa253_info[18] = 0U;

  hypex_device_info_t info;
  TEST_ASSERT(hypex_parse_device_info(fa253_info, 64U, &info));
  TEST_ASSERT_EQ_INT(info.product_id, 0x12);
  TEST_ASSERT_EQ_INT(info.fw_major, 5);
  TEST_ASSERT_EQ_INT(info.fw_minor, 6);
  TEST_ASSERT_EQ_INT(info.fw_build, 0x32);
  TEST_ASSERT_EQ_INT(info.channels, 3);
  TEST_ASSERT(info.has_digital_inputs);
  TEST_ASSERT(info.fir_capable);
  TEST_ASSERT_EQ_INT(info.supported_sources_mask, HYPEX_SOURCE_MASK_MULTIWAY);
  TEST_ASSERT(info.has_bundle_version);
  TEST_ASSERT_EQ_INT(info.bundle_major, 5);
  TEST_ASSERT_EQ_INT(info.bundle_minor, 83);

  /* Hardware-verified FA251 (1-way sub) IN 0x06 report:
   * product=0x11 (17), fw 5.6 build 36 (0x24), 1 ch, 3 analog, digital=0,
   * fir_capable=1 */
  uint8_t fa251_info[64] = {0};
  fa251_info[0] = HYPEX_REPORT_ID_DEVICE_INFO;
  fa251_info[1] = 0x11U;
  fa251_info[2] = 5U;
  fa251_info[3] = 6U;
  fa251_info[4] = 0x24U;
  fa251_info[5] = 1U;
  fa251_info[13] = 3U;
  fa251_info[14] = 0x80U;

  TEST_ASSERT(hypex_parse_device_info(fa251_info, 64U, &info));
  TEST_ASSERT_EQ_INT(info.product_id, 0x11);
  TEST_ASSERT_EQ_INT(info.fw_major, 5);
  TEST_ASSERT_EQ_INT(info.fw_minor, 6);
  TEST_ASSERT_EQ_INT(info.channels, 1);
  TEST_ASSERT(!info.has_digital_inputs);
  TEST_ASSERT(info.fir_capable);
  TEST_ASSERT_EQ_INT(info.supported_sources_mask, HYPEX_SOURCE_MASK_1WAY);
  TEST_ASSERT(!info.has_bundle_version);

  /* Legacy firmware < 5.1 (e.g. v5.0 or v1.51) must report fir_capable=false
   * even if bit 7 of byte[14] were set */
  fa253_info[2] = 5U;
  fa253_info[3] = 0U;
  TEST_ASSERT(hypex_parse_device_info(fa253_info, 64U, &info));
  TEST_ASSERT(!info.fir_capable);

  fa253_info[2] = 1U;
  fa253_info[3] = 51U;
  TEST_ASSERT(hypex_parse_device_info(fa253_info, 64U, &info));
  TEST_ASSERT(!info.fir_capable);

  /* Pre-probe application-mode IN 0x06 (product_id == 0 before 0x9D006EC8
   * completes) must return false so usb_driver retries; bootloader (0x63) with
   * product_id == 0 must still parse cleanly. */
  fa253_info[1] = 0x00U;
  fa253_info[2] = 5U;
  TEST_ASSERT(!hypex_parse_device_info(fa253_info, 64U, &info));
  fa253_info[2] = 0x63U;
  TEST_ASSERT(hypex_parse_device_info(fa253_info, 64U, &info));
  fa253_info[1] = 0x12U;

  /* Truncated or wrong report ID must fail safely */
  TEST_ASSERT(!hypex_parse_device_info(fa253_info, 15U, &info));
  fa253_info[0] = 0x05U;
  TEST_ASSERT(!hypex_parse_device_info(fa253_info, 64U, &info));
}

static void test_device_identity_and_ext_product_code(void) {
  char dev_name[HYPEX_DEVICE_NAME_MAX_LEN];
  char fw_ver[HYPEX_FW_VERSION_MAX_LEN];
  char prod_code[HYPEX_PRODUCT_CODE_MAX_LEN];

  /* Real FA253 IN 0x06 + IN 0x66 (pkt[11]=0x06) -> DSP3-213 (FusionAmp), FA253, 5.83 */
  uint8_t fa253_info[64] = {0};
  fa253_info[0] = HYPEX_REPORT_ID_DEVICE_INFO;
  fa253_info[1] = 0x12U;
  fa253_info[2] = 5U;
  fa253_info[3] = 6U;
  fa253_info[4] = 0x32U;
  fa253_info[5] = 3U;
  fa253_info[13] = 2U;
  fa253_info[14] = 0x81U;
  fa253_info[15] = 5U;
  fa253_info[17] = 83U;

  hypex_device_info_t info;
  TEST_ASSERT(hypex_parse_device_info(fa253_info, sizeof(fa253_info), &info));
  hypex_format_device_identity(&info, dev_name, sizeof(dev_name), fw_ver,
                               sizeof(fw_ver));
  TEST_ASSERT_STR_EQ(dev_name, "DSP3-213 (FusionAmp)");
  TEST_ASSERT_STR_EQ(fw_ver, "5.83");

  uint8_t fa253_ext[64] = {0};
  fa253_ext[0] = HYPEX_REPORT_ID_EXT_DEVICE_INFO;
  fa253_ext[10] = 2U;
  fa253_ext[11] = 0x06U;
  fa253_ext[12] = 0x12U;
  TEST_ASSERT(hypex_parse_ext_device_info(fa253_ext, sizeof(fa253_ext),
                                          info.product_id, prod_code,
                                          sizeof(prod_code)));
  TEST_ASSERT_STR_EQ(prod_code, "FA253");

  /* Real FA251 IN 0x66 (pkt[11]=0x04) + fallback fw_major.fw_minor when no bundle */
  fa253_info[1] = 0x11U;
  fa253_info[15] = 0U;
  fa253_info[17] = 0U;
  TEST_ASSERT(hypex_parse_device_info(fa253_info, sizeof(fa253_info), &info));
  hypex_format_device_identity(&info, dev_name, sizeof(dev_name), fw_ver,
                               sizeof(fw_ver));
  TEST_ASSERT_STR_EQ(dev_name, "DSP3-213 (FusionAmp)");
  TEST_ASSERT_STR_EQ(fw_ver, "5.6");

  fa253_ext[11] = 0x04U;
  fa253_ext[12] = 0x11U;
  TEST_ASSERT(hypex_parse_ext_device_info(fa253_ext, sizeof(fa253_ext), 0U,
                                          prod_code, sizeof(prod_code)));
  TEST_ASSERT_STR_EQ(prod_code, "FA251");

  /* Verify full FA122..FA503 table and 0xFF/0x1F unprogrammed flash handling */
  const char *expected_fa[] = {"FA122", "FA123", "FA251", "FA252",
                               "FA253", "FA501", "FA502", "FA503"};
  for (uint8_t idx = 2U; idx <= 9U; idx++) {
    fa253_ext[11] = idx;
    TEST_ASSERT(hypex_parse_ext_device_info(fa253_ext, sizeof(fa253_ext), 0x12U,
                                            prod_code, sizeof(prod_code)));
    TEST_ASSERT_STR_EQ(prod_code, expected_fa[idx - 2U]);
  }
  fa253_ext[11] = 0xFFU;
  TEST_ASSERT(hypex_parse_ext_device_info(fa253_ext, sizeof(fa253_ext), 0x12U,
                                          prod_code, sizeof(prod_code)));
  TEST_ASSERT_STR_EQ(prod_code, "Unknown");

  /* Bootloader mode (fw_major == 0x63) */
  fa253_info[2] = 0x63U;
  fa253_info[4] = 0x32U;
  TEST_ASSERT(hypex_parse_device_info(fa253_info, sizeof(fa253_info), &info));
  hypex_format_device_identity(&info, dev_name, sizeof(dev_name), fw_ver,
                               sizeof(fw_ver));
  TEST_ASSERT_STR_EQ(dev_name, "Bootloader");
  TEST_ASSERT_STR_EQ(fw_ver, "FABoot v3.2");

  /* Truncated IN 0x66 rejected */
  TEST_ASSERT(!hypex_parse_ext_device_info(fa253_ext, 12U, 0x12U, prod_code,
                                           sizeof(prod_code)));
}

static void test_settings_packet_sanitization_and_preservation(void) {
  uint8_t raw_in05[64];
  for (size_t i = 0; i < 64U; i++) {
    raw_in05[i] = (uint8_t)(0xA0U + (uint8_t)i);
  }
  /* Display/dim bytes on FA251 (0xF6 0x01) + bit 2 noise (0x05 -> 0x01) */
  raw_in05[2] = PRESET_2;
  raw_in05[3] = 0x0CU; /* -500 centi-dB = 0xFE0C */
  raw_in05[4] = 0xFEU;
  raw_in05[6] = 0x25U;  /* Bit 5 noise (0x20) cleared -> 0x05 preserved */
  raw_in05[11] = 0xF2U; /* Upper nibble cleared -> 0x02 preserved */
  raw_in05[12] = 0x91U; /* 0x80 sub flag | 0x10 EQ on | SOURCE_XLR (1) */
  raw_in05[13] = 0x83U; /* 0x80 sub flag | EQ off | SOURCE_HIGH_LEVEL (3) */
  raw_in05[14] = 0x92U; /* 0x80 sub flag | 0x10 EQ on | SOURCE_RCA (2) */
  raw_in05[27] = 0xE3U; /* Upper nibble cleared -> 0x03 preserved */
  raw_in05[31] = 0xFAU; /* Upper bits cleared -> 0x02 preserved */
  raw_in05[35] = 0xF6U;
  raw_in05[36] = 0x05U; /* Bit 2 (~0x04) cleared -> 0x01 preserved */

  uint8_t out_pkt[64];
  hypex_build_settings_packet(raw_in05, out_pkt);

  TEST_ASSERT_EQ_INT(out_pkt[0], HYPEX_REPORT_ID_STATE);
  /* Scratch/read-only indices must be zeroed */
  const size_t zero_indices[] = {1U, 5U, 23U, 26U, 32U, 33U, 34U};
  for (size_t i = 0; i < sizeof(zero_indices) / sizeof(zero_indices[0]); i++) {
    TEST_ASSERT_EQ_INT(out_pkt[zero_indices[i]], 0x00);
  }
  /* DSP3-213 unused Ch4 bytes [37..43] and telemetry tail [44..63] zeroed */
  for (size_t i = HYPEX_DSP3_213_SETTINGS_END; i < HYPEX_PACKET_SIZE; i++) {
    TEST_ASSERT_EQ_INT(out_pkt[i], 0x00);
  }
  /* HFD-verified bitmasks and preserved fields */
  TEST_ASSERT_EQ_INT(out_pkt[6], 0x05);
  TEST_ASSERT_EQ_INT(out_pkt[11], 0x02);
  TEST_ASSERT_EQ_INT(out_pkt[27], 0x03);
  TEST_ASSERT_EQ_INT(out_pkt[31], 0x02);
  TEST_ASSERT_EQ_INT(out_pkt[35], 0xF6);
  TEST_ASSERT_EQ_INT(out_pkt[36], 0x01);
  TEST_ASSERT_EQ_INT(out_pkt[12], 0x91);
  TEST_ASSERT_EQ_INT(out_pkt[13], 0x83);
  TEST_ASSERT_EQ_INT(out_pkt[14], 0x92);

  /* Preset switch MUST preserve current volume (-500 centi-dB) */
  control_action_t cmd_preset = {.action = ACTION_SET_PRESET, .value = PRESET_3};
  hypex_apply_command_to_packet(out_pkt, cmd_preset, 3U);
  TEST_ASSERT_EQ_INT(out_pkt[2], PRESET_3);
  TEST_ASSERT_EQ_INT(hypex_decode_volume(out_pkt), -500);

  /* Source & EQ edits on FA251 MUST preserve upper 0x80 subwoofer flag */
  control_action_t cmd_src = {.action = ACTION_SET_SOURCE_P2,
                              .value = SOURCE_XLR};
  hypex_apply_command_to_packet(out_pkt, cmd_src, 1U);
  TEST_ASSERT_EQ_INT(out_pkt[13], 0x81);

  control_action_t cmd_eq = {.action = ACTION_SET_EQ_P2, .value = 1};
  hypex_apply_command_to_packet(out_pkt, cmd_eq, 1U);
  TEST_ASSERT_EQ_INT(out_pkt[13], 0x91);

  /* Mute toggle MUST preserve DSP3-213 lower bits [0..2] of byte[6] */
  control_action_t cmd_mute = {.action = ACTION_SET_MUTE, .value = 1};
  hypex_apply_command_to_packet(out_pkt, cmd_mute, 3U);
  TEST_ASSERT_EQ_INT(out_pkt[6], 0x85);
  cmd_mute.value = 0;
  hypex_apply_command_to_packet(out_pkt, cmd_mute, 3U);
  TEST_ASSERT_EQ_INT(out_pkt[6], 0x05);
}

static void test_fir_codec_and_toggle_commands(void) {
  uint8_t pkt[64] = {0};
  pkt[0] = HYPEX_REPORT_ID_STATE;
  pkt[2] = PRESET_1;
  /* P1: Input FIR loaded & enabled (0x88)
   * P2: Output FIR loaded on Ch1+Ch2+Ch3, enabled on Ch1+Ch3 (0x75)
   * P3: Input FIR not loaded (0x08 stray enable bit must report off!) */
  pkt[28] = 0x88U;
  pkt[29] = 0x75U;
  pkt[30] = 0x08U;
  pkt[31] = 0x02U; /* Bit 1 = Output FIR on P2; P1 & P3 = Input FIR */

  usb_amp_state_t st = {0};
  st.amp_channels = 3U;
  hypex_decode_state_report(pkt, &st);

  /* Preset 1: Input FIR loaded & active */
  TEST_ASSERT_EQ_INT(st.fir_mode[0], FIR_MODE_INPUT);
  TEST_ASSERT(st.is_fir_loaded[0]);
  TEST_ASSERT(st.is_fir_on[0]);
  TEST_ASSERT_EQ_INT(st.fir_loaded_mask[0], 0x01);
  TEST_ASSERT_EQ_INT(st.fir_enabled_mask[0], 0x01);

  /* Preset 2 (3-ch amp): Output FIR loaded 0x07 (3 ch), enabled 0x05 (2 ch) */
  TEST_ASSERT_EQ_INT(st.fir_mode[1], FIR_MODE_OUTPUT);
  TEST_ASSERT(st.is_fir_loaded[1]);
  TEST_ASSERT(st.is_fir_on[1]);
  TEST_ASSERT_EQ_INT(st.fir_loaded_mask[1], 0x07);
  TEST_ASSERT_EQ_INT(st.fir_enabled_mask[1], 0x05);

  /* Preset 2 on a 2-ch amp: Ch3 bits masked out -> loaded 0x03, enabled 0x01 */
  st.amp_channels = 2U;
  hypex_decode_state_report(pkt, &st);
  TEST_ASSERT_EQ_INT(st.fir_loaded_mask[1], 0x03);
  TEST_ASSERT_EQ_INT(st.fir_enabled_mask[1], 0x01);

  /* Preset 3: Unloaded Input FIR ignores stray enable bit */
  TEST_ASSERT_EQ_INT(st.fir_mode[2], FIR_MODE_INPUT);
  TEST_ASSERT(!st.is_fir_loaded[2]);
  TEST_ASSERT(!st.is_fir_on[2]);
  TEST_ASSERT_EQ_INT(st.fir_loaded_mask[2], 0x00);
  TEST_ASSERT_EQ_INT(st.fir_enabled_mask[2], 0x00);

  TEST_ASSERT(hypex_is_preset_fir_loaded(pkt, PRESET_1, 3U));
  TEST_ASSERT(hypex_is_preset_fir_loaded(pkt, PRESET_2, 3U));
  TEST_ASSERT(!hypex_is_preset_fir_loaded(pkt, PRESET_3, 3U));

  /* Toggle P1 Input FIR bypass -> 0x80, then re-enable -> 0x88 */
  control_action_t cmd = {.action = ACTION_SET_FIR_P1, .value = 0};
  hypex_apply_command_to_packet(pkt, cmd, 3U);
  TEST_ASSERT_EQ_INT(pkt[28], 0x80);
  cmd.value = 1;
  hypex_apply_command_to_packet(pkt, cmd, 3U);
  TEST_ASSERT_EQ_INT(pkt[28], 0x88);

  /* Toggle P2 Output FIR (loaded on Ch1+Ch2 = 0x31): enable -> 0x33, bypass -> 0x30 */
  pkt[29] = 0x31U;
  cmd.action = ACTION_SET_FIR_P2;
  cmd.value = 1;
  hypex_apply_command_to_packet(pkt, cmd, 3U);
  TEST_ASSERT_EQ_INT(pkt[29], 0x33);
  cmd.value = 0;
  hypex_apply_command_to_packet(pkt, cmd, 3U);
  TEST_ASSERT_EQ_INT(pkt[29], 0x30);

  /* Channel-limited Output FIR enablement (1-ch and 2-ch amps):
   * On a 2-ch amp with loaded bits 0x70 (Ch1+Ch2+Ch3), enabling FIR must only
   * enable Ch1+Ch2 (0x03 -> 0x73), not nonexistent Ch3 (0x77).
   * On a 1-ch amp with only Ch2/Ch3 loaded bits (0x60), enabling FIR must be a
   * safe no-op (0x60), matching hypex_is_preset_fir_loaded(). */
  pkt[29] = 0x70U;
  cmd.action = ACTION_SET_FIR_P2;
  cmd.value = 1;
  hypex_apply_command_to_packet(pkt, cmd, 2U);
  TEST_ASSERT_EQ_INT(pkt[29], 0x73);

  pkt[29] = 0x70U;
  hypex_apply_command_to_packet(pkt, cmd, 1U);
  TEST_ASSERT_EQ_INT(pkt[29], 0x71);

  pkt[29] = 0x60U;
  TEST_ASSERT(!hypex_is_preset_fir_loaded(pkt, PRESET_2, 1U));
  hypex_apply_command_to_packet(pkt, cmd, 1U);
  TEST_ASSERT_EQ_INT(pkt[29], 0x60);

  /* Unknown channel count (0) falls back to full 3-channel mask */
  pkt[29] = 0x70U;
  hypex_apply_command_to_packet(pkt, cmd, 0U);
  TEST_ASSERT_EQ_INT(pkt[29], 0x77);

  /* Attempting to enable unloaded P3 FIR (0x00) must be a safe no-op */
  pkt[30] = 0x00U;
  cmd.action = ACTION_SET_FIR_P3;
  cmd.value = 1;
  hypex_apply_command_to_packet(pkt, cmd, 3U);
  TEST_ASSERT_EQ_INT(pkt[30], 0x00);
}

static void test_filter_name_0xff_flash_termination_and_30char_cap(void) {
  char out[HYPEX_FILTER_NAME_MAX_LEN];

  /* Unprogrammed flash (0xFF bytes) terminates cleanly as empty string */
  uint8_t erased[64];
  memset(erased, 0xFF, sizeof(erased));
  erased[0] = HYPEX_REPORT_ID_FILTER_NAME;
  erased[1] = 0x00U;
  TEST_ASSERT(hypex_decode_filter_name(erased, sizeof(erased), out, sizeof(out)));
  TEST_ASSERT_STR_EQ(out, "");

  /* Valid name terminated by 0xFF flash padding */
  const char *name = "LRAI_FIRV2";
  memcpy(&erased[2], name, strlen(name));
  TEST_ASSERT(hypex_decode_filter_name(erased, sizeof(erased), out, sizeof(out)));
  TEST_ASSERT_STR_EQ(out, "LRAI_FIRV2");

  /* Overlong buffer without NUL caps at 30 chars (pkt[2..31]) like HFD.exe */
  uint8_t long_pkt[64];
  memset(long_pkt, 'X', sizeof(long_pkt));
  long_pkt[0] = HYPEX_REPORT_ID_FILTER_NAME;
  long_pkt[1] = 0x00U;
  TEST_ASSERT(
      hypex_decode_filter_name(long_pkt, sizeof(long_pkt), out, sizeof(out)));
  TEST_ASSERT_EQ_INT((int)strlen(out), (int)HYPEX_FILTER_NAME_MAX_CHARS);
}

static void test_volume_centi_db_bounds_and_signed_codec(void) {
  uint8_t pkt[64] = {0};
  const int16_t exact_cases[] = {-9600, -4550, -1, 0, 1, 600, 1800};
  for (size_t i = 0; i < sizeof(exact_cases) / sizeof(exact_cases[0]); i++) {
    hypex_encode_volume(pkt, exact_cases[i]);
    TEST_ASSERT_EQ_INT(hypex_decode_volume(pkt), exact_cases[i]);
  }

  /* Out-of-range inputs clamp safely to DSP3-213 [-9600..+1800] bounds */
  hypex_encode_volume(pkt, -9900);
  TEST_ASSERT_EQ_INT(hypex_decode_volume(pkt), HYPEX_VOLUME_MIN_CENTI_DB);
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

  /* Out-of-range preset byte in malformed IN 0x05 normalizes to PRESET_NONE */
  pkt[2] = 99U;
  hypex_decode_state_report(pkt, &st);
  TEST_ASSERT_EQ_INT(st.preset, PRESET_NONE);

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

  /* Boolean normalization for EQ and FIR commands */
  control_action_t eq_cmd = {.action = ACTION_SET_EQ_P3, .value = 42};
  TEST_ASSERT_EQ_INT(hypex_validate_command(&eq_cmd, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_OK);
  TEST_ASSERT_EQ_INT(eq_cmd.value, 1);

  control_action_t fir_cmd = {.action = ACTION_SET_FIR_P2, .value = -5};
  TEST_ASSERT_EQ_INT(hypex_validate_command(&fir_cmd, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_OK);
  TEST_ASSERT_EQ_INT(fir_cmd.value, 1);
  fir_cmd.value = 0;
  TEST_ASSERT_EQ_INT(hypex_validate_command(&fir_cmd, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_OK);
  TEST_ASSERT_EQ_INT(fir_cmd.value, 0);
}

static void test_blind_test_side_channel_diff_suppression(void) {
  uint8_t a[64] = {0};
  uint8_t b[64] = {0};
  a[2] = PRESET_1;
  b[2] = PRESET_2;
  a[12] = 0x01U;
  b[12] = 0x14U;
  a[28] = 0x88U;
  b[28] = 0x80U;
  a[31] = 0x00U;
  b[31] = 0x01U;
  a[50] = SOURCE_XLR;
  b[50] = SOURCE_SPDIF;

  /* Unmasked: preset/source/EQ/FIR differences trigger state broadcast */
  TEST_ASSERT(hypex_exported_fields_differ(a, b, false));
  /* Masked (Blind AB/ABX active): preset/source/EQ/FIR differences MUST NOT leak */
  TEST_ASSERT(!hypex_exported_fields_differ(a, b, true));

  /* FIR-only change triggers broadcast when unmasked, suppressed when masked */
  uint8_t c[64] = {0};
  memcpy(c, a, sizeof(c));
  c[28] = 0x80U;
  TEST_ASSERT(hypex_exported_fields_differ(a, c, false));
  TEST_ASSERT(!hypex_exported_fields_differ(a, c, true));

  /* Volume and mute changes MUST still broadcast even while masked */
  uint8_t muted[64] = {0};
  memcpy(muted, a, sizeof(muted));
  muted[6] = 0x80U;
  TEST_ASSERT(hypex_exported_fields_differ(a, muted, false));
  TEST_ASSERT(hypex_exported_fields_differ(a, muted, true));

  hypex_encode_volume(b, -300);
  TEST_ASSERT(hypex_exported_fields_differ(a, b, true));
}

static void test_command_edge_cases_and_dsp3_224_tables(void) {
  /* Out-of-range preset, volume, and unknown action validation */
  control_action_t bad = {.action = ACTION_SET_PRESET, .value = 0};
  TEST_ASSERT_EQ_INT(hypex_validate_command(&bad, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_ERR_PRESET);
  bad.value = 4;
  TEST_ASSERT_EQ_INT(hypex_validate_command(&bad, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_ERR_PRESET);

  bad.action = ACTION_SET_VOLUME;
  bad.value = -9601;
  TEST_ASSERT_EQ_INT(hypex_validate_command(&bad, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_ERR_VOLUME);
  bad.value = 1801;
  TEST_ASSERT_EQ_INT(hypex_validate_command(&bad, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_ERR_VOLUME);

  bad.action = (control_action_type_t)99;
  bad.value = 0;
  TEST_ASSERT_EQ_INT(hypex_validate_command(&bad, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_ERR_UNKNOWN_ACTION);

  /* ACTION_SET_SOURCE_Px preserves EQ bit (0x10) and supports SOURCE_EXT (7),
   * and ACTION_SET_VOLUME zeroes trailing bytes 44..63. */
  uint8_t pkt[64];
  memset(pkt, 0xAA, sizeof(pkt));
  pkt[0] = HYPEX_REPORT_ID_STATE;
  pkt[12] = 0x11U; /* EQ on + XLR */
  control_action_t src_cmd = {.action = ACTION_SET_SOURCE_P1,
                              .value = SOURCE_EXT};
  hypex_apply_command_to_packet(pkt, src_cmd, 3U);
  TEST_ASSERT_EQ_INT(pkt[12], 0x17U); /* EQ on preserved + EXT (7) */

  control_action_t vol_cmd = {.action = ACTION_SET_VOLUME, .value = -2550};
  hypex_apply_command_to_packet(pkt, vol_cmd, 3U);
  TEST_ASSERT_EQ_INT(hypex_decode_volume(pkt), -2550);
  for (size_t i = HYPEX_SETTINGS_PAYLOAD_LEN; i < 64U; i++) {
    TEST_ASSERT_EQ_INT(pkt[i], 0x00U);
  }

  /* DSP3-224 identity & extended product code table + out-of-range index */
  uint8_t info224[64] = {0};
  info224[0] = HYPEX_REPORT_ID_DEVICE_INFO;
  info224[1] = 0x20U; /* DSP3-224 (0x20..0x22) */
  info224[2] = 5U;
  info224[3] = 83U;
  info224[5] = 2U; /* analog_inputs == 0 -> falls back to channels == 2 */
  hypex_device_info_t parsed = {0};
  TEST_ASSERT(hypex_parse_device_info(info224, sizeof(info224), &parsed));
  TEST_ASSERT_EQ_INT(parsed.supported_sources_mask, HYPEX_SOURCE_MASK_MULTIWAY);

  char name[HYPEX_DEVICE_NAME_MAX_LEN];
  char fw[HYPEX_FW_VERSION_MAX_LEN];
  hypex_format_device_identity(&parsed, name, sizeof(name), fw, sizeof(fw));
  TEST_ASSERT_STR_EQ(name, "DSP3-224");
  TEST_ASSERT_STR_EQ(fw, "5.83");

  uint8_t ext224[64] = {0};
  ext224[0] = HYPEX_REPORT_ID_EXT_DEVICE_INFO;
  ext224[11] = 1U;
  char prod[HYPEX_PRODUCT_CODE_MAX_LEN];
  TEST_ASSERT(hypex_parse_ext_device_info(ext224, sizeof(ext224), 0x20U, prod,
                                          sizeof(prod)));
  TEST_ASSERT_STR_EQ(prod, "OEM_DSP3_224");
  ext224[11] = 15U; /* Out-of-table index falls back to "Unknown" */
  TEST_ASSERT(hypex_parse_ext_device_info(ext224, sizeof(ext224), 0x20U, prod,
                                          sizeof(prod)));
  TEST_ASSERT_STR_EQ(prod, "Unknown");

  /* Filter name minimum 3-byte packet, embedded 0x00, invalid UTF-8, tiny buf */
  const uint8_t min_flt[3] = {HYPEX_REPORT_ID_FILTER_NAME, 0x00U, 'Z'};
  char flt[HYPEX_FILTER_NAME_MAX_LEN];
  TEST_ASSERT(hypex_decode_filter_name(min_flt, sizeof(min_flt), flt, sizeof(flt)));
  TEST_ASSERT_STR_EQ(flt, "Z");

  uint8_t bad_utf8_flt[8] = {HYPEX_REPORT_ID_FILTER_NAME, 0x00U, 'A', 0xFFU,
                             'B', 0x00U, 'C', 0x00U};
  /* 0xFF terminates flash string -> "A" */
  TEST_ASSERT(hypex_decode_filter_name(bad_utf8_flt, sizeof(bad_utf8_flt), flt,
                                       sizeof(flt)));
  TEST_ASSERT_STR_EQ(flt, "A");
  bad_utf8_flt[3] = 0xC0U; /* Invalid UTF-8 byte before 0x00 -> "A?B" */
  TEST_ASSERT(hypex_decode_filter_name(bad_utf8_flt, sizeof(bad_utf8_flt), flt,
                                       sizeof(flt)));
  TEST_ASSERT_STR_EQ(flt, "A?B");

  char tiny_flt[3];
  TEST_ASSERT(hypex_decode_filter_name(bad_utf8_flt, sizeof(bad_utf8_flt),
                                       tiny_flt, sizeof(tiny_flt)));
  TEST_ASSERT_STR_EQ(tiny_flt, "A?");
}

static void test_volume_while_muted_sync_and_telemetry_decode(void) {
  /* Verify ACTION_SET_VOLUME explicitly clears bit 7 of pkt[6] while preserving
   * lower DSP3-213 flags (0x85 -> 0x05), preventing the 0x800004DA mute-mirror
   * desync and Slave FA253 mute desync on DSP3-213 v5.83. */
  uint8_t pkt[64] = {0};
  pkt[0] = HYPEX_REPORT_ID_STATE;
  pkt[6] = 0x85U;
  control_action_t vol_cmd = {.action = ACTION_SET_VOLUME, .value = -2400};
  hypex_apply_command_to_packet(pkt, vol_cmd, 3U);
  TEST_ASSERT_EQ_INT(hypex_decode_volume(pkt), -2400);
  TEST_ASSERT_EQ_INT(pkt[6], 0x05);

  /* Decode hardware-verified FA253/FA251 IN 0x05 preset offsets & telemetry:
   * - Preset offsets: P1=0, P2=+150 (+1.50 dB), P3=-300 (-3.00 dB = 0xFED4)
   * - Sample rate: 441 (44.1 kHz = 0x01B9)
   * - Temperatures: amp=58 C (0x3A), psu=59 C (0x3B)
   * - Fault/Clip flags: fault=0x00, clip=0x03 (audio clip + thermal -6 dB) */
  uint8_t in05[64] = {0};
  in05[0] = HYPEX_REPORT_ID_STATE;
  in05[2] = PRESET_3;
  in05[17] = 0x96U; /* +150 LE */
  in05[18] = 0x00U;
  in05[19] = 0xD4U; /* -300 LE (0xFED4) */
  in05[20] = 0xFEU;
  in05[44] = 0xB9U; /* 441 LE (0x01B9 = 44.1 kHz) */
  in05[45] = 0x01U;
  in05[55] = 58U;
  in05[56] = 59U;
  in05[57] = 0x00U;
  in05[58] = 0x03U;

  usb_amp_state_t st = {0};
  hypex_decode_state_report(in05, &st);
  TEST_ASSERT_EQ_INT(st.preset_offset_centi_db[0], 0);
  TEST_ASSERT_EQ_INT(st.preset_offset_centi_db[1], 150);
  TEST_ASSERT_EQ_INT(st.preset_offset_centi_db[2], -300);
  TEST_ASSERT_NEAR(st.preset_offset_db[1], 1.50, 1e-5);
  TEST_ASSERT_NEAR(st.preset_offset_db[2], -3.00, 1e-5);
  TEST_ASSERT_EQ_INT(st.sample_rate_dhz, 441);
  TEST_ASSERT_EQ_INT(st.amp_temp_c, 58);
  TEST_ASSERT_EQ_INT(st.psu_temp_c, 59);
  TEST_ASSERT(!st.fault_active);
  TEST_ASSERT(st.clip_active);
  TEST_ASSERT(st.thermal_dim_active);

  /* Bogus sample rate > 3840 (384.0 kHz) clamps safely to 0 */
  in05[44] = 0xFFU;
  in05[45] = 0x7FU;
  hypex_decode_state_report(in05, &st);
  TEST_ASSERT_EQ_INT(st.sample_rate_dhz, 0);

  /* Side-channel & VU-meter churn checks on hypex_exported_fields_differ(): */
  uint8_t base[64] = {0};
  uint8_t other[64] = {0};
  /* Live VU meter bytes (46..49) and dynamic status bytes (59..60) MUST NOT
   * trigger broadcasts in either mode. */
  other[46] = 18U;
  other[48] = 10U;
  other[59] = 0x62U;
  other[60] = 0x40U;
  TEST_ASSERT(!hypex_exported_fields_differ(base, other, false));
  TEST_ASSERT(!hypex_exported_fields_differ(base, other, true));

  /* Offset, sample rate, temp, and clip changes broadcast ONLY when unmasked */
  memcpy(other, base, sizeof(other));
  other[19] = 0xD4U;
  TEST_ASSERT(hypex_exported_fields_differ(base, other, false));
  TEST_ASSERT(!hypex_exported_fields_differ(base, other, true));

  memcpy(other, base, sizeof(other));
  other[44] = 0xE0U; /* 480 = 48.0 kHz */
  other[45] = 0x01U;
  TEST_ASSERT(hypex_exported_fields_differ(base, other, false));
  TEST_ASSERT(!hypex_exported_fields_differ(base, other, true));

  memcpy(other, base, sizeof(other));
  other[55] = 50U;
  TEST_ASSERT(hypex_exported_fields_differ(base, other, false));
  TEST_ASSERT(!hypex_exported_fields_differ(base, other, true));

  memcpy(other, base, sizeof(other));
  other[58] = 0x02U; /* Audio clip */
  TEST_ASSERT(hypex_exported_fields_differ(base, other, false));
  TEST_ASSERT(!hypex_exported_fields_differ(base, other, true));

  /* Hardware thermal/protection fault (Byte 57 & 0x1B) broadcasts ALWAYS */
  memcpy(other, base, sizeof(other));
  other[57] = HYPEX_FAULT_OT_SHUTDOWN_BIT;
  TEST_ASSERT(hypex_exported_fields_differ(base, other, false));
  TEST_ASSERT(hypex_exported_fields_differ(base, other, true));
}

static void test_null_and_boundary_arguments(void) {
  uint8_t pkt[HYPEX_PACKET_SIZE];
  memset(pkt, 0xFF, sizeof(pkt));
  usb_amp_state_t st = {0};
  hypex_device_info_t info = {0};
  char name[HYPEX_DEVICE_NAME_MAX_LEN] = "init";
  char fw[HYPEX_FW_VERSION_MAX_LEN] = "init";
  char prod[HYPEX_PRODUCT_CODE_MAX_LEN] = "init";
  char flt[HYPEX_FILTER_NAME_MAX_LEN] = "init";

  hypex_sanitize_shadow_settings(NULL);
  hypex_encode_volume(NULL, -1000);
  TEST_ASSERT_EQ_INT(hypex_decode_volume(NULL), 0);
  hypex_build_settings_packet(NULL, NULL);

  /* NULL shadow initializes a clean zeroed 0x05 report */
  hypex_build_settings_packet(NULL, pkt);
  TEST_ASSERT_EQ_INT(pkt[0], HYPEX_REPORT_ID_STATE);
  for (size_t i = 1U; i < HYPEX_PACKET_SIZE; i++) {
    TEST_ASSERT_EQ_INT(pkt[i], 0x00U);
  }

  TEST_ASSERT(!hypex_is_preset_fir_loaded(NULL, PRESET_1, 3U));
  TEST_ASSERT(!hypex_is_preset_fir_loaded(pkt, PRESET_NONE, 3U));
  TEST_ASSERT(!hypex_is_preset_fir_loaded(pkt, (preset_t)4, 3U));

  control_action_t cmd = {.action = ACTION_SET_PRESET, .value = PRESET_1};
  hypex_apply_command_to_packet(NULL, cmd, 3U);

  TEST_ASSERT(!hypex_exported_fields_differ(NULL, pkt, false));
  TEST_ASSERT(!hypex_exported_fields_differ(pkt, NULL, false));
  TEST_ASSERT(!hypex_exported_fields_differ(NULL, NULL, true));

  hypex_decode_state_report(NULL, &st);
  hypex_decode_state_report(pkt, NULL);

  TEST_ASSERT(!hypex_decode_filter_name(NULL, HYPEX_PACKET_SIZE, flt,
                                        sizeof(flt)));
  TEST_ASSERT_STR_EQ(flt, "");
  TEST_ASSERT(!hypex_decode_filter_name(pkt, HYPEX_PACKET_SIZE, NULL, 16U));
  TEST_ASSERT(!hypex_decode_filter_name(pkt, HYPEX_PACKET_SIZE, flt, 0U));

  TEST_ASSERT(!hypex_parse_device_info(NULL, HYPEX_PACKET_SIZE, &info));
  TEST_ASSERT(!hypex_parse_device_info(pkt, HYPEX_PACKET_SIZE, NULL));

  hypex_format_device_identity(NULL, name, sizeof(name), fw, sizeof(fw));
  TEST_ASSERT_STR_EQ(name, "");
  TEST_ASSERT_STR_EQ(fw, "");
  hypex_format_device_identity(&info, NULL, 0U, NULL, 0U);

  TEST_ASSERT(!hypex_parse_ext_device_info(NULL, HYPEX_PACKET_SIZE, 0x12U,
                                           prod, sizeof(prod)));
  TEST_ASSERT_STR_EQ(prod, "");
  TEST_ASSERT(!hypex_parse_ext_device_info(pkt, HYPEX_PACKET_SIZE, 0x12U, NULL,
                                           sizeof(prod)));
  TEST_ASSERT(
      !hypex_parse_ext_device_info(pkt, HYPEX_PACKET_SIZE, 0x12U, prod, 0U));

  TEST_ASSERT_EQ_INT(hypex_validate_command(NULL, HYPEX_SOURCE_MASK_ALL),
                     HYPEX_CMD_ERR_UNKNOWN_ACTION);

  /* supported_sources_mask == 0 falls back to HYPEX_SOURCE_MASK_ALL */
  control_action_t src_cmd = {.action = ACTION_SET_SOURCE_P2,
                              .value = SOURCE_EXT};
  TEST_ASSERT_EQ_INT(hypex_validate_command(&src_cmd, 0U), HYPEX_CMD_OK);
  src_cmd.value = -1;
  TEST_ASSERT_EQ_INT(hypex_validate_command(&src_cmd, 0U),
                     HYPEX_CMD_ERR_SOURCE);
  src_cmd.value = 8;
  TEST_ASSERT_EQ_INT(hypex_validate_command(&src_cmd, 0U),
                     HYPEX_CMD_ERR_SOURCE);
}

static void test_eeprom_safety_offsets_eq_and_noop_all_actions(void) {
  const control_action_t all_actions[] = {
      {.action = ACTION_SET_PRESET, .value = PRESET_2},
      {.action = ACTION_SET_VOLUME, .value = -1850},
      {.action = ACTION_SET_SOURCE_P1, .value = SOURCE_XLR},
      {.action = ACTION_SET_SOURCE_P2, .value = SOURCE_RCA},
      {.action = ACTION_SET_SOURCE_P3, .value = SOURCE_OPT},
      {.action = ACTION_SET_MUTE, .value = 1},
      {.action = ACTION_SET_EQ_P1, .value = 1},
      {.action = ACTION_SET_EQ_P2, .value = 0},
      {.action = ACTION_SET_EQ_P3, .value = 1},
      {.action = ACTION_SET_FIR_P1, .value = 1},
      {.action = ACTION_SET_FIR_P2, .value = 0},
      {.action = ACTION_SET_FIR_P3, .value = 1},
  };

  /* Distinctive preset gain offsets (P1=-150, P2=+225, P3=-600) */
  const uint8_t expected_offsets[6] = {0x6AU, 0xFFU, 0xE1U, 0x00U, 0xA8U,
                                       0xFDU};

  for (size_t a = 0; a < sizeof(all_actions) / sizeof(all_actions[0]); a++) {
    uint8_t pkt[HYPEX_PACKET_SIZE];
    memset(pkt, 0xFF, sizeof(pkt));
    pkt[0] = HYPEX_REPORT_ID_STATE;
    pkt[2] = PRESET_1;
    pkt[12] = 0x91U;
    pkt[13] = 0xB2U;
    pkt[14] = 0xD4U;
    memcpy(&pkt[HYPEX_STATE_PRESET_OFFSET_P1], expected_offsets,
           sizeof(expected_offsets));
    pkt[28] = 0x80U;
    pkt[29] = 0x88U;
    pkt[30] = 0x80U;
    pkt[31] = 0x00U;

    hypex_apply_command_to_packet(pkt, all_actions[a], 3U);

    /* Critical EEPROM safety invariants across EVERY control_action_type_t */
    TEST_ASSERT_EQ_INT(pkt[0], HYPEX_REPORT_ID_STATE);
    TEST_ASSERT_EQ_INT(pkt[1], 0x00U);
    TEST_ASSERT_EQ_INT(pkt[5], 0x00U);
    TEST_ASSERT_EQ_INT(pkt[23], 0x00U);
    TEST_ASSERT_EQ_INT(pkt[26], 0x00U);
    TEST_ASSERT_EQ_INT(pkt[32], 0x00U);
    TEST_ASSERT_EQ_INT(pkt[33], 0x00U);
    TEST_ASSERT_EQ_INT(pkt[34], 0x00U);
    for (size_t i = HYPEX_DSP3_213_SETTINGS_END; i < HYPEX_PACKET_SIZE; i++) {
      TEST_ASSERT_EQ_INT(pkt[i], 0x00U);
    }

    /* Preset gain offsets pkt[15..20] must always be preserved untouched */
    TEST_ASSERT(memcmp(&pkt[HYPEX_STATE_PRESET_OFFSET_P1], expected_offsets,
                       sizeof(expected_offsets)) == 0);
  }

  /* EQ 1 -> 0 toggle must preserve upper flags (0xE0) and source nibble */
  uint8_t eq_pkt[HYPEX_PACKET_SIZE] = {0};
  eq_pkt[0] = HYPEX_REPORT_ID_STATE;
  eq_pkt[12] = 0x91U; /* 0x80 sub flag | 0x10 EQ on | SOURCE_XLR */
  eq_pkt[13] = 0xF3U; /* 0xE0 upper flags | 0x10 EQ on | SOURCE_HIGH_LEVEL */
  eq_pkt[14] = 0xB6U; /* 0xA0 upper flags | 0x10 EQ on | SOURCE_OPT */
  hypex_apply_command_to_packet(
      eq_pkt, (control_action_t){.action = ACTION_SET_EQ_P1, .value = 0}, 3U);
  hypex_apply_command_to_packet(
      eq_pkt, (control_action_t){.action = ACTION_SET_EQ_P2, .value = 0}, 3U);
  hypex_apply_command_to_packet(
      eq_pkt, (control_action_t){.action = ACTION_SET_EQ_P3, .value = 0}, 3U);
  TEST_ASSERT_EQ_INT(eq_pkt[12], 0x81U);
  TEST_ASSERT_EQ_INT(eq_pkt[13], 0xE3U);
  TEST_ASSERT_EQ_INT(eq_pkt[14], 0xA6U);

  /* Out-of-range preset and source values in hypex_apply_command_to_packet()
   * must be safe no-ops without corrupting bytes [2] or [12..14]. */
  uint8_t noop_pkt[HYPEX_PACKET_SIZE] = {0};
  noop_pkt[0] = HYPEX_REPORT_ID_STATE;
  noop_pkt[2] = PRESET_2;
  noop_pkt[12] = 0x91U;
  noop_pkt[13] = 0x82U;
  noop_pkt[14] = 0x94U;

  hypex_apply_command_to_packet(
      noop_pkt, (control_action_t){.action = ACTION_SET_PRESET, .value = 0},
      3U);
  TEST_ASSERT_EQ_INT(noop_pkt[2], PRESET_2);
  hypex_apply_command_to_packet(
      noop_pkt, (control_action_t){.action = ACTION_SET_PRESET, .value = 4},
      3U);
  TEST_ASSERT_EQ_INT(noop_pkt[2], PRESET_2);
  hypex_apply_command_to_packet(
      noop_pkt, (control_action_t){.action = ACTION_SET_PRESET, .value = -1},
      3U);
  TEST_ASSERT_EQ_INT(noop_pkt[2], PRESET_2);

  const int16_t bad_sources[] = {-1, 8, 15, 255};
  for (size_t i = 0; i < sizeof(bad_sources) / sizeof(bad_sources[0]); i++) {
    hypex_apply_command_to_packet(
        noop_pkt,
        (control_action_t){.action = ACTION_SET_SOURCE_P1,
                           .value = bad_sources[i]},
        3U);
    hypex_apply_command_to_packet(
        noop_pkt,
        (control_action_t){.action = ACTION_SET_SOURCE_P2,
                           .value = bad_sources[i]},
        3U);
    hypex_apply_command_to_packet(
        noop_pkt,
        (control_action_t){.action = ACTION_SET_SOURCE_P3,
                           .value = bad_sources[i]},
        3U);
  }
  TEST_ASSERT_EQ_INT(noop_pkt[12], 0x91U);
  TEST_ASSERT_EQ_INT(noop_pkt[13], 0x82U);
  TEST_ASSERT_EQ_INT(noop_pkt[14], 0x94U);
}

static void test_telemetry_edge_cases_and_reserved_masks(void) {
  uint8_t in05[HYPEX_PACKET_SIZE] = {0};
  in05[0] = HYPEX_REPORT_ID_STATE;
  in05[2] = PRESET_1;

  /* Negative signed int8_t NTC temperatures (e.g. cold garage / open NTC) */
  in05[HYPEX_STATE_AMP_TEMP_OFFSET] = (uint8_t)(int8_t)(-5);
  in05[HYPEX_STATE_PSU_TEMP_OFFSET] = (uint8_t)(int8_t)(-20);

  /* sample_rate_dhz exact upper bound: 3840 (384.0 kHz) allowed */
  in05[HYPEX_STATE_SAMPLE_RATE_OFFSET] = (uint8_t)(3840U & 0xFFU);
  in05[HYPEX_STATE_SAMPLE_RATE_OFFSET + 1U] = (uint8_t)((3840U >> 8) & 0xFFU);

  /* Byte 57/58 reserved bits only -> masked to 0 */
  in05[HYPEX_STATE_FAULT_FLAGS_OFFSET] = (uint8_t)(~HYPEX_FAULT_ANY_MASK);
  in05[HYPEX_STATE_CLIP_FLAGS_OFFSET] = (uint8_t)(~HYPEX_CLIP_ANY_MASK);

  usb_amp_state_t st = {0};
  hypex_decode_state_report(in05, &st);
  TEST_ASSERT_EQ_INT(st.amp_temp_c, -5);
  TEST_ASSERT_EQ_INT(st.psu_temp_c, -20);
  TEST_ASSERT_EQ_INT(st.sample_rate_dhz, 3840);
  TEST_ASSERT_EQ_INT(st.fault_flags, 0x00U);
  TEST_ASSERT(!st.fault_active);
  TEST_ASSERT_EQ_INT(st.clip_flags, 0x00U);
  TEST_ASSERT(!st.clip_active);
  TEST_ASSERT(!st.thermal_dim_active);

  /* Reserved-only differences in Bytes 57/58 must NOT trigger diff */
  uint8_t clean[HYPEX_PACKET_SIZE];
  memcpy(clean, in05, sizeof(clean));
  clean[HYPEX_STATE_FAULT_FLAGS_OFFSET] = 0x00U;
  clean[HYPEX_STATE_CLIP_FLAGS_OFFSET] = 0x00U;
  TEST_ASSERT(!hypex_exported_fields_differ(clean, in05, false));
  TEST_ASSERT(!hypex_exported_fields_differ(clean, in05, true));

  /* sample_rate_dhz 3841 clamps to 0; int8_t min/max temps decode cleanly */
  in05[HYPEX_STATE_SAMPLE_RATE_OFFSET] = (uint8_t)(3841U & 0xFFU);
  in05[HYPEX_STATE_SAMPLE_RATE_OFFSET + 1U] = (uint8_t)((3841U >> 8) & 0xFFU);
  in05[HYPEX_STATE_AMP_TEMP_OFFSET] = 0x80U; /* -128 */
  in05[HYPEX_STATE_PSU_TEMP_OFFSET] = 0x7FU; /* +127 */
  in05[HYPEX_STATE_FAULT_FLAGS_OFFSET] = 0xFFU;
  in05[HYPEX_STATE_CLIP_FLAGS_OFFSET] = 0xF1U; /* Reserved + thermal dim only */
  hypex_decode_state_report(in05, &st);
  TEST_ASSERT_EQ_INT(st.sample_rate_dhz, 0);
  TEST_ASSERT_EQ_INT(st.amp_temp_c, -128);
  TEST_ASSERT_EQ_INT(st.psu_temp_c, 127);
  TEST_ASSERT_EQ_INT(st.fault_flags, HYPEX_FAULT_ANY_MASK);
  TEST_ASSERT(st.fault_active);
  TEST_ASSERT_EQ_INT(st.clip_flags, HYPEX_CLIP_THERMAL_DIM_BIT);
  TEST_ASSERT(!st.clip_active);
  TEST_ASSERT(st.thermal_dim_active);
}

static void test_report_lengths_channels_boot_fw_and_utf8_truncation(void) {
  uint8_t info_pkt[HYPEX_PACKET_SIZE + 1U];
  memset(info_pkt, 0, sizeof(info_pkt));
  info_pkt[0] = HYPEX_REPORT_ID_DEVICE_INFO;
  info_pkt[1] = 0x12U;
  info_pkt[2] = 5U;
  info_pkt[3] = 6U;
  info_pkt[5] = 8U;
  info_pkt[13] = 2U;
  info_pkt[14] = 0x81U;
  info_pkt[15] = 5U;
  info_pkt[17] = 83U;

  hypex_device_info_t info;
  /* actual_bytes boundaries for IN 0x06: 0, 1, 2, 15 reject; 16..18 no bundle;
   * 19..64 with bundle; 65 rejects */
  TEST_ASSERT(!hypex_parse_device_info(info_pkt, 0U, &info));
  TEST_ASSERT(!hypex_parse_device_info(info_pkt, 1U, &info));
  TEST_ASSERT(!hypex_parse_device_info(info_pkt, 2U, &info));
  TEST_ASSERT(!hypex_parse_device_info(info_pkt, 15U, &info));
  TEST_ASSERT(!hypex_parse_device_info(info_pkt, 65U, &info));

  for (size_t n = 16U; n <= 18U; n++) {
    TEST_ASSERT(hypex_parse_device_info(info_pkt, n, &info));
    TEST_ASSERT(!info.has_bundle_version);
    TEST_ASSERT_EQ_INT(info.channels, 8);
  }
  TEST_ASSERT(hypex_parse_device_info(info_pkt, 19U, &info));
  TEST_ASSERT(info.has_bundle_version);
  TEST_ASSERT_EQ_INT(info.bundle_major, 5);
  TEST_ASSERT_EQ_INT(info.bundle_minor, 83);

  /* channels > 8 clamps to 0 */
  info_pkt[5] = 9U;
  TEST_ASSERT(hypex_parse_device_info(info_pkt, 64U, &info));
  TEST_ASSERT_EQ_INT(info.channels, 0);
  info_pkt[5] = 255U;
  TEST_ASSERT(hypex_parse_device_info(info_pkt, 64U, &info));
  TEST_ASSERT_EQ_INT(info.channels, 0);

  /* Full "DSP3-Boot v15.15" bootloader formatting without truncation */
  uint8_t boot_pkt[HYPEX_PACKET_SIZE] = {0};
  boot_pkt[0] = HYPEX_REPORT_ID_DEVICE_INFO;
  boot_pkt[1] = 0x20U; /* Non-DSP3-213 -> "DSP3-Boot v%u.%u" */
  boot_pkt[2] = 0x63U; /* Bootloader mode */
  boot_pkt[4] = 0xFFU; /* bl_maj=15, bl_min=15 */
  TEST_ASSERT(hypex_parse_device_info(boot_pkt, sizeof(boot_pkt), &info));
  char name[HYPEX_DEVICE_NAME_MAX_LEN];
  char fw[HYPEX_FW_VERSION_MAX_LEN];
  hypex_format_device_identity(&info, name, sizeof(name), fw, sizeof(fw));
  TEST_ASSERT_STR_EQ(name, "Bootloader");
  TEST_ASSERT_STR_EQ(fw, "DSP3-Boot v15.15");

  /* actual_bytes boundaries for IN 0x66: 0, 1, 2, 12, 65 reject */
  uint8_t ext_pkt[HYPEX_PACKET_SIZE + 1U];
  memset(ext_pkt, 0, sizeof(ext_pkt));
  ext_pkt[0] = HYPEX_REPORT_ID_EXT_DEVICE_INFO;
  ext_pkt[11] = 0x06U;
  ext_pkt[12] = 0x12U;
  char prod[HYPEX_PRODUCT_CODE_MAX_LEN];
  TEST_ASSERT(!hypex_parse_ext_device_info(ext_pkt, 0U, 0x12U, prod,
                                           sizeof(prod)));
  TEST_ASSERT(!hypex_parse_ext_device_info(ext_pkt, 1U, 0x12U, prod,
                                           sizeof(prod)));
  TEST_ASSERT(!hypex_parse_ext_device_info(ext_pkt, 2U, 0x12U, prod,
                                           sizeof(prod)));
  TEST_ASSERT(!hypex_parse_ext_device_info(ext_pkt, 12U, 0x12U, prod,
                                           sizeof(prod)));
  TEST_ASSERT(!hypex_parse_ext_device_info(ext_pkt, 65U, 0x12U, prod,
                                           sizeof(prod)));
  TEST_ASSERT(hypex_parse_ext_device_info(ext_pkt, 13U, 0x12U, prod,
                                          sizeof(prod)));
  TEST_ASSERT_STR_EQ(prod, "FA253");

  /* actual_bytes boundaries for IN 0x03 filter name: 0, 1, 2, 65 reject */
  uint8_t flt_pkt[HYPEX_PACKET_SIZE + 1U];
  memset(flt_pkt, 0, sizeof(flt_pkt));
  flt_pkt[0] = HYPEX_REPORT_ID_FILTER_NAME;
  flt_pkt[2] = 'A';
  char flt_out[HYPEX_FILTER_NAME_MAX_LEN];
  TEST_ASSERT(!hypex_decode_filter_name(flt_pkt, 0U, flt_out, sizeof(flt_out)));
  TEST_ASSERT(!hypex_decode_filter_name(flt_pkt, 1U, flt_out, sizeof(flt_out)));
  TEST_ASSERT(!hypex_decode_filter_name(flt_pkt, 2U, flt_out, sizeof(flt_out)));
  TEST_ASSERT(
      !hypex_decode_filter_name(flt_pkt, 65U, flt_out, sizeof(flt_out)));

  /* Multi-byte UTF-8 filter-name truncation:
   * 1) 2-byte UTF-8 'é' (C3 A9) split across the 30-byte packet cap (index 29
   *    at pkt[31], continuation at pkt[32]) replaces lone lead with '?'. */
  uint8_t split_utf8[HYPEX_PACKET_SIZE];
  memset(split_utf8, 0, sizeof(split_utf8));
  split_utf8[0] = HYPEX_REPORT_ID_FILTER_NAME;
  memset(&split_utf8[2], 'A', 29U);
  split_utf8[31] = 0xC3U; /* 30th payload byte (inside cap) */
  split_utf8[32] = 0xA9U; /* 31st payload byte (outside 30-byte cap) */
  TEST_ASSERT(hypex_decode_filter_name(split_utf8, sizeof(split_utf8), flt_out,
                                       sizeof(flt_out)));
  TEST_ASSERT_EQ_INT((int)strlen(flt_out), 30);
  TEST_ASSERT_EQ_INT(flt_out[28], 'A');
  TEST_ASSERT_EQ_INT(flt_out[29], '?');

  /* 2) Valid multi-byte UTF-8 ("A" + 2-byte "é" + 3-byte "€") truncated cleanly
   *    at codepoint boundaries when output buffer is small. */
  const uint8_t mb_pkt[10] = {HYPEX_REPORT_ID_FILTER_NAME, 0x00U, 'A', 0xC3U,
                              0xA9U, 0xE2U, 0x82U, 0xACU, 0x00U, 0x00U};
  char small_buf[7];
  TEST_ASSERT(hypex_decode_filter_name(mb_pkt, sizeof(mb_pkt), small_buf, 7U));
  TEST_ASSERT_STR_EQ(small_buf, "A\xC3\xA9\xE2\x82\xAC");
  /* out_size == 6 (cap 5): cannot fit 3-byte '€' after 3 bytes -> stops at "Aé" */
  TEST_ASSERT(hypex_decode_filter_name(mb_pkt, sizeof(mb_pkt), small_buf, 6U));
  TEST_ASSERT_STR_EQ(small_buf, "A\xC3\xA9");
  /* out_size == 3 (cap 2): cannot fit 2-byte 'é' after 'A' -> stops at "A" */
  TEST_ASSERT(hypex_decode_filter_name(mb_pkt, sizeof(mb_pkt), small_buf, 3U));
  TEST_ASSERT_STR_EQ(small_buf, "A");
}

static void test_dsp_standby_packet_builder(void) {
  uint8_t pkt[HYPEX_PACKET_SIZE];
  memset(pkt, 0xFF, sizeof(pkt));

  /* Standby packet: OUT 0x08 0x00, bytes [2..63] zeroed */
  TEST_ASSERT(hypex_build_standby_packet(pkt));
  TEST_ASSERT_EQ_INT(pkt[0], HYPEX_REPORT_ID_DSP_ACTION);
  TEST_ASSERT_EQ_INT(pkt[1], HYPEX_DSP_ACTION_STANDBY);
  for (size_t i = 2U; i < HYPEX_PACKET_SIZE; i++) {
    TEST_ASSERT_EQ_INT(pkt[i], 0x00);
  }

  /* NULL buffer rejected safely */
  TEST_ASSERT(!hypex_build_standby_packet(NULL));
}

static void test_fixed_source_mismatch_detection(void) {
  uint8_t pkt[HYPEX_PACKET_SIZE];
  memset(pkt, 0x00, sizeof(pkt));
  pkt[0] = HYPEX_REPORT_ID_STATE;
  pkt[2] = PRESET_3;
  pkt[12] = 0x10U | (uint8_t)SOURCE_RCA;   /* P1 = RCA */
  pkt[13] = 0x10U | (uint8_t)SOURCE_XLR;   /* P2 = XLR */
  pkt[14] = 0x10U | (uint8_t)SOURCE_SPDIF; /* P3 = SPDIF */

  /* Matching active source -> no mismatch */
  pkt[50] = (uint8_t)SOURCE_SPDIF;
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));

  /* P3 configured SPDIF but DSP active source stuck on RCA -> mismatch! */
  pkt[50] = (uint8_t)SOURCE_RCA;
  preset_t p = PRESET_NONE;
  input_source_t exp = SOURCE_SCAN;
  input_source_t act = SOURCE_SCAN;
  TEST_ASSERT(hypex_state_has_fixed_source_mismatch(pkt, &p, &exp, &act));
  TEST_ASSERT_EQ_INT(p, PRESET_3);
  TEST_ASSERT_EQ_INT(exp, SOURCE_SPDIF);
  TEST_ASSERT_EQ_INT(act, SOURCE_RCA);

  /* Symmetric case: P1 configured RCA, DSP active source stuck on SPDIF */
  pkt[2] = PRESET_1;
  pkt[50] = (uint8_t)SOURCE_SPDIF;
  TEST_ASSERT(hypex_state_has_fixed_source_mismatch(pkt, &p, &exp, &act));
  TEST_ASSERT_EQ_INT(p, PRESET_1);
  TEST_ASSERT_EQ_INT(exp, SOURCE_RCA);
  TEST_ASSERT_EQ_INT(act, SOURCE_SPDIF);

  /* Preset 2 with FA251-style upper-nibble flag (0x80) + SOURCE_HIGH_LEVEL */
  pkt[2] = PRESET_2;
  pkt[13] = 0x80U | (uint8_t)SOURCE_HIGH_LEVEL;
  pkt[50] = (uint8_t)SOURCE_RCA;
  TEST_ASSERT(hypex_state_has_fixed_source_mismatch(pkt, &p, &exp, &act));
  TEST_ASSERT_EQ_INT(p, PRESET_2);
  TEST_ASSERT_EQ_INT(exp, SOURCE_HIGH_LEVEL);
  TEST_ASSERT_EQ_INT(act, SOURCE_RCA);
  pkt[50] = (uint8_t)SOURCE_HIGH_LEVEL;
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));

  /* Active source == SOURCE_SCAN (0 / unlocked) must NOT trigger false alarm */
  pkt[2] = PRESET_1;
  pkt[50] = (uint8_t)SOURCE_SCAN;
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));

  /* Preset configured to SOURCE_SCAN (0) must NOT trigger mismatch */
  pkt[12] = 0x10U | (uint8_t)SOURCE_SCAN;
  pkt[50] = (uint8_t)SOURCE_RCA;
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));

  /* Invalid configured source low nibble (8, just above SOURCE_EXT) */
  pkt[12] = 0x18U;
  pkt[50] = (uint8_t)SOURCE_RCA;
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));

  /* NULL, wrong report ID, invalid preset, and out-of-range active source */
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(NULL, NULL, NULL, NULL));
  pkt[12] = 0x10U | (uint8_t)SOURCE_RCA;
  pkt[50] = (uint8_t)SOURCE_SPDIF;
  pkt[0] = HYPEX_REPORT_ID_DEVICE_INFO;
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));
  pkt[0] = HYPEX_REPORT_ID_STATE;
  pkt[2] = 0U;
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));
  pkt[2] = 4U;
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));
  pkt[2] = PRESET_1;
  pkt[50] = 8U; /* Exact upper boundary just above SOURCE_EXT (7) */
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));
  pkt[50] = 0xFFU;
  TEST_ASSERT(
      !hypex_state_has_fixed_source_mismatch(pkt, NULL, NULL, NULL));
}

int main(void) {
  RUN_TEST(test_device_info_fa253_fa251_and_legacy_fw);
  RUN_TEST(test_device_identity_and_ext_product_code);
  RUN_TEST(test_settings_packet_sanitization_and_preservation);
  RUN_TEST(test_fir_codec_and_toggle_commands);
  RUN_TEST(test_filter_name_0xff_flash_termination_and_30char_cap);
  RUN_TEST(test_volume_centi_db_bounds_and_signed_codec);
  RUN_TEST(test_state_decode_and_command_validation);
  RUN_TEST(test_blind_test_side_channel_diff_suppression);
  RUN_TEST(test_command_edge_cases_and_dsp3_224_tables);
  RUN_TEST(test_volume_while_muted_sync_and_telemetry_decode);
  RUN_TEST(test_null_and_boundary_arguments);
  RUN_TEST(test_eeprom_safety_offsets_eq_and_noop_all_actions);
  RUN_TEST(test_telemetry_edge_cases_and_reserved_masks);
  RUN_TEST(test_report_lengths_channels_boot_fw_and_utf8_truncation);
  RUN_TEST(test_dsp_standby_packet_builder);
  RUN_TEST(test_fixed_source_mismatch_detection);
  TEST_MAIN_END("test_hypex_codec");
}
