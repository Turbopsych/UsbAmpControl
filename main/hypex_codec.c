#include "hypex_codec.h"

#include <stdio.h>
#include <string.h>

#include "utf8_sanitize.h"

static bool is_dsp3_213_product(uint8_t product_id) {
  return (product_id >= 0x10U && product_id <= 0x1AU) || (product_id == 0x90U);
}

static bool is_dsp3_224_product(uint8_t product_id) {
  return (product_id >= 0x20U && product_id <= 0x22U);
}

static uint8_t fir_channel_limit_mask(uint8_t amp_channels) {
  if (amp_channels >= 1U && amp_channels <= 3U) {
    return (uint8_t)((1U << amp_channels) - 1U);
  }
  return HYPEX_FIR_OUT_EN_MASK;
}

void hypex_sanitize_shadow_settings(uint8_t *buf) {
  if (buf == NULL) {
    return;
  }
  buf[0] = HYPEX_REPORT_ID_STATE;
  buf[1] = 0x00U;   /* Non-zero aborts OUT 0x05 writes in DSP3-213 (0x9D008C52) */
  buf[5] = 0x00U;
  buf[6] &= 0x87U;  /* DSP3-213 OUT 0x05 only uses bits 0..2 and bit 7 (mute) */
  buf[11] &= 0x0FU; /* HFD system option flags low nibble */
  buf[23] = 0x00U;  /* 4-bit EEPROM-commit mask (bits 0..3 -> bytes 24..27, 35..36); keep 0 */
  buf[26] = 0x00U;
  buf[27] &= 0x0FU; /* Digital channel select low nibble */
  buf[31] &= 0x07U; /* Per-preset FIR mode bits 0..2 */
  buf[32] = 0x00U;
  buf[33] = 0x00U;
  buf[34] = 0x00U;
  buf[36] &= 0xFBU; /* HFD explicitly clears bit 2 (~0x04) on OUT 0x05 */
  memset(&buf[HYPEX_DSP3_213_SETTINGS_END], 0x00,
         HYPEX_SETTINGS_PAYLOAD_LEN - HYPEX_DSP3_213_SETTINGS_END);
}

void hypex_encode_volume(uint8_t *pkt, int16_t volume_centi_db) {
  if (pkt == NULL) {
    return;
  }
  if (volume_centi_db < HYPEX_VOLUME_MIN_CENTI_DB) {
    volume_centi_db = HYPEX_VOLUME_MIN_CENTI_DB;
  } else if (volume_centi_db > HYPEX_VOLUME_MAX_CENTI_DB) {
    volume_centi_db = HYPEX_VOLUME_MAX_CENTI_DB;
  }
  uint16_t raw = (uint16_t)volume_centi_db;
  pkt[3] = (uint8_t)(raw & 0xFFU);
  pkt[4] = (uint8_t)((raw >> 8) & 0xFFU);
}

int16_t hypex_decode_volume(const uint8_t *pkt) {
  if (pkt == NULL) {
    return 0;
  }
  return (int16_t)(((uint16_t)pkt[4] << 8) | (uint16_t)pkt[3]);
}

void hypex_build_settings_packet(const uint8_t *shadow44, uint8_t *out_pkt64) {
  if (out_pkt64 == NULL) {
    return;
  }
  memset(out_pkt64, 0x00, HYPEX_PACKET_SIZE);
  if (shadow44 != NULL) {
    memcpy(out_pkt64, shadow44, HYPEX_SETTINGS_PAYLOAD_LEN);
  }
  hypex_sanitize_shadow_settings(out_pkt64);
}

bool hypex_build_standby_packet(uint8_t *out_pkt64) {
  if (out_pkt64 == NULL) {
    return false;
  }
  memset(out_pkt64, 0x00, HYPEX_PACKET_SIZE);
  out_pkt64[0] = HYPEX_REPORT_ID_DSP_ACTION;
  out_pkt64[1] = HYPEX_DSP_ACTION_STANDBY;
  return true;
}

