#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define WIFI_MDNS_HOSTNAME "amp"
#define WIFI_HOSTNAME_MAX_LEN 32U
#define WIFI_MDNS_INSTANCE_NAME "USB based amp control"
#define WIFI_SETUP_AP_IP_STR "192.168.4.1"
#define WIFI_MAX_SCAN_RESULTS 20U

typedef enum {
  WIFI_ONBOARD_STATE_IDLE = 0,
  WIFI_ONBOARD_STATE_AP_ACTIVE,
  WIFI_ONBOARD_STATE_CONNECTING,
  WIFI_ONBOARD_STATE_CONNECTED,
  WIFI_ONBOARD_STATE_FAILED
} wifi_onboard_state_t;

typedef struct {
  char ssid[33];
  int8_t rssi;
  uint8_t authmode; /* 0 = WIFI_AUTH_OPEN, >0 = secured */
} wifi_scan_item_t;

typedef struct {
  bool ap_active;
  bool sta_connected;
  bool has_saved_creds;
  wifi_onboard_state_t state;
  char ap_ssid[33];
  char configured_ssid[33];
  char sta_ip[16];
  char fail_reason[48];
} wifi_manager_status_t;

typedef enum {
  WIFI_BOOT_BTN_EVENT_PRESS = 0,
  WIFI_BOOT_BTN_EVENT_HOLD_5S = 1,
} wifi_boot_btn_event_t;

typedef void (*wifi_wake_activity_cb_t)(void *ctx);
typedef void (*wifi_network_ready_cb_t)(void *ctx);
typedef void (*wifi_boot_btn_cb_t)(wifi_boot_btn_event_t event, void *ctx);

esp_err_t wifi_manager_init_and_start(void);
void wifi_manager_register_activity_cb(wifi_wake_activity_cb_t cb, void *ctx);
void wifi_manager_register_network_ready_cb(wifi_network_ready_cb_t cb,
                                            void *ctx);
void wifi_manager_register_boot_btn_cb(wifi_boot_btn_cb_t cb, void *ctx);
void wifi_manager_notify_portal_activity(void);
void wifi_manager_notify_client_activity(void);
void wifi_manager_set_low_power_standby(bool standby);
bool wifi_manager_can_eco_sleep(void);
bool wifi_manager_is_eco_suspended(void);
esp_err_t wifi_manager_enter_eco_sleep(void);
void wifi_manager_exit_eco_sleep(void);
bool wifi_manager_is_connected(void);
bool wifi_manager_is_ap_active(void);
esp_err_t wifi_manager_get_ip_str(char *buf, size_t buf_size);
typedef struct {
  uint32_t disconnects;
  uint8_t last_disconnect_reason;
  uint32_t connect_errors;
  uint32_t restarts;
} wifi_diag_stats_t;

void wifi_manager_get_status(wifi_manager_status_t *out_status);
void wifi_manager_get_diag_stats(wifi_diag_stats_t *out_stats);
esp_err_t wifi_manager_scan_networks(wifi_scan_item_t *out_items,
                                     size_t max_items, size_t *out_count);
esp_err_t wifi_manager_save_and_connect(const char *ssid,
                                        const char *password);
void wifi_manager_get_hostname(char *buf, size_t buf_size);
esp_err_t wifi_manager_set_hostname(const char *hostname, char *out_normalized,
                                    size_t out_size);
esp_err_t wifi_manager_reset_credentials(void);
void wifi_manager_liveness_wake(void);
uint32_t wifi_manager_get_liveness_count(void);

#endif  // WIFI_MANAGER_H
