#include "usb_driver.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "blind_test.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_private/periph_ctrl.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/usb_dwc_ll.h"
#include "hal/usb_wrap_ll.h"
#include "usb/usb_host.h"

#define USB_OTG_DM_PIN GPIO_NUM_19
#define USB_OTG_DP_PIN GPIO_NUM_20
#define USB_ATTACH_POLL_INTERVAL_MS 250U
#define USB_STUCK_ATTACH_RESET_MS 2500U

#define CLIENT_NUM_EVENT_MSG 8
#define COMMAND_QUEUE_LENGTH 64

#define HYPEX_INTF_NUM 0U
#define HYPEX_ALT_SETTING 0U
#define HYPEX_EP_OUT_ADDR 0x01U
#define HYPEX_EP_IN_ADDR 0x81U

#define HYPEX_REPORT_ID_FILTER_NAME 0x03U
#define HYPEX_REPORT_ID_STATE 0x05U
#define HYPEX_REPORT_ID_DEVICE_INFO 0x06U
#define HYPEX_CMD_GET_INFO_0 0x06U
#define HYPEX_CMD_GET_INFO_1 0x01U
#define HYPEX_CMD_GET_STATE_0 0x06U
#define HYPEX_CMD_GET_STATE_1 0x02U
#define HYPEX_CMD_GET_FILTER_0 0x03U
#define HYPEX_CMD_GET_FILTER_1 0x08U
/* Official HFD copies bytes [0..43] from IN 0x05 (preserving display/dim/system
 * settings at bytes [35..36]), zeroes read-only/scratch indices
 * [1, 5, 23, 26, 32, 33, 34], and zeroes live telemetry tail [44..63]. */
#define HYPEX_SETTINGS_PAYLOAD_LEN 44U

#define CLIENT_IDLE_WAIT_MS 100U
#define STATE_ACK_TIMEOUT_MS 40U
/* On Hypex FusionAmps (verified on FA253 fw 5.18), every OUT 0x05 settings
 * write triggers an immediate +2.3 ms USB echo followed +135.5 ms later by the
 * DSP-committed IN 0x05 report. Enforcing a 150 ms minimum interval between
 * OUT 0x05 writes prevents overlapping mid-commit writes from reverting state
 * while coalescing rapid volume bursts inside s_command_queue. */
#define MIN_SETTINGS_WRITE_INTERVAL_MS 150U
#define INIT_REQ_RETRY_INTERVAL_MS 250U
#define USB_REOPEN_BACKOFF_MS 2000U
#define MAX_INFO_REQ_RETRIES 3U
#define MAX_STATE_REQ_RETRIES 20U
#define MAX_FILTER_REQ_RETRIES 5U
#define MAX_EP_RECOVERY_RETRIES 5U
#define MAX_CMD_SUBMIT_RETRIES 3U
#define MAX_DEV_REOPEN_RETRIES 5U

#define ACTION_OPEN_DEV (1U << 0)
#define ACTION_TRANSFER (1U << 1)
#define ACTION_CLOSE_DEV (1U << 2)
#define ACTION_POLL (1U << 3)
#define ACTION_GET_STATE (1U << 4)
#define ACTION_GET_FILTER_NAME (1U << 5)
#define ACTION_GET_DEVICE_INFO (1U << 6)

typedef struct {
  uint32_t actions;
  uint8_t pending_dev_addr;
  uint8_t open_dev_addr;
  uint8_t reopen_addr;
  uint8_t reopen_retries;
  usb_host_client_handle_t client_hdl;
  usb_device_handle_t dev_hdl;
  usb_transfer_t *out_transfer;
  usb_transfer_t *in_transfer;
  bool interface_claimed;
  bool out_inflight;
  bool in_inflight;
  bool ep_out_halted;
  bool ep_in_halted;
  bool device_gone_seen;
  bool awaiting_state_ack;
  int64_t state_ack_start_ms;
  bool has_sent_settings_out;
  int64_t last_settings_out_ms;
  int64_t last_init_req_ms;
  int64_t reopen_due_ms;
  bool init_req_sent_once;
  uint8_t info_req_retries;
  uint8_t state_req_retries;
  uint8_t filter_req_retries;
  uint8_t ep_out_recovery_count;
  uint8_t ep_in_recovery_count;
  uint8_t cmd_submit_retries;
} class_driver_t;

static const char *TAG_HOST = "USB_HOST";
static const char *TAG_CLASS = "USB_CLASS";
static const char *TAG_DRIVER = "USB_DRIVER";

static usb_state_change_cb_t s_state_change_cb = NULL;
static void *s_state_change_ctx = NULL;

static StaticSemaphore_t s_host_installed_sem_buf;
static SemaphoreHandle_t s_host_installed_sem = NULL;

static StaticSemaphore_t s_state_mutex_buf;
static SemaphoreHandle_t s_state_mutex = NULL;
static uint8_t s_state_cache[HYPEX_PACKET_SIZE] = {0};
static uint8_t s_shadow_settings[HYPEX_SETTINGS_PAYLOAD_LEN] = {0};
static char s_filter_name[HYPEX_FILTER_NAME_MAX_LEN] = {0};
static uint8_t s_amp_channels = 0U;
static uint8_t s_supported_sources_mask = HYPEX_SOURCE_MASK_ALL;

static volatile bool s_dev_opened = false;
static volatile bool s_device_connected = false;
static volatile bool s_has_valid_state = false;
static volatile bool s_request_filter_refresh = false;
static volatile usb_host_client_handle_t s_client_hdl = NULL;

static StaticQueue_t s_command_queue_buf;
static uint8_t
    s_command_queue_storage[COMMAND_QUEUE_LENGTH * sizeof(control_action_t)];
static QueueHandle_t s_command_queue = NULL;

static TaskHandle_t s_host_task_hdl = NULL;
static TaskHandle_t s_driver_task_hdl = NULL;

static esp_pm_lock_handle_t s_usb_no_ls_lock = NULL;
static portMUX_TYPE s_usb_pm_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_usb_pm_lock_held = false;
static volatile bool s_host_installed = false;
static volatile bool s_host_desired_enabled = false;
static volatile bool s_host_active = false;
static volatile bool s_port_cycle_requested = false;
static volatile int64_t s_unopened_line_high_since_ms = 0;

static int64_t usb_now_ms(void) { return esp_timer_get_time() / 1000LL; }

static void set_usb_pm_lock(bool active) {
  bool do_acquire = false;
  bool do_release = false;

  portENTER_CRITICAL(&s_usb_pm_mux);
  if (active && !s_usb_pm_lock_held) {
    s_usb_pm_lock_held = true;
    do_acquire = true;
  } else if (!active && s_usb_pm_lock_held) {
    s_usb_pm_lock_held = false;
    do_release = true;
  }
  portEXIT_CRITICAL(&s_usb_pm_mux);

  if (do_acquire && s_usb_no_ls_lock != NULL) {
    (void)esp_pm_lock_acquire(s_usb_no_ls_lock);
  } else if (do_release && s_usb_no_ls_lock != NULL) {
    (void)esp_pm_lock_release(s_usb_no_ls_lock);
  }
}

static void suspend_usb_otg_phy_and_clock(void) {
  usb_wrap_ll_phy_enable_pad(&USB_WRAP, false);
  (void)gpio_sleep_sel_en(USB_OTG_DM_PIN);
  (void)gpio_sleep_sel_en(USB_OTG_DP_PIN);
  PERIPH_RCC_ATOMIC() {
    usb_wrap_ll_enable_bus_clock(false);
  }
}

static void resume_usb_otg_phy_and_clock(void) {
  PERIPH_RCC_ATOMIC() {
    usb_wrap_ll_enable_bus_clock(true);
  }
  (void)gpio_sleep_sel_dis(USB_OTG_DM_PIN);
  (void)gpio_sleep_sel_dis(USB_OTG_DP_PIN);
  usb_wrap_ll_phy_enable_pad(&USB_WRAP, true);
  vTaskDelay(1);
}

static bool is_active_bus_line_non_se0(void) {
  bool non_se0 = false;
  portENTER_CRITICAL(&s_usb_pm_mux);
  if (s_host_active && s_host_desired_enabled) {
    non_se0 =
        (usb_dwc_ll_hprt_get_pwr_line_status(USB_DWC_LL_GET_HW(0)) != 0U);
  }
  portEXIT_CRITICAL(&s_usb_pm_mux);
  return non_se0;
}

void usb_driver_set_host_enabled(bool enable) {
  if (enable) {
    set_usb_pm_lock(true);
  }

  portENTER_CRITICAL(&s_usb_pm_mux);
  s_host_desired_enabled = enable;
  portEXIT_CRITICAL(&s_usb_pm_mux);

  usb_host_client_handle_t client = s_client_hdl;
  if (client != NULL) {
    (void)usb_host_client_unblock(client);
  }
  if (s_host_installed) {
    (void)usb_host_lib_unblock();
  }
}

static TickType_t ms_to_ticks_min1(uint32_t ms) {
  if (ms == 0U) {
    return 0;
  }
  TickType_t ticks = pdMS_TO_TICKS(ms);
  return (ticks > 0) ? ticks : 1;
}

