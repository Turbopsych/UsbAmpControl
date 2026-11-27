#include "hypex_codec.h"

#include <string.h>

void hypex_sanitize_shadow_settings(uint8_t *buf) {
  if (buf == NULL) {
    return;
  }
  buf[0] = HYPEX_REPORT_ID_STATE;
  buf[1] = 0x00U;
  buf[5] = 0x00U;
  buf[23] = 0x00U;
  buf[26] = 0x00U;
  buf[32] = 0x00U;
  buf[33] = 0x00U;
  buf[34] = 0x00U;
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

void hypex_apply_command_to_packet(uint8_t *pkt64, control_action_t command) {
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
      size_t preset_idx =
          1U + (size_t)(command.action - ACTION_SET_SOURCE_P1); /* 1..3 */
      size_t byte_idx = 11U + preset_idx;
      pkt64[byte_idx] = (uint8_t)((pkt64[byte_idx] & 0xF0U) |
                                  ((uint8_t)command.value & 0x0FU));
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
  bool common_diff = (a64[3] != b64[3]) || (a64[4] != b64[4]) ||
                     ((a64[6] & 0x80U) != (b64[6] & 0x80U));
  if (common_diff) {
    return true;
  }
  if (mask_identity) {
    /* Suppress preset/source/EQ change broadcasts during active blind tests so
     * WebSocket frame counts never reveal whether X == A or X == B. */
    return false;
  }
  return (a64[2] != b64[2]) || ((a64[12] & 0x1FU) != (b64[12] & 0x1FU)) ||
         ((a64[13] & 0x1FU) != (b64[13] & 0x1FU)) ||
         ((a64[14] & 0x1FU) != (b64[14] & 0x1FU)) || (a64[50] != b64[50]);
}

void hypex_decode_state_report(const uint8_t *pkt64,
                               usb_amp_state_t *out_state) {
  if (pkt64 == NULL || out_state == NULL) {
    return;
  }
  out_state->preset = (preset_t)pkt64[2];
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
}

bool hypex_parse_device_info(const uint8_t *pkt, size_t actual_bytes,
                             uint8_t *out_fw_major, uint8_t *out_fw_minor,
                             uint8_t *out_channels, uint8_t *out_source_mask) {
  if (pkt == NULL || actual_bytes < 16U ||
      pkt[0] != HYPEX_REPORT_ID_DEVICE_INFO) {
    return false;
  }

  uint8_t fw_minor = pkt[1];
  uint8_t fw_major = pkt[2];
  uint8_t channels = (pkt[5] <= 8U) ? pkt[5] : 0U;
  uint8_t analog_inputs = pkt[13];
  uint8_t input_flags = pkt[14];

  uint8_t mask = HYPEX_SOURCE_MASK_ALL;
  if (analog_inputs >= 1U && analog_inputs <= 3U) {
    mask = (uint8_t)HYPEX_SOURCE_BIT(SOURCE_SCAN);
    for (uint8_t src = 1U; src <= analog_inputs; src++) {
      mask |= (uint8_t)HYPEX_SOURCE_BIT(src);
    }
    if ((input_flags & 0x01U) != 0U) {
      mask |= (uint8_t)(HYPEX_SOURCE_BIT(SOURCE_SPDIF) |
                        HYPEX_SOURCE_BIT(SOURCE_AES) |
                        HYPEX_SOURCE_BIT(SOURCE_OPT) |
                        HYPEX_SOURCE_BIT(SOURCE_EXT));
    }
  } else if (channels == 1U) {
    mask = HYPEX_SOURCE_MASK_1WAY;
  } else if (channels == 2U || channels == 3U) {
    mask = HYPEX_SOURCE_MASK_MULTIWAY;
  }

  if (out_fw_major != NULL) {
    *out_fw_major = fw_major;
  }
  if (out_fw_minor != NULL) {
    *out_fw_minor = fw_minor;
  }
  if (out_channels != NULL) {
    *out_channels = channels;
  }
  if (out_source_mask != NULL) {
    *out_source_mask = mask;
  }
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
      inout_cmd->value = (inout_cmd->value != 0) ? 1 : 0;
      return HYPEX_CMD_OK;

    default:
      return HYPEX_CMD_ERR_UNKNOWN_ACTION;
  }
}