bool hypex_is_preset_fir_loaded(const uint8_t *pkt64, preset_t preset,
                                uint8_t amp_channels) {
  if (pkt64 == NULL || preset < PRESET_1 || preset > PRESET_3) {
    return false;
  }
  size_t idx = (size_t)(preset - PRESET_1);
  uint8_t raw_fir = pkt64[HYPEX_STATE_FIR_P1_OFFSET + idx];
  bool is_out = (pkt64[HYPEX_STATE_FIR_MODE_OFFSET] & (1U << idx)) != 0U;
  if (is_out) {
    uint8_t ch_limit = fir_channel_limit_mask(amp_channels);
    return ((raw_fir >> 4) & ch_limit) != 0U;
  }
  return (raw_fir & HYPEX_FIR_IN_LD_BIT) != 0U;
}

void hypex_apply_command_to_packet(uint8_t *pkt64, control_action_t command,
                                   uint8_t amp_channels) {
  if (pkt64 == NULL) {
    return;
  }

  switch (command.action) {
    case ACTION_SET_PRESET:
      /* Switching presets ALWAYS preserves current playback volume (pkt[3..4]) */
      if (command.value >= PRESET_1 && command.value <= PRESET_3) {
        pkt64[2] = (uint8_t)command.value;
      }
      break;

    case ACTION_SET_VOLUME:
      hypex_encode_volume(pkt64, command.value);
      /* DSP3-213 (0x9D00972A..0x9D009756) auto-unmutes local hardware on any
       * volume change without updating its OUT 0x05 mute mirror (0x800004DA)
       * or forwarding unmute (0x9D00EA28(3)) to a Slave amplifier. Clearing
       * bit 7 explicitly keeps Master mirror and Slave mute state synchronized. */
      pkt64[6] &= (uint8_t)~(1U << 7);
      break;

    case ACTION_SET_MUTE: {
      const uint8_t mask = (1U << 7);
      if (command.value != 0) {
        pkt64[6] |= mask;
      } else {
        pkt64[6] &= (uint8_t)~mask;
      }
      break;
    }

    case ACTION_SET_SOURCE_P1:
    case ACTION_SET_SOURCE_P2:
    case ACTION_SET_SOURCE_P3: {
      if (usb_driver_is_valid_source(command.value)) {
        size_t preset_idx =
            1U + (size_t)(command.action - ACTION_SET_SOURCE_P1); /* 1..3 */
        size_t byte_idx = 11U + preset_idx;
        pkt64[byte_idx] = (uint8_t)((pkt64[byte_idx] & 0xF0U) |
                                    ((uint8_t)command.value & 0x0FU));
      }
      break;
    }

    case ACTION_SET_EQ_P1:
    case ACTION_SET_EQ_P2:
    case ACTION_SET_EQ_P3: {
      const uint8_t mask = (1U << 4);
      size_t preset_idx =
          1U + (size_t)(command.action - ACTION_SET_EQ_P1); /* 1..3 */
      size_t byte_idx = 11U + preset_idx;
      if (command.value != 0) {
        pkt64[byte_idx] |= mask;
      } else {
        pkt64[byte_idx] &= (uint8_t)~mask;
      }
      break;
    }

    case ACTION_SET_FIR_P1:
    case ACTION_SET_FIR_P2:
    case ACTION_SET_FIR_P3: {
      size_t idx = (size_t)(command.action - ACTION_SET_FIR_P1); /* 0..2 */
      size_t byte_idx = HYPEX_STATE_FIR_P1_OFFSET + idx;
      bool is_out =
          (pkt64[HYPEX_STATE_FIR_MODE_OFFSET] & (1U << idx)) != 0U;
      if (is_out) {
        uint8_t ch_limit = fir_channel_limit_mask(amp_channels);
        uint8_t loaded_ch = (uint8_t)((pkt64[byte_idx] >> 4) & ch_limit);
        if (command.value != 0) {
          if (loaded_ch != 0U) {
            pkt64[byte_idx] =
                (uint8_t)((pkt64[byte_idx] & ~HYPEX_FIR_OUT_EN_MASK) |
                          loaded_ch);
          }
        } else {
          pkt64[byte_idx] &= (uint8_t)~HYPEX_FIR_OUT_EN_MASK;
        }
      } else {
        bool loaded = (pkt64[byte_idx] & HYPEX_FIR_IN_LD_BIT) != 0U;
        if (command.value != 0) {
          if (loaded) {
            pkt64[byte_idx] |= HYPEX_FIR_IN_EN_BIT;
          }
        } else {
          pkt64[byte_idx] &= (uint8_t)~HYPEX_FIR_IN_EN_BIT;
        }
      }
      break;
    }

    default:
      break;
  }

  hypex_sanitize_shadow_settings(pkt64);
  memset(&pkt64[HYPEX_SETTINGS_PAYLOAD_LEN], 0x00,
         HYPEX_PACKET_SIZE - HYPEX_SETTINGS_PAYLOAD_LEN);
}