static uint32_t settings_settle_remaining_ms(const class_driver_t *driver_obj,
                                             int64_t now_ms) {
  if (driver_obj == NULL || !driver_obj->has_sent_settings_out) {
    return 0U;
  }
  int64_t elapsed = now_ms - driver_obj->last_settings_out_ms;
  if (elapsed < 0 || elapsed >= (int64_t)MIN_SETTINGS_WRITE_INTERVAL_MS) {
    return 0U;
  }
  return (uint32_t)((int64_t)MIN_SETTINGS_WRITE_INTERVAL_MS - elapsed);
}

static void notify_state_updated(void) {
  if (s_state_change_cb != NULL) {
    s_state_change_cb(s_state_change_ctx);
  }
}

/* ========================================================================== *
 * 1. Hypex 64-Byte HID Protocol Codec & State Cache                          *
 * ========================================================================== */

/**
 * @brief Copy and sanitize a raw USB filter-name byte slice into valid UTF-8.
 *
 * Stops at the first NUL byte, allows printable ASCII (0x20..0x7E) and valid
 * RFC 3629 multi-byte UTF-8 sequences, and replaces control or malformed bytes
 * with '?' so outbound WebSocket JSON frames never violate RFC 6455 UTF-8 rules.
 */
static void sanitize_filter_name_utf8(const uint8_t *src, size_t max_src_bytes,
                                      char *dst, size_t dst_size) {
  if (dst == NULL || dst_size == 0U) {
    return;
  }

  size_t out_idx = 0U;
  size_t out_cap = dst_size - 1U;
  size_t i = 0U;

  while (i < max_src_bytes && out_idx < out_cap) {
    uint8_t b0 = src[i];
    if (b0 == 0x00U) {
      break;
    }

    /* Printable ASCII */
    if (b0 >= 0x20U && b0 <= 0x7EU) {
      dst[out_idx++] = (char)b0;
      i++;
      continue;
    }

    /* 2-byte UTF-8: C2..DF, 80..BF */
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
      if ((i + 1U) < max_src_bytes && (out_idx + 2U) <= out_cap) {
        uint8_t b1 = src[i + 1U];
        if ((b1 & 0xC0U) == 0x80U) {
          dst[out_idx++] = (char)b0;
          dst[out_idx++] = (char)b1;
          i += 2U;
          continue;
        }
      }
      dst[out_idx++] = '?';
      i++;
      continue;
    }

    /* 3-byte UTF-8: E0..EF, excluding overlongs and UTF-16 surrogates */
    if (b0 >= 0xE0U && b0 <= 0xEFU) {
      if ((i + 2U) < max_src_bytes && (out_idx + 3U) <= out_cap) {
        uint8_t b1 = src[i + 1U];
        uint8_t b2 = src[i + 2U];
        bool valid_b1 = ((b1 & 0xC0U) == 0x80U) &&
                        !(b0 == 0xE0U && b1 < 0xA0U) &&
                        !(b0 == 0xEDU && b1 >= 0xA0U);
        if (valid_b1 && ((b2 & 0xC0U) == 0x80U)) {
          dst[out_idx++] = (char)b0;
          dst[out_idx++] = (char)b1;
          dst[out_idx++] = (char)b2;
          i += 3U;
          continue;
        }
      }
      dst[out_idx++] = '?';
      i++;
      continue;
    }

    /* 4-byte UTF-8: F0..F4, <= U+10FFFF */
    if (b0 >= 0xF0U && b0 <= 0xF4U) {
      if ((i + 3U) < max_src_bytes && (out_idx + 4U) <= out_cap) {
        uint8_t b1 = src[i + 1U];
        uint8_t b2 = src[i + 2U];
        uint8_t b3 = src[i + 3U];
        bool valid_b1 = ((b1 & 0xC0U) == 0x80U) &&
                        !(b0 == 0xF0U && b1 < 0x90U) &&
                        !(b0 == 0xF4U && b1 >= 0x90U);
        if (valid_b1 && ((b2 & 0xC0U) == 0x80U) && ((b3 & 0xC0U) == 0x80U)) {
          dst[out_idx++] = (char)b0;
          dst[out_idx++] = (char)b1;
          dst[out_idx++] = (char)b2;
          dst[out_idx++] = (char)b3;
          i += 4U;
          continue;
        }
      }
      dst[out_idx++] = '?';
      i++;
      continue;
    }

    /* Control characters (0x01..0x1F, 0x7F) or invalid UTF-8 bytes */
    dst[out_idx++] = '?';
    i++;
  }

  dst[out_idx] = '\0';
}

static void sanitize_shadow_reserved_bytes(uint8_t *buf) {
  buf[0] = HYPEX_REPORT_ID_STATE;
  buf[1] = 0x00;
  buf[5] = 0x00;
  buf[23] = 0x00;
  buf[26] = 0x00;
  buf[32] = 0x00;
  buf[33] = 0x00;
  buf[34] = 0x00;
}

static bool exported_amp_fields_differ(const uint8_t *a, const uint8_t *b) {
  bool common_diff = (a[3] != b[3]) || (a[4] != b[4]) ||
                     ((a[6] & 0x80U) != (b[6] & 0x80U));
  if (common_diff) {
    return true;
  }
  if (blind_test_should_mask_state()) {
    /* Suppress preset/source/EQ change broadcasts during active blind tests so
     * WebSocket frame counts never reveal whether X == A or X == B. */
    return false;
  }
  return (a[2] != b[2]) || ((a[12] & 0x1FU) != (b[12] & 0x1FU)) ||
         ((a[13] & 0x1FU) != (b[13] & 0x1FU)) ||
         ((a[14] & 0x1FU) != (b[14] & 0x1FU)) || (a[50] != b[50]);
}

static bool cache_hypex_state_buffer(const uint8_t *data,
                                     bool sync_shadow_settings) {
  ESP_LOGD(TAG_DRIVER, "Received Hypex state report:");
  ESP_LOG_BUFFER_HEX_LEVEL(TAG_DRIVER, data, HYPEX_PACKET_SIZE, ESP_LOG_DEBUG);

  bool state_changed = false;
  bool preset_changed = false;
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    bool first_valid = !s_has_valid_state;
    if (!first_valid && s_state_cache[2] != data[2]) {
      preset_changed = true;
    }
    if (first_valid || exported_amp_fields_differ(data, s_state_cache)) {
      state_changed = true;
    }
    if (first_valid || memcmp(data, s_state_cache, HYPEX_PACKET_SIZE) != 0) {
      memcpy(s_state_cache, data, HYPEX_PACKET_SIZE);
    }

    if (first_valid || sync_shadow_settings) {
      memcpy(s_shadow_settings, data, HYPEX_SETTINGS_PAYLOAD_LEN);
      sanitize_shadow_reserved_bytes(s_shadow_settings);
    }

    s_has_valid_state = true;
    if (s_dev_opened && !s_device_connected) {
      s_device_connected = true;
      state_changed = true;
    }
    xSemaphoreGive(s_state_mutex);
  }

  if (state_changed) {
    notify_state_updated();
  }
  return preset_changed;
}

static void build_hypex_settings_packet(uint8_t *packet) {
  /* Settings write packets carry bytes [0..43] of the shadow settings (keeping
   * display/dim/system config at [35..36]) while [44..63] telemetry is 0x00. */
  memset(packet, 0x00, HYPEX_PACKET_SIZE);
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    memcpy(packet, s_shadow_settings, HYPEX_SETTINGS_PAYLOAD_LEN);
    xSemaphoreGive(s_state_mutex);
  }
  sanitize_shadow_reserved_bytes(packet);
}

static void commit_shadow_settings(const uint8_t *packet) {
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    memcpy(s_shadow_settings, packet, HYPEX_SETTINGS_PAYLOAD_LEN);
    sanitize_shadow_reserved_bytes(s_shadow_settings);
    xSemaphoreGive(s_state_mutex);
  }
}

static void cache_filter_name(const uint8_t *data, size_t actual_bytes) {
  if (actual_bytes <= 2U) {
    return;
  }

  size_t payload_avail = actual_bytes - 2U;
  size_t max_copy = HYPEX_FILTER_NAME_MAX_LEN - 1U;
  if (payload_avail < max_copy) {
    max_copy = payload_avail;
  }

  char sanitized[HYPEX_FILTER_NAME_MAX_LEN];
  sanitize_filter_name_utf8(&data[2], max_copy, sanitized, sizeof(sanitized));

  bool changed = false;
  bool can_notify = false;
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    if (strcmp(sanitized, s_filter_name) != 0) {
      memcpy(s_filter_name, sanitized, sizeof(s_filter_name));
      changed = true;
    }
    can_notify = s_has_valid_state;
    xSemaphoreGive(s_state_mutex);
  }

  if (changed && !blind_test_should_mask_state()) {
    ESP_LOGI(TAG_CLASS, "Active DSP filter: \"%s\"", sanitized);
    if (can_notify) {
      notify_state_updated();
    }
  }
}

