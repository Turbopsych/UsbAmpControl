#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define WIFI_MDNS_HOSTNAME "amp"
#define WIFI_MDNS_INSTANCE_NAME "USB based amp control"

/**
 * @brief Optional callback invoked when the STA interface acquires an IPv4 address.
 */
typedef void (*wifi_got_ip_cb_t)(void *ctx);

/**
 * @brief Initialize NVS, esp_netif, default event loop, and Wi-Fi STA configuration.
 */
esp_err_t wifi_manager_init(wifi_got_ip_cb_t on_got_ip, void *cb_ctx);

/**
 * @brief Start Wi-Fi station connection and mDNS responder (amp.local).
 */
esp_err_t wifi_manager_start(void);

/**
 * @brief Return true if the STA interface currently holds an IP address.
 */
bool wifi_manager_is_connected(void);

/**
 * @brief Format the current STA IPv4 address into @p out_buf (e.g. for Origin/Host checks).
 */
esp_err_t wifi_manager_get_ip_str(char *out_buf, size_t buf_len);

#endif  // WIFI_MANAGER_H