bool hypex_exported_fields_differ(const uint8_t *a64, const uint8_t *b64,
                                  bool mask_identity) {
  if (a64 == NULL || b64 == NULL) {
    return false;
  }
  bool common_diff =
      (a64[3] != b64[3]) || (a64[4] != b64[4]) ||
      ((a64[6] & 0x80U) != (b64[6] & 0x80U)) ||
      ((a64[HYPEX_STATE_FAULT_FLAGS_OFFSET] & HYPEX_FAULT_ANY_MASK) !=
       (b64[HYPEX_STATE_FAULT_FLAGS_OFFSET] & HYPEX_FAULT_ANY_MASK));
  if (common_diff) {
    return true;
  }
  if (mask_identity) {
    /* Suppress preset/source/EQ/FIR/offset/clock/clip/temp change broadcasts
     * during active blind tests so WebSocket frame counts never leak X. */
    return false;
  }
  return (a64[2] != b64[2]) || ((a64[12] & 0x1FU) != (b64[12] & 0x1FU)) ||
         ((a64[13] & 0x1FU) != (b64[13] & 0x1FU)) ||
         ((a64[14] & 0x1FU) != (b64[14] & 0x1FU)) ||
         (memcmp(&a64[HYPEX_STATE_PRESET_OFFSET_P1],
                 &b64[HYPEX_STATE_PRESET_OFFSET_P1], 6U) != 0) ||
         (a64[28] != b64[28]) || (a64[29] != b64[29]) || (a64[30] != b64[30]) ||
         ((a64[31] & 0x07U) != (b64[31] & 0x07U)) ||
         (a64[HYPEX_STATE_SAMPLE_RATE_OFFSET] !=
          b64[HYPEX_STATE_SAMPLE_RATE_OFFSET]) ||
         (a64[HYPEX_STATE_SAMPLE_RATE_OFFSET + 1U] !=
          b64[HYPEX_STATE_SAMPLE_RATE_OFFSET + 1U]) ||
         (a64[50] != b64[50]) ||
         (a64[HYPEX_STATE_AMP_TEMP_OFFSET] !=
          b64[HYPEX_STATE_AMP_TEMP_OFFSET]) ||
         (a64[HYPEX_STATE_PSU_TEMP_OFFSET] !=
          b64[HYPEX_STATE_PSU_TEMP_OFFSET]) ||
         ((a64[HYPEX_STATE_CLIP_FLAGS_OFFSET] & HYPEX_CLIP_ANY_MASK) !=
          (b64[HYPEX_STATE_CLIP_FLAGS_OFFSET] & HYPEX_CLIP_ANY_MASK));
}

