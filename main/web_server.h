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
 * @brief Flush pending WebSocket broadcast and close active client sockets
 *        cleanly prior to suspending Wi-Fi for Eco Trigger Sleep.
 */
void web_server_prepare_for_eco_sleep(void);

#endif  // WEB_SERVER_H