static void cache_device_info(const uint8_t *data, size_t actual_bytes) {
  if (actual_bytes < 16U) {
    return;
  }

  /* Verified against live Hypex USBPcap captures:
   * - FA253 (3-way): 06 12 05 06 32 03 ... 03 02 81 05 ...
   *     byte[5]=3 channels, byte[13]=2 analog inputs (XLR, RCA),
   *     byte[14] bit 0=1 (digital inputs SPDIF/AES/OPT/EXT present).
   * - FA251 (1-way): 06 11 05 06 24 01 ... 03 03 80 05 ...
   *     byte[5]=1 channel, byte[13]=3 analog inputs (XLR, RCA, High-Level),
   *     byte[14] bit 0=0 (no digital inputs). */
  uint8_t fw_minor = data[1];
  uint8_t fw_major = data[2];
  uint8_t channels = (data[5] <= 8U) ? data[5] : 0U;
  uint8_t analog_inputs = data[13];
  uint8_t input_flags = data[14];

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

  bool changed = false;
  bool can_notify = false;
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    if (s_amp_channels != channels || s_supported_sources_mask != mask) {
      s_amp_channels = channels;
      s_supported_sources_mask = mask;
      changed = true;
    }
    can_notify = s_has_valid_state;
    xSemaphoreGive(s_state_mutex);
  }

  ESP_LOGI(TAG_CLASS,
           "Hypex DSP capabilities: %u-ch, fw %u.%u, analog=%u, digital=%u "
           "(source_mask=0x%02X)",
           (unsigned)channels, (unsigned)fw_major, (unsigned)fw_minor,
           (unsigned)analog_inputs, (unsigned)(input_flags & 0x01U),
           (unsigned)mask);

  if (changed && can_notify) {
    notify_state_updated();
  }
}

static void clear_caches(void) {
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    memset(s_state_cache, 0x00, sizeof(s_state_cache));
    memset(s_shadow_settings, 0x00, sizeof(s_shadow_settings));
    memset(s_filter_name, 0x00, sizeof(s_filter_name));
    s_amp_channels = 0U;
    s_supported_sources_mask = HYPEX_SOURCE_MASK_ALL;
    s_has_valid_state = false;
    s_device_connected = false;
    xSemaphoreGive(s_state_mutex);
  }
}

static void encode_volume_in_packet(uint8_t *packet, int16_t volume_centi_db) {
  if (volume_centi_db < HYPEX_VOLUME_MIN_CENTI_DB) {
    volume_centi_db = HYPEX_VOLUME_MIN_CENTI_DB;
  } else if (volume_centi_db > HYPEX_VOLUME_MAX_CENTI_DB) {
    volume_centi_db = HYPEX_VOLUME_MAX_CENTI_DB;
  }
  uint16_t raw = (uint16_t)volume_centi_db;
  packet[3] = (uint8_t)(raw & 0xFFU);
  packet[4] = (uint8_t)((raw >> 8) & 0xFFU);
}

uint8_t usb_driver_get_supported_sources_mask(void) {
  uint8_t mask = HYPEX_SOURCE_MASK_ALL;
  if (s_state_mutex != NULL &&
      xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    mask = s_supported_sources_mask;
    xSemaphoreGive(s_state_mutex);
  }
  return (mask != 0U) ? mask : HYPEX_SOURCE_MASK_ALL;
}

bool usb_driver_is_source_supported(int source) {
  if (!usb_driver_is_valid_source(source)) {
    return false;
  }
  uint8_t mask = usb_driver_get_supported_sources_mask();
  return (mask & HYPEX_SOURCE_BIT(source)) != 0U;
}

void usb_driver_get_state(usb_amp_state_t *out_state) {
  if (out_state == NULL) {
    return;
  }
  memset(out_state, 0, sizeof(*out_state));
  out_state->supported_sources_mask = HYPEX_SOURCE_MASK_ALL;

  if (s_state_mutex != NULL &&
      xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    out_state->usb_connected = s_device_connected;
    out_state->has_valid_state = s_has_valid_state;
    out_state->amp_channels = s_amp_channels;
    out_state->supported_sources_mask = (s_supported_sources_mask != 0U)
                                            ? s_supported_sources_mask
                                            : HYPEX_SOURCE_MASK_ALL;
    if (s_has_valid_state) {
      out_state->preset = (preset_t)s_state_cache[2];
      int16_t centi_db =
          (int16_t)(((uint16_t)s_state_cache[4] << 8) | s_state_cache[3]);
      out_state->volume_centi_db = centi_db;
      out_state->volume_db = (float)centi_db / 100.0f;
      out_state->is_muted = (s_state_cache[6] & 0x80U) != 0;
      out_state->current_source = (input_source_t)s_state_cache[50];
      out_state->preset_source[0] = (input_source_t)(s_state_cache[12] & 0x0FU);
      out_state->preset_source[1] = (input_source_t)(s_state_cache[13] & 0x0FU);
      out_state->preset_source[2] = (input_source_t)(s_state_cache[14] & 0x0FU);
      out_state->is_eq_on[0] = (s_state_cache[12] & 0x10U) != 0;
      out_state->is_eq_on[1] = (s_state_cache[13] & 0x10U) != 0;
      out_state->is_eq_on[2] = (s_state_cache[14] & 0x10U) != 0;
    }
    memcpy(out_state->filter_name, s_filter_name,
           sizeof(out_state->filter_name));
    xSemaphoreGive(s_state_mutex);
  }
}

void usb_driver_get_filter_name(char *out_name, size_t max_len) {
  if (out_name == NULL || max_len == 0U) {
    return;
  }
  if (s_state_mutex != NULL &&
      xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    strncpy(out_name, s_filter_name, max_len - 1U);
    out_name[max_len - 1U] = '\0';
    xSemaphoreGive(s_state_mutex);
  } else {
    out_name[0] = '\0';
  }
}

void usb_driver_refresh_filter_name(void) {
  if (!s_dev_opened) {
    return;
  }
  s_request_filter_refresh = true;
  usb_host_client_handle_t client_hdl = s_client_hdl;
  if (client_hdl != NULL) {
    (void)usb_host_client_unblock(client_hdl);
  }
}

bool usb_driver_is_connected(void) { return s_device_connected; }

bool usb_driver_has_valid_state(void) { return s_has_valid_state; }

/* ========================================================================== *
 * 2. USB Interrupt Transfer & Command Queue Execution                        *
 * ========================================================================== */

static void in_transfer_callback(usb_transfer_t *transfer) {
  class_driver_t *driver_obj = (class_driver_t *)transfer->context;
  if (driver_obj != NULL) {
    driver_obj->in_inflight = false;
  }

  ESP_LOGD(TAG_DRIVER, "IN transfer callback (status=%d, bytes=%d)",
           (int)transfer->status, transfer->actual_num_bytes);

  if (transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
    if (driver_obj != NULL) {
      driver_obj->ep_in_recovery_count = 0U;
    }
    if (transfer->actual_num_bytes > 0) {
      uint8_t report_id = transfer->data_buffer[0];
      if (report_id == HYPEX_REPORT_ID_STATE) {
        if ((size_t)transfer->actual_num_bytes == HYPEX_PACKET_SIZE) {
          bool sync_shadow = true;
          if (driver_obj != NULL) {
            if ((driver_obj->actions & ACTION_GET_STATE) != 0U) {
              driver_obj->actions &= ~ACTION_GET_STATE;
              driver_obj->init_req_sent_once = false;
            }
            driver_obj->awaiting_state_ack = false;
            driver_obj->reopen_retries = 0U;
            driver_obj->reopen_addr = 0U;
            int64_t now_ms = usb_now_ms();
            bool in_settle_window =
                (settings_settle_remaining_ms(driver_obj, now_ms) > 0U);
            sync_shadow = !driver_obj->out_inflight && !in_settle_window &&
                          (uxQueueMessagesWaiting(s_command_queue) == 0U);
          }
          bool preset_changed =
              cache_hypex_state_buffer(transfer->data_buffer, sync_shadow);
          /* Official HFD re-queries 0x03 0x08 after preset switches; suppress
           * during blind tests so USB/UART/WS traffic stays indistinguishable. */
          if (preset_changed && driver_obj != NULL &&
              !blind_test_should_mask_state()) {
            driver_obj->actions |= ACTION_GET_FILTER_NAME;
            driver_obj->filter_req_retries = 0U;
            driver_obj->init_req_sent_once = false;
          }
        } else {
          ESP_LOGW(TAG_DRIVER,
                   "Ignoring truncated Hypex state packet (%d bytes).",
                   transfer->actual_num_bytes);
        }
      } else if (report_id == HYPEX_REPORT_ID_FILTER_NAME) {
        if (transfer->actual_num_bytes >= 3 &&
            (size_t)transfer->actual_num_bytes <= HYPEX_PACKET_SIZE) {
          if (driver_obj != NULL) {
            driver_obj->actions &= ~ACTION_GET_FILTER_NAME;
          }
          cache_filter_name(transfer->data_buffer,
                            (size_t)transfer->actual_num_bytes);
        } else {
          ESP_LOGW(TAG_DRIVER,
                   "Ignoring malformed filter name packet (%d bytes).",
                   transfer->actual_num_bytes);
        }
      } else if (report_id == HYPEX_REPORT_ID_DEVICE_INFO) {
        if (transfer->actual_num_bytes >= 16 &&
            (size_t)transfer->actual_num_bytes <= HYPEX_PACKET_SIZE) {
          if (driver_obj != NULL) {
            driver_obj->actions &= ~ACTION_GET_DEVICE_INFO;
            driver_obj->init_req_sent_once = false;
          }
          cache_device_info(transfer->data_buffer,
                            (size_t)transfer->actual_num_bytes);
        } else {
          ESP_LOGW(TAG_DRIVER,
                   "Ignoring truncated device info packet (%d bytes).",
                   transfer->actual_num_bytes);
        }
      } else {
        ESP_LOGD(TAG_DRIVER, "Unhandled HID packet (0x%02X, %d bytes).",
                 report_id, transfer->actual_num_bytes);
        ESP_LOG_BUFFER_HEX_LEVEL(TAG_DRIVER, transfer->data_buffer,
                                 (size_t)transfer->actual_num_bytes,
                                 ESP_LOG_DEBUG);
      }
    }
    return;
  }

  if (transfer->status == USB_TRANSFER_STATUS_NO_DEVICE ||
      transfer->status == USB_TRANSFER_STATUS_CANCELED) {
    if (driver_obj != NULL &&
        transfer->status == USB_TRANSFER_STATUS_NO_DEVICE) {
      driver_obj->device_gone_seen = true;
      driver_obj->actions &= ~ACTION_POLL;
    }
    return;
  }

  ESP_LOGW(TAG_DRIVER, "IN transfer error status: %d", (int)transfer->status);
  if (driver_obj != NULL) {
    driver_obj->ep_in_halted = true;
  }
}

