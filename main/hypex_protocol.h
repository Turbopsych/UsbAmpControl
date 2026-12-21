#ifndef HYPEX_PROTOCOL_H
#define HYPEX_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HYPEX_USB_VID 0x345EU
#define HYPEX_USB_PID 0x03E8U

#define HYPEX_PACKET_SIZE 64
#define HYPEX_FILTER_NAME_MAX_CHARS 30U
#define HYPEX_FILTER_NAME_MAX_LEN 64
#define HYPEX_DEVICE_NAME_MAX_LEN 24
#define HYPEX_PRODUCT_CODE_MAX_LEN 16
#define HYPEX_FW_VERSION_MAX_LEN 20
#define HYPEX_SETTINGS_PAYLOAD_LEN 44U
#define HYPEX_DSP3_213_SETTINGS_END 37U

/* IN/OUT 0x05 preset offset, FIR, & read-only telemetry offsets/masks
 * (verified vs DSP3-213 v5.83 disassembly and FA253/FA251 USB captures) */
#define HYPEX_STATE_PRESET_OFFSET_P1 15U
#define HYPEX_STATE_FIR_P1_OFFSET 28U
#define HYPEX_STATE_FIR_MODE_OFFSET 31U
#define HYPEX_STATE_SAMPLE_RATE_OFFSET 44U
#define HYPEX_STATE_AMP_TEMP_OFFSET 55U
#define HYPEX_STATE_PSU_TEMP_OFFSET 56U
#define HYPEX_STATE_FAULT_FLAGS_OFFSET 57U
#define HYPEX_STATE_CLIP_FLAGS_OFFSET 58U
#define HYPEX_SAMPLE_RATE_MAX_DHZ 3840U

#define HYPEX_FIR_OUT_EN_MASK 0x07U
#define HYPEX_FIR_IN_EN_BIT 0x08U
#define HYPEX_FIR_OUT_LD_MASK 0x70U
#define HYPEX_FIR_IN_LD_BIT 0x80U

/* IN 0x05 Byte 57 hardware thermal & protection fault flags (-32380($gp)) */
#define HYPEX_FAULT_OT_WARN_BIT 0x01U
#define HYPEX_FAULT_OT_SHUTDOWN_BIT 0x02U
#define HYPEX_FAULT_HW_PROTECT_MASK 0x18U
#define HYPEX_FAULT_ANY_MASK 0x1BU

/* IN 0x05 Byte 58 audio clip & thermal -6 dB attenuation flags (-32379($gp)) */
#define HYPEX_CLIP_THERMAL_DIM_BIT 0x01U
#define HYPEX_CLIP_AUDIO_MASK 0x0EU
#define HYPEX_CLIP_ANY_MASK 0x0FU

/* IN 0x06 device capability flags at Byte 14 */
#define HYPEX_INFO_DIGITAL_BIT 0x01U
#define HYPEX_INFO_FIR_CAPABLE_BIT 0x80U

#define HYPEX_REPORT_ID_FILTER_NAME 0x03U
#define HYPEX_REPORT_ID_STATE 0x05U
#define HYPEX_REPORT_ID_DEVICE_INFO 0x06U
#define HYPEX_REPORT_ID_DSP_ACTION 0x08U
#define HYPEX_REPORT_ID_EXT_DEVICE_INFO 0x66U

#define HYPEX_CMD_GET_INFO_0 0x06U
#define HYPEX_CMD_GET_INFO_1 0x01U
#define HYPEX_CMD_GET_STATE_0 0x06U
#define HYPEX_CMD_GET_STATE_1 0x02U
#define HYPEX_CMD_GET_EXT_INFO_0 0x06U
#define HYPEX_CMD_GET_EXT_INFO_1 0x03U
#define HYPEX_CMD_GET_FILTER_0 0x03U
#define HYPEX_CMD_GET_FILTER_1 0x08U

/* Safe DSP3-213 OUT 0x08 power subcommands (never emit EEPROM writes 0x14/0x15) */
#define HYPEX_DSP_ACTION_STANDBY 0x00U
#define HYPEX_DSP_ACTION_WAKE 0x01U

#define HYPEX_VOLUME_MIN_DB (-96)
#define HYPEX_VOLUME_MAX_DB (18)
#define HYPEX_VOLUME_MIN_CENTI_DB (-9600)
#define HYPEX_VOLUME_MAX_CENTI_DB (1800)

/**
 * @brief Hypex Fusion amplifier input source identifiers.
 *
 * - 1-way subwoofer models (e.g. FA251, FA501): SCAN (0), XLR (1), RCA (2),
 *   HIGH_LEVEL (3).
 * - 2/3-way models (e.g. FA122, FA123, FA252, FA253, FA502, FA503): SCAN (0),
 *   XLR (1), RCA (2), SPDIF (4), AES (5), OPT (6), EXT (7).
 */
typedef enum {
  SOURCE_SCAN = 0,
  SOURCE_XLR = 1,
  SOURCE_RCA = 2,
  SOURCE_HIGH_LEVEL = 3,
  SOURCE_SPDIF = 4,
  SOURCE_AES = 5,
  SOURCE_OPT = 6,
  SOURCE_EXT = 7,
} input_source_t;

#define HYPEX_SOURCE_BIT(src) (1U << (unsigned)(src))
#define HYPEX_SOURCE_MASK_1WAY                                           \
  ((uint8_t)(HYPEX_SOURCE_BIT(SOURCE_SCAN) |                             \
             HYPEX_SOURCE_BIT(SOURCE_XLR) |                              \
             HYPEX_SOURCE_BIT(SOURCE_RCA) |                              \
             HYPEX_SOURCE_BIT(SOURCE_HIGH_LEVEL))) /* 0x0F */
