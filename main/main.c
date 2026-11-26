#include <stdbool.h>
#include <stdint.h>

#include "blind_test.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "power_control.h"
#include "usb_driver.h"
#include "web_server.h"
#include "wifi_manager.h"

#define USB_LIB_TASK_PRIORITY 4
#define USB_CLASS_TASK_PRIORITY 3
#define TRIGGER_TASK_PRIORITY 3

#define USB_CORE_ID 1
#define CONTROL_CORE_ID 0

#define EVENT_BIT_AMP_STATE (1UL << 0)
#define EVENT_BIT_POWER_STATE (1UL << 1)
#define EVENT_BIT_BLIND_TEST (1UL << 2)

static const char *TAG = "APP_MAIN";
static TaskHandle_t s_main_task_hdl = NULL;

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

void app_main(void) {
  /* Hold GPIO 14 mains relay low immediately and inspect warm-reset state */
  power_control_early_gpio_init();

  ESP_LOGI(TAG, "Initializing UsbAmpControl subsystems...");
  s_main_task_hdl = xTaskGetCurrentTaskHandle();

  ESP_ERROR_CHECK(wifi_manager_init(NULL, NULL));
  ESP_ERROR_CHECK(usb_driver_init(on_amp_state_changed, NULL));
  ESP_ERROR_CHECK(power_control_init(on_power_state_changed, NULL));
  ESP_ERROR_CHECK(blind_test_init(on_blind_test_changed, NULL));
  ESP_ERROR_CHECK(web_server_init());

  /* Elevate dispatcher priority above idle/mDNS so state broadcasts stay responsive */
  vTaskPrioritySet(NULL, TRIGGER_TASK_PRIORITY);

  ESP_ERROR_CHECK(usb_driver_start(USB_LIB_TASK_PRIORITY,
                                   USB_CLASS_TASK_PRIORITY, USB_CORE_ID));
  ESP_ERROR_CHECK(power_control_start(TRIGGER_TASK_PRIORITY, CONTROL_CORE_ID));
  ESP_ERROR_CHECK(wifi_manager_start());
  ESP_ERROR_CHECK(web_server_start());

  ESP_LOGI(TAG, "All subsystems started.");

  bool was_masking = blind_test_should_mask_state();

  while (1) {
    uint32_t notified_bits = 0;
    if (xTaskNotifyWait(0, UINT32_MAX, &notified_bits, portMAX_DELAY) ==
        pdTRUE) {
      bool now_masking = blind_test_should_mask_state();
      bool blind_event = (notified_bits & EVENT_BIT_BLIND_TEST) != 0;
      /* Include amp_state on USB changes and whenever blind-test masking toggles
       * or exits so clients immediately receive restored unmasked amp fields. */
      bool include_amp = ((notified_bits & EVENT_BIT_AMP_STATE) != 0) ||
                         (was_masking != now_masking) ||
                         (blind_event && !now_masking);
      was_masking = now_masking;
      web_server_broadcast_current_state(include_amp);
    }
  }
}
