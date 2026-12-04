#include "liveness.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "power_control.h"
#include "usb_driver.h"
#include "web_server.h"
#include "wifi_manager.h"

#define LIVENESS_TASK_PRIORITY 6
#define LIVENESS_TASK_STACK_BYTES 3072U
#define LIVENESS_TASK_CORE_ID 0

#define LIVENESS_FIRST_ROUND_BOOT_MS 30000U
#define LIVENESS_PERIOD_ON_MS 10000U
#define LIVENESS_PERIOD_OFF_MS 60000U
#define LIVENESS_FAST_POLL_MS 5U
#define LIVENESS_FAST_POLL_WINDOW_MS 50U
#define LIVENESS_SLOW_POLL_MS 50U

#define LIVENESS_LIMIT_MAIN_MS 10000U
#define LIVENESS_LIMIT_TRIGGER_MS 10000U
#define LIVENESS_LIMIT_USB_DRIVER_MS 15000U
#define LIVENESS_LIMIT_USB_HOST_MS 15000U
#define LIVENESS_LIMIT_WIFI_MGR_MS 60000U
#define LIVENESS_LIMIT_HTTPD_MS 300000U
#define LIVENESS_RESEND_HTTPD_MS 60000U

_Static_assert(LIVENESS_LIMIT_HTTPD_MS > WEB_SERVER_OTA_UPLOAD_DEADLINE_MS,
               "httpd liveness limit must exceed OTA upload deadline");

static const char *TAG = "LIVENESS";

typedef void (*liveness_wake_fn_t)(void);
typedef uint32_t (*liveness_count_fn_t)(void);

typedef struct {
  const char *name;
  uint32_t limit_ms;
  uint32_t resend_ms;
  liveness_wake_fn_t wake;
  liveness_count_fn_t get_count;
} liveness_entry_t;

static void (*s_main_wake_fn)(void) = NULL;
static uint32_t (*s_main_count_fn)(void) = NULL;
static void (*s_httpd_wake_request_fn)(void) = NULL;

static portMUX_TYPE s_stats_mux = portMUX_INITIALIZER_UNLOCKED;
static liveness_diag_stats_t s_stats = {0};

static void wake_main_adapter(void) {
  if (s_main_wake_fn != NULL) {
    s_main_wake_fn();
  }
}

static uint32_t count_main_adapter(void) {
  return (s_main_count_fn != NULL) ? s_main_count_fn() : 0U;
}

static void wake_httpd_adapter(void) {
  if (s_httpd_wake_request_fn != NULL) {
    s_httpd_wake_request_fn();
  }
}

static const liveness_entry_t k_entries[LIVENESS_TASK_COUNT] = {
    [LIVENESS_TASK_MAIN] =
        {
            .name = "main",
            .limit_ms = LIVENESS_LIMIT_MAIN_MS,
            .resend_ms = 0U,
            .wake = wake_main_adapter,
            .get_count = count_main_adapter,
        },
    [LIVENESS_TASK_TRIGGER_MONITOR] =
        {
            .name = "trigger_monitor",
            .limit_ms = LIVENESS_LIMIT_TRIGGER_MS,
            .resend_ms = 0U,
            .wake = power_control_liveness_wake,
            .get_count = power_control_get_liveness_count,
        },
    [LIVENESS_TASK_USB_DRIVER] =
        {
            .name = "usb_driver",
            .limit_ms = LIVENESS_LIMIT_USB_DRIVER_MS,
            .resend_ms = 0U,
            .wake = usb_driver_liveness_wake_driver,
            .get_count = usb_driver_get_driver_liveness_count,
        },
    [LIVENESS_TASK_USB_HOST] =
        {
            .name = "usb_host",
            .limit_ms = LIVENESS_LIMIT_USB_HOST_MS,
            .resend_ms = 0U,
            .wake = usb_driver_liveness_wake_host,
            .get_count = usb_driver_get_host_liveness_count,
        },
    [LIVENESS_TASK_WIFI_MGR] =
        {
            .name = "wifi_mgr",
            .limit_ms = LIVENESS_LIMIT_WIFI_MGR_MS,
            .resend_ms = 0U,
            .wake = wifi_manager_liveness_wake,
            .get_count = wifi_manager_get_liveness_count,
        },
    [LIVENESS_TASK_HTTPD] =
        {
            .name = "httpd",
            .limit_ms = LIVENESS_LIMIT_HTTPD_MS,
            .resend_ms = LIVENESS_RESEND_HTTPD_MS,
            .wake = wake_httpd_adapter,
            .get_count = web_server_get_liveness_count,
        },
};

const char *liveness_task_name(liveness_task_id_t id) {
  if ((int)id < 0 || id >= LIVENESS_TASK_COUNT) {
    return "unknown";
  }
  return k_entries[id].name;
}