#define HYPEX_SOURCE_MASK_MULTIWAY                                       \
  ((uint8_t)(HYPEX_SOURCE_BIT(SOURCE_SCAN) |                             \
             HYPEX_SOURCE_BIT(SOURCE_XLR) |                              \
             HYPEX_SOURCE_BIT(SOURCE_RCA) |                              \
             HYPEX_SOURCE_BIT(SOURCE_SPDIF) |                            \
             HYPEX_SOURCE_BIT(SOURCE_AES) |                              \
             HYPEX_SOURCE_BIT(SOURCE_OPT) |                              \
             HYPEX_SOURCE_BIT(SOURCE_EXT))) /* 0xF7 */
#define HYPEX_SOURCE_MASK_ALL ((uint8_t)0xFFU)

/**
 * @brief Hypex Fusion preset slot identifiers.
 */
typedef enum {
  PRESET_NONE = 0,
  PRESET_1 = 1,
  PRESET_2 = 2,
  PRESET_3 = 3,
} preset_t;

/**
 * @brief Per-preset FIR filter placement mode (Byte 31 bits 0..2).
 */
typedef enum {
  FIR_MODE_INPUT = 0,  /**< Global Input FIR (bit 7 loaded, bit 3 enabled) */
  FIR_MODE_OUTPUT = 1, /**< Per-channel Output FIR (bits 4..6 loaded, 0..2 enabled) */
} fir_mode_t;

/**
 * @brief Complete thread-safe snapshot of the Hypex DSP amplifier state.
 */
typedef struct {
  bool usb_connected;
  bool has_valid_state;
  bool fir_capable;               /**< True when DSP hardware/firmware supports FIR */
  uint8_t amp_channels;           /**< 1 (FA251/501), 2, 3 (FA253), or 0 unknown */
  uint8_t supported_sources_mask; /**< Bitmask of supported input_source_t IDs */
  preset_t preset;
  int16_t volume_centi_db;
  float volume_db;
  bool is_muted;
  input_source_t current_source;
  input_source_t preset_source[3];
  bool is_eq_on[3];
  fir_mode_t fir_mode[3];
  uint8_t fir_loaded_mask[3];
  uint8_t fir_enabled_mask[3];
  bool is_fir_loaded[3];
  bool is_fir_on[3];
  int16_t preset_offset_centi_db[3];
  float preset_offset_db[3];
  uint16_t sample_rate_dhz; /**< Digital input lock rate in 0.1 kHz (e.g. 441 = 44.1 kHz), 0 if analog/unlocked */
  int8_t amp_temp_c;        /**< Amplifier module NTC temperature in deg C (Byte 55) */
  int8_t psu_temp_c;        /**< SMPS / PSU NTC temperature in deg C (Byte 56) */
  uint8_t fault_flags;      /**< Masked thermal/protection fault bits (Byte 57 & 0x1B) */
  uint8_t clip_flags;       /**< Masked clip/thermal-dim bits (Byte 58 & 0x0F) */
  bool fault_active;
  bool clip_active;
  bool thermal_dim_active;
  char device_name[HYPEX_DEVICE_NAME_MAX_LEN];
  char product_code[HYPEX_PRODUCT_CODE_MAX_LEN];
  char fw_version[HYPEX_FW_VERSION_MAX_LEN];
  char filter_name[HYPEX_FILTER_NAME_MAX_LEN];
} usb_amp_state_t;

/**
 * @brief Command types accepted by the USB HID control queue.
 */
typedef enum {
  ACTION_SET_PRESET = 0, /**< value: 1..3 */
  ACTION_SET_VOLUME,     /**< value: centi-dB (dB * 100), [-9600..1800] */
  ACTION_SET_SOURCE_P1,  /**< value: input_source_t */
  ACTION_SET_SOURCE_P2,  /**< value: input_source_t */
  ACTION_SET_SOURCE_P3,  /**< value: input_source_t */
  ACTION_SET_MUTE,       /**< value: 0 (unmute) or 1 (mute) */
  ACTION_SET_EQ_P1,      /**< value: 0 (off) or 1 (on) */
  ACTION_SET_EQ_P2,      /**< value: 0 (off) or 1 (on) */
  ACTION_SET_EQ_P3,      /**< value: 0 (off) or 1 (on) */
  ACTION_SET_FIR_P1,     /**< value: 0 (bypass) or 1 (enable loaded FIR) */
  ACTION_SET_FIR_P2,     /**< value: 0 (bypass) or 1 (enable loaded FIR) */
  ACTION_SET_FIR_P3,     /**< value: 0 (bypass) or 1 (enable loaded FIR) */
  ACTION_SET_USB_POWER,  /**< value: 0 (standby OUT 0x08 0x00) or 1 (wake OUT 0x08 0x01) */
} control_action_type_t;

/**
 * @brief Queued control command sent to the USB HID driver task.
 *
 * Uses int16_t so centi-dB volume values (-9600..+1800) pass without narrowing.
 */
typedef struct {
  control_action_type_t action;
  int16_t value;
} control_action_t;

/**
 * @brief Return true if @p source is a valid Hypex input_source_t enum value.
 */
static inline bool usb_driver_is_valid_source(int source) {
  return (source >= SOURCE_SCAN && source <= SOURCE_EXT);
}

#endif  // HYPEX_PROTOCOL_H
