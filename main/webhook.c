#include "webhook.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "webhook_client.h"
#include "wifi_manager.h"

#define WEBHOOK_NVS_NAMESPACE "hook_cfg"
#define WEBHOOK_BLOB_MAX_LEN (1U + WEBHOOK_URL_MAX_LEN)
#define WEBHOOK_FLAG_ENABLED 0x01U

#define WEBHOOK_QUEUE_LEN 8U
#define WEBHOOK_TASK_CORE 0
#define WEBHOOK_TASK_PRIORITY 2
#define WEBHOOK_TASK_STACK_BYTES 6144U

#define WEBHOOK_HTTP_TIMEOUT_MS 5000U
#define WEBHOOK_MAX_ATTEMPTS 3U
#define WEBHOOK_RETRY_DELAY_1_MS 2000U
#define WEBHOOK_RETRY_DELAY_2_MS 8000U
#define WEBHOOK_EVENT_MAX_AGE_US (60LL * 1000000LL)

typedef struct {
  uint8_t trigger;
  bool active;
  bool is_test;
  int64_t queued_us;
} webhook_event_t;

static const char *TAG = "WEBHOOK";

static const char *const k_nvs_keys[WEBHOOK_HOOK_COUNT] = {
    "t1_on", "t1_off", "t2_on", "t2_off", "t3_on", "t3_off",
};

static SemaphoreHandle_t s_mutex = NULL;
static _Atomic(QueueHandle_t) s_queue = NULL;
static _Atomic(TaskHandle_t) s_sender_task = NULL;

static webhook_config_t s_configs[WEBHOOK_HOOK_COUNT];
static webhook_result_t s_results[WEBHOOK_HOOK_COUNT];

static _Atomic uint8_t s_enabled_mask = 0U;
static _Atomic uint32_t s_sent = 0U;
static _Atomic uint32_t s_failed = 0U;
static _Atomic uint32_t s_dropped = 0U;

static void update_enabled_mask_locked(void) {
  uint8_t mask = 0U;
  for (size_t i = 0U; i < WEBHOOK_HOOK_COUNT; i++) {
    if (s_configs[i].enabled) {
      mask |= (uint8_t)(1U << i);
    }
  }
  atomic_store_explicit(&s_enabled_mask, mask, memory_order_release);
}

static void load_configs_from_nvs(void) {
  memset(s_configs, 0, sizeof(s_configs));

  nvs_handle_t handle = 0;
  esp_err_t err = nvs_open(WEBHOOK_NVS_NAMESPACE, NVS_READONLY, &handle);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    update_enabled_mask_locked();
    return;
  }
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "NVS open failed (%s); using empty webhook config",
             esp_err_to_name(err));
    update_enabled_mask_locked();
    return;
  }

  for (size_t i = 0U; i < WEBHOOK_HOOK_COUNT; i++) {
    size_t blob_len = 0U;
    err = nvs_get_blob(handle, k_nvs_keys[i], NULL, &blob_len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
      continue;
    }
    if (err != ESP_OK) {
      ESP_LOGW(TAG, "NVS read size failed for %s (%s)", k_nvs_keys[i],
               esp_err_to_name(err));
      continue;
    }
    if (blob_len == 0U || blob_len > WEBHOOK_BLOB_MAX_LEN) {
      ESP_LOGW(TAG, "Ignoring malformed blob length (%u) for %s",
               (unsigned)blob_len, k_nvs_keys[i]);
      continue;
    }

    uint8_t blob[WEBHOOK_BLOB_MAX_LEN];
    err = nvs_get_blob(handle, k_nvs_keys[i], blob, &blob_len);
    if (err != ESP_OK) {
      ESP_LOGW(TAG, "NVS read failed for %s (%s)", k_nvs_keys[i],
               esp_err_to_name(err));
      continue;
    }

    uint8_t flags = blob[0];
    if ((flags & (uint8_t)(~WEBHOOK_FLAG_ENABLED)) != 0U) {
      ESP_LOGW(TAG, "Ignoring malformed flags for %s", k_nvs_keys[i]);
      continue;
    }

    bool enabled = (flags & WEBHOOK_FLAG_ENABLED) != 0U;
    size_t url_len = blob_len - 1U;
    if (enabled && url_len == 0U) {
      ESP_LOGW(TAG, "Ignoring enabled empty hook %s", k_nvs_keys[i]);
      continue;
    }

    char url_buf[WEBHOOK_URL_MAX_LEN + 1U];
    if (url_len > 0U) {
      memcpy(url_buf, blob + 1U, url_len);
    }
    url_buf[url_len] = '\0';

    if (url_len > 0U &&
        (strlen(url_buf) != url_len || !webhook_http_url_is_valid(url_buf))) {
      ESP_LOGW(TAG, "Ignoring malformed URL in NVS for %s", k_nvs_keys[i]);
      continue;
    }

    s_configs[i].enabled = enabled;
    memcpy(s_configs[i].url, url_buf, url_len + 1U);
  }

  nvs_close(handle);
  update_enabled_mask_locked();
}

