#ifndef LIVENESS_H
#define LIVENESS_H

#include <stdint.h>

#include "esp_err.h"

typedef enum {
  LIVENESS_TASK_MAIN = 0,
  LIVENESS_TASK_TRIGGER_MONITOR,
  LIVENESS_TASK_USB_DRIVER,
  LIVENESS_TASK_USB_HOST,
  LIVENESS_TASK_WIFI_MGR,
  LIVENESS_TASK_HTTPD,
  LIVENESS_TASK_COUNT
} liveness_task_id_t;

typedef struct {
  uint32_t rounds;
  uint32_t max_answer_ms[LIVENESS_TASK_COUNT];
} liveness_diag_stats_t;

/**
 * @brief Return the canonical diagnostic name for a supervised task slot.
 */
const char *liveness_task_name(liveness_task_id_t id);

/**
 * @brief Start the Core 0 liveness supervisor task (priority 6, stack 3072 B).
 *        Must be called after all supervised tasks have started.
 */
esp_err_t liveness_start(void (*main_wake_fn)(void),
                         uint32_t (*main_count_fn)(void),
                         void (*httpd_wake_request_fn)(void));

/**
 * @brief Snapshot completed liveness round count and per-task max answer latency.
 */
void liveness_get_diag_stats(liveness_diag_stats_t *out_stats);

#endif  // LIVENESS_H