static void out_transfer_callback(usb_transfer_t *transfer) {
  class_driver_t *driver_obj = (class_driver_t *)transfer->context;
  if (driver_obj != NULL) {
    driver_obj->out_inflight = false;
  }

  ESP_LOGD(TAG_DRIVER, "OUT transfer callback (status=%d, bytes=%d)",
           (int)transfer->status, transfer->actual_num_bytes);

  if (transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
    if (driver_obj != NULL) {
      driver_obj->ep_out_recovery_count = 0U;
    }
    return;
  }

  if (transfer->status == USB_TRANSFER_STATUS_NO_DEVICE ||
      transfer->status == USB_TRANSFER_STATUS_CANCELED) {
    if (driver_obj != NULL &&
        transfer->status == USB_TRANSFER_STATUS_NO_DEVICE) {
      driver_obj->device_gone_seen = true;
    }
    return;
  }

  ESP_LOGW(TAG_DRIVER, "OUT transfer error status: %d", (int)transfer->status);
  if (driver_obj != NULL) {
    driver_obj->ep_out_halted = true;
  }
}

static esp_err_t submit_out_packet(class_driver_t *driver_obj) {
  if (!s_dev_opened || driver_obj->dev_hdl == NULL ||
      driver_obj->device_gone_seen) {
    return ESP_ERR_NOT_FOUND;
  }
  if (driver_obj->out_inflight) {
    return ESP_ERR_NOT_FINISHED;
  }

  ESP_LOGD(TAG_DRIVER, "Submitting OUT packet:");
  ESP_LOG_BUFFER_HEX_LEVEL(TAG_DRIVER, driver_obj->out_transfer->data_buffer,
                           HYPEX_PACKET_SIZE, ESP_LOG_DEBUG);

  driver_obj->out_transfer->num_bytes = HYPEX_PACKET_SIZE;
  esp_err_t err = usb_host_transfer_submit(driver_obj->out_transfer);
  if (err != ESP_OK) {
    ESP_LOGW(TAG_DRIVER, "OUT transfer submit failed: %s",
             esp_err_to_name(err));
    if (err == ESP_ERR_INVALID_STATE) {
      driver_obj->ep_out_halted = true;
    }
    return err;
  }

  driver_obj->out_inflight = true;
  return ESP_OK;
}

esp_err_t usb_driver_enqueue_command(control_action_t command) {
  if (s_command_queue == NULL || !s_dev_opened) {
    ESP_LOGW(TAG_CLASS,
             "Dropping command %d: USB amplifier not open/connected.",
             (int)command.action);
    return ESP_ERR_INVALID_STATE;
  }

  switch (command.action) {
    case ACTION_SET_PRESET:
      if (command.value < PRESET_1 || command.value > PRESET_3) {
        ESP_LOGE(TAG_CLASS, "Invalid preset %d (expected 1..3).",
                 (int)command.value);
        return ESP_ERR_INVALID_ARG;
      }
      break;
    case ACTION_SET_VOLUME:
      if (command.value < HYPEX_VOLUME_MIN_CENTI_DB ||
          command.value > HYPEX_VOLUME_MAX_CENTI_DB) {
        ESP_LOGE(TAG_CLASS, "Invalid volume %d centi-dB (expected %d..%d).",
                 (int)command.value, HYPEX_VOLUME_MIN_CENTI_DB,
                 HYPEX_VOLUME_MAX_CENTI_DB);
        return ESP_ERR_INVALID_ARG;
      }
      break;
    case ACTION_SET_SOURCE_P1:
    case ACTION_SET_SOURCE_P2:
    case ACTION_SET_SOURCE_P3:
      if (!usb_driver_is_source_supported(command.value)) {
        ESP_LOGW(TAG_CLASS,
                 "Rejected unsupported input source %d (mask=0x%02X).",
                 (int)command.value,
                 (unsigned)usb_driver_get_supported_sources_mask());
        return ESP_ERR_INVALID_ARG;
      }
      break;
    case ACTION_SET_MUTE:
    case ACTION_SET_EQ_P1:
    case ACTION_SET_EQ_P2:
    case ACTION_SET_EQ_P3:
      command.value = (command.value != 0) ? 1 : 0;
      break;
    default:
      ESP_LOGE(TAG_CLASS, "Unknown command action %d.", (int)command.action);
      return ESP_ERR_INVALID_ARG;
  }

  if (xQueueSend(s_command_queue, &command, 0) != pdPASS) {
    ESP_LOGW(TAG_DRIVER, "Command queue full; dropping command %d.",
             (int)command.action);
    return ESP_ERR_TIMEOUT;
  }

  ESP_LOGD(TAG_DRIVER, "Enqueued command %d (value=%d).", (int)command.action,
           (int)command.value);

  usb_host_client_handle_t client_hdl = s_client_hdl;
  if (client_hdl != NULL) {
    (void)usb_host_client_unblock(client_hdl);
  }
  return ESP_OK;
}

static void prepare_command_packet(uint8_t *buf, control_action_t command) {
  build_hypex_settings_packet(buf);

  switch (command.action) {
    case ACTION_SET_PRESET:
      /* Decision #1: Switching presets ALWAYS preserves current volume */
      buf[2] = (uint8_t)command.value;
      break;

    case ACTION_SET_VOLUME:
      encode_volume_in_packet(buf, command.value);
      break;

    case ACTION_SET_MUTE: {
      const uint8_t mask = (1U << 7);
      if (command.value != 0) {
        buf[6] |= mask;
      } else {
        buf[6] &= (uint8_t)~mask;
      }
      break;
    }

    case ACTION_SET_SOURCE_P1:
    case ACTION_SET_SOURCE_P2:
    case ACTION_SET_SOURCE_P3: {
      size_t preset_idx =
          1U + (size_t)(command.action - ACTION_SET_SOURCE_P1); /* 1..3 */
      size_t byte_idx = 11U + preset_idx;
      buf[byte_idx] = (uint8_t)((buf[byte_idx] & 0xF0U) |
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
        buf[byte_idx] |= mask;
      } else {
        buf[byte_idx] &= (uint8_t)~mask;
      }
      break;
    }

    default:
      break;
  }
}

static void action_execute_command(class_driver_t *driver_obj) {
  if (driver_obj->out_inflight) {
    return;
  }

  control_action_t command;
  if (xQueuePeek(s_command_queue, &command, 0) != pdPASS) {
    return;
  }

  /* Coalesce consecutive volume slider updates so rapid drags jump straight to
   * the latest target volume without queue build-up. */
  if (command.action == ACTION_SET_VOLUME) {
    control_action_t popped;
    (void)xQueueReceive(s_command_queue, &popped, 0);
    command = popped;
    control_action_t next_cmd;
    while (xQueuePeek(s_command_queue, &next_cmd, 0) == pdPASS &&
           next_cmd.action == ACTION_SET_VOLUME) {
      (void)xQueueReceive(s_command_queue, &command, 0);
    }

    prepare_command_packet(driver_obj->out_transfer->data_buffer, command);
    if (submit_out_packet(driver_obj) == ESP_OK) {
      int64_t sent_ms = usb_now_ms();
      commit_shadow_settings(driver_obj->out_transfer->data_buffer);
      driver_obj->has_sent_settings_out = true;
      driver_obj->last_settings_out_ms = sent_ms;
      driver_obj->awaiting_state_ack = true;
      driver_obj->state_ack_start_ms = sent_ms;
      driver_obj->cmd_submit_retries = 0U;
      ESP_LOGD(TAG_DRIVER, "Dispatched coalesced volume (%d centi-dB).",
               (int)command.value);
    }
    return;
  }

  prepare_command_packet(driver_obj->out_transfer->data_buffer, command);
  esp_err_t err = submit_out_packet(driver_obj);
  if (err == ESP_OK) {
    control_action_t popped;
    (void)xQueueReceive(s_command_queue, &popped, 0);
    int64_t sent_ms = usb_now_ms();
    commit_shadow_settings(driver_obj->out_transfer->data_buffer);
    driver_obj->has_sent_settings_out = true;
    driver_obj->last_settings_out_ms = sent_ms;
    driver_obj->awaiting_state_ack = true;
    driver_obj->state_ack_start_ms = sent_ms;
    driver_obj->cmd_submit_retries = 0U;
    ESP_LOGD(TAG_DRIVER, "Dispatched command %d (value=%d).",
             (int)command.action, (int)command.value);
  } else {
    driver_obj->cmd_submit_retries++;
    if (driver_obj->cmd_submit_retries >= MAX_CMD_SUBMIT_RETRIES ||
        err == ESP_ERR_NOT_FOUND || err == ESP_ERR_INVALID_ARG) {
      control_action_t dropped;
      (void)xQueueReceive(s_command_queue, &dropped, 0);
      driver_obj->cmd_submit_retries = 0U;
      ESP_LOGW(TAG_DRIVER, "Dropping command %d after submit error: %s",
               (int)command.action, esp_err_to_name(err));
    } else {
      vTaskDelay(ms_to_ticks_min1(5U));
    }
  }
}

