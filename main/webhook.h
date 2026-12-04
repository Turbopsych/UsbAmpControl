#ifndef WEBHOOK_H
#define WEBHOOK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "webhook_http.h"

#define WEBHOOK_TRIGGER_COUNT 3U
#define WEBHOOK_HOOK_COUNT 6U
#define WEBHOOK_ERROR_MAX_LEN 16U

typedef struct {
  bool enabled;
  char url[WEBHOOK_URL_MAX_LEN + 1U];
} webhook_config_t;

typedef struct {
  bool has_result;
  int64_t timestamp_us;
  bool ok;
  int http_status;
  uint8_t attempts;
  char error[WEBHOOK_ERROR_MAX_LEN];
} webhook_result_t;

typedef struct {
  webhook_result_t last[WEBHOOK_HOOK_COUNT];
  uint32_t sent;
  uint32_t failed;
  uint32_t dropped;
} webhook_status_t;

/**
 * @brief Map (trigger 1..3, active true=on/false=off) to hook index 0..5.
 * @return Hook index [0, 5], or -1 for an out-of-range trigger.
 */
static inline int webhook_hook_index(uint8_t trigger, bool active) {
  if (trigger < 1U || trigger > WEBHOOK_TRIGGER_COUNT) {
    return -1;
  }
  return (int)(((trigger - 1U) * 2U) + (active ? 0U : 1U));
}

esp_err_t webhook_init(void);
esp_err_t webhook_start(void);
void webhook_notify_trigger(uint8_t trigger, bool active);
void webhook_notify_network_ready(void);
esp_err_t webhook_get_config(uint8_t trigger, bool active,
                             webhook_config_t *out_cfg);
esp_err_t webhook_set_config(uint8_t trigger, bool active, bool enabled,
                             const char *url);
esp_err_t webhook_test(uint8_t trigger, bool active);
void webhook_get_status(webhook_status_t *out_status);

#endif  // WEBHOOK_H
