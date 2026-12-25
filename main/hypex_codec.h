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
 * @brief Parsed fields of an IN 0x06 device-capabilities report (DSP3-213).
 */
typedef struct {
  uint8_t product_id;             /**< Byte 1: productnr (e.g. 0x11 FA251, 0x12 FA253) */
  uint8_t fw_major;               /**< Byte 2: DSP firmware major version (e.g. 5) */
  uint8_t fw_minor;               /**< Byte 3: DSP firmware minor version (e.g. 6) */
  uint8_t fw_build;               /**< Byte 4: Peripheral status mask (app) / BCD bootloader version (fw_major == 0x63) */
  uint8_t channels;               /**< Byte 5: Amplifier output channel count (1..3) */
  uint8_t analog_inputs;          /**< Byte 13: Analog input count (2 or 3) */
  bool has_digital_inputs;        /**< Byte 14 bit 0 */
  bool fir_capable;               /**< Byte 14 bit 7 && fw >= 5.1 */
  uint8_t supported_sources_mask; /**< Derived bitmask of supported input_source_t IDs */
  bool has_bundle_version;        /**< True when actual_bytes >= 19 and bundle_major > 0 */
  uint16_t bundle_major;          /**< Bytes 15..16 LE */
  uint16_t bundle_minor;          /**< Bytes 17..18 LE */
} hypex_device_info_t;

/**
 * @brief Enforce report ID 0x05 at byte[0], apply DSP3-213 bitmasks, and zero
 *        reserved/scratch indices [1, 5, 23, 26, 32..34, 37..43] within a
 *        >=44-byte settings buffer.
 */
void hypex_sanitize_shadow_settings(uint8_t *buf);

/**
 * @brief Clamp @p volume_centi_db to [-9600..+1800] and write little-endian
 *        signed int16_t into @p pkt[3..4].
 */
void hypex_encode_volume(uint8_t *pkt, int16_t volume_centi_db);

/**
 * @brief Decode little-endian signed int16_t centi-dB volume from @p pkt[3..4].
 */
int16_t hypex_decode_volume(const uint8_t *pkt);

/**
 * @brief Build a clean 64-byte OUT 0x05 settings packet from @p shadow44
 *        (preserving DSP3-213 settings in [0..36] such as display dim [35..36],
 *        subwoofer flags [12..14 & 0xE0], and FIR state [28..31], while zeroing
 *        scratch bytes and tail [37..63]).
 */
void hypex_build_settings_packet(const uint8_t *shadow44, uint8_t *out_pkt64);

/**
 * @brief Build a 64-byte OUT 0x08 0x00 DSP standby packet (zeroes bytes 2..63;
 *        never emits EEPROM-writing 0x08 subcommands).
 */
bool hypex_build_standby_packet(uint8_t *out_pkt64);

/**
 * @brief Apply @p command onto an already-initialized 64-byte OUT 0x05 packet
 *        (respecting @p amp_channels when 1..3 for Output FIR enablement).
 */
void hypex_apply_command_to_packet(uint8_t *pkt64, control_action_t command,
                                   uint8_t amp_channels);

/**
 * @brief Return true if at least one FIR filter slot is loaded on @p preset
 *        (1..3) within @p pkt64 (respecting @p amp_channels when 1..3).
 */
bool hypex_is_preset_fir_loaded(const uint8_t *pkt64, preset_t preset,
                                uint8_t amp_channels);

/**
 * @brief Return true if exported WebSocket fields differ between two 64-byte
 *        IN 0x05 state packets, suppressing preset/source/EQ/FIR changes when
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
 * @brief Decode an IN 0x03 filter-name report (scanning up to 30 bytes at
 *        pkt[2..31], stopping at 0x00 or unprogrammed-flash 0xFF, and UTF-8
 *        sanitizing into @p out_name).
 */
bool hypex_decode_filter_name(const uint8_t *pkt, size_t actual_bytes,
                              char *out_name, size_t out_size);

/**
 * @brief Parse an IN 0x06 device-capabilities report (>=16 bytes) into
 *        @p out_info (product ID, firmware/bundle versions, channel count,
 *        FIR capability, and supported input source bitmask).
 */
bool hypex_parse_device_info(const uint8_t *pkt, size_t actual_bytes,
                             hypex_device_info_t *out_info);

/**
 * @brief Format HFD-equivalent Device Info strings ("Name" and "FW Version")
 *        from a parsed IN 0x06 @p info struct.
 */
void hypex_format_device_identity(const hypex_device_info_t *info,
                                  char *out_name, size_t name_size,
                                  char *out_fw, size_t fw_size);

/**
 * @brief Decode an IN 0x66 extended device-info report (from OUT 0x06 0x03)
 *        into the HFD "Productcode" string (e.g. "FA253", "FA251").
 */
bool hypex_parse_ext_device_info(const uint8_t *pkt, size_t actual_bytes,
                                 uint8_t product_id, char *out_product_code,
                                 size_t out_size);

/**
 * @brief Validate and normalize a control command against @p supported_sources_mask.
 */
hypex_cmd_validation_t hypex_validate_command(control_action_t *inout_cmd,
                                              uint8_t supported_sources_mask);

/**
 * @brief Return true if a 64-byte IN 0x05 report has an active fixed (non-SCAN)
 *        preset source in Bytes 12..14 that disagrees with the concrete active
 *        hardware input source reported in Byte 50.
 */
bool hypex_state_has_fixed_source_mismatch(const uint8_t *pkt64,
                                           preset_t *out_preset,
                                           input_source_t *out_expected,
                                           input_source_t *out_active);

#endif  // HYPEX_CODEC_H
