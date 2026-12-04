#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include <stdbool.h>

#include "blind_test.h"
#include "esp_err.h"
#include "power_control.h"
#include "usb_driver.h"

/**
 * @brief Combined cross-module state snapshot serialized to WebSocket clients.
 */
typedef struct {
  bool include_amp_state;
  usb_amp_state_t amp;
  power_status_t power;
  blind_test_status_t blind_test;
} system_state_snapshot_t;

/**
 * @brief Initialize HTTP/WebSocket server state.
 */
esp_err_t web_server_init(void);

/**
 * @brief Start the HTTP static asset and WebSocket server on port 80.
 */
esp_err_t web_server_start(void);

/**
 * @brief Serialize @p snapshot to JSON and broadcast to connected WebSocket clients.
 */
void web_server_notify_state_changed(const system_state_snapshot_t *snapshot);

/**
 * @brief Gather current state from all modules and broadcast to WebSocket clients.
 */
void web_server_broadcast_current_state(bool include_amp_state);

/**
 * @brief Return true while an OTA firmware upload, verification, or pending
 *        reboot is in progress (used to keep the mains relay safely OFF).
 */
bool web_server_is_ota_in_progress(void);

/**
 * @brief Wait briefly for any queued Eco Sleep broadcast frame to flush over
 *        TCP before deciding whether to close client sockets.
 */
void web_server_flush_for_eco_sleep(void);

#define WEB_SERVER_OTA_UPLOAD_DEADLINE_MS 120000U

/**
 * @brief Trigger clean TCP close (FIN) on all open HTTP/WebSocket sessions
 *        and wait briefly for lwIP to flush before Eco Sleep or OTA reboot.
 */
void web_server_close_all_clients(void);

/**
 * @brief Lock-free liveness probe wake-up (via httpd_queue_work) and counter
 *        for the httpd task.
 */
bool web_server_liveness_wake(void);
uint32_t web_server_get_liveness_count(void);

/**
 * @brief Re-queue a pending WebSocket state broadcast if at least 10 s have
 *        elapsed since the last queue attempt (recovers dropped work items).
 */
void web_server_kick_stale_broadcast(void);

#endif  // WEB_SERVER_H
