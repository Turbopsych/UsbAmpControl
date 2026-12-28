#include "usb_driver.h"

#include <stdatomic.h>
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
#include "hypex_codec.h"
#include "power_control.h"
#include "usb/usb_host.h"
#include "utf8_sanitize.h"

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

#define CLIENT_IDLE_WAIT_MS 100U
#define STATE_ACK_TIMEOUT_MS 40U
/* On Hypex FusionAmps (verified on FA253 fw 5.6), every OUT 0x05 settings
 * write triggers an immediate +2.3 ms USB echo followed +135.5 ms later by the
 * DSP-committed IN 0x05 report. Enforcing a 150 ms minimum interval between
 * OUT 0x05 writes prevents overlapping mid-commit writes from reverting state
 * while coalescing rapid volume bursts inside s_command_queue. */
#define MIN_SETTINGS_WRITE_INTERVAL_MS 150U
/* DSP3-213 calls USBDeviceInit() immediately at reset, ~1.4 s before finishing
 * its front-panel '?' OLED probe (0x9D006EC8), ADAU1452 load, Startup Volume
 * copy over the -96.0 dB boot mute floor (state 13, 0x9D00B95C), and one-shot
 * 'E' (0x45) OLED logo unlock (state 14->17, 0x9D00BA76). Waiting 1.6 s after
 * physical USB enumeration (min 1.8 s after relay ON) lets that boot sequence
 * complete undisturbed. */
#define HYPEX_BOOT_SETTLE_MS 1600U
#define HYPEX_RELAY_BOOT_SETTLE_MS 1800U
#define INIT_REQ_RETRY_INTERVAL_MS 250U
#define USB_REOPEN_BACKOFF_MS 2000U
#define MAX_INFO_REQ_RETRIES 5U
#define MAX_EXT_INFO_REQ_RETRIES 3U
#define MAX_STATE_REQ_RETRIES 20U
#define MAX_FILTER_REQ_RETRIES 5U
#define MAX_EP_RECOVERY_RETRIES 5U
#define MAX_CMD_SUBMIT_RETRIES 3U
#define MAX_DEV_REOPEN_RETRIES 5U
#define USB_CLOSE_URB_DRAIN_TIMEOUT_MS 150U
#define USB_CLOSE_URB_DRAIN_SLICE_MS 10U

#define ACTION_OPEN_DEV (1U << 0)
#define ACTION_TRANSFER (1U << 1)
#define ACTION_CLOSE_DEV (1U << 2)
#define ACTION_POLL (1U << 3)
#define ACTION_GET_STATE (1U << 4)
#define ACTION_GET_FILTER_NAME (1U << 5)
#define ACTION_GET_DEVICE_INFO (1U << 6)
#define ACTION_GET_EXT_INFO (1U << 7)

typedef struct {
  control_action_t cmd;
  uint32_t seq;
} queued_command_t;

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
  int64_t boot_settle_until_ms;
  int64_t last_init_req_ms;
  int64_t reopen_due_ms;
  bool init_req_sent_once;
  uint8_t info_req_retries;
  uint8_t ext_info_req_retries;
  uint8_t state_req_retries;
  uint8_t filter_req_retries;
  uint8_t ep_out_recovery_count;
  uint8_t ep_in_recovery_count;
  bool ep_recovery_exhausted;
  bool close_deferred;
  bool close_port_cycle_sent;
  uint8_t cmd_submit_retries;
  bool shadow_resync_ready;
  uint8_t last_mismatch_preset;
  uint8_t last_mismatch_expected;
  uint8_t last_mismatch_active;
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
static char s_device_name[HYPEX_DEVICE_NAME_MAX_LEN] = {0};
static char s_product_code[HYPEX_PRODUCT_CODE_MAX_LEN] = {0};
static char s_fw_version[HYPEX_FW_VERSION_MAX_LEN] = {0};
static char s_filter_name[HYPEX_FILTER_NAME_MAX_LEN] = {0};
static uint8_t s_product_id = 0U;
static uint8_t s_amp_channels = 0U;
static uint8_t s_supported_sources_mask = HYPEX_SOURCE_MASK_ALL;
static bool s_fir_capable = true;

static volatile bool s_dev_opened = false;
static volatile bool s_device_connected = false;
static volatile bool s_has_valid_state = false;
static volatile bool s_request_filter_refresh = false;
static volatile usb_host_client_handle_t s_client_hdl = NULL;

static StaticQueue_t s_command_queue_buf;
static uint8_t
    s_command_queue_storage[COMMAND_QUEUE_LENGTH * sizeof(queued_command_t)];
static QueueHandle_t s_command_queue = NULL;

static portMUX_TYPE s_cmd_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_cmd_seq = 0U;
static bool s_has_pending_volume = false;
static int16_t s_pending_volume_centi_db = 0;
static uint32_t s_pending_volume_seq = 0U;
static bool s_standby_pending = false;
static bool s_standby_latched = false;
static bool s_boot_settled = false;

static esp_pm_lock_handle_t s_usb_no_ls_lock = NULL;
static StaticSemaphore_t s_usb_pm_mutex_buf;
static SemaphoreHandle_t s_usb_pm_mutex = NULL;
static portMUX_TYPE s_usb_pm_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_usb_pm_lock_held = false;
static volatile bool s_host_installed = false;
static _Atomic uint32_t s_driver_liveness_count = 0U;
static _Atomic uint32_t s_host_liveness_count = 0U;
static volatile bool s_host_desired_enabled = false;
static volatile bool s_host_active = false;
static bool s_host_transitioning = false;
static bool s_port_cycle_requested = false;
static int64_t s_host_enabled_since_ms = 0;
static int64_t s_unopened_line_high_since_ms = 0;
static uint8_t s_rejected_dev_addr = 0U;
static uint32_t s_diag_port_cycles = 0U;
static uint32_t s_diag_reopens = 0U;
static uint32_t s_diag_ep_recoveries = 0U;

static int64_t usb_now_ms(void) { return esp_timer_get_time() / 1000LL; }

/* Must be called with s_usb_pm_mutex held */
static void set_usb_pm_lock_locked(bool active) {
  if (s_usb_no_ls_lock == NULL) {
    return;
  }
  if (active && !s_usb_pm_lock_held) {
    (void)esp_pm_lock_acquire(s_usb_no_ls_lock);
    s_usb_pm_lock_held = true;
  } else if (!active && s_usb_pm_lock_held) {
    (void)esp_pm_lock_release(s_usb_no_ls_lock);
    s_usb_pm_lock_held = false;
  }
}

static void sync_usb_pm_lock(void) {
  if (s_usb_pm_mutex != NULL &&
      xSemaphoreTake(s_usb_pm_mutex, portMAX_DELAY) == pdTRUE) {
    portENTER_CRITICAL(&s_usb_pm_mux);
    bool should_hold =
        s_host_desired_enabled || s_host_active || s_host_transitioning;
    portEXIT_CRITICAL(&s_usb_pm_mux);
    set_usb_pm_lock_locked(should_hold);
    xSemaphoreGive(s_usb_pm_mutex);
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
  int64_t now_ms = usb_now_ms();
  if (!enable) {
    portENTER_CRITICAL(&s_cmd_mux);
    s_standby_pending = false;
    s_standby_latched = false;
    s_boot_settled = false;
    portEXIT_CRITICAL(&s_cmd_mux);
  }
  if (s_usb_pm_mutex != NULL &&
      xSemaphoreTake(s_usb_pm_mutex, portMAX_DELAY) == pdTRUE) {
    portENTER_CRITICAL(&s_usb_pm_mux);
    if (enable && !s_host_desired_enabled) {
      s_host_enabled_since_ms = now_ms;
    }
    s_host_desired_enabled = enable;
    bool should_hold =
        s_host_desired_enabled || s_host_active || s_host_transitioning;
    portEXIT_CRITICAL(&s_usb_pm_mux);

    set_usb_pm_lock_locked(should_hold);
    xSemaphoreGive(s_usb_pm_mutex);
  } else {
    portENTER_CRITICAL(&s_usb_pm_mux);
    if (enable && !s_host_desired_enabled) {
      s_host_enabled_since_ms = now_ms;
    }
    s_host_desired_enabled = enable;
    portEXIT_CRITICAL(&s_usb_pm_mux);
  }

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

static uint32_t boot_settle_remaining_ms(const class_driver_t *driver_obj,
                                         int64_t now_ms) {
  if (driver_obj == NULL || driver_obj->boot_settle_until_ms <= 0) {
    return 0U;
  }
  int64_t rem = driver_obj->boot_settle_until_ms - now_ms;
  return (rem > 0) ? (uint32_t)rem : 0U;
}

static void notify_state_updated(void) {
  if (s_state_change_cb != NULL) {
    s_state_change_cb(s_state_change_ctx);
  }
}

/* ========================================================================== *
 * 1. Hypex 64-Byte HID Protocol Codec & State Cache                          *
 * ========================================================================== */

static bool cache_hypex_state_buffer(const uint8_t *data,
                                     bool sync_shadow_settings) {
  ESP_LOGD(TAG_DRIVER, "Received Hypex state report:");
  ESP_LOG_BUFFER_HEX_LEVEL(TAG_DRIVER, data, HYPEX_PACKET_SIZE, ESP_LOG_DEBUG);

  bool mask_identity = blind_test_should_mask_state();
  bool state_changed = false;
  bool preset_changed = false;
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    bool first_valid = !s_has_valid_state;
    if (!first_valid && s_state_cache[2] != data[2]) {
      preset_changed = true;
    }
    if (first_valid ||
        hypex_exported_fields_differ(data, s_state_cache, mask_identity)) {
      state_changed = true;
    }
    if (first_valid || memcmp(data, s_state_cache, HYPEX_PACKET_SIZE) != 0) {
      memcpy(s_state_cache, data, HYPEX_PACKET_SIZE);
    }

    if (first_valid || sync_shadow_settings) {
      memcpy(s_shadow_settings, data, HYPEX_SETTINGS_PAYLOAD_LEN);
      hypex_sanitize_shadow_settings(s_shadow_settings);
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
  uint8_t local_shadow[HYPEX_SETTINGS_PAYLOAD_LEN] = {0};
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    memcpy(local_shadow, s_shadow_settings, HYPEX_SETTINGS_PAYLOAD_LEN);
    xSemaphoreGive(s_state_mutex);
  }
  hypex_build_settings_packet(local_shadow, packet);
}

static void commit_shadow_settings(const uint8_t *packet) {
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    memcpy(s_shadow_settings, packet, HYPEX_SETTINGS_PAYLOAD_LEN);
    hypex_sanitize_shadow_settings(s_shadow_settings);
    xSemaphoreGive(s_state_mutex);
  }
}

static void resync_shadow_from_state_cache(void) {
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    if (s_has_valid_state) {
      memcpy(s_shadow_settings, s_state_cache, HYPEX_SETTINGS_PAYLOAD_LEN);
      hypex_sanitize_shadow_settings(s_shadow_settings);
    }
    xSemaphoreGive(s_state_mutex);
  }
}