static esp_err_t action_request_device_info(class_driver_t *driver_obj) {
  ESP_LOGI(TAG_CLASS, "Requesting Hypex DSP capabilities (attempt %u)",
           (unsigned)(driver_obj->info_req_retries + 1U));
  memset(driver_obj->out_transfer->data_buffer, 0x00, HYPEX_PACKET_SIZE);
  driver_obj->out_transfer->data_buffer[0] = HYPEX_CMD_GET_INFO_0;
  driver_obj->out_transfer->data_buffer[1] = HYPEX_CMD_GET_INFO_1;
  return submit_out_packet(driver_obj);
}

static esp_err_t action_request_initial_state(class_driver_t *driver_obj) {
  ESP_LOGI(TAG_CLASS, "Requesting initial Hypex state (attempt %u)",
           (unsigned)(driver_obj->state_req_retries + 1U));
  memset(driver_obj->out_transfer->data_buffer, 0x00, HYPEX_PACKET_SIZE);
  driver_obj->out_transfer->data_buffer[0] = HYPEX_CMD_GET_STATE_0;
  driver_obj->out_transfer->data_buffer[1] = HYPEX_CMD_GET_STATE_1;
  return submit_out_packet(driver_obj);
}

static esp_err_t action_request_filter_name(class_driver_t *driver_obj) {
  ESP_LOGD(TAG_CLASS, "Requesting active DSP filter name (attempt %u)",
           (unsigned)(driver_obj->filter_req_retries + 1U));
  memset(driver_obj->out_transfer->data_buffer, 0x00, HYPEX_PACKET_SIZE);
  driver_obj->out_transfer->data_buffer[0] = HYPEX_CMD_GET_FILTER_0;
  driver_obj->out_transfer->data_buffer[1] = HYPEX_CMD_GET_FILTER_1;
  return submit_out_packet(driver_obj);
}

/* ========================================================================== *
 * 3. USB Host Library & Client Lifecycle Tasks                               *
 * ========================================================================== */

static void client_event_cb(const usb_host_client_event_msg_t *event_msg,
                            void *arg) {
  class_driver_t *driver_obj = (class_driver_t *)arg;
  switch (event_msg->event) {
    case USB_HOST_CLIENT_EVENT_NEW_DEV:
      s_unopened_line_high_since_ms = 0;
      if (!s_host_desired_enabled) {
        break;
      }
      driver_obj->pending_dev_addr = event_msg->new_dev.address;
      driver_obj->reopen_addr = 0U;
      driver_obj->reopen_retries = 0U;
      driver_obj->actions |= ACTION_OPEN_DEV;
      break;
    case USB_HOST_CLIENT_EVENT_DEV_GONE:
      driver_obj->reopen_addr = 0U;
      driver_obj->reopen_retries = 0U;
      if (driver_obj->dev_hdl == NULL ||
          event_msg->dev_gone.dev_hdl == driver_obj->dev_hdl) {
        driver_obj->device_gone_seen = true;
        driver_obj->actions |= ACTION_CLOSE_DEV;
      }
      break;
    default:
      break;
  }
}

static bool validate_hypex_descriptors(usb_device_handle_t dev_hdl) {
  const usb_device_desc_t *dev_desc = NULL;
  const usb_config_desc_t *cfg_desc = NULL;

  if (usb_host_get_device_descriptor(dev_hdl, &dev_desc) != ESP_OK ||
      dev_desc == NULL) {
    ESP_LOGE(TAG_CLASS, "Failed to read USB device descriptor.");
    return false;
  }

  if (usb_host_get_active_config_descriptor(dev_hdl, &cfg_desc) != ESP_OK ||
      cfg_desc == NULL) {
    ESP_LOGE(TAG_CLASS, "Failed to read active USB configuration descriptor.");
    return false;
  }

  ESP_LOGI(TAG_CLASS, "Enumerated USB device VID=0x%04X PID=0x%04X",
           dev_desc->idVendor, dev_desc->idProduct);

  const usb_intf_desc_t *intf_desc = usb_parse_interface_descriptor(
      cfg_desc, HYPEX_INTF_NUM, HYPEX_ALT_SETTING, NULL);
  if (intf_desc == NULL) {
    ESP_LOGW(TAG_CLASS, "Interface %u alt %u not found on USB device.",
             HYPEX_INTF_NUM, HYPEX_ALT_SETTING);
    return false;
  }

  const usb_ep_desc_t *ep_out = usb_parse_endpoint_descriptor_by_address(
      cfg_desc, HYPEX_INTF_NUM, HYPEX_ALT_SETTING, HYPEX_EP_OUT_ADDR, NULL);
  const usb_ep_desc_t *ep_in = usb_parse_endpoint_descriptor_by_address(
      cfg_desc, HYPEX_INTF_NUM, HYPEX_ALT_SETTING, HYPEX_EP_IN_ADDR, NULL);
  if (ep_out == NULL || ep_in == NULL) {
    ESP_LOGW(TAG_CLASS,
             "Required HID endpoints (OUT 0x%02X / IN 0x%02X) missing.",
             HYPEX_EP_OUT_ADDR, HYPEX_EP_IN_ADDR);
    return false;
  }

  uint16_t mps_out = USB_EP_DESC_GET_MPS(ep_out);
  uint16_t mps_in = USB_EP_DESC_GET_MPS(ep_in);
  if (mps_out == 0U || mps_in == 0U || (HYPEX_PACKET_SIZE % mps_in) != 0U) {
    ESP_LOGW(TAG_CLASS,
             "Incompatible endpoint MPS (OUT=%u, IN=%u for %u-byte reports).",
             (unsigned)mps_out, (unsigned)mps_in, (unsigned)HYPEX_PACKET_SIZE);
    return false;
  }

  return true;
}

static bool action_open_dev(class_driver_t *driver_obj) {
  if (driver_obj->dev_hdl != NULL) {
    ESP_LOGW(TAG_CLASS,
             "Ignoring NEW_DEV (addr %u): device addr %u already open.",
             driver_obj->pending_dev_addr, driver_obj->open_dev_addr);
    return false;
  }

  uint8_t addr = driver_obj->pending_dev_addr;
  if (addr == 0U) {
    return false;
  }

  ESP_LOGI(TAG_CLASS, "Opening USB device at address %u", addr);
  usb_device_handle_t dev_hdl = NULL;
  esp_err_t err =
      usb_host_device_open(driver_obj->client_hdl, addr, &dev_hdl);
  if (err != ESP_OK || dev_hdl == NULL) {
    ESP_LOGW(TAG_CLASS, "usb_host_device_open(addr=%u) failed: %s", addr,
             esp_err_to_name(err));
    return false;
  }

  if (!validate_hypex_descriptors(dev_hdl)) {
    (void)usb_host_device_close(driver_obj->client_hdl, dev_hdl);
    return false;
  }

  err = usb_host_interface_claim(driver_obj->client_hdl, dev_hdl,
                                 HYPEX_INTF_NUM, HYPEX_ALT_SETTING);
  if (err != ESP_OK) {
    ESP_LOGW(TAG_CLASS, "usb_host_interface_claim failed: %s",
             esp_err_to_name(err));
    (void)usb_host_device_close(driver_obj->client_hdl, dev_hdl);
    return false;
  }

  clear_caches();
  xQueueReset(s_command_queue);

  driver_obj->dev_hdl = dev_hdl;
  driver_obj->open_dev_addr = addr;
  driver_obj->pending_dev_addr = 0U;
  driver_obj->interface_claimed = true;
  driver_obj->out_inflight = false;
  driver_obj->in_inflight = false;
  driver_obj->ep_out_halted = false;
  driver_obj->ep_in_halted = false;
  driver_obj->device_gone_seen = false;
  driver_obj->awaiting_state_ack = false;
  driver_obj->has_sent_settings_out = false;
  driver_obj->last_settings_out_ms = 0;
  driver_obj->last_init_req_ms = 0;
  driver_obj->init_req_sent_once = false;
  driver_obj->info_req_retries = 0U;
  driver_obj->state_req_retries = 0U;
  driver_obj->filter_req_retries = 0U;
  driver_obj->ep_out_recovery_count = 0U;
  driver_obj->ep_in_recovery_count = 0U;
  driver_obj->cmd_submit_retries = 0U;

  driver_obj->in_transfer->device_handle = dev_hdl;
  driver_obj->out_transfer->device_handle = dev_hdl;
  s_dev_opened = true;
  return true;
}

