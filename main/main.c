#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "blind_test.h"
#include "diag.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "liveness.h"
#include "nvs_flash.h"
#include "power_control.h"
#include "usb_driver.h"
#include "web_server.h"
#include "webhook.h"
#include "wifi_manager.h"

#define USB_LIB_TASK_PRIORITY 4
#define USB_CLASS_TASK_PRIORITY 3
#define TRIGGER_TASK_PRIORITY 3

#define USB_CORE_ID 1
#define CONTROL_CORE_ID 0

#define EVENT_BIT_AMP_STATE (1UL << 0)
#define EVENT_BIT_POWER_STATE (1UL << 1)
#define EVENT_BIT_BLIND_TEST (1UL << 2)
#define EVENT_BIT_NET_READY (1UL << 3)
#define EVENT_BIT_LIVENESS (1UL << 4)
#define EVENT_BIT_LIVENESS_HTTPD (1UL << 5)

static const char *TAG = "APP_MAIN";
static TaskHandle_t s_main_task_hdl = NULL;
static _Atomic uint32_t s_main_liveness_count = 0U;

static void main_liveness_wake(void) {
  TaskHandle_t hdl = s_main_task_hdl;
  if (hdl != NULL) {
    (void)xTaskNotify(hdl, EVENT_BIT_LIVENESS, eSetBits);
  }
}

static void main_liveness_request_httpd_wake(void) {
  TaskHandle_t hdl = s_main_task_hdl;
  if (hdl != NULL) {
    (void)xTaskNotify(hdl, EVENT_BIT_LIVENESS_HTTPD, eSetBits);
  }
}

static uint32_t main_liveness_count(void) {
  return atomic_load_explicit(&s_main_liveness_count, memory_order_relaxed);
}

static void on_amp_state_changed(void *ctx) {
  (void)ctx;
  if (s_main_task_hdl != NULL) {
    xTaskNotify(s_main_task_hdl, EVENT_BIT_AMP_STATE, eSetBits);
  }
}

static void on_power_state_changed(void *ctx) {
  (void)ctx;
  if (s_main_task_hdl != NULL) {
    xTaskNotify(s_main_task_hdl, EVENT_BIT_POWER_STATE, eSetBits);
  }
}

static void on_blind_test_changed(void *ctx) {
  (void)ctx;
  if (s_main_task_hdl != NULL) {
    xTaskNotify(s_main_task_hdl, EVENT_BIT_BLIND_TEST, eSetBits);
  }
}

static void on_wifi_wake_activity(void *ctx) {
  (void)ctx;
  power_control_notify_activity();
}

static void on_wifi_network_ready(void *ctx) {
  (void)ctx;
  webhook_notify_network_ready();
  if (s_main_task_hdl != NULL) {
    xTaskNotify(s_main_task_hdl, EVENT_BIT_NET_READY, eSetBits);
  }
}

static void on_boot_btn_event(wifi_boot_btn_event_t event, void *ctx) {
  (void)ctx;
  if (event == WIFI_BOOT_BTN_EVENT_PRESS) {
    power_control_clear_crash_lockout();
  } else if (event == WIFI_BOOT_BTN_EVENT_HOLD_5S) {
    (void)power_control_set_mode(POWER_MODE_AUTO);
  }
}

static void confirm_ota_image_valid_once(void) {
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
  static bool s_ota_confirmed = false;
  if (s_ota_confirmed) {
    return;
  }
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
  if (running != NULL &&
      esp_ota_get_state_partition(running, &ota_state) == ESP_OK &&
      ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
    esp_err_t ota_err = esp_ota_mark_app_valid_cancel_rollback();
    if (ota_err == ESP_OK) {
      s_ota_confirmed = true;
      ESP_LOGI(TAG,
               "Confirmed OTA image valid on partition '%s' after network and "
               "HTTP readiness.",
               running->label);
    } else {
      ESP_LOGW(TAG, "Failed to confirm OTA image valid: %s",
               esp_err_to_name(ota_err));
    }
  } else {
    s_ota_confirmed = true;
  }
#endif
}

