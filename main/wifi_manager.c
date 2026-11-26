#include "wifi_manager.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "secrets.h"

#define WIFI_RECONNECT_INITIAL_MS 1000U
#define WIFI_RECONNECT_MAX_MS 15000U

static const char *TAG = "WIFI_MGR";

static esp_netif_t *s_sta_netif = NULL;
static esp_timer_handle_t s_reconnect_timer = NULL;
static uint32_t s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
static volatile bool s_has_ip = false;
static wifi_got_ip_cb_t s_got_ip_cb = NULL;
static void *s_got_ip_ctx = NULL;

static void reconnect_timer_cb(void *arg) {
  (void)arg;
  esp_err_t err = esp_wifi_connect();
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "esp_wifi_connect() failed: %s", esp_err_to_name(err));
  }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
  (void)arg;
  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
    s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
    (void)esp_wifi_connect();
  } else if (event_base == WIFI_EVENT &&
             event_id == WIFI_EVENT_STA_DISCONNECTED) {
    s_has_ip = false;
    const wifi_event_sta_disconnected_t *disc =
        (const wifi_event_sta_disconnected_t *)event_data;
    uint8_t reason = (disc != NULL) ? disc->reason : 0U;
    uint32_t delay_ms = s_retry_delay_ms;
    s_retry_delay_ms = (s_retry_delay_ms * 2U > WIFI_RECONNECT_MAX_MS)
                           ? WIFI_RECONNECT_MAX_MS
                           : (s_retry_delay_ms * 2U);

    ESP_LOGW(TAG,
             "Wi-Fi disconnected (reason=%u); retrying in %" PRIu32 " ms...",
             (unsigned)reason, delay_ms);

    if (s_reconnect_timer != NULL) {
      (void)esp_timer_stop(s_reconnect_timer);
      (void)esp_timer_start_once(s_reconnect_timer,
                                 (uint64_t)delay_ms * 1000ULL);
    } else {
      (void)esp_wifi_connect();
    }
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)event_data;
    if (s_reconnect_timer != NULL) {
      (void)esp_timer_stop(s_reconnect_timer);
    }
    s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
    s_has_ip = true;
    ESP_LOGI(TAG, "Acquired IPv4: " IPSTR, IP2STR(&event->ip_info.ip));
    if (s_got_ip_cb != NULL) {
      s_got_ip_cb(s_got_ip_ctx);
    }
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_LOST_IP) {
    s_has_ip = false;
    ESP_LOGW(TAG, "Lost STA IPv4 address.");
  }
}

static esp_err_t start_mdns_service(void) {
  esp_err_t err = mdns_init();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "mDNS init failed: %s", esp_err_to_name(err));
    return err;
  }

  err = mdns_hostname_set(WIFI_MDNS_HOSTNAME);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "mDNS hostname set failed: %s", esp_err_to_name(err));
    return err;
  }

  err = mdns_instance_name_set(WIFI_MDNS_INSTANCE_NAME);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "mDNS instance set failed: %s", esp_err_to_name(err));
    return err;
  }

  err = mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "mDNS _http._tcp service registration failed: %s",
             esp_err_to_name(err));
  }

  ESP_LOGI(TAG, "mDNS responder active: http://%s.local", WIFI_MDNS_HOSTNAME);
  return ESP_OK;
}

esp_err_t wifi_manager_init(wifi_got_ip_cb_t on_got_ip, void *cb_ctx) {
  s_got_ip_cb = on_got_ip;
  s_got_ip_ctx = cb_ctx;

  esp_err_t nvs_err = nvs_flash_init();
  if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES ||
      nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_LOGW(TAG, "Erasing and re-initializing NVS (%s)...",
             esp_err_to_name(nvs_err));
    ESP_ERROR_CHECK(nvs_flash_erase());
    nvs_err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(nvs_err);

  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());

  const esp_timer_create_args_t timer_args = {
      .callback = &reconnect_timer_cb,
      .arg = NULL,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_reconn",
  };
  ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_reconnect_timer));

  s_sta_netif = esp_netif_create_default_wifi_sta();
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));

  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                             &wifi_event_handler, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                             &wifi_event_handler, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP,
                                             &wifi_event_handler, NULL));

  wifi_config_t wifi_config = {0};
  size_t ssid_len = strlen(WIFI_SSID);
  if (ssid_len == 0 || strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0) {
    ESP_LOGW(TAG, "WIFI_SSID is unconfigured placeholder; update main/secrets.h");
  }
  if (ssid_len == sizeof(wifi_config.sta.ssid)) {
    /* IEEE 802.11 allows a 32-octet SSID without NUL termination */
    memcpy(wifi_config.sta.ssid, WIFI_SSID, sizeof(wifi_config.sta.ssid));
  } else {
    if (ssid_len > sizeof(wifi_config.sta.ssid)) {
      ESP_LOGW(TAG, "WIFI_SSID exceeds 32 characters; truncating.");
    }
    strlcpy((char *)wifi_config.sta.ssid, WIFI_SSID,
            sizeof(wifi_config.sta.ssid));
  }

  if (strlen(WIFI_PASS) >= sizeof(wifi_config.sta.password)) {
    ESP_LOGW(TAG, "WIFI_PASS exceeds 63 characters; truncating.");
  }
  strlcpy((char *)wifi_config.sta.password, WIFI_PASS,
          sizeof(wifi_config.sta.password));

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
  return ESP_OK;
}

esp_err_t wifi_manager_start(void) {
  /* Initialize mDNS before esp_wifi_start so STA_START/GOT_IP events are seen */
  (void)start_mdns_service();
  ESP_ERROR_CHECK(esp_wifi_start());
  /* Disable Wi-Fi modem sleep on mains-powered controller for low WS latency */
  ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
  return ESP_OK;
}

bool wifi_manager_is_connected(void) { return s_has_ip; }

esp_err_t wifi_manager_get_ip_str(char *out_buf, size_t buf_len) {
  if (out_buf == NULL || buf_len == 0) {
    return ESP_ERR_INVALID_ARG;
  }
  out_buf[0] = '\0';
  if (!s_has_ip || s_sta_netif == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  esp_netif_ip_info_t ip_info;
  esp_err_t err = esp_netif_get_ip_info(s_sta_netif, &ip_info);
  if (err != ESP_OK) {
    return err;
  }
  snprintf(out_buf, buf_len, IPSTR, IP2STR(&ip_info.ip));
  return ESP_OK;
}