static void run_liveness_round(void) {
  uint32_t baseline[LIVENESS_TASK_COUNT] = {0};
  uint32_t answer_ms[LIVENESS_TASK_COUNT] = {0};
  uint32_t next_resend_ms[LIVENESS_TASK_COUNT] = {0};
  bool answered[LIVENESS_TASK_COUNT] = {false};

  int64_t round_start_us = esp_timer_get_time();

  for (size_t i = 0; i < (size_t)LIVENESS_TASK_COUNT; i++) {
    baseline[i] = k_entries[i].get_count();
    next_resend_ms[i] = k_entries[i].resend_ms;
  }
  for (size_t i = 0; i < (size_t)LIVENESS_TASK_COUNT; i++) {
    k_entries[i].wake();
  }

  size_t remaining = (size_t)LIVENESS_TASK_COUNT;
  while (remaining > 0U) {
    int64_t pre_elapsed_ms = (esp_timer_get_time() - round_start_us) / 1000LL;
    uint32_t poll_ms = (pre_elapsed_ms < (int64_t)LIVENESS_FAST_POLL_WINDOW_MS)
                           ? LIVENESS_FAST_POLL_MS
                           : LIVENESS_SLOW_POLL_MS;
    TickType_t ticks = pdMS_TO_TICKS(poll_ms);
    if (ticks == 0) {
      ticks = 1;
    }
    vTaskDelay(ticks);

    int64_t now_us = esp_timer_get_time();
    uint32_t elapsed_ms = (now_us > round_start_us)
                              ? (uint32_t)((now_us - round_start_us) / 1000LL)
                              : 0U;

    for (size_t i = 0; i < (size_t)LIVENESS_TASK_COUNT; i++) {
      if (answered[i]) {
        continue;
      }
      if (k_entries[i].get_count() != baseline[i]) {
        answered[i] = true;
        answer_ms[i] = elapsed_ms;
        remaining--;
        continue;
      }
      if (elapsed_ms >= k_entries[i].limit_ms) {
        ESP_LOGE(TAG,
                 "Liveness check failed: task '%s' did not answer within "
                 "%" PRIu32 " ms (elapsed %" PRIu32 " ms); aborting!",
                 k_entries[i].name, k_entries[i].limit_ms, elapsed_ms);
        abort();
      }
      if (k_entries[i].resend_ms > 0U && elapsed_ms >= next_resend_ms[i]) {
        k_entries[i].wake();
        while (next_resend_ms[i] <= elapsed_ms) {
          next_resend_ms[i] += k_entries[i].resend_ms;
        }
      }
    }
  }

  portENTER_CRITICAL(&s_stats_mux);
  s_stats.rounds++;
  for (size_t i = 0; i < (size_t)LIVENESS_TASK_COUNT; i++) {
    if (answer_ms[i] > s_stats.max_answer_ms[i]) {
      s_stats.max_answer_ms[i] = answer_ms[i];
    }
  }
  portEXIT_CRITICAL(&s_stats_mux);
}

static void liveness_task(void *arg) {
  (void)arg;

  int64_t uptime_ms = esp_timer_get_time() / 1000LL;
  if (uptime_ms < (int64_t)LIVENESS_FIRST_ROUND_BOOT_MS) {
    uint32_t wait_ms = (uint32_t)((int64_t)LIVENESS_FIRST_ROUND_BOOT_MS -
                                  uptime_ms);
    vTaskDelay(pdMS_TO_TICKS(wait_ms));
  }

  while (1) {
    run_liveness_round();

    uint32_t period_ms = power_control_is_powered_on() ? LIVENESS_PERIOD_ON_MS
                                                       : LIVENESS_PERIOD_OFF_MS;
    vTaskDelay(pdMS_TO_TICKS(period_ms));
  }
}

esp_err_t liveness_start(void (*main_wake_fn)(void),
                         uint32_t (*main_count_fn)(void),
                         void (*httpd_wake_request_fn)(void)) {
  if (main_wake_fn == NULL || main_count_fn == NULL ||
      httpd_wake_request_fn == NULL) {
    return ESP_ERR_INVALID_ARG;
  }
  s_main_wake_fn = main_wake_fn;
  s_main_count_fn = main_count_fn;
  s_httpd_wake_request_fn = httpd_wake_request_fn;

  BaseType_t ok = xTaskCreatePinnedToCore(
      liveness_task, "liveness", LIVENESS_TASK_STACK_BYTES, NULL,
      LIVENESS_TASK_PRIORITY, NULL, LIVENESS_TASK_CORE_ID);
  if (ok != pdTRUE) {
    ESP_LOGE(TAG, "Failed to create liveness supervisor task");
    return ESP_ERR_NO_MEM;
  }
  return ESP_OK;
}

void liveness_get_diag_stats(liveness_diag_stats_t *out_stats) {
  if (out_stats == NULL) {
    return;
  }
  portENTER_CRITICAL(&s_stats_mux);
  *out_stats = s_stats;
  portEXIT_CRITICAL(&s_stats_mux);
}