static void webhook_sender_task(void *arg) {
  (void)arg;

  QueueHandle_t queue = atomic_load_explicit(&s_queue, memory_order_acquire);
  webhook_event_t ev;

  while (xQueueReceive(queue, &ev, portMAX_DELAY) == pdTRUE) {
    int idx = webhook_hook_index(ev.trigger, ev.active);
    if (idx < 0) {
      atomic_fetch_add_explicit(&s_dropped, 1U, memory_order_relaxed);
      continue;
    }

    webhook_config_t cfg;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    cfg = s_configs[idx];
    xSemaphoreGive(s_mutex);

    if (cfg.url[0] == '\0' || (!ev.is_test && !cfg.enabled)) {
      atomic_fetch_add_explicit(&s_dropped, 1U, memory_order_relaxed);
      continue;
    }

    const int64_t expiry_us = ev.queued_us + WEBHOOK_EVENT_MAX_AGE_US;
    uint8_t attempts = 0U;
    int last_rc = 0;

    for (;;) {
      if (esp_timer_get_time() >= expiry_us) {
        break;
      }

      while (!wifi_manager_is_connected()) {
        int64_t rem_us = expiry_us - esp_timer_get_time();
        if (rem_us <= 0) {
          break;
        }
        uint32_t rem_ms = (uint32_t)((rem_us + 999LL) / 1000LL);
        TickType_t wait_ticks = pdMS_TO_TICKS(rem_ms);
        if (wait_ticks == 0U) {
          wait_ticks = 1U;
        }
        (void)ulTaskNotifyTake(pdTRUE, wait_ticks);
      }

      if (!wifi_manager_is_connected() || esp_timer_get_time() >= expiry_us) {
        break;
      }

      wifi_manager_notify_client_activity();
      last_rc = webhook_client_send(cfg.url, WEBHOOK_HTTP_TIMEOUT_MS);
      attempts++;

      ESP_LOGI(TAG, "Trigger %u %s%s attempt %u/%u -> rc=%d",
               (unsigned)ev.trigger, ev.active ? "on" : "off",
               ev.is_test ? " (test)" : "", (unsigned)attempts,
               (unsigned)WEBHOOK_MAX_ATTEMPTS, last_rc);

      if (last_rc > 0 || last_rc == WEBHOOK_CLIENT_ERR_RESOLVE) {
        break;
      }
      if (attempts >= WEBHOOK_MAX_ATTEMPTS) {
        break;
      }

      uint32_t wait_ms = (attempts == 1U) ? WEBHOOK_RETRY_DELAY_1_MS
                                          : WEBHOOK_RETRY_DELAY_2_MS;
      int64_t after_wait_us =
          esp_timer_get_time() + ((int64_t)wait_ms * 1000LL);
      if (after_wait_us >= expiry_us) {
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(wait_ms));
    }

    webhook_result_t res;
    memset(&res, 0, sizeof(res));
    res.has_result = true;
    res.timestamp_us = esp_timer_get_time();
    res.attempts = attempts;
    res.http_status = (attempts > 0U && last_rc > 0) ? last_rc : 0;
    res.ok = (attempts > 0U && last_rc >= 200 && last_rc <= 299);

    const char *err_class = "";
    if (!res.ok) {
      if (attempts == 0U) {
        err_class = "expired";
      } else if (last_rc == WEBHOOK_CLIENT_ERR_RESOLVE) {
        err_class = "dns";
      } else if (last_rc == WEBHOOK_CLIENT_ERR_TRANSPORT) {
        err_class = "transport";
      } else {
        err_class = "http_status";
      }
    }
    (void)snprintf(res.error, sizeof(res.error), "%s", err_class);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_results[idx] = res;
    xSemaphoreGive(s_mutex);

    if (res.ok) {
      atomic_fetch_add_explicit(&s_sent, 1U, memory_order_relaxed);
      ESP_LOGI(TAG, "Trigger %u %s delivered (status=%d, attempts=%u)",
               (unsigned)ev.trigger, ev.active ? "on" : "off", res.http_status,
               (unsigned)res.attempts);
    } else {
      atomic_fetch_add_explicit(&s_failed, 1U, memory_order_relaxed);
      ESP_LOGW(TAG, "Trigger %u %s failed (error=%s, status=%d, attempts=%u)",
               (unsigned)ev.trigger, ev.active ? "on" : "off", res.error,
               res.http_status, (unsigned)res.attempts);
    }
  }
}