static void action_close_dev(class_driver_t *driver_obj) {
  bool was_connected = s_device_connected || s_has_valid_state;
  s_device_connected = false;
  xQueueReset(s_command_queue);

  if (driver_obj->dev_hdl != NULL) {
    ESP_LOGI(TAG_CLASS, "Closing USB device at address %u",
             driver_obj->open_dev_addr);

    if (driver_obj->interface_claimed) {
      /* Halt & flush both endpoints and drain pending client URB completions so
       * usb_host_interface_release() never fails with ESP_ERR_INVALID_STATE. */
      (void)usb_host_endpoint_halt(driver_obj->dev_hdl, HYPEX_EP_OUT_ADDR);
      (void)usb_host_endpoint_flush(driver_obj->dev_hdl, HYPEX_EP_OUT_ADDR);
      (void)usb_host_endpoint_halt(driver_obj->dev_hdl, HYPEX_EP_IN_ADDR);
      (void)usb_host_endpoint_flush(driver_obj->dev_hdl, HYPEX_EP_IN_ADDR);
      (void)usb_host_client_handle_events(driver_obj->client_hdl, 0);

      esp_err_t rel_err = usb_host_interface_release(
          driver_obj->client_hdl, driver_obj->dev_hdl, HYPEX_INTF_NUM);
      if (rel_err != ESP_OK) {
        ESP_LOGW(TAG_CLASS, "usb_host_interface_release returned %s",
                 esp_err_to_name(rel_err));
      }
      driver_obj->interface_claimed = false;
    }

    esp_err_t close_err =
        usb_host_device_close(driver_obj->client_hdl, driver_obj->dev_hdl);
    if (close_err != ESP_OK) {
      ESP_LOGW(TAG_CLASS, "usb_host_device_close returned %s",
               esp_err_to_name(close_err));
    }
  }

  driver_obj->in_transfer->device_handle = NULL;
  driver_obj->out_transfer->device_handle = NULL;
  driver_obj->dev_hdl = NULL;
  s_dev_opened = false;
  driver_obj->open_dev_addr = 0U;
  driver_obj->out_inflight = false;
  driver_obj->in_inflight = false;
  driver_obj->ep_out_halted = false;
  driver_obj->ep_in_halted = false;
  driver_obj->device_gone_seen = false;
  driver_obj->awaiting_state_ack = false;
  driver_obj->has_sent_settings_out = false;
  driver_obj->last_settings_out_ms = 0;
  driver_obj->last_init_req_ms = 0;
  driver_obj->init_req_sent_once = false;

  clear_caches();
  if (!s_host_desired_enabled && s_host_installed) {
    (void)usb_host_lib_unblock();
  }
  if (was_connected) {
    notify_state_updated();
  }
}

static void recover_halted_endpoint(class_driver_t *driver_obj,
                                    uint8_t ep_addr, bool *halted_flag,
                                    uint8_t *retry_counter) {
  if (!(*halted_flag)) {
    return;
  }
  *halted_flag = false;

  if (driver_obj->dev_hdl == NULL || driver_obj->device_gone_seen ||
      (driver_obj->actions & ACTION_CLOSE_DEV) != 0U) {
    return;
  }

  (*retry_counter)++;
  if (*retry_counter > MAX_EP_RECOVERY_RETRIES) {
    ESP_LOGE(TAG_DRIVER,
             "Endpoint 0x%02X recovery exceeded %u attempts; closing device.",
             ep_addr, (unsigned)MAX_EP_RECOVERY_RETRIES);
    driver_obj->actions |= ACTION_CLOSE_DEV;
    return;
  }

  ESP_LOGW(TAG_DRIVER, "Clearing halted endpoint 0x%02X (attempt %u)", ep_addr,
           (unsigned)(*retry_counter));
  (void)usb_host_endpoint_halt(driver_obj->dev_hdl, ep_addr);
  (void)usb_host_endpoint_flush(driver_obj->dev_hdl, ep_addr);
  esp_err_t err = usb_host_endpoint_clear(driver_obj->dev_hdl, ep_addr);
  if (err != ESP_OK) {
    ESP_LOGW(TAG_DRIVER, "usb_host_endpoint_clear(0x%02X) failed: %s", ep_addr,
             esp_err_to_name(err));
  }
  vTaskDelay(ms_to_ticks_min1(10U));
}

static TickType_t compute_client_wait_ticks(const class_driver_t *driver_obj) {
  const TickType_t idle_ticks = ms_to_ticks_min1(CLIENT_IDLE_WAIT_MS);
  int64_t now_ms = usb_now_ms();

  if (!s_host_desired_enabled && driver_obj->dev_hdl != NULL) {
    return 0;
  }
  if ((driver_obj->actions & (ACTION_CLOSE_DEV | ACTION_OPEN_DEV)) != 0U) {
    return 0;
  }
  if (s_request_filter_refresh && driver_obj->dev_hdl != NULL &&
      !driver_obj->device_gone_seen) {
    return 0;
  }
  if (driver_obj->ep_in_halted || driver_obj->ep_out_halted) {
    return 0;
  }
  if ((driver_obj->actions & ACTION_POLL) != 0U && !driver_obj->in_inflight &&
      !driver_obj->device_gone_seen) {
    return 0;
  }
  if (driver_obj->dev_hdl == NULL && driver_obj->actions == 0U) {
    if (!s_host_active || !s_host_desired_enabled) {
      /* Sleep indefinitely (0 Hz) while the amplifier mains relay and USB-OTG
       * PHY/clock are gated off in standby. */
      return portMAX_DELAY;
    }
    if (driver_obj->reopen_addr != 0U) {
      int64_t rem_ms = driver_obj->reopen_due_ms - now_ms;
      return (rem_ms <= 0) ? 0 : ms_to_ticks_min1((uint32_t)rem_ms);
    }
    /* While relay is ON (Light Sleep already inhibited), wake gently at 4 Hz
     * until enumeration completes so stuck-attach bus recovery can trigger. */
    return ms_to_ticks_min1(USB_ATTACH_POLL_INTERVAL_MS);
  }

  TickType_t wait_ticks = idle_ticks;

  if (!driver_obj->out_inflight && !driver_obj->device_gone_seen &&
      driver_obj->dev_hdl != NULL) {
    bool get_info_pending =
        (driver_obj->actions & ACTION_GET_DEVICE_INFO) != 0U;
    bool get_state_pending =
        !get_info_pending && ((driver_obj->actions & ACTION_GET_STATE) != 0U);
    bool get_filter_pending =
        !get_info_pending && !get_state_pending &&
        ((driver_obj->actions & ACTION_GET_FILTER_NAME) != 0U) &&
        s_has_valid_state && !driver_obj->awaiting_state_ack &&
        (uxQueueMessagesWaiting(s_command_queue) == 0U);

    if (get_info_pending || get_state_pending || get_filter_pending) {
      if (!driver_obj->init_req_sent_once) {
        return 0;
      }
      int64_t elapsed_ms = now_ms - driver_obj->last_init_req_ms;
      if (elapsed_ms >= (int64_t)INIT_REQ_RETRY_INTERVAL_MS) {
        return 0;
      }
      TickType_t rem =
          ms_to_ticks_min1((uint32_t)((int64_t)INIT_REQ_RETRY_INTERVAL_MS - elapsed_ms));
      if (rem < wait_ticks) {
        wait_ticks = rem;
      }
    }

    if ((driver_obj->actions & ACTION_TRANSFER) != 0U && s_has_valid_state &&
        uxQueueMessagesWaiting(s_command_queue) > 0U) {
      uint32_t settle_rem_ms = settings_settle_remaining_ms(driver_obj, now_ms);
      uint32_t ack_rem_ms = 0U;
      if (driver_obj->awaiting_state_ack) {
        int64_t ack_elapsed_ms = now_ms - driver_obj->state_ack_start_ms;
        if (ack_elapsed_ms >= 0 &&
            ack_elapsed_ms < (int64_t)STATE_ACK_TIMEOUT_MS) {
          ack_rem_ms =
              (uint32_t)((int64_t)STATE_ACK_TIMEOUT_MS - ack_elapsed_ms);
        }
      }
      uint32_t cmd_wait_ms =
          (settle_rem_ms > ack_rem_ms) ? settle_rem_ms : ack_rem_ms;
      if (cmd_wait_ms == 0U) {
        return 0;
      }
      TickType_t cmd_wait = ms_to_ticks_min1(cmd_wait_ms);
      if (cmd_wait < wait_ticks) {
        wait_ticks = cmd_wait;
      }
    }
  }

  return wait_ticks;
}

static void cycle_root_port_power(void) {
  s_port_cycle_requested = false;
  ESP_LOGW(TAG_HOST, "Cycling USB root port power to recover bus state...");

  uint32_t event_flags = 0;
  (void)usb_host_lib_handle_events(0, &event_flags);

  if (usb_host_lib_set_root_port_power(false) == ESP_OK) {
    for (int i = 0; i < 20; i++) {
      (void)usb_host_lib_handle_events(ms_to_ticks_min1(25U), &event_flags);
      usb_host_lib_info_t info = {0};
      if (usb_host_lib_info(&info) == ESP_OK && info.num_devices == 0) {
        (void)usb_host_lib_handle_events(0, &event_flags);
        break;
      }
    }
    vTaskDelay(ms_to_ticks_min1(60U));
    if (s_host_desired_enabled) {
      esp_err_t on_err = usb_host_lib_set_root_port_power(true);
      if (on_err != ESP_OK) {
        ESP_LOGE(TAG_HOST, "Failed to re-enable USB root port power: %s",
                 esp_err_to_name(on_err));
      }
    }
  }

  s_unopened_line_high_since_ms = usb_now_ms();
}