void app_main(void) {
  /* Hold GPIO 14 mains relay low immediately and inspect warm-reset state */
  power_control_early_gpio_init();

#if CONFIG_IDF_TARGET_ESP32S3 && !CONFIG_SPIRAM
  /* PSRAM chip-select (SPICS1). ESP-IDF keeps it pulled up in light sleep only
   * when CONFIG_SPIRAM=y; without this it floats while the chip sleeps. */
  (void)gpio_sleep_set_pull_mode(GPIO_NUM_26, GPIO_PULLUP_ONLY);
#endif

  /* Initialize NVS early so both power_control and wifi_manager can load cfg */
  esp_err_t nvs_err = nvs_flash_init();
  if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES ||
      nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_LOGW(TAG, "Erasing and re-initializing NVS (%s)...",
             esp_err_to_name(nvs_err));
    ESP_ERROR_CHECK(nvs_flash_erase());
    nvs_err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(nvs_err);
  diag_init();

  /* Install shared GPIO ISR service & enable Light Sleep GPIO wakeup across
   * both RTC IOs (GPIO 0, 1, 2) and digital IO (GPIO 42). */
  esp_err_t isr_err = gpio_install_isr_service(0);
  if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE) {
    ESP_ERROR_CHECK(isr_err);
  }
  ESP_ERROR_CHECK(esp_sleep_enable_gpio_wakeup());

  ESP_LOGI(TAG, "Initializing UsbAmpControl subsystems...");
  s_main_task_hdl = xTaskGetCurrentTaskHandle();

  ESP_ERROR_CHECK(usb_driver_init(on_amp_state_changed, NULL));
  ESP_ERROR_CHECK(power_control_init(on_power_state_changed, NULL));
  ESP_ERROR_CHECK(blind_test_init(on_blind_test_changed, NULL));
  ESP_ERROR_CHECK(web_server_init());
  ESP_ERROR_CHECK(webhook_init());
  wifi_manager_register_activity_cb(on_wifi_wake_activity, NULL);
  wifi_manager_register_network_ready_cb(on_wifi_network_ready, NULL);
  wifi_manager_register_boot_btn_cb(on_boot_btn_event, NULL);

  /* Elevate dispatcher priority above idle/mDNS so state broadcasts stay responsive */
  vTaskPrioritySet(NULL, TRIGGER_TASK_PRIORITY);

  /* Enable DFS (240 MHz <-> 40 MHz) & Tickless Automatic Light Sleep before
   * starting USB Host so PLL/APB config is settled prior to PHY init; active
   * PM locks hold 240 MHz whenever the amp, USB bus, or SoftAP is running. */
  const esp_pm_config_t pm_cfg = {
      .max_freq_mhz = 240,
      .min_freq_mhz = 40,
      .light_sleep_enable = true,
  };
  ESP_ERROR_CHECK(esp_pm_configure(&pm_cfg));

  ESP_ERROR_CHECK(wifi_manager_init_and_start());
  ESP_ERROR_CHECK(web_server_start());
  ESP_ERROR_CHECK(webhook_start());
  ESP_ERROR_CHECK(usb_driver_start(USB_LIB_TASK_PRIORITY,
                                   USB_CLASS_TASK_PRIORITY, USB_CORE_ID));
  ESP_ERROR_CHECK(power_control_start(TRIGGER_TASK_PRIORITY, CONTROL_CORE_ID));
  ESP_ERROR_CHECK(liveness_start(main_liveness_wake, main_liveness_count,
                                 main_liveness_request_httpd_wake));

  ESP_LOGI(TAG, "All subsystems started (Tickless Light Sleep enabled).");

  bool was_masking = blind_test_should_mask_state();

  while (1) {
    uint32_t notified_bits = 0;
    if (xTaskNotifyWait(0, UINT32_MAX, &notified_bits, portMAX_DELAY) ==
        pdTRUE) {
      if ((notified_bits & EVENT_BIT_LIVENESS_HTTPD) != 0) {
        (void)web_server_liveness_wake();
      }
      if ((notified_bits & EVENT_BIT_LIVENESS) != 0) {
        web_server_kick_stale_broadcast();
      }
      atomic_fetch_add_explicit(&s_main_liveness_count, 1U,
                                memory_order_relaxed);
      if ((notified_bits & EVENT_BIT_NET_READY) != 0) {
        confirm_ota_image_valid_once();
      }
      uint32_t state_bits = notified_bits & (EVENT_BIT_AMP_STATE |
                                             EVENT_BIT_POWER_STATE |
                                             EVENT_BIT_BLIND_TEST);
      if (state_bits == 0) {
        continue;
      }
      bool now_masking = blind_test_should_mask_state();
      bool blind_event = (state_bits & EVENT_BIT_BLIND_TEST) != 0;
      /* Include amp_state on USB changes and whenever blind-test masking toggles
       * or exits so clients immediately receive restored unmasked amp fields. */
      bool include_amp = ((state_bits & EVENT_BIT_AMP_STATE) != 0) ||
                         (was_masking != now_masking) ||
                         (blind_event && !now_masking);
      was_masking = now_masking;
      web_server_broadcast_current_state(include_amp);
    }
  }
}