void hypex_decode_state_report(const uint8_t *pkt64,
                               usb_amp_state_t *out_state) {
  if (pkt64 == NULL || out_state == NULL) {
    return;
  }
  out_state->preset =
      (pkt64[2] >= PRESET_1 && pkt64[2] <= PRESET_3) ? (preset_t)pkt64[2]
                                                     : PRESET_NONE;
  int16_t centi_db = hypex_decode_volume(pkt64);
  out_state->volume_centi_db = centi_db;
  out_state->volume_db = (float)centi_db / 100.0f;
  out_state->is_muted = (pkt64[6] & 0x80U) != 0U;
  out_state->current_source = (input_source_t)pkt64[50];
  out_state->preset_source[0] = (input_source_t)(pkt64[12] & 0x0FU);
  out_state->preset_source[1] = (input_source_t)(pkt64[13] & 0x0FU);
  out_state->preset_source[2] = (input_source_t)(pkt64[14] & 0x0FU);
  out_state->is_eq_on[0] = (pkt64[12] & 0x10U) != 0U;
  out_state->is_eq_on[1] = (pkt64[13] & 0x10U) != 0U;
  out_state->is_eq_on[2] = (pkt64[14] & 0x10U) != 0U;

  for (size_t i = 0; i < 3U; i++) {
    size_t off_idx = HYPEX_STATE_PRESET_OFFSET_P1 + (i * 2U);
    int16_t off_centi =
        (int16_t)(((uint16_t)pkt64[off_idx + 1U] << 8) |
                  (uint16_t)pkt64[off_idx]);
    out_state->preset_offset_centi_db[i] = off_centi;
    out_state->preset_offset_db[i] = (float)off_centi / 100.0f;
  }

  uint16_t raw_sr =
      (uint16_t)(((uint16_t)pkt64[HYPEX_STATE_SAMPLE_RATE_OFFSET + 1U] << 8) |
                 (uint16_t)pkt64[HYPEX_STATE_SAMPLE_RATE_OFFSET]);
  out_state->sample_rate_dhz =
      (raw_sr <= HYPEX_SAMPLE_RATE_MAX_DHZ) ? raw_sr : 0U;
  out_state->amp_temp_c = (int8_t)pkt64[HYPEX_STATE_AMP_TEMP_OFFSET];
  out_state->psu_temp_c = (int8_t)pkt64[HYPEX_STATE_PSU_TEMP_OFFSET];
  out_state->fault_flags =
      pkt64[HYPEX_STATE_FAULT_FLAGS_OFFSET] & HYPEX_FAULT_ANY_MASK;
  out_state->clip_flags =
      pkt64[HYPEX_STATE_CLIP_FLAGS_OFFSET] & HYPEX_CLIP_ANY_MASK;
  out_state->fault_active = (out_state->fault_flags != 0U);
  out_state->clip_active =
      ((out_state->clip_flags & HYPEX_CLIP_AUDIO_MASK) != 0U);
  out_state->thermal_dim_active =
      ((out_state->clip_flags & HYPEX_CLIP_THERMAL_DIM_BIT) != 0U);

  uint8_t ch_limit = fir_channel_limit_mask(out_state->amp_channels);
  uint8_t mode_bits = pkt64[HYPEX_STATE_FIR_MODE_OFFSET];
  for (size_t i = 0; i < 3U; i++) {
    uint8_t raw_fir = pkt64[HYPEX_STATE_FIR_P1_OFFSET + i];
    bool is_out = (mode_bits & (1U << i)) != 0U;
    out_state->fir_mode[i] = is_out ? FIR_MODE_OUTPUT : FIR_MODE_INPUT;
    if (is_out) {
      uint8_t loaded = (uint8_t)((raw_fir >> 4) & ch_limit);
      uint8_t enabled = (uint8_t)((raw_fir & HYPEX_FIR_OUT_EN_MASK) & loaded);
      out_state->fir_loaded_mask[i] = loaded;
      out_state->fir_enabled_mask[i] = enabled;
      out_state->is_fir_loaded[i] = (loaded != 0U);
      out_state->is_fir_on[i] = (enabled != 0U);
    } else {
      bool loaded = (raw_fir & HYPEX_FIR_IN_LD_BIT) != 0U;
      bool enabled = loaded && ((raw_fir & HYPEX_FIR_IN_EN_BIT) != 0U);
      out_state->fir_loaded_mask[i] = loaded ? 0x01U : 0x00U;
      out_state->fir_enabled_mask[i] = enabled ? 0x01U : 0x00U;
      out_state->is_fir_loaded[i] = loaded;
      out_state->is_fir_on[i] = enabled;
    }
  }
}