static void cache_filter_name(const uint8_t *data, size_t actual_bytes) {
  char sanitized[HYPEX_FILTER_NAME_MAX_LEN];
  if (!hypex_decode_filter_name(data, actual_bytes, sanitized,
                                sizeof(sanitized))) {
    return;
  }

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

static bool cache_device_info(const uint8_t *data, size_t actual_bytes) {
  hypex_device_info_t info;
  if (!hypex_parse_device_info(data, actual_bytes, &info)) {
    return false;
  }

  char dev_name[HYPEX_DEVICE_NAME_MAX_LEN];
  char fw_ver[HYPEX_FW_VERSION_MAX_LEN];
  hypex_format_device_identity(&info, dev_name, sizeof(dev_name), fw_ver,
                               sizeof(fw_ver));

  bool changed = false;
  bool can_notify = false;
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    if (s_product_id != info.product_id || s_amp_channels != info.channels ||
        s_supported_sources_mask != info.supported_sources_mask ||
        s_fir_capable != info.fir_capable ||
        strcmp(dev_name, s_device_name) != 0 ||
        strcmp(fw_ver, s_fw_version) != 0) {
      s_product_id = info.product_id;
      s_amp_channels = info.channels;
      s_supported_sources_mask = info.supported_sources_mask;
      s_fir_capable = info.fir_capable;
      memcpy(s_device_name, dev_name, sizeof(s_device_name));
      memcpy(s_fw_version, fw_ver, sizeof(s_fw_version));
      changed = true;
    }
    can_notify = s_has_valid_state;
    xSemaphoreGive(s_state_mutex);
  }

  if (info.has_bundle_version) {
    ESP_LOGI(TAG_CLASS,
             "Hypex DSP capabilities: \"%s\" (product=0x%02X), %u-ch, fw %u.%u "
             "(bundle %u.%u), analog=%u, digital=%u, fir=%u "
             "(source_mask=0x%02X)",
             dev_name, (unsigned)info.product_id, (unsigned)info.channels,
             (unsigned)info.fw_major, (unsigned)info.fw_minor,
             (unsigned)info.bundle_major, (unsigned)info.bundle_minor,
             (unsigned)info.analog_inputs,
             (unsigned)(info.has_digital_inputs ? 1U : 0U),
             (unsigned)(info.fir_capable ? 1U : 0U),
             (unsigned)info.supported_sources_mask);
  } else {
    ESP_LOGI(TAG_CLASS,
             "Hypex DSP capabilities: \"%s\" (product=0x%02X), %u-ch, fw %u.%u, "
             "analog=%u, digital=%u, fir=%u (source_mask=0x%02X)",
             dev_name, (unsigned)info.product_id, (unsigned)info.channels,
             (unsigned)info.fw_major, (unsigned)info.fw_minor,
             (unsigned)info.analog_inputs,
             (unsigned)(info.has_digital_inputs ? 1U : 0U),
             (unsigned)(info.fir_capable ? 1U : 0U),
             (unsigned)info.supported_sources_mask);
  }

  if (changed && can_notify) {
    notify_state_updated();
  }
  return true;
}

static void cache_ext_device_info(const uint8_t *data, size_t actual_bytes) {
  uint8_t prod_id = 0U;
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    prod_id = s_product_id;
    xSemaphoreGive(s_state_mutex);
  }

  char prod_code[HYPEX_PRODUCT_CODE_MAX_LEN];
  if (!hypex_parse_ext_device_info(data, actual_bytes, prod_id, prod_code,
                                   sizeof(prod_code))) {
    return;
  }

  bool changed = false;
  bool can_notify = false;
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    if (strcmp(prod_code, s_product_code) != 0) {
      memcpy(s_product_code, prod_code, sizeof(s_product_code));
      changed = true;
    }
    can_notify = s_has_valid_state;
    xSemaphoreGive(s_state_mutex);
  }

  if (changed) {
    ESP_LOGI(TAG_CLASS, "Hypex Productcode: \"%s\" (raw=0x%02X)", prod_code,
             (unsigned)data[11]);
    if (can_notify) {
      notify_state_updated();
    }
  }
}

static void clear_caches(void) {
  if (xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    memset(s_state_cache, 0x00, sizeof(s_state_cache));
    memset(s_shadow_settings, 0x00, sizeof(s_shadow_settings));
    memset(s_device_name, 0x00, sizeof(s_device_name));
    memset(s_product_code, 0x00, sizeof(s_product_code));
    memset(s_fw_version, 0x00, sizeof(s_fw_version));
    memset(s_filter_name, 0x00, sizeof(s_filter_name));
    s_product_id = 0U;
    s_amp_channels = 0U;
    s_supported_sources_mask = HYPEX_SOURCE_MASK_ALL;
    s_fir_capable = true;
    s_has_valid_state = false;
    s_device_connected = false;
    xSemaphoreGive(s_state_mutex);
  }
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
  out_state->fir_capable = true;
  out_state->supported_sources_mask = HYPEX_SOURCE_MASK_ALL;

  if (s_state_mutex != NULL &&
      xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    out_state->usb_connected = s_device_connected;
    out_state->has_valid_state = s_has_valid_state;
    out_state->fir_capable = s_fir_capable;
    out_state->amp_channels = s_amp_channels;
    out_state->supported_sources_mask = (s_supported_sources_mask != 0U)
                                            ? s_supported_sources_mask
                                            : HYPEX_SOURCE_MASK_ALL;
    if (s_has_valid_state) {
      hypex_decode_state_report(s_state_cache, out_state);
      if (!s_fir_capable) {
        memset(out_state->fir_mode, 0, sizeof(out_state->fir_mode));
        memset(out_state->fir_loaded_mask, 0,
               sizeof(out_state->fir_loaded_mask));
        memset(out_state->fir_enabled_mask, 0,
               sizeof(out_state->fir_enabled_mask));
        memset(out_state->is_fir_loaded, 0, sizeof(out_state->is_fir_loaded));
        memset(out_state->is_fir_on, 0, sizeof(out_state->is_fir_on));
      }
    }
    memcpy(out_state->device_name, s_device_name,
           sizeof(out_state->device_name));
    memcpy(out_state->product_code, s_product_code,
           sizeof(out_state->product_code));
    memcpy(out_state->fw_version, s_fw_version, sizeof(out_state->fw_version));
    memcpy(out_state->filter_name, s_filter_name,
           sizeof(out_state->filter_name));
    xSemaphoreGive(s_state_mutex);
  }
}