static void usb_host_lib_task(void *arg) {
  SemaphoreHandle_t installed_sem = (SemaphoreHandle_t)arg;
  ESP_LOGI(TAG_HOST, "Installing USB Host Library (relay-gated)");

  usb_host_config_t host_config = {
      .skip_phy_setup = false,
      .root_port_unpowered = true,
      .intr_flags = ESP_INTR_FLAG_LEVEL1,
  };
  ESP_ERROR_CHECK(usb_host_install(&host_config));

  /* Start with FSLS analog PHY pads & USB_WRAP clock gated off in standby
   * until the amplifier mains relay is energized. */
  suspend_usb_otg_phy_and_clock();
  s_host_active = false;
  s_host_installed = true;

  xSemaphoreGive(installed_sem);
  vTaskDelay(ms_to_ticks_min1(10U));

  while (1) {
    while (s_host_desired_enabled != s_host_active) {
      if (s_host_desired_enabled) {
        ESP_LOGI(TAG_HOST,
                 "Relay ON -> enabling USB-OTG PHY, clock, and root port");
        set_usb_pm_lock(true);
        resume_usb_otg_phy_and_clock();
        esp_err_t pwr_err = usb_host_lib_set_root_port_power(true);
        if (pwr_err != ESP_OK) {
          ESP_LOGE(TAG_HOST, "Failed to enable USB root port power: %s",
                   esp_err_to_name(pwr_err));
        }

        portENTER_CRITICAL(&s_usb_pm_mux);
        s_unopened_line_high_since_ms = 0;
        s_port_cycle_requested = false;
        s_host_active = true;
        portEXIT_CRITICAL(&s_usb_pm_mux);

        usb_host_client_handle_t client = s_client_hdl;
        if (client != NULL) {
          (void)usb_host_client_unblock(client);
        }
      } else {
        ESP_LOGI(TAG_HOST,
                 "Relay OFF -> powering down USB-OTG root port and PHY");
        portENTER_CRITICAL(&s_usb_pm_mux);
        s_host_active = false;
        s_port_cycle_requested = false;
        s_unopened_line_high_since_ms = 0;
        portEXIT_CRITICAL(&s_usb_pm_mux);

        uint32_t drain_flags = 0;
        (void)usb_host_lib_handle_events(0, &drain_flags);
        esp_err_t off_err = usb_host_lib_set_root_port_power(false);
        if (off_err != ESP_OK && off_err != ESP_ERR_INVALID_STATE) {
          ESP_LOGW(TAG_HOST, "usb_host_lib_set_root_port_power(false): %s",
                   esp_err_to_name(off_err));
        }

        usb_host_client_handle_t client = s_client_hdl;
        if (client != NULL) {
          (void)usb_host_client_unblock(client);
        }

        for (int i = 0; i < 40; i++) {
          (void)usb_host_lib_handle_events(ms_to_ticks_min1(15U), &drain_flags);
          usb_host_lib_info_t info = {0};
          if (!s_dev_opened && usb_host_lib_info(&info) == ESP_OK &&
              info.num_devices == 0) {
            (void)usb_host_lib_handle_events(0, &drain_flags);
            break;
          }
        }

        suspend_usb_otg_phy_and_clock();
        if (!s_host_desired_enabled) {
          set_usb_pm_lock(false);
        }
      }
    }

    if (s_host_active && s_host_desired_enabled && s_port_cycle_requested &&
        !s_dev_opened) {
      cycle_root_port_power();
    }

    if (s_host_desired_enabled != s_host_active) {
      continue;
    }

    uint32_t event_flags = 0;
    esp_err_t err = usb_host_lib_handle_events(portMAX_DELAY, &event_flags);
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
      ESP_LOGE(TAG_HOST, "usb_host_lib_handle_events error: %s",
               esp_err_to_name(err));
    }
    if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
      ESP_LOGI(TAG_HOST, "No more USB clients registered");
    }
    if (event_flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) {
      ESP_LOGD(TAG_HOST, "All USB devices freed");
    }
  }
}