bool hypex_decode_filter_name(const uint8_t *pkt, size_t actual_bytes,
                              char *out_name, size_t out_size) {
  if (out_name == NULL || out_size == 0U) {
    return false;
  }
  out_name[0] = '\0';
  if (pkt == NULL || actual_bytes < 3U || actual_bytes > HYPEX_PACKET_SIZE ||
      pkt[0] != HYPEX_REPORT_ID_FILTER_NAME) {
    return false;
  }

  size_t avail = actual_bytes - 2U;
  if (avail > HYPEX_FILTER_NAME_MAX_CHARS) {
    avail = HYPEX_FILTER_NAME_MAX_CHARS;
  }

  /* HFD.exe scans pkt[2..31] (30 chars max) and terminates on 0x00 or 0xFF
   * (unprogrammed flash). */
  size_t raw_len = 0U;
  while (raw_len < avail) {
    uint8_t b = pkt[2U + raw_len];
    if (b == 0x00U || b == 0xFFU) {
      break;
    }
    raw_len++;
  }

  utf8_sanitize_bytes(&pkt[2], raw_len, out_name, out_size);
  return true;
}

bool hypex_parse_device_info(const uint8_t *pkt, size_t actual_bytes,
                             hypex_device_info_t *out_info) {
  if (pkt == NULL || out_info == NULL || actual_bytes < 16U ||
      actual_bytes > HYPEX_PACKET_SIZE ||
      pkt[0] != HYPEX_REPORT_ID_DEVICE_INFO) {
    return false;
  }
  /* In DSP3-213 application mode (fw_major != 0x63), product_id (pkt[1]) is 0
   * only before the cold-boot peripheral/OLED probe (0x9D006EC8) completes. */
  if (pkt[1] == 0x00U && pkt[2] != 0x63U) {
    return false;
  }

  memset(out_info, 0, sizeof(*out_info));
  out_info->product_id = pkt[1];
  out_info->fw_major = pkt[2];
  out_info->fw_minor = pkt[3];
  out_info->fw_build = pkt[4];
  out_info->channels = (pkt[5] <= 8U) ? pkt[5] : 0U;
  out_info->analog_inputs = pkt[13];

  uint8_t input_flags = pkt[14];
  out_info->has_digital_inputs = (input_flags & HYPEX_INFO_DIGITAL_BIT) != 0U;
  bool fw_supports_fir =
      (out_info->fw_major > 5U) ||
      (out_info->fw_major == 5U && out_info->fw_minor > 0U);
  out_info->fir_capable =
      fw_supports_fir && ((input_flags & HYPEX_INFO_FIR_CAPABLE_BIT) != 0U);

  uint8_t mask = HYPEX_SOURCE_MASK_ALL;
  if (out_info->analog_inputs >= 1U && out_info->analog_inputs <= 3U) {
    mask = (uint8_t)HYPEX_SOURCE_BIT(SOURCE_SCAN);
    for (uint8_t src = 1U; src <= out_info->analog_inputs; src++) {
      mask |= (uint8_t)HYPEX_SOURCE_BIT(src);
    }
    if (out_info->has_digital_inputs) {
      mask |= (uint8_t)(HYPEX_SOURCE_BIT(SOURCE_SPDIF) |
                        HYPEX_SOURCE_BIT(SOURCE_AES) |
                        HYPEX_SOURCE_BIT(SOURCE_OPT) |
                        HYPEX_SOURCE_BIT(SOURCE_EXT));
    }
  } else if (out_info->channels == 1U) {
    mask = HYPEX_SOURCE_MASK_1WAY;
  } else if (out_info->channels == 2U || out_info->channels == 3U) {
    mask = HYPEX_SOURCE_MASK_MULTIWAY;
  }
  out_info->supported_sources_mask = mask;

  if (actual_bytes >= 19U) {
    uint16_t b_maj = (uint16_t)(((uint16_t)pkt[16] << 8) | (uint16_t)pkt[15]);
    uint16_t b_min = (uint16_t)(((uint16_t)pkt[18] << 8) | (uint16_t)pkt[17]);
    if (b_maj > 0U) {
      out_info->has_bundle_version = true;
      out_info->bundle_major = b_maj;
      out_info->bundle_minor = b_min;
    }
  }

  return true;
}