esp_err_t webhook_init(void) {
  if (s_mutex != NULL &&
      atomic_load_explicit(&s_queue, memory_order_acquire) != NULL) {
    return ESP_OK;
  }

  s_mutex = xSemaphoreCreateMutex();
  if (s_mutex == NULL) {
    return ESP_ERR_NO_MEM;
  }

  QueueHandle_t q = xQueueCreate(WEBHOOK_QUEUE_LEN, sizeof(webhook_event_t));
  if (q == NULL) {
    vSemaphoreDelete(s_mutex);
    s_mutex = NULL;
    return ESP_ERR_NO_MEM;
  }

  memset(s_results, 0, sizeof(s_results));
  atomic_store_explicit(&s_sent, 0U, memory_order_relaxed);
  atomic_store_explicit(&s_failed, 0U, memory_order_relaxed);
  atomic_store_explicit(&s_dropped, 0U, memory_order_relaxed);

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  load_configs_from_nvs();
  xSemaphoreGive(s_mutex);

  atomic_store_explicit(&s_queue, q, memory_order_release);
  return ESP_OK;
}

esp_err_t webhook_start(void) {
  if (s_mutex == NULL ||
      atomic_load_explicit(&s_queue, memory_order_acquire) == NULL) {
    return ESP_ERR_INVALID_STATE;
  }
  if (atomic_load_explicit(&s_sender_task, memory_order_acquire) != NULL) {
    return ESP_OK;
  }

  TaskHandle_t task = NULL;
  BaseType_t ok = xTaskCreatePinnedToCore(
      webhook_sender_task, "webhook", WEBHOOK_TASK_STACK_BYTES, NULL,
      WEBHOOK_TASK_PRIORITY, &task, WEBHOOK_TASK_CORE);
  if (ok != pdPASS || task == NULL) {
    return ESP_ERR_NO_MEM;
  }

  atomic_store_explicit(&s_sender_task, task, memory_order_release);
  return ESP_OK;
}

void webhook_notify_trigger(uint8_t trigger, bool active) {
  int idx = webhook_hook_index(trigger, active);
  if (idx < 0) {
    return;
  }

  QueueHandle_t q = atomic_load_explicit(&s_queue, memory_order_acquire);
  if (q == NULL) {
    return;
  }

  uint8_t mask = atomic_load_explicit(&s_enabled_mask, memory_order_acquire);
  if ((mask & (uint8_t)(1U << idx)) == 0U) {
    return;
  }

  webhook_event_t ev = {
      .trigger = trigger,
      .active = active,
      .is_test = false,
      .queued_us = esp_timer_get_time(),
  };
  if (xQueueSend(q, &ev, 0) != pdTRUE) {
    atomic_fetch_add_explicit(&s_dropped, 1U, memory_order_relaxed);
  }
}

