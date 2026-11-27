#ifndef HYPEX_PROTOCOL_H
#define HYPEX_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HYPEX_PACKET_SIZE 64
#define HYPEX_FILTER_NAME_MAX_LEN 64
#define HYPEX_SETTINGS_PAYLOAD_LEN 44U

#define HYPEX_REPORT_ID_FILTER_NAME 0x03U
#define HYPEX_REPORT_ID_STATE 0x05U
#define HYPEX_REPORT_ID_DEVICE_INFO 0x06U

#define HYPEX_CMD_GET_INFO_0 0x06U
#define HYPEX_CMD_GET_INFO_1 0x01U
#define HYPEX_CMD_GET_STATE_0 0x06U
#define HYPEX_CMD_GET_STATE_1 0x02U
#define HYPEX_CMD_GET_FILTER_0 0x03U
#define HYPEX_CMD_GET_FILTER_1 0x08U

#define HYPEX_VOLUME_MIN_DB (-99)
#define HYPEX_VOLUME_MAX_DB (18)
#define HYPEX_VOLUME_MIN_CENTI_DB (-9900)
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
 * @brief Complete thread-safe snapshot of the Hypex DSP amplifier state.
 */
typedef struct {
  bool usb_connected;
  bool has_valid_state;
  uint8_t amp_channels;           /**< 1 (FA251/501), 2, 3 (FA253), or 0 unknown */
  uint8_t supported_sources_mask; /**< Bitmask of supported input_source_t IDs */
  preset_t preset;
  int16_t volume_centi_db;
  float volume_db;
  bool is_muted;
  input_source_t current_source;
  input_source_t preset_source[3];
  bool is_eq_on[3];
  char filter_name[HYPEX_FILTER_NAME_MAX_LEN];
} usb_amp_state_t;

/**
 * @brief Command types accepted by the USB HID control queue.
 */
typedef enum {
  ACTION_SET_PRESET = 0, /**< value: 1..3 */
  ACTION_SET_VOLUME,     /**< value: centi-dB (dB * 100), [-9900..1800] */
  ACTION_SET_SOURCE_P1,  /**< value: input_source_t */
  ACTION_SET_SOURCE_P2,  /**< value: input_source_t */
  ACTION_SET_SOURCE_P3,  /**< value: input_source_t */
  ACTION_SET_MUTE,       /**< value: 0 (unmute) or 1 (mute) */
  ACTION_SET_EQ_P1,      /**< value: 0 (off) or 1 (on) */
  ACTION_SET_EQ_P2,      /**< value: 0 (off) or 1 (on) */
  ACTION_SET_EQ_P3,      /**< value: 0 (off) or 1 (on) */
} control_action_type_t;

/**
 * @brief Queued control command sent to the USB HID driver task.
 *
 * Uses int16_t so centi-dB volume values (-9900..+1800) pass without narrowing.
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