void hypex_format_device_identity(const hypex_device_info_t *info,
                                  char *out_name, size_t name_size,
                                  char *out_fw, size_t fw_size) {
  if (out_name != NULL && name_size > 0U) {
    out_name[0] = '\0';
  }
  if (out_fw != NULL && fw_size > 0U) {
    out_fw[0] = '\0';
  }
  if (info == NULL) {
    return;
  }

  bool dsp213 = is_dsp3_213_product(info->product_id);
  bool dsp224 = is_dsp3_224_product(info->product_id);

  /* Bootloader mode (fw_major == 0x63 == 99, verified at HFD.exe 0x00cfe820) */
  if (info->fw_major == 0x63U) {
    if (out_name != NULL && name_size > 0U) {
      (void)snprintf(out_name, name_size, "Bootloader");
    }
    if (out_fw != NULL && fw_size > 0U) {
      unsigned bl_maj = (unsigned)((info->fw_build >> 4) & 0x0FU);
      unsigned bl_min = (unsigned)(info->fw_build & 0x0FU);
      (void)snprintf(out_fw, fw_size,
                     dsp213 ? "FABoot v%u.%u" : "DSP3-Boot v%u.%u", bl_maj,
                     bl_min);
    }
    return;
  }

  if (out_name != NULL && name_size > 0U) {
    const char *name = "Unknown";
    switch (info->product_id) {
      case 0x01U:
        name = "AS2";
        break;
      case 0x02U:
        name = "PSC2.400";
        break;
      case 0x03U:
        name = "DLCP";
        break;
      case 0x04U:
        name = "SC1";
        break;
      case 0x05U:
        name = "DSP2W";
        break;
      case 0x07U:
        name = "PSC2.700";
        break;
      case 0x63U:
        name = "Bootloader";
        break;
      case 0x90U:
        name = "ASUBDSP";
        break;
      default:
        if (info->product_id >= 0x10U && info->product_id <= 0x1AU) {
          name = "DSP3-213 (FusionAmp)";
        } else if (dsp224) {
          name = "DSP3-224";
        }
        break;
    }
    (void)snprintf(out_name, name_size, "%s", name);
  }

  if (out_fw != NULL && fw_size > 0U) {
    if ((dsp213 || dsp224) && info->has_bundle_version) {
      (void)snprintf(out_fw, fw_size, "%u.%u", (unsigned)info->bundle_major,
                     (unsigned)info->bundle_minor);
    } else {
      (void)snprintf(out_fw, fw_size, "%u.%u", (unsigned)info->fw_major,
                     (unsigned)info->fw_minor);
    }
  }
}

bool hypex_parse_ext_device_info(const uint8_t *pkt, size_t actual_bytes,
                                 uint8_t product_id, char *out_product_code,
                                 size_t out_size) {
  if (out_product_code == NULL || out_size == 0U) {
    return false;
  }
  out_product_code[0] = '\0';

  if (pkt == NULL || actual_bytes < 13U || actual_bytes > HYPEX_PACKET_SIZE ||
      pkt[0] != HYPEX_REPORT_ID_EXT_DEVICE_INFO) {
    return false;
  }

  uint8_t eff_product_id = (product_id != 0U) ? product_id : pkt[12];
  uint8_t code_idx = pkt[11] & 0x1FU;
  if (code_idx == 0x1FU) {
    code_idx = 0U;
  }

  static const char *const k_dsp3_213_codes[] = {
      "Unknown",      /* 0 */
      "OEM DSP3-213", /* 1 */
      "FA122",        /* 2 */
      "FA123",        /* 3 */
      "FA251",        /* 4 */
      "FA252",        /* 5 */
      "FA253",        /* 6 */
      "FA501",        /* 7 */
      "FA502",        /* 8 */
      "FA503",        /* 9 */
  };
  static const char *const k_dsp3_224_codes[] = {
      "Unknown",        /* 0 */
      "OEM_DSP3_224",   /* 1 */
      "DSP3_224_Bare",  /* 2 */
      "DSP3_224_Digin", /* 3 */
  };

  const char *resolved = "Unknown";
  if (is_dsp3_224_product(eff_product_id)) {
    if (code_idx <
        (sizeof(k_dsp3_224_codes) / sizeof(k_dsp3_224_codes[0]))) {
      resolved = k_dsp3_224_codes[code_idx];
    }
  } else {
    if (code_idx <
        (sizeof(k_dsp3_213_codes) / sizeof(k_dsp3_213_codes[0]))) {
      resolved = k_dsp3_213_codes[code_idx];
    }
  }

  (void)snprintf(out_product_code, out_size, "%s", resolved);
  return true;
}