void webhook_notify_network_ready(void) {
  TaskHandle_t task =
      atomic_load_explicit(&s_sender_task, memory_order_acquire);
  if (task != NULL) {
    (void)xTaskNotifyGive(task);
  }
}

esp_err_t webhook_get_config(uint8_t trigger, bool active,
                             webhook_config_t *out_cfg) {
  int idx = webhook_hook_index(trigger, active);
  if (idx < 0 || out_cfg == NULL) {
    return ESP_ERR_INVALID_ARG;
  }
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  *out_cfg = s_configs[idx];
  xSemaphoreGive(s_mutex);
  return ESP_OK;
}

esp_err_t webhook_set_config(uint8_t trigger, bool active, bool enabled,
                             const char *url) {
  int idx = webhook_hook_index(trigger, active);
  if (idx < 0 || url == NULL) {
    return ESP_ERR_INVALID_ARG;
  }
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  size_t url_len = strlen(url);
  if (url_len > 0U && !webhook_http_url_is_valid(url)) {
    return ESP_ERR_INVALID_ARG;
  }
  if (enabled && url_len == 0U) {
    return ESP_ERR_INVALID_ARG;
  }

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (s_configs[idx].enabled == enabled &&
      strcmp(s_configs[idx].url, url) == 0) {
    xSemaphoreGive(s_mutex);
    return ESP_OK;
  }

  uint8_t blob[WEBHOOK_BLOB_MAX_LEN];
  blob[0] = enabled ? WEBHOOK_FLAG_ENABLED : 0x00U;
  if (url_len > 0U) {
    memcpy(blob + 1U, url, url_len);
  }

  nvs_handle_t handle = 0;
  esp_err_t err = nvs_open(WEBHOOK_NVS_NAMESPACE, NVS_READWRITE, &handle);
  if (err == ESP_OK) {
    err = nvs_set_blob(handle, k_nvs_keys[idx], blob, 1U + url_len);
    if (err == ESP_OK) {
      err = nvs_commit(handle);
    }
    nvs_close(handle);
  }

  if (err != ESP_OK) {
    xSemaphoreGive(s_mutex);
    ESP_LOGE(TAG, "Failed to persist webhook %s (%s)", k_nvs_keys[idx],
             esp_err_to_name(err));
    return err;
  }

  s_configs[idx].enabled = enabled;
  memcpy(s_configs[idx].url, url, url_len + 1U);
  update_enabled_mask_locked();
  xSemaphoreGive(s_mutex);

  ESP_LOGI(TAG, "Updated webhook %s (enabled=%d, has_url=%d)", k_nvs_keys[idx],
           enabled ? 1 : 0, url_len > 0U ? 1 : 0);
  return ESP_OK;
}

esp_err_t webhook_test(uint8_t trigger, bool active) {
  int idx = webhook_hook_index(trigger, active);
  if (idx < 0) {
    return ESP_ERR_INVALID_ARG;
  }
  QueueHandle_t q = atomic_load_explicit(&s_queue, memory_order_acquire);
  if (s_mutex == NULL || q == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  bool has_url = (s_configs[idx].url[0] != '\0');
  xSemaphoreGive(s_mutex);

  if (!has_url) {
    return ESP_ERR_INVALID_STATE;
  }

  webhook_event_t ev = {
      .trigger = trigger,
      .active = active,
      .is_test = true,
      .queued_us = esp_timer_get_time(),
  };
  if (xQueueSend(q, &ev, 0) != pdTRUE) {
    atomic_fetch_add_explicit(&s_dropped, 1U, memory_order_relaxed);
    return ESP_ERR_NO_MEM;
  }
  return ESP_OK;
}

void webhook_get_status(webhook_status_t *out_status) {
  if (out_status == NULL) {
    return;
  }
  memset(out_status, 0, sizeof(*out_status));
  if (s_mutex != NULL) {
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(out_status->last, s_results, sizeof(out_status->last));
    xSemaphoreGive(s_mutex);
  }
  out_status->sent = atomic_load_explicit(&s_sent, memory_order_relaxed);
  out_status->failed = atomic_load_explicit(&s_failed, memory_order_relaxed);
  out_status->dropped = atomic_load_explicit(&s_dropped, memory_order_relaxed);
}
