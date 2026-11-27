#ifndef HYPEX_CODEC_H
#define HYPEX_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hypex_protocol.h"

typedef enum {
  HYPEX_CMD_OK = 0,
  HYPEX_CMD_ERR_PRESET,
  HYPEX_CMD_ERR_VOLUME,
  HYPEX_CMD_ERR_SOURCE,
  HYPEX_CMD_ERR_UNKNOWN_ACTION,
} hypex_cmd_validation_t;

/**
 * @brief Enforce report ID 0x05 at byte[0] and zero reserved/scratch indices
 *        [1, 5, 23, 26, 32, 33, 34] within a >=44-byte settings buffer.
 */
void hypex_sanitize_shadow_settings(uint8_t *buf);

/**
 * @brief Clamp @p volume_centi_db to [-9900..+1800] and write little-endian
 *        signed int16_t into @p pkt[3..4].
 */
void hypex_encode_volume(uint8_t *pkt, int16_t volume_centi_db);

/**
 * @brief Decode little-endian signed int16_t centi-dB volume from @p pkt[3..4].
 */
int16_t hypex_decode_volume(const uint8_t *pkt);

/**
 * @brief Build a clean 64-byte OUT 0x05 settings packet from @p shadow44
 *        (preserving bytes [0..43] such as display dim [35..36] and subwoofer
 *        flags [12..14 & 0xE0], while zeroing scratch bytes and tail [44..63]).
 */
void hypex_build_settings_packet(const uint8_t *shadow44, uint8_t *out_pkt64);

/**
 * @brief Apply @p command onto an already-initialized 64-byte OUT 0x05 packet.
 */
void hypex_apply_command_to_packet(uint8_t *pkt64, control_action_t command);

/**
 * @brief Return true if exported WebSocket fields differ between two 64-byte
 *        IN 0x05 state packets, suppressing preset/source/EQ changes when
 *        @p mask_identity is true (preventing blind-test side-channel leaks).
 */
bool hypex_exported_fields_differ(const uint8_t *a64, const uint8_t *b64,
                                  bool mask_identity);

/**
 * @brief Decode fields of a 64-byte IN 0x05 report into @p out_state (leaves
 *        connection/capability/filter_name fields untouched for caller).
 */
void hypex_decode_state_report(const uint8_t *pkt64, usb_amp_state_t *out_state);

/**
 * @brief Parse an IN 0x06 device-capabilities report (>=16 bytes) into firmware
 *        version, channel count, and supported input source bitmask.
 */
bool hypex_parse_device_info(const uint8_t *pkt, size_t actual_bytes,
                             uint8_t *out_fw_major, uint8_t *out_fw_minor,
                             uint8_t *out_channels, uint8_t *out_source_mask);

/**
 * @brief Validate and normalize a control command against @p supported_sources_mask.
 */
hypex_cmd_validation_t hypex_validate_command(control_action_t *inout_cmd,
                                              uint8_t supported_sources_mask);

#endif  // HYPEX_CODEC_H