hypex_cmd_validation_t hypex_validate_command(control_action_t *inout_cmd,
                                              uint8_t supported_sources_mask) {
  if (inout_cmd == NULL) {
    return HYPEX_CMD_ERR_UNKNOWN_ACTION;
  }

  uint8_t mask = (supported_sources_mask != 0U) ? supported_sources_mask
                                                : HYPEX_SOURCE_MASK_ALL;

  switch (inout_cmd->action) {
    case ACTION_SET_PRESET:
      if (inout_cmd->value < PRESET_1 || inout_cmd->value > PRESET_3) {
        return HYPEX_CMD_ERR_PRESET;
      }
      return HYPEX_CMD_OK;

    case ACTION_SET_VOLUME:
      if (inout_cmd->value < HYPEX_VOLUME_MIN_CENTI_DB ||
          inout_cmd->value > HYPEX_VOLUME_MAX_CENTI_DB) {
        return HYPEX_CMD_ERR_VOLUME;
      }
      return HYPEX_CMD_OK;

    case ACTION_SET_SOURCE_P1:
    case ACTION_SET_SOURCE_P2:
    case ACTION_SET_SOURCE_P3:
      if (!usb_driver_is_valid_source(inout_cmd->value) ||
          (mask & HYPEX_SOURCE_BIT(inout_cmd->value)) == 0U) {
        return HYPEX_CMD_ERR_SOURCE;
      }
      return HYPEX_CMD_OK;

    case ACTION_SET_MUTE:
    case ACTION_SET_EQ_P1:
    case ACTION_SET_EQ_P2:
    case ACTION_SET_EQ_P3:
    case ACTION_SET_FIR_P1:
    case ACTION_SET_FIR_P2:
    case ACTION_SET_FIR_P3:
      inout_cmd->value = (inout_cmd->value != 0) ? 1 : 0;
      return HYPEX_CMD_OK;

    default:
      return HYPEX_CMD_ERR_UNKNOWN_ACTION;
  }
}

bool hypex_state_has_fixed_source_mismatch(const uint8_t *pkt64,
                                           preset_t *out_preset,
                                           input_source_t *out_expected,
                                           input_source_t *out_active) {
  if (pkt64 == NULL || pkt64[0] != HYPEX_REPORT_ID_STATE) {
    return false;
  }
  uint8_t raw_preset = pkt64[2];
  if (raw_preset < (uint8_t)PRESET_1 || raw_preset > (uint8_t)PRESET_3) {
    return false;
  }
  int expected_raw = (int)(pkt64[11U + (size_t)raw_preset] & 0x0FU);
  int active_raw = (int)pkt64[50];
  if (expected_raw == (int)SOURCE_SCAN ||
      !usb_driver_is_valid_source(expected_raw) ||
      active_raw == (int)SOURCE_SCAN ||
      !usb_driver_is_valid_source(active_raw) ||
      active_raw == expected_raw) {
    return false;
  }
  if (out_preset != NULL) {
    *out_preset = (preset_t)raw_preset;
  }
  if (out_expected != NULL) {
    *out_expected = (input_source_t)expected_raw;
  }
  if (out_active != NULL) {
    *out_active = (input_source_t)active_raw;
  }
  return true;
}