preset_t usb_driver_get_active_preset(void) {
  preset_t active = PRESET_NONE;
  if (s_state_mutex != NULL &&
      xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    if (s_has_valid_state) {
      uint8_t raw = s_state_cache[2];
      if (raw >= (uint8_t)PRESET_1 && raw <= (uint8_t)PRESET_3) {
        active = (preset_t)raw;
      }
    }
    xSemaphoreGive(s_state_mutex);
  }
  return active;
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

static bool is_standby_latched(void) {
  bool latched = false;
  portENTER_CRITICAL(&s_cmd_mux);
  latched = s_standby_latched;
  portEXIT_CRITICAL(&s_cmd_mux);
  return latched;
}

void usb_driver_refresh_filter_name(void) {
  if (is_standby_latched()) {
    return;
  }
  if (s_state_mutex != NULL &&
      xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    s_filter_name[0] = '\0';
    xSemaphoreGive(s_state_mutex);
  }
  if (!s_dev_opened || is_standby_latched()) {
    return;
  }
  s_request_filter_refresh = true;
  usb_driver_unblock_client();
}

static bool has_pending_volume(void) {
  bool pending = false;
  portENTER_CRITICAL(&s_cmd_mux);
  pending = s_has_pending_volume;
  portEXIT_CRITICAL(&s_cmd_mux);
  return pending;
}

void usb_driver_clear_pending_volume(void) {
  portENTER_CRITICAL(&s_cmd_mux);
  s_has_pending_volume = false;
  s_pending_volume_centi_db = 0;
  portEXIT_CRITICAL(&s_cmd_mux);
}

void usb_driver_unblock_client(void) {
  if (!s_dev_opened) {
    return;
  }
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

  if (!s_dev_opened) {
    return;
  }

  if (transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
    if (driver_obj != NULL) {
      driver_obj->ep_in_recovery_count = 0U;
    }
    if (transfer->actual_num_bytes > 0) {
      uint8_t report_id = transfer->data_buffer[0];
      if (report_id == HYPEX_REPORT_ID_STATE) {
        if ((size_t)transfer->actual_num_bytes == HYPEX_PACKET_SIZE) {
          int64_t now_ms = usb_now_ms();
          if (driver_obj != NULL) {
            uint32_t boot_rem_ms = boot_settle_remaining_ms(driver_obj, now_ms);
            if (boot_rem_ms > 0U) {
              ESP_LOGD(
                  TAG_DRIVER,
                  "Ignoring pre-settle unsolicited IN 0x05 (%u ms remaining).",
                  (unsigned)boot_rem_ms);
              return;
            }
          }
          bool sync_shadow = true;
          bool post_settings_echo = true;
          if (driver_obj != NULL) {
            if ((driver_obj->actions & ACTION_GET_STATE) != 0U) {
              driver_obj->actions &= ~ACTION_GET_STATE;
              driver_obj->init_req_sent_once = false;
            }
            driver_obj->awaiting_state_ack = false;
            driver_obj->reopen_retries = 0U;
            driver_obj->reopen_addr = 0U;
            bool in_settle_window =
                (settings_settle_remaining_ms(driver_obj, now_ms) > 0U);
            post_settings_echo =
                !driver_obj->has_sent_settings_out ||
                (now_ms - driver_obj->last_settings_out_ms) >= 80LL;
            sync_shadow = !driver_obj->out_inflight && !in_settle_window &&
                          !has_pending_volume() &&
                          (uxQueueMessagesWaiting(s_command_queue) == 0U);
            if (sync_shadow) {
              driver_obj->shadow_resync_ready = false;
            } else if (post_settings_echo) {
              /* Mark the +135.5 ms DSP-committed IN 0x05 (or any unsolicited
               * IR/front-panel report outside the +2.3 ms echo) for deferred
               * shadow sync once the write settle window expires. */
              driver_obj->shadow_resync_ready = true;
            }
          }
          bool preset_changed =
              cache_hypex_state_buffer(transfer->data_buffer, sync_shadow);
          if (driver_obj != NULL && !driver_obj->out_inflight &&
              post_settings_echo && !is_standby_latched()) {
            preset_t mm_preset = PRESET_NONE;
            input_source_t mm_expected = SOURCE_SCAN;
            input_source_t mm_active = SOURCE_SCAN;
            if (hypex_state_has_fixed_source_mismatch(
                    transfer->data_buffer, &mm_preset, &mm_expected,
                    &mm_active)) {
              if (!blind_test_should_mask_state() &&
                  (driver_obj->last_mismatch_preset != (uint8_t)mm_preset ||
                   driver_obj->last_mismatch_expected != (uint8_t)mm_expected ||
                   driver_obj->last_mismatch_active != (uint8_t)mm_active)) {
                driver_obj->last_mismatch_preset = (uint8_t)mm_preset;
                driver_obj->last_mismatch_expected = (uint8_t)mm_expected;
                driver_obj->last_mismatch_active = (uint8_t)mm_active;
                ESP_LOGW(TAG_CLASS,
                         "Active source mismatch on Preset %u: configured=%u, "
                         "DSP active(B50)=%u, echo(B1)=%u",
                         (unsigned)mm_preset, (unsigned)mm_expected,
                         (unsigned)mm_active,
                         (unsigned)(transfer->data_buffer[1] & 0x0FU));
              }
            } else {
              driver_obj->last_mismatch_preset = 0U;
              driver_obj->last_mismatch_expected = 0U;
              driver_obj->last_mismatch_active = 0U;
            }
          }
          /* Official HFD re-queries 0x03 0x08 after preset switches; suppress
           * during blind tests so USB/UART/WS traffic stays indistinguishable. */
          if (preset_changed && driver_obj != NULL &&
              !blind_test_should_mask_state() && !is_standby_latched()) {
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
            driver_obj->init_req_sent_once = false;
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
          if (cache_device_info(transfer->data_buffer,
                                (size_t)transfer->actual_num_bytes)) {
            if (driver_obj != NULL) {
              driver_obj->actions &= ~ACTION_GET_DEVICE_INFO;
              driver_obj->init_req_sent_once = false;
            }
          }
        } else {
          ESP_LOGW(TAG_DRIVER,
                   "Ignoring truncated device info packet (%d bytes).",
                   transfer->actual_num_bytes);
        }
      } else if (report_id == HYPEX_REPORT_ID_EXT_DEVICE_INFO) {
        if (transfer->actual_num_bytes >= 13 &&
            (size_t)transfer->actual_num_bytes <= HYPEX_PACKET_SIZE) {
          if (driver_obj != NULL) {
            driver_obj->actions &= ~ACTION_GET_EXT_INFO;
            driver_obj->init_req_sent_once = false;
          }
          cache_ext_device_info(transfer->data_buffer,
                                (size_t)transfer->actual_num_bytes);
        } else {
          ESP_LOGW(TAG_DRIVER,
                   "Ignoring truncated extended device info packet (%d bytes).",
                   transfer->actual_num_bytes);
        }
      } else if (report_id == HYPEX_REPORT_ID_DSP_ACTION) {
        if (transfer->actual_num_bytes >= 2 &&
            (size_t)transfer->actual_num_bytes <= HYPEX_PACKET_SIZE) {
          uint8_t status = transfer->data_buffer[1];
          if (is_standby_latched()) {
            ESP_LOGI(TAG_CLASS,
                     "Hypex DSP standby reply (IN 0x08): status=0x%02X (%d bytes).",
                     (unsigned)status, transfer->actual_num_bytes);
          } else {
            ESP_LOGD(TAG_DRIVER,
                     "Unsolicited DSP action packet (IN 0x08): status=0x%02X (%d bytes).",
                     (unsigned)status, transfer->actual_num_bytes);
          }
        } else {
          ESP_LOGW(TAG_DRIVER,
                   "Ignoring malformed DSP action packet (%d bytes).",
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

  if (!s_dev_opened) {
    return;
  }

  if (transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
    if (driver_obj != NULL) {
      driver_obj->ep_out_recovery_count = 0U;
    }
    return;
  }

  /* An optimistic OUT 0x05 write failed to complete on the bus; roll back
   * s_shadow_settings to the last confirmed DSP state so subsequent commands
   * do not build on stale uncommitted fields. */
  if (driver_obj != NULL) {
    driver_obj->awaiting_state_ack = false;
    driver_obj->shadow_resync_ready = false;
  }
  resync_shadow_from_state_cache();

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
  if (s_command_queue == NULL || !s_dev_opened || !s_has_valid_state ||
      is_standby_latched()) {
    ESP_LOGW(TAG_CLASS, "Dropping command %d: USB amplifier not ready.",
             (int)command.action);
    return ESP_ERR_INVALID_STATE;
  }

  uint8_t src_mask = usb_driver_get_supported_sources_mask();
  hypex_cmd_validation_t v = hypex_validate_command(&command, src_mask);
  if (v != HYPEX_CMD_OK) {
    if (v == HYPEX_CMD_ERR_PRESET) {
      ESP_LOGE(TAG_CLASS, "Invalid preset %d (expected 1..3).",
               (int)command.value);
    } else if (v == HYPEX_CMD_ERR_VOLUME) {
      ESP_LOGE(TAG_CLASS, "Invalid volume %d centi-dB (expected %d..%d).",
               (int)command.value, HYPEX_VOLUME_MIN_CENTI_DB,
               HYPEX_VOLUME_MAX_CENTI_DB);
    } else if (v == HYPEX_CMD_ERR_SOURCE) {
      ESP_LOGW(TAG_CLASS,
               "Rejected unsupported input source %d (mask=0x%02X).",
               (int)command.value, (unsigned)src_mask);
    } else {
      ESP_LOGE(TAG_CLASS, "Unknown command action %d.", (int)command.action);
    }
    return ESP_ERR_INVALID_ARG;
  }

  if (command.action >= ACTION_SET_FIR_P1 &&
      command.action <= ACTION_SET_FIR_P3) {
    preset_t target_preset =
        (preset_t)(PRESET_1 + (command.action - ACTION_SET_FIR_P1));
    bool can_toggle_fir = false;
    if (s_state_mutex != NULL &&
        xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
      can_toggle_fir = s_has_valid_state && s_fir_capable &&
                       hypex_is_preset_fir_loaded(s_state_cache, target_preset,
                                                  s_amp_channels);
      xSemaphoreGive(s_state_mutex);
    }
    if (!can_toggle_fir) {
      ESP_LOGW(TAG_CLASS,
               "Rejected FIR toggle on Preset %u: no FIR filter loaded or "
               "DSP not FIR-capable.",
               (unsigned)target_preset);
      return ESP_ERR_INVALID_STATE;
    }
  }

  /* Coalesce continuous volume slider updates directly into the dedicated
   * pending-volume slot so rapid WS bursts can never saturate s_command_queue
   * and drop discrete mute/preset commands. */
  if (command.action == ACTION_SET_VOLUME) {
    bool accepted = false;
    portENTER_CRITICAL(&s_cmd_mux);
    if (s_dev_opened && s_has_valid_state && !s_standby_latched) {
      s_pending_volume_centi_db = command.value;
      s_pending_volume_seq = ++s_cmd_seq;
      s_has_pending_volume = true;
      accepted = true;
    }
    portEXIT_CRITICAL(&s_cmd_mux);

    if (!accepted) {
      ESP_LOGW(TAG_CLASS, "Dropping command %d: USB amplifier not ready.",
               (int)command.action);
      return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGD(TAG_DRIVER, "Coalesced volume command (%d centi-dB).",
             (int)command.value);

    usb_host_client_handle_t client_hdl = s_client_hdl;
    if (client_hdl != NULL) {
      (void)usb_host_client_unblock(client_hdl);
    }
    return ESP_OK;
  }

  queued_command_t qcmd = {
      .cmd = command,
      .seq = 0U,
  };
  portENTER_CRITICAL(&s_cmd_mux);
  if (!s_dev_opened || !s_has_valid_state || s_standby_latched) {
    portEXIT_CRITICAL(&s_cmd_mux);
    ESP_LOGW(TAG_CLASS, "Dropping command %d: USB amplifier not ready.",
             (int)command.action);
    return ESP_ERR_INVALID_STATE;
  }
  qcmd.seq = ++s_cmd_seq;
  portEXIT_CRITICAL(&s_cmd_mux);

  if (xQueueSend(s_command_queue, &qcmd, 0) != pdPASS) {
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

esp_err_t usb_driver_request_standby(void) {
  bool accepted = false;
  portENTER_CRITICAL(&s_cmd_mux);
  if (s_dev_opened && s_has_valid_state && s_boot_settled &&
      !s_standby_latched) {
    s_standby_pending = true;
    s_standby_latched = true;
    s_has_pending_volume = false;
    s_pending_volume_centi_db = 0;
    accepted = true;
  }
  portEXIT_CRITICAL(&s_cmd_mux);

  if (!accepted) {
    return ESP_ERR_INVALID_STATE;
  }

  s_request_filter_refresh = false;
  usb_host_client_handle_t client_hdl = s_client_hdl;
  if (client_hdl != NULL) {
    (void)usb_host_client_unblock(client_hdl);
  }
  return ESP_OK;
}

static void prepare_command_packet(uint8_t *buf, control_action_t command) {
  uint8_t amp_channels = 0U;
  if (s_state_mutex != NULL &&
      xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
    amp_channels = s_amp_channels;
    xSemaphoreGive(s_state_mutex);
  }
  build_hypex_settings_packet(buf);
  hypex_apply_command_to_packet(buf, command, amp_channels);
}

static void action_execute_command(class_driver_t *driver_obj) {
  if (driver_obj->out_inflight) {
    return;
  }

  /* Snapshot any coalesced pending volume update. While blind_test is inside a
   * muted preset switch, hold pending volume (since DSP3-213 auto-unmutes
   * hardware on any volume write) while allowing discrete mute/preset commands
   * in s_command_queue to proceed. Queued ACTION_SET_PRESET commands also run
   * ahead of pending volume so preset restores never unmute on the wrong preset. */
  bool has_vol = false;
  int16_t vol_val = 0;
  uint32_t vol_seq = 0U;
  portENTER_CRITICAL(&s_cmd_mux);
  has_vol = s_has_pending_volume;
  vol_val = s_pending_volume_centi_db;
  vol_seq = s_pending_volume_seq;
  portEXIT_CRITICAL(&s_cmd_mux);

  bool can_send_vol = has_vol && !blind_test_is_mute_switching();

  queued_command_t qcmd;
  bool has_qcmd = (xQueuePeek(s_command_queue, &qcmd, 0) == pdPASS);

  bool dispatch_vol = false;
  if (can_send_vol) {
    if (!has_qcmd) {
      dispatch_vol = true;
    } else if (qcmd.cmd.action != ACTION_SET_PRESET &&
               (int32_t)(vol_seq - qcmd.seq) < 0) {
      dispatch_vol = true;
    }
  }

  if (dispatch_vol) {
    control_action_t command = {
        .action = ACTION_SET_VOLUME,
        .value = vol_val,
    };
    prepare_command_packet(driver_obj->out_transfer->data_buffer, command);
    esp_err_t vol_err = submit_out_packet(driver_obj);
    if (vol_err == ESP_OK) {
      int64_t sent_ms = usb_now_ms();
      portENTER_CRITICAL(&s_cmd_mux);
      if (s_has_pending_volume && s_pending_volume_seq == vol_seq) {
        s_has_pending_volume = false;
      }
      portEXIT_CRITICAL(&s_cmd_mux);
      driver_obj->shadow_resync_ready = false;
      commit_shadow_settings(driver_obj->out_transfer->data_buffer);
      driver_obj->has_sent_settings_out = true;
      driver_obj->last_settings_out_ms = sent_ms;
      driver_obj->awaiting_state_ack = true;
      driver_obj->state_ack_start_ms = sent_ms;
      driver_obj->cmd_submit_retries = 0U;
      ESP_LOGD(TAG_DRIVER, "Dispatched coalesced volume (%d centi-dB).",
               (int)command.value);
      return;
    }

    driver_obj->cmd_submit_retries++;
    if (driver_obj->cmd_submit_retries >= MAX_CMD_SUBMIT_RETRIES ||
        vol_err == ESP_ERR_NOT_FOUND || vol_err == ESP_ERR_INVALID_ARG) {
      portENTER_CRITICAL(&s_cmd_mux);
      if (s_has_pending_volume && s_pending_volume_seq == vol_seq) {
        s_has_pending_volume = false;
      }
      portEXIT_CRITICAL(&s_cmd_mux);
      driver_obj->cmd_submit_retries = 0U;
      ESP_LOGW(TAG_DRIVER, "Dropping volume command after submit error: %s",
               esp_err_to_name(vol_err));
    } else {
      vTaskDelay(ms_to_ticks_min1(5U));
    }
    return;
  }

  if (!has_qcmd) {
    return;
  }

  control_action_t command = qcmd.cmd;

  /* Re-validate against live DSP capabilities in case command was enqueued
   * before IN 0x06 device info arrived. */
  if (hypex_validate_command(&command, usb_driver_get_supported_sources_mask()) !=
      HYPEX_CMD_OK) {
    queued_command_t dropped;
    (void)xQueueReceive(s_command_queue, &dropped, 0);
    driver_obj->cmd_submit_retries = 0U;
    ESP_LOGW(TAG_CLASS, "Dropping command %d rejected by DSP capability mask.",
             (int)command.action);
    return;
  }

  if (command.action >= ACTION_SET_FIR_P1 &&
      command.action <= ACTION_SET_FIR_P3) {
    preset_t target_preset =
        (preset_t)(PRESET_1 + (command.action - ACTION_SET_FIR_P1));
    bool can_toggle_fir = false;
    if (s_state_mutex != NULL &&
        xSemaphoreTake(s_state_mutex, portMAX_DELAY) == pdTRUE) {
      can_toggle_fir = s_has_valid_state && s_fir_capable &&
                       hypex_is_preset_fir_loaded(s_state_cache, target_preset,
                                                  s_amp_channels);
      xSemaphoreGive(s_state_mutex);
    }
    if (!can_toggle_fir) {
      queued_command_t dropped;
      (void)xQueueReceive(s_command_queue, &dropped, 0);
      driver_obj->cmd_submit_retries = 0U;
      ESP_LOGW(TAG_CLASS,
               "Dropping FIR command on Preset %u: no FIR filter loaded or "
               "DSP not FIR-capable.",
               (unsigned)target_preset);
      return;
    }
  }

  prepare_command_packet(driver_obj->out_transfer->data_buffer, command);
  esp_err_t err = submit_out_packet(driver_obj);
  if (err == ESP_OK) {
    queued_command_t popped;
    (void)xQueueReceive(s_command_queue, &popped, 0);
    int64_t sent_ms = usb_now_ms();
    driver_obj->shadow_resync_ready = false;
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
      queued_command_t dropped;
      (void)xQueueReceive(s_command_queue, &dropped, 0);
      driver_obj->cmd_submit_retries = 0U;
      ESP_LOGW(TAG_DRIVER, "Dropping command %d after submit error: %s",
               (int)command.action, esp_err_to_name(err));
    } else {
      vTaskDelay(ms_to_ticks_min1(5U));
    }
  }
}

static void action_send_standby(class_driver_t *driver_obj) {
  if (driver_obj->out_inflight) {
    return;
  }
  if (!hypex_build_standby_packet(driver_obj->out_transfer->data_buffer)) {
    portENTER_CRITICAL(&s_cmd_mux);
    s_standby_pending = false;
    portEXIT_CRITICAL(&s_cmd_mux);
    return;
  }
  esp_err_t err = submit_out_packet(driver_obj);
  if (err == ESP_OK) {
    portENTER_CRITICAL(&s_cmd_mux);
    s_standby_pending = false;
    portEXIT_CRITICAL(&s_cmd_mux);
    driver_obj->cmd_submit_retries = 0U;
    ESP_LOGI(TAG_CLASS, "Sent Hypex USB standby command (OUT 0x08 0x00).");
  } else {
    driver_obj->cmd_submit_retries++;
    if (driver_obj->cmd_submit_retries >= MAX_CMD_SUBMIT_RETRIES ||
        err == ESP_ERR_NOT_FOUND || err == ESP_ERR_INVALID_ARG) {
      portENTER_CRITICAL(&s_cmd_mux);
      s_standby_pending = false;
      portEXIT_CRITICAL(&s_cmd_mux);
      driver_obj->cmd_submit_retries = 0U;
      ESP_LOGW(TAG_DRIVER, "Dropping USB standby command after submit error: %s",
               esp_err_to_name(err));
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

static esp_err_t action_request_ext_device_info(class_driver_t *driver_obj) {
  ESP_LOGI(TAG_CLASS, "Requesting Hypex extended device info (attempt %u)",
           (unsigned)(driver_obj->ext_info_req_retries + 1U));
  memset(driver_obj->out_transfer->data_buffer, 0x00, HYPEX_PACKET_SIZE);
  driver_obj->out_transfer->data_buffer[0] = HYPEX_CMD_GET_EXT_INFO_0;
  driver_obj->out_transfer->data_buffer[1] = HYPEX_CMD_GET_EXT_INFO_1;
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
    case USB_HOST_CLIENT_EVENT_NEW_DEV: {
      bool host_desired = false;
      portENTER_CRITICAL(&s_usb_pm_mux);
      s_unopened_line_high_since_ms = 0;
      s_rejected_dev_addr = 0U;
      s_port_cycle_requested = false;
      host_desired = s_host_desired_enabled;
      portEXIT_CRITICAL(&s_usb_pm_mux);
      if (!host_desired) {
        break;
      }
      driver_obj->pending_dev_addr = event_msg->new_dev.address;
      driver_obj->reopen_addr = 0U;
      driver_obj->reopen_retries = 0U;
      driver_obj->actions |= ACTION_OPEN_DEV;
      break;
    }
    case USB_HOST_CLIENT_EVENT_DEV_GONE:
      portENTER_CRITICAL(&s_usb_pm_mux);
      s_rejected_dev_addr = 0U;
      portEXIT_CRITICAL(&s_usb_pm_mux);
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

static bool validate_hypex_descriptors(usb_device_handle_t dev_hdl,
                                       bool *out_identity_mismatch) {
  const usb_device_desc_t *dev_desc = NULL;
  const usb_config_desc_t *cfg_desc = NULL;
  *out_identity_mismatch = false;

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
  if (dev_desc->idVendor != HYPEX_USB_VID ||
      dev_desc->idProduct != HYPEX_USB_PID) {
    ESP_LOGW(TAG_CLASS,
             "Ignoring non-Hypex USB device (expected VID=0x%04X PID=0x%04X).",
             HYPEX_USB_VID, HYPEX_USB_PID);
    *out_identity_mismatch = true;
    return false;
  }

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
  if (ep_out == NULL || ep_in == NULL ||
      USB_EP_DESC_GET_XFERTYPE(ep_out) != USB_BM_ATTRIBUTES_XFER_INT ||
      USB_EP_DESC_GET_XFERTYPE(ep_in) != USB_BM_ATTRIBUTES_XFER_INT) {
    ESP_LOGW(TAG_CLASS,
             "Required HID interrupt endpoints (OUT 0x%02X / IN 0x%02X) "
             "missing or wrong transfer type.",
             HYPEX_EP_OUT_ADDR, HYPEX_EP_IN_ADDR);
    *out_identity_mismatch = true;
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
  if (driver_obj->dev_hdl != NULL || driver_obj->in_inflight ||
      driver_obj->out_inflight) {
    ESP_LOGW(TAG_CLASS,
             "Ignoring NEW_DEV (addr %u): previous device/URBs still active "
             "(addr=%u, in=%d, out=%d).",
             driver_obj->pending_dev_addr, driver_obj->open_dev_addr,
             (int)driver_obj->in_inflight, (int)driver_obj->out_inflight);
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

  bool identity_mismatch = false;
  if (!validate_hypex_descriptors(dev_hdl, &identity_mismatch)) {
    /* Only suppress stuck-attach port cycling for a positively identified
     * foreign device; transient descriptor read errors on a real Hypex must
     * still be recoverable via root-port reset. */
    if (identity_mismatch) {
      portENTER_CRITICAL(&s_usb_pm_mux);
      s_rejected_dev_addr = addr;
      portEXIT_CRITICAL(&s_usb_pm_mux);
    }
    driver_obj->pending_dev_addr = 0U;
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
  usb_driver_clear_pending_volume();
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
  if (driver_obj->reopen_retries == 0U) {
    int64_t opened_ms = usb_now_ms();
    int64_t open_due = opened_ms + (int64_t)HYPEX_BOOT_SETTLE_MS;
    portENTER_CRITICAL(&s_usb_pm_mux);
    int64_t host_enabled_ms = s_host_enabled_since_ms;
    portEXIT_CRITICAL(&s_usb_pm_mux);
    int64_t relay_due = host_enabled_ms + (int64_t)HYPEX_RELAY_BOOT_SETTLE_MS;
    driver_obj->boot_settle_until_ms =
        (relay_due > open_due) ? relay_due : open_due;
  } else {
    driver_obj->boot_settle_until_ms = 0;
  }
  driver_obj->last_init_req_ms = 0;
  driver_obj->init_req_sent_once = false;
  driver_obj->info_req_retries = 0U;
  driver_obj->ext_info_req_retries = 0U;
  driver_obj->state_req_retries = 0U;
  driver_obj->filter_req_retries = 0U;
  driver_obj->ep_out_recovery_count = 0U;
  driver_obj->ep_in_recovery_count = 0U;
  driver_obj->close_deferred = false;
  driver_obj->close_port_cycle_sent = false;
  driver_obj->cmd_submit_retries = 0U;
  driver_obj->shadow_resync_ready = false;
  driver_obj->last_mismatch_preset = 0U;
  driver_obj->last_mismatch_expected = 0U;
  driver_obj->last_mismatch_active = 0U;

  portENTER_CRITICAL(&s_usb_pm_mux);
  s_port_cycle_requested = false;
  s_unopened_line_high_since_ms = 0;
  portEXIT_CRITICAL(&s_usb_pm_mux);

  driver_obj->in_transfer->device_handle = dev_hdl;
  driver_obj->out_transfer->device_handle = dev_hdl;
  portENTER_CRITICAL(&s_cmd_mux);
  s_standby_pending = false;
  s_standby_latched = false;
  s_boot_settled = (driver_obj->boot_settle_until_ms == 0);
  s_dev_opened = true;
  portEXIT_CRITICAL(&s_cmd_mux);
  return true;
}

static bool action_close_dev(class_driver_t *driver_obj) {
  bool was_connected = s_device_connected || s_has_valid_state;
  portENTER_CRITICAL(&s_cmd_mux);
  s_dev_opened = false;
  s_boot_settled = false;
  s_standby_pending = false;
  s_has_pending_volume = false;
  s_pending_volume_centi_db = 0;
  portEXIT_CRITICAL(&s_cmd_mux);
  s_device_connected = false;
  driver_obj->device_gone_seen = true;
  xQueueReset(s_command_queue);

  if (driver_obj->dev_hdl != NULL) {
    if (!driver_obj->close_deferred) {
      ESP_LOGI(TAG_CLASS, "Closing USB device at address %u",
               driver_obj->open_dev_addr);
    }

    if (driver_obj->interface_claimed || driver_obj->in_inflight ||
        driver_obj->out_inflight) {
      /* Halt & flush both endpoints and drain pending client URB completions in
       * a bounded loop so usb_host_interface_release() does not fail with
       * ESP_ERR_INVALID_STATE while DWC2 pipe halt completes asynchronously. */
      (void)usb_host_endpoint_halt(driver_obj->dev_hdl, HYPEX_EP_OUT_ADDR);
      (void)usb_host_endpoint_flush(driver_obj->dev_hdl, HYPEX_EP_OUT_ADDR);
      (void)usb_host_endpoint_halt(driver_obj->dev_hdl, HYPEX_EP_IN_ADDR);
      (void)usb_host_endpoint_flush(driver_obj->dev_hdl, HYPEX_EP_IN_ADDR);

      int64_t drain_deadline_ms =
          usb_now_ms() + (int64_t)USB_CLOSE_URB_DRAIN_TIMEOUT_MS;
      do {
        TickType_t slice = (driver_obj->in_inflight || driver_obj->out_inflight)
                               ? ms_to_ticks_min1(USB_CLOSE_URB_DRAIN_SLICE_MS)
                               : 0;
        (void)usb_host_client_handle_events(driver_obj->client_hdl, slice);
      } while ((driver_obj->in_inflight || driver_obj->out_inflight) &&
               usb_now_ms() < drain_deadline_ms);

      if (driver_obj->in_inflight || driver_obj->out_inflight) {
        if (!driver_obj->close_deferred) {
          ESP_LOGW(TAG_CLASS,
                   "URB drain timed out before interface release "
                   "(in=%d, out=%d); deferring device close.",
                   (int)driver_obj->in_inflight,
                   (int)driver_obj->out_inflight);
        }
        goto defer_close;
      }

      if (driver_obj->interface_claimed) {
        esp_err_t rel_err = usb_host_interface_release(
            driver_obj->client_hdl, driver_obj->dev_hdl, HYPEX_INTF_NUM);
        if (rel_err != ESP_OK && rel_err != ESP_ERR_NOT_FOUND) {
          if (!driver_obj->close_deferred) {
            ESP_LOGW(TAG_CLASS,
                     "usb_host_interface_release returned %s; deferring close.",
                     esp_err_to_name(rel_err));
          }
          goto defer_close;
        }
        if (rel_err == ESP_ERR_NOT_FOUND) {
          ESP_LOGW(TAG_CLASS, "usb_host_interface_release returned %s",
                   esp_err_to_name(rel_err));
        }
        driver_obj->interface_claimed = false;
      }
    }

    esp_err_t close_err =
        usb_host_device_close(driver_obj->client_hdl, driver_obj->dev_hdl);
    if (close_err != ESP_OK && close_err != ESP_ERR_NOT_FOUND) {
      if (!driver_obj->close_deferred) {
        ESP_LOGW(TAG_CLASS,
                 "usb_host_device_close returned %s; deferring close.",
                 esp_err_to_name(close_err));
      }
      goto defer_close;
    }
    if (close_err == ESP_ERR_NOT_FOUND) {
      ESP_LOGW(TAG_CLASS, "usb_host_device_close returned %s",
               esp_err_to_name(close_err));
    }
  }

  /* Defense-in-depth: never mutate transfer handles while any URB is active. */
  if (driver_obj->in_inflight || driver_obj->out_inflight) {
    goto defer_close;
  }

  if (driver_obj->close_deferred) {
    ESP_LOGI(TAG_CLASS, "Deferred USB device close completed.");
  }

  driver_obj->in_transfer->device_handle = NULL;
  driver_obj->out_transfer->device_handle = NULL;
  driver_obj->dev_hdl = NULL;
  driver_obj->open_dev_addr = 0U;
  driver_obj->interface_claimed = false;
  driver_obj->out_inflight = false;
  driver_obj->in_inflight = false;
  driver_obj->ep_out_halted = false;
  driver_obj->ep_in_halted = false;
  driver_obj->device_gone_seen = false;
  driver_obj->awaiting_state_ack = false;
  driver_obj->has_sent_settings_out = false;
  driver_obj->last_settings_out_ms = 0;
  driver_obj->boot_settle_until_ms = 0;
  driver_obj->last_init_req_ms = 0;
  driver_obj->init_req_sent_once = false;
  driver_obj->shadow_resync_ready = false;
  driver_obj->close_deferred = false;
  driver_obj->close_port_cycle_sent = false;
  driver_obj->last_mismatch_preset = 0U;
  driver_obj->last_mismatch_expected = 0U;
  driver_obj->last_mismatch_active = 0U;

  was_connected = was_connected || s_device_connected || s_has_valid_state;
  clear_caches();
  if (!s_host_desired_enabled && s_host_installed) {
    (void)usb_host_lib_unblock();
  }
  if (was_connected) {
    notify_state_updated();
  }
  return true;

defer_close:
  driver_obj->close_deferred = true;
  if (!driver_obj->close_port_cycle_sent && s_host_desired_enabled &&
      !is_standby_latched()) {
    driver_obj->close_port_cycle_sent = true;
    portENTER_CRITICAL(&s_usb_pm_mux);
    s_port_cycle_requested = true;
    portEXIT_CRITICAL(&s_usb_pm_mux);
    if (s_host_installed) {
      (void)usb_host_lib_unblock();
    }
  } else if (!s_host_desired_enabled && s_host_installed) {
    (void)usb_host_lib_unblock();
  }
  was_connected = was_connected || s_device_connected || s_has_valid_state;
  clear_caches();
  if (was_connected) {
    notify_state_updated();
  }
  return false;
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

  if (is_standby_latched()) {
    ESP_LOGI(TAG_DRIVER,
             "Endpoint 0x%02X halted during USB standby; closing device.",
             ep_addr);
    driver_obj->device_gone_seen = true;
    driver_obj->actions |= ACTION_CLOSE_DEV;
    return;
  }

  (*retry_counter)++;
  if (*retry_counter > MAX_EP_RECOVERY_RETRIES) {
    ESP_LOGE(TAG_DRIVER,
             "Endpoint 0x%02X recovery exceeded %u attempts; closing device.",
             ep_addr, (unsigned)MAX_EP_RECOVERY_RETRIES);
    driver_obj->ep_recovery_exhausted = true;
    driver_obj->actions |= ACTION_CLOSE_DEV;
    return;
  }

  portENTER_CRITICAL(&s_usb_pm_mux);
  s_diag_ep_recoveries++;
  portEXIT_CRITICAL(&s_usb_pm_mux);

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

  if ((!s_host_desired_enabled && driver_obj->dev_hdl != NULL) ||
      (driver_obj->actions & ACTION_CLOSE_DEV) != 0U) {
    return driver_obj->close_deferred
               ? ms_to_ticks_min1(USB_CLOSE_URB_DRAIN_SLICE_MS)
               : 0;
  }
  if ((driver_obj->actions & ACTION_OPEN_DEV) != 0U) {
    return 0;
  }
  bool standby_pending = false;
  bool standby_latched = false;
  portENTER_CRITICAL(&s_cmd_mux);
  standby_pending = s_standby_pending;
  standby_latched = s_standby_latched;
  portEXIT_CRITICAL(&s_cmd_mux);

  if (s_request_filter_refresh && !standby_latched &&
      driver_obj->dev_hdl != NULL && !driver_obj->device_gone_seen) {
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
    uint32_t boot_rem_ms = boot_settle_remaining_ms(driver_obj, now_ms);
    if (boot_rem_ms > 0U) {
      TickType_t boot_wait = ms_to_ticks_min1(boot_rem_ms);
      return (boot_wait < wait_ticks) ? boot_wait : wait_ticks;
    }

    if (standby_latched) {
      if (standby_pending) {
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
      return wait_ticks;
    }

    bool can_send_vol =
        has_pending_volume() && !blind_test_is_mute_switching();
    bool has_cmds =
        can_send_vol || (uxQueueMessagesWaiting(s_command_queue) > 0U);
    bool get_info_pending =
        (driver_obj->actions & ACTION_GET_DEVICE_INFO) != 0U;
    bool get_state_pending =
        !get_info_pending && ((driver_obj->actions & ACTION_GET_STATE) != 0U);
    bool get_ext_pending =
        !get_info_pending && !get_state_pending &&
        ((driver_obj->actions & ACTION_GET_EXT_INFO) != 0U) &&
        s_has_valid_state && !driver_obj->awaiting_state_ack && !has_cmds;
    bool get_filter_pending =
        !get_info_pending && !get_state_pending && !get_ext_pending &&
        ((driver_obj->actions & ACTION_GET_FILTER_NAME) != 0U) &&
        s_has_valid_state && !driver_obj->awaiting_state_ack && !has_cmds;

    if (get_info_pending || get_state_pending || get_ext_pending ||
        get_filter_pending) {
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
        has_cmds) {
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
  portENTER_CRITICAL(&s_usb_pm_mux);
  s_port_cycle_requested = false;
  s_diag_port_cycles++;
  portEXIT_CRITICAL(&s_usb_pm_mux);
  ESP_LOGW(TAG_HOST, "Cycling USB root port & VBUS power to recover bus state...");

  uint32_t event_flags = 0;
  (void)usb_host_lib_handle_events(0, &event_flags);

  /* On Rev 2.3+, cutting GPIO 21 (/VBUS_EN) physically removes 5 V VBUS via U9
   * without interrupting the 230 V AC mains relay. Harmless no-op on Rev 2.0-2.2. */
  power_control_set_vbus_enabled(false);

  if (usb_host_lib_set_root_port_power(false) == ESP_OK) {
    for (int i = 0; i < 20; i++) {
      (void)usb_host_lib_handle_events(ms_to_ticks_min1(25U), &event_flags);
      usb_host_lib_info_t info = {0};
      if (usb_host_lib_info(&info) == ESP_OK && info.num_devices == 0) {
        (void)usb_host_lib_handle_events(0, &event_flags);
        break;
      }
    }
    /* Plain TPS2553DBVR (C55266) has no Quick Output Discharge (QOD); Rev 2.3
     * adds R20 (1 kOhm) across VBUS_USB to GND, giving a ~22 ms RC time constant
     * with C7+C8 (22.1 uF) so VBUS decays to < 10 mV within 150 ms even at no load. */
    vTaskDelay(ms_to_ticks_min1(150U));
    if (s_host_desired_enabled) {
      power_control_set_vbus_enabled(true);
      esp_err_t on_err = usb_host_lib_set_root_port_power(true);
      if (on_err != ESP_OK) {
        ESP_LOGE(TAG_HOST, "Failed to re-enable USB root port power: %s",
                 esp_err_to_name(on_err));
      }
    }
  } else if (s_host_desired_enabled) {
    power_control_set_vbus_enabled(true);
  }

  int64_t cycle_done_ms = usb_now_ms();
  portENTER_CRITICAL(&s_usb_pm_mux);
  s_unopened_line_high_since_ms = cycle_done_ms;
  portEXIT_CRITICAL(&s_usb_pm_mux);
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
  portENTER_CRITICAL(&s_usb_pm_mux);
  s_host_active = false;
  s_host_transitioning = false;
  portEXIT_CRITICAL(&s_usb_pm_mux);
  s_host_installed = true;

  xSemaphoreGive(installed_sem);
  vTaskDelay(ms_to_ticks_min1(10U));

  while (1) {
    atomic_fetch_add_explicit(&s_host_liveness_count, 1U, memory_order_relaxed);
    while (1) {
      bool desired = false;
      bool active = false;
      if (s_usb_pm_mutex != NULL &&
          xSemaphoreTake(s_usb_pm_mutex, portMAX_DELAY) == pdTRUE) {
        portENTER_CRITICAL(&s_usb_pm_mux);
        desired = s_host_desired_enabled;
        active = s_host_active;
        if (desired != active) {
          s_host_transitioning = true;
        }
        portEXIT_CRITICAL(&s_usb_pm_mux);
        if (desired != active) {
          set_usb_pm_lock_locked(true);
        }
        xSemaphoreGive(s_usb_pm_mutex);
      }
      if (desired == active) {
        break;
      }

      if (desired) {
        ESP_LOGI(TAG_HOST,
                 "Relay ON -> enabling USB-OTG PHY, clock, and root port");
        resume_usb_otg_phy_and_clock();
        esp_err_t pwr_err = usb_host_lib_set_root_port_power(true);
        if (pwr_err != ESP_OK) {
          ESP_LOGE(TAG_HOST, "Failed to enable USB root port power: %s",
                   esp_err_to_name(pwr_err));
        }

        if (s_usb_pm_mutex != NULL &&
            xSemaphoreTake(s_usb_pm_mutex, portMAX_DELAY) == pdTRUE) {
          portENTER_CRITICAL(&s_usb_pm_mux);
          s_unopened_line_high_since_ms = 0;
          s_port_cycle_requested = false;
          s_host_active = true;
          s_host_transitioning = false;
          bool should_hold = s_host_desired_enabled || s_host_active;
          portEXIT_CRITICAL(&s_usb_pm_mux);
          set_usb_pm_lock_locked(should_hold);
          xSemaphoreGive(s_usb_pm_mutex);
        }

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
        s_rejected_dev_addr = 0U;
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
        if (s_usb_pm_mutex != NULL &&
            xSemaphoreTake(s_usb_pm_mutex, portMAX_DELAY) == pdTRUE) {
          portENTER_CRITICAL(&s_usb_pm_mux);
          s_host_transitioning = false;
          bool should_hold = s_host_desired_enabled || s_host_active;
          portEXIT_CRITICAL(&s_usb_pm_mux);
          set_usb_pm_lock_locked(should_hold);
          xSemaphoreGive(s_usb_pm_mutex);
        }
      }
    }

    bool do_port_cycle = false;
    bool state_mismatch = false;
    portENTER_CRITICAL(&s_usb_pm_mux);
    do_port_cycle = s_host_active && s_host_desired_enabled &&
                    s_port_cycle_requested && !s_dev_opened;
    state_mismatch = (s_host_desired_enabled != s_host_active);
    portEXIT_CRITICAL(&s_usb_pm_mux);

    if (do_port_cycle) {
      cycle_root_port_power();
      continue;
    }

    if (state_mismatch) {
      continue;
    }
    sync_usb_pm_lock();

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
    atomic_fetch_add_explicit(&s_driver_liveness_count, 1U,
                              memory_order_relaxed);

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
      bool standby_latched = is_standby_latched();
      uint32_t keep_open =
          s_host_desired_enabled ? (driver_obj.actions & ACTION_OPEN_DEV) : 0U;
      bool non_detach_close = s_host_desired_enabled && !standby_latched &&
                              !driver_obj.device_gone_seen &&
                              driver_obj.open_dev_addr != 0U &&
                              keep_open == 0U;
      /* When every endpoint clear fails (USB_TRANSFER_STATUS_ERROR with no
       * DEV_GONE), DSP3-213 has re-initialized its USB stack during boot and
       * dropped back to address 0. Reopening the stale address can never
       * succeed, so escalate straight to a root-port reset (re-enumeration). */
      bool stale_address = driver_obj.ep_recovery_exhausted;
      bool schedule_reopen =
          non_detach_close && !stale_address &&
          driver_obj.reopen_retries < MAX_DEV_REOPEN_RETRIES;
      uint8_t prev_addr = driver_obj.open_dev_addr;
      if (!action_close_dev(&driver_obj)) {
        /* Close deferred (URBs still inflight or interface release / device
         * close failed): keep ACTION_CLOSE_DEV pending, preserve any NEW_DEV
         * delivered during the drain slice, and retry after a bounded wait. */
        uint32_t opened_during_close =
            s_host_desired_enabled ? (driver_obj.actions & ACTION_OPEN_DEV) : 0U;
        driver_obj.actions = ACTION_CLOSE_DEV | keep_open | opened_during_close;
        continue;
      }
      driver_obj.ep_recovery_exhausted = false;
      /* action_close_dev() drains client events; a NEW_DEV delivered during
       * that drain sets ACTION_OPEN_DEV + pending_dev_addr and must survive,
       * superseding any EMI reopen / port-cycle recovery for the old handle. */
      uint32_t opened_during_close =
          s_host_desired_enabled ? (driver_obj.actions & ACTION_OPEN_DEV) : 0U;
      driver_obj.actions = keep_open | opened_during_close;
      if (opened_during_close != 0U) {
        schedule_reopen = false;
        non_detach_close = false;
      }
      if (schedule_reopen) {
        driver_obj.reopen_addr = prev_addr;
        driver_obj.reopen_due_ms =
            usb_now_ms() + (int64_t)USB_REOPEN_BACKOFF_MS;
        driver_obj.reopen_retries++;
        portENTER_CRITICAL(&s_usb_pm_mux);
        s_diag_reopens++;
        portEXIT_CRITICAL(&s_usb_pm_mux);
        ESP_LOGW(TAG_DRIVER,
                 "Scheduled USB reopen for addr %u in %u ms (attempt %u/%u).",
                 (unsigned)prev_addr, (unsigned)USB_REOPEN_BACKOFF_MS,
                 (unsigned)driver_obj.reopen_retries,
                 (unsigned)MAX_DEV_REOPEN_RETRIES);
      } else if (non_detach_close) {
        driver_obj.reopen_retries = 0U;
        if (!power_control_has_vbus_fault()) {
          portENTER_CRITICAL(&s_usb_pm_mux);
          s_port_cycle_requested = true;
          portEXIT_CRITICAL(&s_usb_pm_mux);
          (void)usb_host_lib_unblock();
          if (stale_address) {
            ESP_LOGW(TAG_DRIVER,
                     "Hypex stopped responding at its USB address; requesting "
                     "root-port reset to re-enumerate.");
          } else {
            ESP_LOGW(TAG_DRIVER,
                     "USB reopen retries exhausted; requesting root-port reset.");
          }
        }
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
             ACTION_GET_EXT_INFO | ACTION_GET_FILTER_NAME | ACTION_TRANSFER);
      }
    }

    /* Recover if an attached amplifier pulls D+ high for >= 2.5 s without
     * completing initial descriptor enumeration (e.g. USB suspend wake).
     * Skip if an enumerated non-Hypex device was intentionally rejected or
     * while a U9 VBUS overcurrent/thermal fault is latched. */
    bool can_check_stuck_attach =
        (driver_obj.dev_hdl == NULL) &&
        ((driver_obj.actions & ACTION_OPEN_DEV) == 0U) &&
        (driver_obj.reopen_addr == 0U) && !power_control_has_vbus_fault() &&
        !is_standby_latched();
    if (can_check_stuck_attach) {
      uint8_t rejected_addr = 0U;
      portENTER_CRITICAL(&s_usb_pm_mux);
      rejected_addr = s_rejected_dev_addr;
      portEXIT_CRITICAL(&s_usb_pm_mux);

      if (rejected_addr != 0U) {
        uint8_t addr_list[8] = {0};
        int num_devs = 0;
        if (usb_host_device_addr_list_fill(8, addr_list, &num_devs) == ESP_OK) {
          bool still_present = false;
          for (int i = 0; i < num_devs; i++) {
            if (addr_list[i] == rejected_addr) {
              still_present = true;
              break;
            }
          }
          if (!still_present) {
            ESP_LOGI(TAG_CLASS,
                     "Rejected USB device (addr %u) detached; re-enabling "
                     "stuck-attach recovery.",
                     (unsigned)rejected_addr);
            portENTER_CRITICAL(&s_usb_pm_mux);
            if (s_rejected_dev_addr == rejected_addr) {
              s_rejected_dev_addr = 0U;
            }
            portEXIT_CRITICAL(&s_usb_pm_mux);
          }
        }
      }

      bool bus_non_se0 = is_active_bus_line_non_se0();
      int64_t check_ms = usb_now_ms();
      bool trigger_port_cycle = false;

      portENTER_CRITICAL(&s_usb_pm_mux);
      if (s_rejected_dev_addr != 0U || s_port_cycle_requested || !bus_non_se0) {
        s_unopened_line_high_since_ms = 0;
      } else if (s_unopened_line_high_since_ms == 0) {
        s_unopened_line_high_since_ms = check_ms;
      } else if ((check_ms - s_unopened_line_high_since_ms) >=
                 (int64_t)USB_STUCK_ATTACH_RESET_MS) {
        s_unopened_line_high_since_ms = check_ms;
        s_port_cycle_requested = true;
        trigger_port_cycle = true;
      }
      portEXIT_CRITICAL(&s_usb_pm_mux);

      if (trigger_port_cycle) {
        (void)usb_host_lib_unblock();
      }
    } else {
      portENTER_CRITICAL(&s_usb_pm_mux);
      s_unopened_line_high_since_ms = 0;
      portEXIT_CRITICAL(&s_usb_pm_mux);
    }

    if (s_request_filter_refresh) {
      s_request_filter_refresh = false;
      if (driver_obj.dev_hdl != NULL && !driver_obj.device_gone_seen &&
          !blind_test_should_mask_state() && !is_standby_latched()) {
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

    /* 5. Dispatch at most one OUT transfer when OUT 0x01 is idle and the
     *    cold-boot DSP/OLED settle window has elapsed */
    if (!driver_obj.out_inflight && !driver_obj.device_gone_seen &&
        driver_obj.dev_hdl != NULL &&
        boot_settle_remaining_ms(&driver_obj, now_ms) == 0U) {
      bool standby_pending = false;
      bool standby_latched = false;
      portENTER_CRITICAL(&s_cmd_mux);
      if (s_dev_opened) {
        s_boot_settled = true;
      }
      standby_pending = s_standby_pending;
      standby_latched = s_standby_latched;
      portEXIT_CRITICAL(&s_cmd_mux);

      bool settings_write_due =
          (settings_settle_remaining_ms(&driver_obj, now_ms) == 0U);

      if (standby_latched) {
        xQueueReset(s_command_queue);
        driver_obj.actions &=
            ~(ACTION_GET_DEVICE_INFO | ACTION_GET_STATE | ACTION_GET_EXT_INFO |
              ACTION_GET_FILTER_NAME);
        s_request_filter_refresh = false;
        if (standby_pending && !driver_obj.awaiting_state_ack &&
            settings_write_due) {
          action_send_standby(&driver_obj);
        }
        continue;
      }

      bool init_due = !driver_obj.init_req_sent_once ||
                      ((now_ms - driver_obj.last_init_req_ms) >=
                       (int64_t)INIT_REQ_RETRY_INTERVAL_MS);
      bool can_send_vol =
          has_pending_volume() && !blind_test_is_mute_switching();
      UBaseType_t queued_cmds = uxQueueMessagesWaiting(s_command_queue);
      bool has_cmds = can_send_vol || (queued_cmds > 0U);

      if (driver_obj.shadow_resync_ready && settings_write_due) {
        driver_obj.shadow_resync_ready = false;
        resync_shadow_from_state_cache();
      }

      if ((driver_obj.actions & ACTION_GET_DEVICE_INFO) != 0U && init_due) {
        if (driver_obj.info_req_retries >= MAX_INFO_REQ_RETRIES) {
          ESP_LOGW(TAG_CLASS,
                   "Hypex DSP capability query timed out; allowing all sources.");
          driver_obj.actions &= ~ACTION_GET_DEVICE_INFO;
          driver_obj.init_req_sent_once = false;
        } else {
          (void)action_request_device_info(&driver_obj);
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
        } else {
          (void)action_request_initial_state(&driver_obj);
          driver_obj.state_req_retries++;
          driver_obj.init_req_sent_once = true;
          driver_obj.last_init_req_ms = now_ms;
        }
      } else if ((driver_obj.actions & ACTION_TRANSFER) != 0U &&
                 s_has_valid_state && !driver_obj.awaiting_state_ack &&
                 settings_write_due && has_cmds) {
        action_execute_command(&driver_obj);
      } else if ((driver_obj.actions & ACTION_GET_EXT_INFO) != 0U &&
                 s_has_valid_state && !driver_obj.awaiting_state_ack &&
                 !has_cmds && init_due) {
        if (driver_obj.ext_info_req_retries >= MAX_EXT_INFO_REQ_RETRIES) {
          ESP_LOGW(TAG_CLASS,
                   "Hypex extended device info query timed out; continuing.");
          driver_obj.actions &= ~ACTION_GET_EXT_INFO;
          driver_obj.init_req_sent_once = false;
        } else {
          (void)action_request_ext_device_info(&driver_obj);
          driver_obj.ext_info_req_retries++;
          driver_obj.init_req_sent_once = true;
          driver_obj.last_init_req_ms = now_ms;
        }
      } else if ((driver_obj.actions & ACTION_GET_FILTER_NAME) != 0U &&
                 s_has_valid_state && !driver_obj.awaiting_state_ack &&
                 !has_cmds && init_due) {
        if (driver_obj.filter_req_retries >= MAX_FILTER_REQ_RETRIES) {
          ESP_LOGW(TAG_CLASS,
                   "DSP filter name request timed out; continuing without name.");
          driver_obj.actions &= ~ACTION_GET_FILTER_NAME;
          driver_obj.init_req_sent_once = false;
        } else {
          (void)action_request_filter_name(&driver_obj);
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
      xQueueCreateStatic(COMMAND_QUEUE_LENGTH, sizeof(queued_command_t),
                         s_command_queue_storage, &s_command_queue_buf);
  s_state_mutex = xSemaphoreCreateMutexStatic(&s_state_mutex_buf);
  s_usb_pm_mutex = xSemaphoreCreateMutexStatic(&s_usb_pm_mutex_buf);
  s_host_installed_sem =
      xSemaphoreCreateBinaryStatic(&s_host_installed_sem_buf);

  if (s_command_queue == NULL || s_state_mutex == NULL ||
      s_usb_pm_mutex == NULL || s_host_installed_sem == NULL) {
    return ESP_ERR_NO_MEM;
  }

  (void)esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "usb_otg",
                           &s_usb_no_ls_lock);

  s_dev_opened = false;
  s_device_connected = false;
  s_has_valid_state = false;
  portENTER_CRITICAL(&s_cmd_mux);
  s_cmd_seq = 0U;
  s_has_pending_volume = false;
  s_pending_volume_centi_db = 0;
  s_pending_volume_seq = 0U;
  s_standby_pending = false;
  s_standby_latched = false;
  s_boot_settled = false;
  portEXIT_CRITICAL(&s_cmd_mux);
  clear_caches();
  return ESP_OK;
}

esp_err_t usb_driver_start(UBaseType_t host_lib_prio,
                           UBaseType_t class_driver_prio,
                           BaseType_t core_id) {
  /* Keep USB Host library task strictly above class driver priority on the
   * same core so bus-level pipe flush / DEV_GONE processing preempts cleanly. */
  if (host_lib_prio <= class_driver_prio) {
    if (class_driver_prio + 1U < configMAX_PRIORITIES) {
      host_lib_prio = class_driver_prio + 1U;
    } else {
      host_lib_prio = configMAX_PRIORITIES - 1U;
      if (class_driver_prio >= host_lib_prio && host_lib_prio > 0U) {
        class_driver_prio = host_lib_prio - 1U;
      }
    }
  }

  BaseType_t created = xTaskCreatePinnedToCore(
      usb_host_lib_task, "usb_host", 4096, s_host_installed_sem, host_lib_prio,
      NULL, core_id);
  if (created != pdTRUE) {
    return ESP_ERR_NO_MEM;
  }

  xSemaphoreTake(s_host_installed_sem, portMAX_DELAY);

  created = xTaskCreatePinnedToCore(usb_driver_task, "usb_driver", 4096, NULL,
                                    class_driver_prio, NULL, core_id);
  return (created == pdTRUE) ? ESP_OK : ESP_ERR_NO_MEM;
}

void usb_driver_get_diag_stats(usb_diag_stats_t *out_stats) {
  if (out_stats == NULL) {
    return;
  }
  portENTER_CRITICAL(&s_usb_pm_mux);
  out_stats->port_cycles = s_diag_port_cycles;
  out_stats->reopens = s_diag_reopens;
  out_stats->ep_recoveries = s_diag_ep_recoveries;
  portEXIT_CRITICAL(&s_usb_pm_mux);
}

void usb_driver_liveness_wake_driver(void) {
  usb_host_client_handle_t client = s_client_hdl;
  if (client != NULL) {
    (void)usb_host_client_unblock(client);
  }
}

uint32_t usb_driver_get_driver_liveness_count(void) {
  return atomic_load_explicit(&s_driver_liveness_count, memory_order_relaxed);
}

void usb_driver_liveness_wake_host(void) {
  if (s_host_installed) {
    (void)usb_host_lib_unblock();
  }
}

uint32_t usb_driver_get_host_liveness_count(void) {
  return atomic_load_explicit(&s_host_liveness_count, memory_order_relaxed);
}