static void usb_driver_task(void *arg) {
  (void)arg;
  ESP_LOGI(TAG_DRIVER, "Starting Hypex USB class driver task");

  class_driver_t driver_obj = {0};

  usb_host_client_config_t client_config = {
      .is_synchronous = false,
      .max_num_event_msg = CLIENT_NUM_EVENT_MSG,
      .async =
          {
              .client_event_callback = client_event_cb,
              .callback_arg = &driver_obj,
          },
  };
  ESP_ERROR_CHECK(
      usb_host_client_register(&client_config, &driver_obj.client_hdl));
  s_client_hdl = driver_obj.client_hdl;

  /* Allocate interrupt OUT (0x01) transfer */
  ESP_ERROR_CHECK(usb_host_transfer_alloc(HYPEX_PACKET_SIZE, 0,
                                          &driver_obj.out_transfer));
  driver_obj.out_transfer->bEndpointAddress = HYPEX_EP_OUT_ADDR;
  driver_obj.out_transfer->callback = out_transfer_callback;
  driver_obj.out_transfer->context = &driver_obj;
  driver_obj.out_transfer->num_bytes = HYPEX_PACKET_SIZE;

  /* Allocate interrupt IN (0x81) transfer */
  ESP_ERROR_CHECK(
      usb_host_transfer_alloc(HYPEX_PACKET_SIZE, 0, &driver_obj.in_transfer));
  driver_obj.in_transfer->bEndpointAddress = HYPEX_EP_IN_ADDR;
  driver_obj.in_transfer->callback = in_transfer_callback;
  driver_obj.in_transfer->context = &driver_obj;
  driver_obj.in_transfer->num_bytes = HYPEX_PACKET_SIZE;

  while (1) {
    if (!s_host_desired_enabled) {
      driver_obj.reopen_addr = 0U;
      driver_obj.reopen_retries = 0U;
      driver_obj.actions &= ~ACTION_OPEN_DEV;
      if (driver_obj.dev_hdl != NULL) {
        driver_obj.device_gone_seen = true;
        driver_obj.actions |= ACTION_CLOSE_DEV;
      }
    }

    TickType_t wait_ticks = compute_client_wait_ticks(&driver_obj);
    (void)usb_host_client_handle_events(driver_obj.client_hdl, wait_ticks);

    if (!s_host_desired_enabled) {
      driver_obj.reopen_addr = 0U;
      driver_obj.reopen_retries = 0U;
      driver_obj.actions &= ~ACTION_OPEN_DEV;
      if (driver_obj.dev_hdl != NULL) {
        driver_obj.device_gone_seen = true;
        driver_obj.actions |= ACTION_CLOSE_DEV;
      }
    }

    /* 1. Always process CLOSE before OPEN so rapid VBUS/relay bounces never
     *    overwrite an active handle or leak HCD channels. */
    if ((driver_obj.actions & ACTION_CLOSE_DEV) != 0U) {
      uint32_t keep_open =
          s_host_desired_enabled ? (driver_obj.actions & ACTION_OPEN_DEV) : 0U;
      bool non_detach_close = s_host_desired_enabled &&
                              !driver_obj.device_gone_seen &&
                              driver_obj.open_dev_addr != 0U &&
                              keep_open == 0U;
      bool schedule_reopen =
          non_detach_close && driver_obj.reopen_retries < MAX_DEV_REOPEN_RETRIES;
      uint8_t prev_addr = driver_obj.open_dev_addr;
      action_close_dev(&driver_obj);
      driver_obj.actions = keep_open;
      if (schedule_reopen) {
        driver_obj.reopen_addr = prev_addr;
        driver_obj.reopen_due_ms =
            usb_now_ms() + (int64_t)USB_REOPEN_BACKOFF_MS;
        driver_obj.reopen_retries++;
        ESP_LOGW(TAG_DRIVER,
                 "Scheduled USB reopen for addr %u in %u ms (attempt %u/%u).",
                 (unsigned)prev_addr, (unsigned)USB_REOPEN_BACKOFF_MS,
                 (unsigned)driver_obj.reopen_retries,
                 (unsigned)MAX_DEV_REOPEN_RETRIES);
      } else if (non_detach_close) {
        driver_obj.reopen_retries = 0U;
        s_port_cycle_requested = true;
        (void)usb_host_lib_unblock();
        ESP_LOGW(TAG_DRIVER,
                 "USB reopen retries exhausted; requesting root-port reset.");
      }
      continue;
    }

    /* Re-probe an attached USB device if an EMI error closed dev_hdl while
     * VBUS remained energized (no physical detach/NEW_DEV event). */
    if (s_host_desired_enabled && driver_obj.dev_hdl == NULL &&
        driver_obj.reopen_addr != 0U &&
        usb_now_ms() >= driver_obj.reopen_due_ms) {
      uint8_t addr_list[4] = {0};
      int num_devs = 0;
      uint8_t target_addr = 0U;
      if (usb_host_device_addr_list_fill(4, addr_list, &num_devs) == ESP_OK &&
          num_devs > 0) {
        target_addr = addr_list[0];
        for (int i = 0; i < num_devs; i++) {
          if (addr_list[i] == driver_obj.reopen_addr) {
            target_addr = addr_list[i];
            break;
          }
        }
      }
      driver_obj.reopen_addr = 0U;
      if (target_addr != 0U) {
        driver_obj.pending_dev_addr = target_addr;
        driver_obj.actions |= ACTION_OPEN_DEV;
      } else {
        driver_obj.reopen_retries = 0U;
      }
    }

    if (s_host_desired_enabled &&
        (driver_obj.actions & ACTION_OPEN_DEV) != 0U) {
      driver_obj.actions &= ~ACTION_OPEN_DEV;
      s_request_filter_refresh = false;
      if (action_open_dev(&driver_obj)) {
        driver_obj.actions |=
            (ACTION_POLL | ACTION_GET_DEVICE_INFO | ACTION_GET_STATE |
             ACTION_GET_FILTER_NAME | ACTION_TRANSFER);
      }
    }

    /* Recover if an attached amplifier pulls D+ high for >= 2.5 s without
     * completing initial descriptor enumeration (e.g. USB suspend wake). */
    if (driver_obj.dev_hdl == NULL &&
        (driver_obj.actions & ACTION_OPEN_DEV) == 0U &&
        driver_obj.reopen_addr == 0U && !s_port_cycle_requested) {
      if (is_active_bus_line_non_se0()) {
        int64_t check_ms = usb_now_ms();
        if (s_unopened_line_high_since_ms == 0) {
          s_unopened_line_high_since_ms = check_ms;
        } else if ((check_ms - s_unopened_line_high_since_ms) >=
                   (int64_t)USB_STUCK_ATTACH_RESET_MS) {
          s_unopened_line_high_since_ms = check_ms;
          s_port_cycle_requested = true;
          (void)usb_host_lib_unblock();
        }
      } else {
        s_unopened_line_high_since_ms = 0;
      }
    } else {
      s_unopened_line_high_since_ms = 0;
    }

    if (s_request_filter_refresh) {
      s_request_filter_refresh = false;
      if (driver_obj.dev_hdl != NULL && !driver_obj.device_gone_seen &&
          !blind_test_should_mask_state()) {
        driver_obj.actions |= ACTION_GET_FILTER_NAME;
        driver_obj.filter_req_retries = 0U;
        driver_obj.init_req_sent_once = false;
      }
    }

    /* 2. Recover halted pipes on STALL or transient EMI bus error */
    recover_halted_endpoint(&driver_obj, HYPEX_EP_OUT_ADDR,
                            &driver_obj.ep_out_halted,
                            &driver_obj.ep_out_recovery_count);
    recover_halted_endpoint(&driver_obj, HYPEX_EP_IN_ADDR,
                            &driver_obj.ep_in_halted,
                            &driver_obj.ep_in_recovery_count);
    if ((driver_obj.actions & ACTION_CLOSE_DEV) != 0U) {
      continue;
    }

    /* 3. Keep IN 0x81 interrupt poll armed before issuing OUT requests so fast
     *    device responses are captured immediately. */
    if ((driver_obj.actions & ACTION_POLL) != 0U && !driver_obj.in_inflight &&
        !driver_obj.device_gone_seen && driver_obj.dev_hdl != NULL) {
      driver_obj.in_transfer->num_bytes = HYPEX_PACKET_SIZE;
      esp_err_t poll_err = usb_host_transfer_submit(driver_obj.in_transfer);
      if (poll_err == ESP_OK) {
        driver_obj.in_inflight = true;
      } else {
        ESP_LOGW(TAG_DRIVER, "IN polling submit failed: %s",
                 esp_err_to_name(poll_err));
        driver_obj.ep_in_halted = true;
      }
    }

    /* 4. Expire 0x05 state-ack pacing window if the DSP suppressed a duplicate
     *    report on an idempotent command. */
    int64_t now_ms = usb_now_ms();
    if (driver_obj.awaiting_state_ack &&
        (now_ms - driver_obj.state_ack_start_ms) >=
            (int64_t)STATE_ACK_TIMEOUT_MS) {
      driver_obj.awaiting_state_ack = false;
    }

    /* 5. Dispatch at most one OUT transfer when OUT 0x01 is idle */
    if (!driver_obj.out_inflight && !driver_obj.device_gone_seen &&
        driver_obj.dev_hdl != NULL) {
      bool init_due = !driver_obj.init_req_sent_once ||
                      ((now_ms - driver_obj.last_init_req_ms) >=
                       (int64_t)INIT_REQ_RETRY_INTERVAL_MS);
      bool settings_write_due =
          (settings_settle_remaining_ms(&driver_obj, now_ms) == 0U);
      UBaseType_t queued_cmds = uxQueueMessagesWaiting(s_command_queue);

      if ((driver_obj.actions & ACTION_GET_DEVICE_INFO) != 0U && init_due) {
        if (driver_obj.info_req_retries >= MAX_INFO_REQ_RETRIES) {
          ESP_LOGW(TAG_CLASS,
                   "Hypex DSP capability query timed out; allowing all sources.");
          driver_obj.actions &= ~ACTION_GET_DEVICE_INFO;
          driver_obj.init_req_sent_once = false;
        } else if (action_request_device_info(&driver_obj) == ESP_OK) {
          driver_obj.info_req_retries++;
          driver_obj.init_req_sent_once = true;
          driver_obj.last_init_req_ms = now_ms;
        }
      } else if ((driver_obj.actions & ACTION_GET_STATE) != 0U && init_due) {
        if (driver_obj.state_req_retries >= MAX_STATE_REQ_RETRIES) {
          ESP_LOGE(TAG_CLASS,
                   "Hypex initial state timed out after %u attempts; closing.",
                   (unsigned)MAX_STATE_REQ_RETRIES);
          driver_obj.actions |= ACTION_CLOSE_DEV;
        } else if (action_request_initial_state(&driver_obj) == ESP_OK) {
          driver_obj.state_req_retries++;
          driver_obj.init_req_sent_once = true;
          driver_obj.last_init_req_ms = now_ms;
        }
      } else if ((driver_obj.actions & ACTION_TRANSFER) != 0U &&
                 s_has_valid_state && !driver_obj.awaiting_state_ack &&
                 settings_write_due && queued_cmds > 0U) {
        action_execute_command(&driver_obj);
      } else if ((driver_obj.actions & ACTION_GET_FILTER_NAME) != 0U &&
                 s_has_valid_state && !driver_obj.awaiting_state_ack &&
                 queued_cmds == 0U && init_due) {
        if (driver_obj.filter_req_retries >= MAX_FILTER_REQ_RETRIES) {
          ESP_LOGW(TAG_CLASS,
                   "DSP filter name request timed out; continuing without name.");
          driver_obj.actions &= ~ACTION_GET_FILTER_NAME;
        } else if (action_request_filter_name(&driver_obj) == ESP_OK) {
          driver_obj.filter_req_retries++;
          driver_obj.init_req_sent_once = true;
          driver_obj.last_init_req_ms = now_ms;
        }
      }
    }
  }
}

esp_err_t usb_driver_init(usb_state_change_cb_t on_state_change, void *cb_ctx) {
  s_state_change_cb = on_state_change;
  s_state_change_ctx = cb_ctx;

  s_command_queue =
      xQueueCreateStatic(COMMAND_QUEUE_LENGTH, sizeof(control_action_t),
                         s_command_queue_storage, &s_command_queue_buf);
  s_state_mutex = xSemaphoreCreateMutexStatic(&s_state_mutex_buf);
  s_host_installed_sem =
      xSemaphoreCreateBinaryStatic(&s_host_installed_sem_buf);

  if (s_command_queue == NULL || s_state_mutex == NULL ||
      s_host_installed_sem == NULL) {
    return ESP_ERR_NO_MEM;
  }

  (void)esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "usb_otg",
                           &s_usb_no_ls_lock);

  s_dev_opened = false;
  s_device_connected = false;
  s_has_valid_state = false;
  clear_caches();
  return ESP_OK;
}

esp_err_t usb_driver_start(UBaseType_t host_lib_prio,
                           UBaseType_t class_driver_prio,
                           BaseType_t core_id) {
  /* Keep USB Host library task at >= class driver priority on the same core so
   * bus-level pipe flush / DEV_GONE processing completes atomically. */
  if (host_lib_prio < class_driver_prio) {
    host_lib_prio = class_driver_prio;
  }

  BaseType_t created = xTaskCreatePinnedToCore(
      usb_host_lib_task, "usb_host", 4096, s_host_installed_sem, host_lib_prio,
      &s_host_task_hdl, core_id);
  if (created != pdTRUE) {
    return ESP_ERR_NO_MEM;
  }

  xSemaphoreTake(s_host_installed_sem, portMAX_DELAY);

  created =
      xTaskCreatePinnedToCore(usb_driver_task, "usb_driver", 4096, NULL,
                              class_driver_prio, &s_driver_task_hdl, core_id);
  return (created == pdTRUE) ? ESP_OK : ESP_ERR_NO_MEM;
}
