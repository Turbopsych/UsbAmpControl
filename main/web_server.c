#include "web_server.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#include "cJSON.h"
#include "diag.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_pm.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "utf8_sanitize.h"
#include "web_security.h"
#include "webhook.h"
#include "wifi_manager.h"

#define HTTPD_SERVER_CORE_ID 0
#define HTTPD_SERVER_STACK_SIZE 8192
#define HTTPD_DESIRED_OPEN_SOCKETS 10
#define HTTPD_MAX_URI_HANDLERS 28
#define MAX_WS_CLIENTS 6
#define WS_MAX_RX_FRAME_LEN 256
#define WS_MAX_CONTROL_FRAME_LEN 125
#define WIFI_API_MAX_BODY_LEN 512
#define WEBHOOK_API_MAX_BODY_LEN 1024U
#define JSON_MAX_NESTING_DEPTH 4U
#define RECV_BODY_MAX_TIMEOUTS 2U
#define RECV_BODY_DEADLINE_US (10LL * 1000000LL)
#define OTA_RX_BUF_SIZE 4096U
#define OTA_UPLOAD_DEADLINE_US ((int64_t)WEB_SERVER_OTA_UPLOAD_DEADLINE_MS * 1000LL)
#define OTA_MAX_CONSECUTIVE_TIMEOUTS 6U
#define OTA_REBOOT_DELAY_US (800LL * 1000LL)
#define BCAST_STALE_US (10LL * 1000000LL)

#define CAPTIVE_PORTAL_SETUP_URL "http://" WIFI_SETUP_AP_IP_STR "/setup"

#if defined(CONFIG_LWIP_MAX_SOCKETS) && \
    ((CONFIG_LWIP_MAX_SOCKETS - 3) < HTTPD_DESIRED_OPEN_SOCKETS)
#define HTTPD_EFFECTIVE_OPEN_SOCKETS (CONFIG_LWIP_MAX_SOCKETS - 3)
#else
#define HTTPD_EFFECTIVE_OPEN_SOCKETS HTTPD_DESIRED_OPEN_SOCKETS
#endif

static const char *TAG = "WEB_SERVER";

static httpd_handle_t s_server = NULL;
static _Atomic uint32_t s_httpd_liveness_count = 0U;

/* Coalesced HTTPD work-queue broadcast slot (prevents UDP ctrl_sock overflow,
 * preserves include_amp_state across rapid multi-source updates, and runs all
 * cJSON serialization + WebSocket writes on the 8 KB HTTPD thread). */
static SemaphoreHandle_t s_bcast_mutex = NULL;
static StaticSemaphore_t s_bcast_mutex_buf;
static system_state_snapshot_t s_pending_snapshot = {0};
static bool s_has_pending_bcast = false;
static bool s_bcast_work_queued = false;
static int64_t s_bcast_queued_at_us = 0;
static bool s_prev_masked_state = false;
static bool s_ota_in_progress = false;
static esp_pm_lock_handle_t s_ota_no_ls_lock = NULL;
static esp_pm_lock_handle_t s_ota_cpu_lock = NULL;
static esp_timer_handle_t s_ota_reboot_timer = NULL;
static char s_asset_etag[20] = {0};

extern const uint8_t index_html_gz_start[] asm("_binary_index_html_gz_start");
extern const uint8_t index_html_gz_end[] asm("_binary_index_html_gz_end");
extern const uint8_t index_css_gz_start[] asm("_binary_index_css_gz_start");
extern const uint8_t index_css_gz_end[] asm("_binary_index_css_gz_end");
extern const uint8_t index_js_gz_start[] asm("_binary_index_js_gz_start");
extern const uint8_t index_js_gz_end[] asm("_binary_index_js_gz_end");
extern const uint8_t favicon_ico_gz_start[] asm("_binary_favicon_ico_gz_start");
extern const uint8_t favicon_ico_gz_end[] asm("_binary_favicon_ico_gz_end");
extern const uint8_t settings_html_gz_start[] asm("_binary_settings_html_gz_start");
extern const uint8_t settings_html_gz_end[] asm("_binary_settings_html_gz_end");

/* ========================================================================== *
 * 1. Origin / Host Security, Memory Zeroing, & UTF-8 Validation Helpers      *
 * ========================================================================== */

static void secure_zero_memory(void *ptr, size_t len) {
  volatile uint8_t *p = (volatile uint8_t *)ptr;
  while (len-- > 0) {
    *p++ = 0U;
  }
}

static void sanitize_utf8_string(const char *src, char *dst, size_t dst_size) {
  utf8_sanitize_cstr(src, dst, dst_size);
}

static esp_err_t send_json_error(httpd_req_t *req, const char *http_status,
                                 const char *message);
static esp_err_t send_json_error_closing(httpd_req_t *req,
                                         const char *http_status,
                                         const char *message);
static esp_err_t send_gzip_asset(httpd_req_t *req, const char *content_type,
                                 const char *cache_control, bool use_etag,
                                 const uint8_t *body, size_t body_len);

static bool is_allowed_host_authority(const char *authority) {
  char sta_ip[20] = {0};
  const char *sta_ip_ptr = NULL;
  if (wifi_manager_get_ip_str(sta_ip, sizeof(sta_ip)) == ESP_OK &&
      sta_ip[0] != '\0') {
    sta_ip_ptr = sta_ip;
  }
  char hostname[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  wifi_manager_get_hostname(hostname, sizeof(hostname));
  return web_is_allowed_host_authority(
      authority, hostname, WIFI_SETUP_AP_IP_STR,
      wifi_manager_is_ap_active(), sta_ip_ptr);
}

static bool is_allowed_origin_header(const char *origin_hdr) {
  char sta_ip[20] = {0};
  const char *sta_ip_ptr = NULL;
  if (wifi_manager_get_ip_str(sta_ip, sizeof(sta_ip)) == ESP_OK &&
      sta_ip[0] != '\0') {
    sta_ip_ptr = sta_ip;
  }
  char hostname[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  wifi_manager_get_hostname(hostname, sizeof(hostname));
  return web_is_allowed_origin_header(
      origin_hdr, hostname, WIFI_SETUP_AP_IP_STR,
      wifi_manager_is_ap_active(), sta_ip_ptr);
}

static bool check_lan_only_access(httpd_req_t *req, const char **out_reason) {
  bool ap_active = wifi_manager_is_ap_active();
  bool sta_connected = wifi_manager_is_connected();
  if (ap_active) {
    if (out_reason != NULL) {
      *out_reason = "Disabled while Setup SoftAP is active.";
    }
    return false;
  }
  if (!sta_connected) {
    if (out_reason != NULL) {
      *out_reason = "Requires active LAN Wi-Fi connection.";
    }
    return false;
  }

  char host_hdr[96] = {0};
  if (httpd_req_get_hdr_value_str(req, "Host", host_hdr, sizeof(host_hdr)) !=
      ESP_OK) {
    if (out_reason != NULL) {
      *out_reason = "Forbidden Host";
    }
    return false;
  }

  char origin_hdr[128] = {0};
  const char *origin_ptr = NULL;
  esp_err_t origin_err = httpd_req_get_hdr_value_str(
      req, "Origin", origin_hdr, sizeof(origin_hdr));
  if (origin_err == ESP_OK) {
    origin_ptr = origin_hdr;
  } else if (origin_err != ESP_ERR_NOT_FOUND) {
    if (out_reason != NULL) {
      *out_reason = "Invalid Origin";
    }
    return false;
  }

  char sta_ip[20] = {0};
  const char *sta_ip_ptr = NULL;
  if (wifi_manager_get_ip_str(sta_ip, sizeof(sta_ip)) == ESP_OK &&
      sta_ip[0] != '\0') {
    sta_ip_ptr = sta_ip;
  }
  char hostname[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  wifi_manager_get_hostname(hostname, sizeof(hostname));

  if (!web_is_allowed_lan_only_request(host_hdr, origin_ptr, hostname,
                                       WIFI_SETUP_AP_IP_STR, ap_active,
                                       sta_connected, sta_ip_ptr)) {
    if (out_reason != NULL) {
      *out_reason = (origin_ptr != NULL &&
                     web_is_allowed_lan_only_request(
                         host_hdr, NULL, hostname,
                         WIFI_SETUP_AP_IP_STR, ap_active, sta_connected,
                         sta_ip_ptr))
                        ? "Forbidden Origin"
                        : "Forbidden Host";
    }
    return false;
  }
  return true;
}

static esp_err_t validate_ws_handshake_headers(httpd_req_t *req) {
  const char *reason = "Forbidden";
  if (!check_lan_only_access(req, &reason)) {
    ESP_LOGW(TAG, "Rejected WS handshake (%s).", reason);
    (void)httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, reason);
    return ESP_ERR_INVALID_STATE;
  }
  return ESP_OK;
}

static size_t count_active_ws_clients(httpd_handle_t hd);

#if CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT
static esp_err_t ws_pre_handshake_cb(httpd_req_t *req) {
  esp_err_t err = validate_ws_handshake_headers(req);
  if (err != ESP_OK) {
    return err;
  }
  if (count_active_ws_clients(req->handle) >= MAX_WS_CLIENTS) {
    ESP_LOGW(TAG,
             "Max WebSocket clients (%d) reached; rejecting WS handshake.",
             MAX_WS_CLIENTS);
    (void)httpd_resp_set_status(req, "503 Service Unavailable");
    (void)httpd_resp_set_type(req, "text/plain");
    (void)httpd_resp_set_hdr(req, "Connection", "close");
    (void)httpd_resp_send(req, "Too many WebSocket clients",
                          HTTPD_RESP_USE_STRLEN);
    return ESP_ERR_INVALID_STATE;
  }
  return ESP_OK;
}
#endif

static esp_err_t validate_lan_http_api_request(httpd_req_t *req,
                                               bool closing_on_error) {
  const char *reason = "Forbidden";
  if (!check_lan_only_access(req, &reason)) {
    ESP_LOGW(TAG, "Rejected LAN-only API request '%s' (%s).", req->uri, reason);
    if (closing_on_error) {
      (void)send_json_error_closing(req, "403 Forbidden", reason);
    } else {
      (void)send_json_error(req, "403 Forbidden", reason);
    }
    return ESP_FAIL;
  }
  return ESP_OK;
}

static esp_err_t validate_http_api_request(httpd_req_t *req,
                                           bool require_json_post) {
  char host_hdr[96] = {0};
  if (httpd_req_get_hdr_value_str(req, "Host", host_hdr, sizeof(host_hdr)) !=
          ESP_OK ||
      !is_allowed_host_authority(host_hdr)) {
    ESP_LOGW(TAG, "Rejected API request with untrusted Host: '%s'", host_hdr);
    httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden Host");
    return ESP_FAIL;
  }

  char origin_hdr[128] = {0};
  esp_err_t origin_err = httpd_req_get_hdr_value_str(
      req, "Origin", origin_hdr, sizeof(origin_hdr));
  if (origin_err == ESP_OK) {
    if (!is_allowed_origin_header(origin_hdr)) {
      ESP_LOGW(TAG, "Rejected cross-origin API request from Origin: '%s'",
               origin_hdr);
      httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden Origin");
      return ESP_FAIL;
    }
  } else if (origin_err != ESP_ERR_NOT_FOUND) {
    httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Invalid Origin");
    return ESP_FAIL;
  }

  if (require_json_post) {
    char content_type[64] = {0};
    if (httpd_req_get_hdr_value_str(req, "Content-Type", content_type,
                                    sizeof(content_type)) != ESP_OK ||
        strncasecmp(content_type, "application/json", 16) != 0) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                          "Content-Type must be application/json");
      return ESP_FAIL;
    }
  }

  return ESP_OK;
}

/* ========================================================================== *
 * 2. HTTPD-Marshaled WebSocket Broadcast Transport                           *
 * ========================================================================== */

static size_t count_active_ws_clients(httpd_handle_t hd) {
  int fds[HTTPD_EFFECTIVE_OPEN_SOCKETS];
  size_t count = HTTPD_EFFECTIVE_OPEN_SOCKETS;
  if (httpd_get_client_list(hd, &count, fds) != ESP_OK) {
    return 0;
  }

  size_t ws_clients = 0;
  for (size_t i = 0; i < count; i++) {
    if (httpd_ws_get_fd_info(hd, fds[i]) == HTTPD_WS_CLIENT_WEBSOCKET) {
      ws_clients++;
    }
  }
  return ws_clients;
}

static cJSON *build_snapshot_json(const system_state_snapshot_t *snapshot,
                                  bool mask_identity);

static void ws_broadcast_work_cb(void *arg) {
  (void)arg;

  while (1) {
    system_state_snapshot_t snap = {0};

    xSemaphoreTake(s_bcast_mutex, portMAX_DELAY);
    if (!s_has_pending_bcast) {
      s_bcast_work_queued = false;
      xSemaphoreGive(s_bcast_mutex);
      return;
    }
    snap = s_pending_snapshot;
    s_has_pending_bcast = false;
    s_pending_snapshot.include_amp_state = false;
    xSemaphoreGive(s_bcast_mutex);

    bool mask_identity = (snap.blind_test.mode != BLIND_TEST_MODE_NONE) &&
                         snap.blind_test.is_running;
    cJSON *root = build_snapshot_json(&snap, mask_identity);
    if (root == NULL) {
      continue;
    }
    char *json_payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json_payload == NULL) {
      continue;
    }

    ESP_LOGD(TAG, "WS broadcast: %s", json_payload);

    if (s_server != NULL) {
      int fds[HTTPD_EFFECTIVE_OPEN_SOCKETS];
      size_t count = HTTPD_EFFECTIVE_OPEN_SOCKETS;
      if (httpd_get_client_list(s_server, &count, fds) == ESP_OK) {
        httpd_ws_frame_t ws_pkt = {
            .type = HTTPD_WS_TYPE_TEXT,
            .payload = (uint8_t *)json_payload,
            .len = strlen(json_payload),
        };

        for (size_t i = 0; i < count; i++) {
          int fd = fds[i];
          if (httpd_ws_get_fd_info(s_server, fd) == HTTPD_WS_CLIENT_WEBSOCKET) {
            esp_err_t err = httpd_ws_send_frame_async(s_server, fd, &ws_pkt);
            if (err != ESP_OK) {
              ESP_LOGW(TAG, "WS send failed on fd %d (%s); closing session.",
                       fd, esp_err_to_name(err));
              (void)httpd_sess_trigger_close(s_server, fd);
            }
          }
        }
      }
    }

    free(json_payload);
  }
}

static void queue_snapshot_broadcast(const system_state_snapshot_t *snapshot) {
  if (s_server == NULL || s_bcast_mutex == NULL || snapshot == NULL) {
    return;
  }

  bool schedule_work = false;
  int64_t now_us = esp_timer_get_time();
  xSemaphoreTake(s_bcast_mutex, portMAX_DELAY);
  if (snapshot->include_amp_state) {
    s_pending_snapshot.amp = snapshot->amp;
    s_pending_snapshot.include_amp_state = true;
  }
  s_pending_snapshot.power = snapshot->power;
  s_pending_snapshot.blind_test = snapshot->blind_test;
  s_has_pending_bcast = true;
  if (!s_bcast_work_queued) {
    s_bcast_work_queued = true;
    s_bcast_queued_at_us = now_us;
    schedule_work = true;
  }
  xSemaphoreGive(s_bcast_mutex);

  if (schedule_work) {
    esp_err_t err = httpd_queue_work(s_server, ws_broadcast_work_cb, NULL);
    if (err != ESP_OK) {
      ESP_LOGW(TAG, "Failed to queue WS broadcast work: %s",
               esp_err_to_name(err));
      xSemaphoreTake(s_bcast_mutex, portMAX_DELAY);
      s_bcast_work_queued = false;
      xSemaphoreGive(s_bcast_mutex);
    }
  }
}

void web_server_kick_stale_broadcast(void) {
  if (s_server == NULL || s_bcast_mutex == NULL) {
    return;
  }

  bool schedule_work = false;
  int64_t now_us = esp_timer_get_time();
  xSemaphoreTake(s_bcast_mutex, portMAX_DELAY);
  if (s_has_pending_bcast && (now_us - s_bcast_queued_at_us) >= BCAST_STALE_US) {
    s_bcast_work_queued = true;
    s_bcast_queued_at_us = now_us;
    schedule_work = true;
  }
  xSemaphoreGive(s_bcast_mutex);

  if (schedule_work) {
    esp_err_t err = httpd_queue_work(s_server, ws_broadcast_work_cb, NULL);
    if (err != ESP_OK) {
      ESP_LOGW(TAG, "Failed to re-queue stale WS broadcast work: %s",
               esp_err_to_name(err));
      xSemaphoreTake(s_bcast_mutex, portMAX_DELAY);
      s_bcast_work_queued = false;
      xSemaphoreGive(s_bcast_mutex);
    }
  }
}

/* ========================================================================== *
 * 3. JSON State Serialization                                                *
 * ========================================================================== */

static cJSON *build_amp_state_json(const usb_amp_state_t *amp,
                                   bool mask_identity) {
  cJSON *amp_json = cJSON_CreateObject();
  if (amp_json == NULL) {
    return NULL;
  }

  cJSON_AddBoolToObject(amp_json, "usb_connected", amp->usb_connected);
  cJSON_AddBoolToObject(amp_json, "has_valid_state", amp->has_valid_state);
  cJSON_AddBoolToObject(amp_json, "fir_capable", amp->fir_capable);
  cJSON_AddNumberToObject(amp_json, "amp_channels", amp->amp_channels);
  uint8_t src_mask = (amp->supported_sources_mask != 0U)
                         ? amp->supported_sources_mask
                         : HYPEX_SOURCE_MASK_ALL;
  cJSON_AddNumberToObject(amp_json, "supported_sources", src_mask);
  cJSON_AddNumberToObject(amp_json, "volume_db", amp->volume_db);
  cJSON_AddBoolToObject(amp_json, "is_muted", amp->is_muted);
  cJSON_AddBoolToObject(amp_json, "fault_active", amp->fault_active);
  cJSON_AddNumberToObject(amp_json, "fault_flags", amp->fault_flags);

  char safe_dev_name[HYPEX_DEVICE_NAME_MAX_LEN];
  char safe_prod_code[HYPEX_PRODUCT_CODE_MAX_LEN];
  char safe_fw_ver[HYPEX_FW_VERSION_MAX_LEN];
  sanitize_utf8_string(amp->device_name, safe_dev_name, sizeof(safe_dev_name));
  sanitize_utf8_string(amp->product_code, safe_prod_code,
                       sizeof(safe_prod_code));
  sanitize_utf8_string(amp->fw_version, safe_fw_ver, sizeof(safe_fw_ver));
  cJSON_AddStringToObject(amp_json, "device_name", safe_dev_name);
  cJSON_AddStringToObject(amp_json, "product_code", safe_prod_code);
  cJSON_AddStringToObject(amp_json, "fw_version", safe_fw_ver);

  if (!mask_identity) {
    cJSON_AddNumberToObject(amp_json, "current_source", amp->current_source);
    cJSON_AddNumberToObject(amp_json, "preset", amp->preset);
    cJSON_AddNumberToObject(amp_json, "sample_rate_khz",
                            (double)amp->sample_rate_dhz / 10.0);
    cJSON_AddNumberToObject(amp_json, "amp_temp_c", amp->amp_temp_c);
    cJSON_AddNumberToObject(amp_json, "psu_temp_c", amp->psu_temp_c);
    cJSON_AddBoolToObject(amp_json, "clip_active", amp->clip_active);
    cJSON_AddBoolToObject(amp_json, "thermal_dim", amp->thermal_dim_active);

    cJSON *source_array = cJSON_CreateArray();
    cJSON *offset_array = cJSON_CreateArray();
    cJSON *eq_on_array = cJSON_CreateArray();
    cJSON *fir_on_array = cJSON_CreateArray();
    cJSON *fir_loaded_array = cJSON_CreateArray();
    cJSON *fir_mode_array = cJSON_CreateArray();
    cJSON *fir_ld_mask_array = cJSON_CreateArray();
    cJSON *fir_en_mask_array = cJSON_CreateArray();
    if (source_array == NULL || offset_array == NULL || eq_on_array == NULL ||
        fir_on_array == NULL || fir_loaded_array == NULL ||
        fir_mode_array == NULL || fir_ld_mask_array == NULL ||
        fir_en_mask_array == NULL) {
      cJSON_Delete(source_array);
      cJSON_Delete(offset_array);
      cJSON_Delete(eq_on_array);
      cJSON_Delete(fir_on_array);
      cJSON_Delete(fir_loaded_array);
      cJSON_Delete(fir_mode_array);
      cJSON_Delete(fir_ld_mask_array);
      cJSON_Delete(fir_en_mask_array);
      cJSON_Delete(amp_json);
      return NULL;
    }
    for (int i = 0; i < 3; i++) {
      cJSON_AddItemToArray(source_array,
                           cJSON_CreateNumber(amp->preset_source[i]));
      cJSON_AddItemToArray(
          offset_array,
          cJSON_CreateNumber((double)amp->preset_offset_centi_db[i] / 100.0));
      cJSON_AddItemToArray(eq_on_array, cJSON_CreateBool(amp->is_eq_on[i]));
      cJSON_AddItemToArray(fir_on_array, cJSON_CreateBool(amp->is_fir_on[i]));
      cJSON_AddItemToArray(fir_loaded_array,
                           cJSON_CreateBool(amp->is_fir_loaded[i]));
      cJSON_AddItemToArray(fir_mode_array,
                           cJSON_CreateNumber(amp->fir_mode[i]));
      cJSON_AddItemToArray(fir_ld_mask_array,
                           cJSON_CreateNumber(amp->fir_loaded_mask[i]));
      cJSON_AddItemToArray(fir_en_mask_array,
                           cJSON_CreateNumber(amp->fir_enabled_mask[i]));
    }
    cJSON_AddItemToObject(amp_json, "preset_source", source_array);
    cJSON_AddItemToObject(amp_json, "preset_offset_db", offset_array);
    cJSON_AddItemToObject(amp_json, "eq_on", eq_on_array);
    cJSON_AddItemToObject(amp_json, "fir_on", fir_on_array);
    cJSON_AddItemToObject(amp_json, "fir_loaded", fir_loaded_array);
    cJSON_AddItemToObject(amp_json, "fir_mode", fir_mode_array);
    cJSON_AddItemToObject(amp_json, "fir_loaded_mask", fir_ld_mask_array);
    cJSON_AddItemToObject(amp_json, "fir_enabled_mask", fir_en_mask_array);

    char safe_filter_name[HYPEX_FILTER_NAME_MAX_LEN];
    sanitize_utf8_string(amp->filter_name, safe_filter_name,
                         sizeof(safe_filter_name));
    cJSON_AddStringToObject(amp_json, "filter_name", safe_filter_name);
  }

  return amp_json;
}

static cJSON *build_power_status_json(const power_status_t *power) {
  cJSON *power_json = cJSON_CreateObject();
  if (power_json == NULL) {
    return NULL;
  }
  cJSON_AddNumberToObject(power_json, "mode", power->mode);
  cJSON_AddNumberToObject(power_json, "state", power->state);
  cJSON_AddBoolToObject(power_json, "relay_on", power->relay_on);
  cJSON_AddBoolToObject(power_json, "vbus_fault", power->vbus_fault);
  cJSON_AddBoolToObject(power_json, "crash_lockout", power->crash_lockout);
  cJSON_AddBoolToObject(power_json, "eco_sleep", power->eco_sleep_enabled);
  cJSON_AddBoolToObject(power_json, "eco_sleeping", power->eco_sleep_active);
  cJSON_AddNumberToObject(power_json, "active_trigger_preset",
                          power->active_trigger_preset);
  cJSON_AddNumberToObject(power_json, "off_delay_remaining_ms",
                          power->off_delay_remaining_ms);
  cJSON_AddNumberToObject(power_json, "cooldown_remaining_ms",
                          power->cooldown_remaining_ms);
  return power_json;
}

static cJSON *build_blind_test_json(const blind_test_status_t *bt) {
  cJSON *bt_json = cJSON_CreateObject();
  if (bt_json == NULL) {
    return NULL;
  }
  cJSON_AddNumberToObject(bt_json, "mode", bt->mode);
  cJSON_AddBoolToObject(bt_json, "is_running", bt->is_running);
  cJSON_AddBoolToObject(bt_json, "is_finished", bt->is_finished);
  cJSON_AddBoolToObject(bt_json, "is_switching", bt->is_switching);
  cJSON_AddBoolToObject(bt_json, "mute_on_switch", bt->mute_on_switch);
  cJSON_AddNumberToObject(bt_json, "elapsed_ms", bt->elapsed_ms);
  cJSON_AddNumberToObject(bt_json, "preset_a", bt->preset_a);
  cJSON_AddNumberToObject(bt_json, "preset_b", bt->preset_b);
  if (bt->is_running && bt->mode == BLIND_TEST_MODE_AB && !bt->mute_on_switch) {
    /* Hide live tally in unmuted A/B so repeated clicks cannot probe hidden
     * transition boundaries via DevTools. */
    cJSON_AddNumberToObject(bt_json, "likes_total", -1);
  } else {
    cJSON_AddNumberToObject(bt_json, "likes_total", bt->likes_total);
    cJSON_AddBoolToObject(bt_json, "segment_liked", bt->segment_liked);
  }
  cJSON_AddNumberToObject(bt_json, "active_slot", bt->active_slot);
  cJSON_AddNumberToObject(bt_json, "current_trial", bt->current_trial);
  cJSON_AddNumberToObject(bt_json, "completed_trials", bt->completed_trials);
  cJSON_AddNumberToObject(bt_json, "total_trials", bt->total_trials);

  if (bt->is_finished) {
    cJSON_AddNumberToObject(bt_json, "likes_a", bt->likes_a);
    cJSON_AddNumberToObject(bt_json, "likes_b", bt->likes_b);
    cJSON_AddNumberToObject(bt_json, "exposure_a_ms", bt->exposure_a_ms);
    cJSON_AddNumberToObject(bt_json, "exposure_b_ms", bt->exposure_b_ms);
    cJSON_AddNumberToObject(bt_json, "correct_guesses", bt->correct_guesses);
    if (bt->has_p_value && isfinite(bt->p_value)) {
      cJSON_AddNumberToObject(bt_json, "p_value", bt->p_value);
    }
  }
  return bt_json;
}

static cJSON *build_snapshot_json(const system_state_snapshot_t *snapshot,
                                  bool mask_identity) {
  cJSON *root = cJSON_CreateObject();
  if (root == NULL) {
    return NULL;
  }

  if (snapshot->include_amp_state) {
    cJSON *amp_json = build_amp_state_json(&snapshot->amp, mask_identity);
    if (amp_json != NULL) {
      cJSON_AddItemToObject(root, "amp_state", amp_json);
    }
  }

  cJSON *power_json = build_power_status_json(&snapshot->power);
  if (power_json != NULL) {
    cJSON_AddItemToObject(root, "power_status", power_json);
  }

  if (snapshot->blind_test.mode != BLIND_TEST_MODE_NONE) {
    cJSON *ab_json = build_blind_test_json(&snapshot->blind_test);
    if (ab_json != NULL) {
      cJSON_AddItemToObject(root, "ab_test", ab_json);
    }
  }

  return root;
}

void web_server_notify_state_changed(const system_state_snapshot_t *snapshot) {
  if (s_server == NULL || snapshot == NULL) {
    return;
  }
  queue_snapshot_broadcast(snapshot);
}

void web_server_broadcast_current_state(bool include_amp_state) {
  bool mask_now = blind_test_should_mask_state();
  if (s_bcast_mutex != NULL &&
      xSemaphoreTake(s_bcast_mutex, portMAX_DELAY) == pdTRUE) {
    /* Automatically push unmasked amp_state whenever blind-test masking ends */
    if (s_prev_masked_state && !mask_now) {
      include_amp_state = true;
    }
    s_prev_masked_state = mask_now;
    xSemaphoreGive(s_bcast_mutex);
  }

  system_state_snapshot_t snapshot = {0};
  snapshot.include_amp_state = include_amp_state;
  if (include_amp_state) {
    usb_driver_get_state(&snapshot.amp);
  }
  power_control_get_status(&snapshot.power);
  blind_test_get_status(&snapshot.blind_test);
  web_server_notify_state_changed(&snapshot);
}

void web_server_flush_for_eco_sleep(void) {
  if (s_server == NULL) {
    return;
  }
  /* Allow queued eco_sleeping broadcast frame to flush over TCP while client
   * sockets remain open so late activity can still abort Eco Sleep cleanly. */
  vTaskDelay(pdMS_TO_TICKS(60));
}

void web_server_close_all_clients(void) {
  if (s_server == NULL) {
    return;
  }
  int fds[HTTPD_EFFECTIVE_OPEN_SOCKETS];
  size_t count = HTTPD_EFFECTIVE_OPEN_SOCKETS;
  if (httpd_get_client_list(s_server, &count, fds) == ESP_OK) {
    for (size_t i = 0; i < count; i++) {
      (void)httpd_sess_trigger_close(s_server, fds[i]);
    }
  }
  /* Yield so httpd + lwIP transmit TCP FIN packets before Wi-Fi stop / reboot */
  vTaskDelay(pdMS_TO_TICKS(50));
}

static void send_unicast_state_to_client(httpd_req_t *req) {
  system_state_snapshot_t snapshot = {0};
  snapshot.include_amp_state = true;
  usb_driver_get_state(&snapshot.amp);
  power_control_get_status(&snapshot.power);
  blind_test_get_status(&snapshot.blind_test);

  bool mask_identity = (snapshot.blind_test.mode != BLIND_TEST_MODE_NONE) &&
                       snapshot.blind_test.is_running;
  cJSON *root = build_snapshot_json(&snapshot, mask_identity);
  if (root == NULL) {
    return;
  }

  char *json_string = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (json_string == NULL) {
    return;
  }

  ESP_LOGD(TAG, "WS unicast get_state: %s", json_string);

  httpd_ws_frame_t ws_pkt = {
      .type = HTTPD_WS_TYPE_TEXT,
      .payload = (uint8_t *)json_string,
      .len = strlen(json_string),
  };
  (void)httpd_ws_send_frame(req, &ws_pkt);
  free(json_string);
}

/* ========================================================================== *
 * 4. Strict JSON Validation & WebSocket RPC Dispatch                         *
 * ========================================================================== */

static bool json_parse_bounded_int(const cJSON *item, int min_val, int max_val,
                                   int *out_val) {
  if (!cJSON_IsNumber(item)) {
    return false;
  }
  return web_parse_bounded_double_int(item->valuedouble, min_val, max_val,
                                      out_val);
}

static bool json_parse_bool_flag(const cJSON *item, bool *out_val) {
  if (out_val == NULL || item == NULL) {
    return false;
  }
  if (cJSON_IsBool(item)) {
    *out_val = cJSON_IsTrue(item);
    return true;
  }
  int iv = 0;
  if (json_parse_bounded_int(item, 0, 1, &iv)) {
    *out_val = (iv == 1);
    return true;
  }
  return false;
}

static void dispatch_ws_command(httpd_req_t *req, const char *action,
                                const cJSON *value_json) {
  control_action_t cmd = {0};
  wifi_manager_notify_client_activity();

  /* Foreground browser heartbeats must NOT reset the Eco Trigger Sleep idle
   * timer so an open idle tab still lets the controller enter Eco Sleep. */
  if (strcmp(action, "ping") == 0) {
    static const char k_pong[] = "{\"pong\":true}";
    httpd_ws_frame_t pong_pkt = {
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)k_pong,
        .len = sizeof(k_pong) - 1U,
    };
    (void)httpd_ws_send_frame(req, &pong_pkt);
    return;
  }

  power_control_notify_activity();

  if (strcmp(action, "get_state") == 0) {
    send_unicast_state_to_client(req);
    return;
  }

  if (strcmp(action, "set_power_mode") == 0) {
    int mode = 0;
    if (json_parse_bounded_int(value_json, POWER_MODE_AUTO,
                               POWER_MODE_FORCE_OFF, &mode)) {
      (void)power_control_set_mode((power_mode_t)mode);
    } else {
      ESP_LOGW(TAG, "Rejected invalid set_power_mode payload.");
    }
    return;
  }

  if (strcmp(action, "clear_crash_lockout") == 0) {
    power_control_clear_crash_lockout();
    return;
  }

  if (strcmp(action, "set_eco_sleep") == 0) {
    bool eco = false;
    if (json_parse_bool_flag(value_json, &eco)) {
      (void)power_control_set_eco_sleep(eco);
    } else {
      ESP_LOGW(TAG, "Rejected invalid set_eco_sleep payload.");
    }
    return;
  }

  if (strcmp(action, "disable_test_mode") == 0) {
    (void)blind_test_disable_mode();
    return;
  }

  if (strcmp(action, "start_test") == 0) {
    if (!cJSON_IsObject(value_json)) {
      ESP_LOGW(TAG, "Rejected malformed start_test payload.");
      return;
    }
    int preset_a = 0;
    int preset_b = 0;
    int min_time = 0;
    int max_time = 0;
    const cJSON *mute_item = cJSON_GetObjectItem(value_json, "mute_on_switch");
    bool mute_on_switch = true;
    if (mute_item != NULL && !json_parse_bool_flag(mute_item, &mute_on_switch)) {
      ESP_LOGW(TAG, "Rejected invalid start_test mute_on_switch flag.");
      return;
    }

    if (json_parse_bounded_int(cJSON_GetObjectItem(value_json, "preset_a"),
                               PRESET_1, PRESET_3, &preset_a) &&
        json_parse_bounded_int(cJSON_GetObjectItem(value_json, "preset_b"),
                               PRESET_1, PRESET_3, &preset_b) &&
        preset_a != preset_b &&
        json_parse_bounded_int(cJSON_GetObjectItem(value_json, "min_time"), 1,
                               3599, &min_time) &&
        json_parse_bounded_int(cJSON_GetObjectItem(value_json, "max_time"), 2,
                               3600, &max_time) &&
        min_time < max_time) {
      blind_ab_config_t cfg = {
          .preset_a = (uint8_t)preset_a,
          .preset_b = (uint8_t)preset_b,
          .min_time_s = (uint32_t)min_time,
          .max_time_s = (uint32_t)max_time,
          .mute_on_switch = mute_on_switch,
      };
      (void)blind_test_start_ab(&cfg);
    } else {
      ESP_LOGW(TAG, "Rejected out-of-range start_test configuration.");
    }
    return;
  }

  if (strcmp(action, "stop_test") == 0) {
    (void)blind_test_stop();
    return;
  }

  if (strcmp(action, "reset_test") == 0) {
    (void)blind_test_reset();
    return;
  }

  if (strcmp(action, "ab_like") == 0) {
    (void)blind_test_record_ab_like();
    return;
  }

  if (strcmp(action, "start_abx") == 0) {
    if (!cJSON_IsObject(value_json)) {
      ESP_LOGW(TAG, "Rejected malformed start_abx payload.");
      return;
    }
    int preset_a = 0;
    int preset_b = 0;
    int trials = 0;
    const cJSON *mute_item = cJSON_GetObjectItem(value_json, "mute_on_switch");
    bool mute_on_switch = true;
    if (mute_item != NULL && !json_parse_bool_flag(mute_item, &mute_on_switch)) {
      ESP_LOGW(TAG, "Rejected invalid start_abx mute_on_switch flag.");
      return;
    }

    if (json_parse_bounded_int(cJSON_GetObjectItem(value_json, "preset_a"),
                               PRESET_1, PRESET_3, &preset_a) &&
        json_parse_bounded_int(cJSON_GetObjectItem(value_json, "preset_b"),
                               PRESET_1, PRESET_3, &preset_b) &&
        preset_a != preset_b &&
        json_parse_bounded_int(cJSON_GetObjectItem(value_json, "trials"), 5,
                               100, &trials)) {
      blind_abx_config_t cfg = {
          .preset_a = (uint8_t)preset_a,
          .preset_b = (uint8_t)preset_b,
          .total_trials = (uint16_t)trials,
          .mute_on_switch = mute_on_switch,
      };
      (void)blind_test_start_abx(&cfg);
    } else {
      ESP_LOGW(TAG, "Rejected out-of-range start_abx configuration.");
    }
    return;
  }

  if (strcmp(action, "abx_select_slot") == 0) {
    int slot = 0;
    if (json_parse_bounded_int(value_json, BLIND_ABX_SLOT_A, BLIND_ABX_SLOT_X,
                               &slot)) {
      (void)blind_test_abx_select_slot((blind_abx_slot_t)slot);
    } else if (cJSON_IsString(value_json) && value_json->valuestring != NULL) {
      if (strcasecmp(value_json->valuestring, "A") == 0) {
        (void)blind_test_abx_select_slot(BLIND_ABX_SLOT_A);
      } else if (strcasecmp(value_json->valuestring, "B") == 0) {
        (void)blind_test_abx_select_slot(BLIND_ABX_SLOT_B);
      } else if (strcasecmp(value_json->valuestring, "X") == 0) {
        (void)blind_test_abx_select_slot(BLIND_ABX_SLOT_X);
      } else {
        ESP_LOGW(TAG, "Rejected unknown ABX slot string.");
      }
    } else {
      ESP_LOGW(TAG, "Rejected invalid abx_select_slot payload.");
    }
    return;
  }

  if (strcmp(action, "abx_guess") == 0) {
    bool guess_is_a = false;
    if (json_parse_bool_flag(value_json, &guess_is_a)) {
      (void)blind_test_abx_submit_guess(guess_is_a);
    } else if (cJSON_IsString(value_json) && value_json->valuestring != NULL) {
      if (strcasecmp(value_json->valuestring, "A") == 0 ||
          strcasecmp(value_json->valuestring, "presetA") == 0) {
        (void)blind_test_abx_submit_guess(true);
      } else if (strcasecmp(value_json->valuestring, "B") == 0 ||
                 strcasecmp(value_json->valuestring, "presetB") == 0) {
        (void)blind_test_abx_submit_guess(false);
      } else {
        ESP_LOGW(TAG, "Rejected unknown abx_guess string.");
      }
    } else {
      ESP_LOGW(TAG, "Rejected invalid abx_guess payload.");
    }
    return;
  }

  if (strcmp(action, "set_volume") == 0) {
    if (!cJSON_IsNumber(value_json) || !isfinite(value_json->valuedouble)) {
      ESP_LOGW(TAG, "Rejected non-numeric set_volume payload.");
      return;
    }
    double db = value_json->valuedouble;
    if (db < (double)HYPEX_VOLUME_MIN_DB || db > (double)HYPEX_VOLUME_MAX_DB) {
      ESP_LOGW(TAG, "Rejected out-of-range volume %.2f dB.", db);
      return;
    }
    long centi_db = lround(db * 100.0);
    if (centi_db < HYPEX_VOLUME_MIN_CENTI_DB) {
      centi_db = HYPEX_VOLUME_MIN_CENTI_DB;
    } else if (centi_db > HYPEX_VOLUME_MAX_CENTI_DB) {
      centi_db = HYPEX_VOLUME_MAX_CENTI_DB;
    }
    cmd.action = ACTION_SET_VOLUME;
    cmd.value = (int16_t)centi_db;
    (void)usb_driver_enqueue_command(cmd);
    return;
  }

  if (strcmp(action, "set_mute") == 0) {
    if (blind_test_is_mute_switching()) {
      ESP_LOGW(TAG, "Ignoring 'set_mute' during blind test switch window.");
      return;
    }
    bool mute = false;
    if (json_parse_bool_flag(value_json, &mute)) {
      cmd.action = ACTION_SET_MUTE;
      cmd.value = mute ? 1 : 0;
      (void)usb_driver_enqueue_command(cmd);
    } else {
      ESP_LOGW(TAG, "Rejected invalid set_mute payload.");
    }
    return;
  }

  /* Block direct preset/EQ/FIR/source mutations while a blind test is running */
  if (blind_test_is_active()) {
    ESP_LOGW(TAG, "Ignoring '%s' while blind test is active.", action);
    return;
  }

  if (strcmp(action, "set_preset") == 0) {
    int preset = 0;
    if (json_parse_bounded_int(value_json, PRESET_1, PRESET_3, &preset)) {
      cmd.action = ACTION_SET_PRESET;
      cmd.value = (int16_t)preset;
      (void)usb_driver_enqueue_command(cmd);
    } else {
      ESP_LOGW(TAG, "Rejected out-of-range set_preset payload.");
    }
  } else if (strcmp(action, "set_eq_p1") == 0 ||
             strcmp(action, "set_eq_p2") == 0 ||
             strcmp(action, "set_eq_p3") == 0) {
    bool eq_enable = false;
    if (json_parse_bool_flag(value_json, &eq_enable)) {
      if (action[8] == '1') {
        cmd.action = ACTION_SET_EQ_P1;
      } else if (action[8] == '2') {
        cmd.action = ACTION_SET_EQ_P2;
      } else {
        cmd.action = ACTION_SET_EQ_P3;
      }
      cmd.value = eq_enable ? 1 : 0;
      (void)usb_driver_enqueue_command(cmd);
    } else {
      ESP_LOGW(TAG, "Rejected invalid %s payload.", action);
    }
  } else if (strcmp(action, "set_fir_p1") == 0 ||
             strcmp(action, "set_fir_p2") == 0 ||
             strcmp(action, "set_fir_p3") == 0) {
    bool fir_enable = false;
    if (json_parse_bool_flag(value_json, &fir_enable)) {
      if (action[9] == '1') {
        cmd.action = ACTION_SET_FIR_P1;
      } else if (action[9] == '2') {
        cmd.action = ACTION_SET_FIR_P2;
      } else {
        cmd.action = ACTION_SET_FIR_P3;
      }
      cmd.value = fir_enable ? 1 : 0;
      (void)usb_driver_enqueue_command(cmd);
    } else {
      ESP_LOGW(TAG, "Rejected invalid %s payload.", action);
    }
  } else if (strcmp(action, "set_source_p1") == 0 ||
             strcmp(action, "set_source_p2") == 0 ||
             strcmp(action, "set_source_p3") == 0) {
    int src = 0;
    if (json_parse_bounded_int(value_json, SOURCE_SCAN, SOURCE_EXT, &src) &&
        usb_driver_is_source_supported(src)) {
      if (action[12] == '1') {
        cmd.action = ACTION_SET_SOURCE_P1;
      } else if (action[12] == '2') {
        cmd.action = ACTION_SET_SOURCE_P2;
      } else {
        cmd.action = ACTION_SET_SOURCE_P3;
      }
      cmd.value = (int16_t)src;
      (void)usb_driver_enqueue_command(cmd);
    } else {
      ESP_LOGW(TAG, "Rejected invalid %s payload.", action);
    }
  } else {
    ESP_LOGW(TAG, "Unknown WebSocket command: %s", action);
  }
}

static esp_err_t websocket_handler(httpd_req_t *req) {
  if (req->method == HTTP_GET) {
    int sockfd = httpd_req_to_sockfd(req);
    if (httpd_ws_get_fd_info(req->handle, sockfd) !=
        HTTPD_WS_CLIENT_WEBSOCKET) {
      if (validate_ws_handshake_headers(req) != ESP_OK) {
        return ESP_FAIL;
      }
      httpd_resp_set_status(req, "426 Upgrade Required");
      httpd_resp_set_hdr(req, "Upgrade", "websocket");
      return httpd_resp_send(req, "WebSocket Upgrade Required",
                             HTTPD_RESP_USE_STRLEN);
    }

#if !CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT
    if (validate_ws_handshake_headers(req) != ESP_OK) {
      return ESP_FAIL;
    }
#endif

    size_t active_ws = count_active_ws_clients(req->handle);
    if (active_ws > MAX_WS_CLIENTS) {
      ESP_LOGW(TAG, "Max WebSocket clients (%d) reached; closing socket #%d.",
               MAX_WS_CLIENTS, sockfd);
      /* Do NOT call close(sockfd) here; returning ESP_FAIL lets httpd_sess_delete
       * close the descriptor exactly once without FD reuse races. */
      return ESP_FAIL;
    }

    ESP_LOGI(TAG, "WebSocket client connected on socket #%d (%zu/%d active).",
             sockfd, active_ws, MAX_WS_CLIENTS);
    power_control_notify_activity();
    wifi_manager_notify_client_activity();
    return ESP_OK;
  }

  if (wifi_manager_is_ap_active()) {
    ESP_LOGW(TAG, "Closing WS session because Setup SoftAP is active.");
    return ESP_FAIL;
  }

  httpd_ws_frame_t ws_pkt = {0};
  esp_err_t ret = httpd_ws_recv_frame(req, &ws_pkt, 0);
  if (ret != ESP_OK) {
    return ret;
  }

  /* Drain PONG payloads cleanly so TCP stream framing stays aligned */
  if (ws_pkt.type == HTTPD_WS_TYPE_PONG) {
    if (ws_pkt.len > 0) {
      if (ws_pkt.len > WS_MAX_CONTROL_FRAME_LEN) {
        return ESP_ERR_INVALID_SIZE;
      }
      uint8_t pong_buf[WS_MAX_CONTROL_FRAME_LEN + 1];
      ws_pkt.payload = pong_buf;
      return httpd_ws_recv_frame(req, &ws_pkt, WS_MAX_CONTROL_FRAME_LEN);
    }
    return ESP_OK;
  }

  if (!ws_pkt.final || ws_pkt.type != HTTPD_WS_TYPE_TEXT) {
    ESP_LOGW(TAG, "Rejected unsupported/fragmented WS frame (type=%d, final=%d)",
             (int)ws_pkt.type, (int)ws_pkt.final);
    return ESP_ERR_INVALID_ARG;
  }

  if (ws_pkt.len == 0 || ws_pkt.len > WS_MAX_RX_FRAME_LEN) {
    ESP_LOGW(TAG, "Rejected WS frame of invalid length (%zu bytes).",
             ws_pkt.len);
    return ESP_ERR_INVALID_SIZE;
  }

  uint8_t buf[WS_MAX_RX_FRAME_LEN + 1];
  ws_pkt.payload = buf;
  ret = httpd_ws_recv_frame(req, &ws_pkt, WS_MAX_RX_FRAME_LEN);
  if (ret != ESP_OK) {
    return ret;
  }
  buf[ws_pkt.len] = '\0';

  if (!web_json_depth_within_limit((const char *)buf, JSON_MAX_NESTING_DEPTH)) {
    ESP_LOGW(TAG, "Dropped overly nested JSON WebSocket frame.");
    return ESP_OK;
  }

  cJSON *root = cJSON_Parse((const char *)buf);
  if (root != NULL) {
    if (cJSON_IsObject(root)) {
      const cJSON *action_json = cJSON_GetObjectItem(root, "action");
      const cJSON *value_json = cJSON_GetObjectItem(root, "value");
      if (cJSON_IsString(action_json) && action_json->valuestring != NULL) {
        dispatch_ws_command(req, action_json->valuestring, value_json);
      }
    }
    cJSON_Delete(root);
  } else {
    ESP_LOGW(TAG, "Dropped malformed JSON WebSocket frame.");
  }

  return ESP_OK;
}

/* ========================================================================== *
 * 5. Wi-Fi Captive Portal & Onboarding REST API                              *
 * ========================================================================== */

static void set_common_security_headers(httpd_req_t *req,
                                        const char *cache_control) {
  httpd_resp_set_hdr(req, "Cache-Control", cache_control);
  httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
}

static esp_err_t send_json_response(httpd_req_t *req, const char *http_status,
                                    cJSON *root) {
  if (root == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }
  char *json_str = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (json_str == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }

  httpd_resp_set_status(req, http_status);
  httpd_resp_set_type(req, "application/json; charset=utf-8");
  set_common_security_headers(req, "no-store");
  esp_err_t err = httpd_resp_send(req, json_str, HTTPD_RESP_USE_STRLEN);
  free(json_str);
  return err;
}

static esp_err_t send_json_error(httpd_req_t *req, const char *http_status,
                                 const char *message) {
  cJSON *root = cJSON_CreateObject();
  if (root == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, message);
  }
  cJSON_AddBoolToObject(root, "ok", false);
  cJSON_AddStringToObject(root, "error", message);
  return send_json_response(req, http_status, root);
}

static esp_err_t send_json_error_closing(httpd_req_t *req,
                                         const char *http_status,
                                         const char *message) {
  (void)httpd_resp_set_hdr(req, "Connection", "close");
  (void)send_json_error(req, http_status, message);

  /* Half-close TX (sends FIN after the JSON response) and briefly drain unread
   * RX bytes so lwIP does not emit a TCP RST that wipes out the 4xx/5xx error
   * body in browsers or CLI clients when rejecting a POST mid-stream. */
  int fd = httpd_req_to_sockfd(req);
  if (fd >= 0) {
    (void)shutdown(fd, SHUT_WR);
    char drain[256];
    int64_t deadline_us = esp_timer_get_time() + 150000LL;
    while (esp_timer_get_time() < deadline_us) {
      ssize_t n = recv(fd, drain, sizeof(drain), MSG_DONTWAIT);
      if (n == 0) {
        break;
      }
      if (n < 0) {
        vTaskDelay(pdMS_TO_TICKS(10));
      }
    }
  }
  return ESP_FAIL;
}

static void wipe_cjson_string(const cJSON *item) {
  if (item != NULL && cJSON_IsString(item) && item->valuestring != NULL) {
    secure_zero_memory(item->valuestring, strlen(item->valuestring));
  }
}

static esp_err_t recv_bounded_body(httpd_req_t *req, char *buf,
                                   size_t max_len) {
  if (req->content_len > max_len) {
    return ESP_ERR_INVALID_SIZE;
  }
  size_t received = 0;
  /* Bound both socket-timeout retries AND total wall-clock duration (10 s) so
   * neither zero-byte stalls nor 1-byte/4s slowloris drips can pin the single
   * httpd thread and freeze HTTP/WebSocket traffic. */
  unsigned timeouts = 0U;
  int64_t start_us = esp_timer_get_time();
  while (received < req->content_len) {
    if ((esp_timer_get_time() - start_us) >= RECV_BODY_DEADLINE_US) {
      return ESP_ERR_TIMEOUT;
    }
    int ret =
        httpd_req_recv(req, buf + received, req->content_len - received);
    if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
      if (++timeouts >= RECV_BODY_MAX_TIMEOUTS ||
          (esp_timer_get_time() - start_us) >= RECV_BODY_DEADLINE_US) {
        return ESP_ERR_TIMEOUT;
      }
      continue;
    }
    if (ret <= 0) {
      return ESP_FAIL;
    }
    received += (size_t)ret;
  }
  buf[received] = '\0';
  return ESP_OK;
}

static const char *onboard_state_to_str(wifi_onboard_state_t state) {
  switch (state) {
    case WIFI_ONBOARD_STATE_IDLE:
      return "idle";
    case WIFI_ONBOARD_STATE_AP_ACTIVE:
      return "ap_active";
    case WIFI_ONBOARD_STATE_CONNECTING:
      return "connecting";
    case WIFI_ONBOARD_STATE_CONNECTED:
      return "connected";
    case WIFI_ONBOARD_STATE_FAILED:
      return "failed";
    default:
      return "unknown";
  }
}

static esp_err_t send_captive_redirect(httpd_req_t *req) {
  static const char k_redirect_body[] =
      "<!doctype html><html><head><meta charset=\"utf-8\">"
      "<meta http-equiv=\"refresh\" content=\"0;url=" CAPTIVE_PORTAL_SETUP_URL
      "\"></head><body><a href=\"" CAPTIVE_PORTAL_SETUP_URL
      "\">Open Wi-Fi Setup</a></body></html>";
  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Location", CAPTIVE_PORTAL_SETUP_URL);
  httpd_resp_set_hdr(req, "Connection", "close");
  set_common_security_headers(req, "no-store");
  return httpd_resp_send(req, k_redirect_body, sizeof(k_redirect_body) - 1);
}

static esp_err_t settings_get_handler(httpd_req_t *req) {
  wifi_manager_notify_portal_activity();
  if (wifi_manager_is_ap_active()) {
    char host_hdr[96] = {0};
    if (httpd_req_get_hdr_value_str(req, "Host", host_hdr, sizeof(host_hdr)) ==
            ESP_OK &&
        !is_allowed_host_authority(host_hdr)) {
      return send_captive_redirect(req);
    }
    return send_gzip_asset(
        req, "text/html; charset=utf-8", "no-store", false,
        settings_html_gz_start,
        (size_t)(settings_html_gz_end - settings_html_gz_start));
  }
  power_control_notify_activity();
  wifi_manager_notify_client_activity();
  return send_gzip_asset(
      req, "text/html; charset=utf-8", "no-cache", true,
      settings_html_gz_start,
      (size_t)(settings_html_gz_end - settings_html_gz_start));
}

static esp_err_t captive_probe_get_handler(httpd_req_t *req) {
  if (wifi_manager_is_ap_active()) {
    return send_captive_redirect(req);
  }
  return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not Found");
}

static esp_err_t captive_404_err_handler(httpd_req_t *req,
                                         httpd_err_code_t err) {
  (void)err;
  if (wifi_manager_is_ap_active() && strncmp(req->uri, "/api/", 5) != 0) {
    (void)send_captive_redirect(req);
    return ESP_FAIL; /* Close probe socket after sending 302 redirect */
  }
  httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not Found");
  return ESP_FAIL;
}

static esp_err_t wifi_status_get_handler(httpd_req_t *req) {
  if (validate_http_api_request(req, false) != ESP_OK) {
    return ESP_OK;
  }
  wifi_manager_notify_portal_activity();

  wifi_manager_status_t st = {0};
  wifi_manager_get_status(&st);

  char safe_ap_ssid[sizeof(st.ap_ssid)];
  char safe_cfg_ssid[sizeof(st.configured_ssid)];
  char safe_sta_ip[sizeof(st.sta_ip)];
  char safe_fail[sizeof(st.fail_reason)];
  sanitize_utf8_string(st.ap_ssid, safe_ap_ssid, sizeof(safe_ap_ssid));
  sanitize_utf8_string(st.configured_ssid, safe_cfg_ssid,
                       sizeof(safe_cfg_ssid));
  sanitize_utf8_string(st.sta_ip, safe_sta_ip, sizeof(safe_sta_ip));
  sanitize_utf8_string(st.fail_reason, safe_fail, sizeof(safe_fail));

  cJSON *root = cJSON_CreateObject();
  if (root == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }

  /* Never expose Wi-Fi password in any status payload */
  cJSON_AddBoolToObject(root, "ap_active", st.ap_active);
  cJSON_AddBoolToObject(root, "sta_connected", st.sta_connected);
  cJSON_AddBoolToObject(root, "has_saved_creds", st.has_saved_creds);
  cJSON_AddNumberToObject(root, "state", (int)st.state);
  cJSON_AddStringToObject(root, "state_name", onboard_state_to_str(st.state));
  cJSON_AddStringToObject(root, "ap_ssid", safe_ap_ssid);
  cJSON_AddStringToObject(root, "configured_ssid", safe_cfg_ssid);
  cJSON_AddStringToObject(root, "sta_ip", safe_sta_ip);
  char hostname[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  char mdns_host[WIFI_HOSTNAME_MAX_LEN + 8U] = {0};
  wifi_manager_get_hostname(hostname, sizeof(hostname));
  snprintf(mdns_host, sizeof(mdns_host), "%s.local", hostname);
  cJSON_AddStringToObject(root, "hostname", hostname);
  cJSON_AddStringToObject(root, "mdns_host", mdns_host);
  cJSON_AddStringToObject(root, "fail_reason", safe_fail);

  return send_json_response(req, "200 OK", root);
}

static esp_err_t wifi_scan_get_handler(httpd_req_t *req) {
  if (validate_http_api_request(req, false) != ESP_OK) {
    return ESP_OK;
  }
  if (!wifi_manager_is_ap_active()) {
    return send_json_error(
        req, "403 Forbidden",
        "Wi-Fi setup is locked on LAN. Hold BOOT for 5 s to activate Setup AP.");
  }
  wifi_manager_notify_portal_activity();

  wifi_scan_item_t raw_items[WIFI_MAX_SCAN_RESULTS];
  memset(raw_items, 0, sizeof(raw_items));
  size_t raw_count = 0;

  /* wifi_manager_scan_networks() already strips blank/own-AP SSIDs,
   * deduplicates keeping strongest RSSI/authmode, and sorts descending. */
  esp_err_t scan_err =
      wifi_manager_scan_networks(raw_items, WIFI_MAX_SCAN_RESULTS, &raw_count);
  if (scan_err != ESP_OK) {
    return send_json_error(
        req, "503 Service Unavailable",
        "Wi-Fi scan is currently busy while connecting. Try again shortly.");
  }
  if (raw_count > WIFI_MAX_SCAN_RESULTS) {
    raw_count = WIFI_MAX_SCAN_RESULTS;
  }

  cJSON *root = cJSON_CreateObject();
  cJSON *arr = cJSON_CreateArray();
  if (root == NULL || arr == NULL) {
    cJSON_Delete(root);
    cJSON_Delete(arr);
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }

  for (size_t i = 0; i < raw_count; i++) {
    raw_items[i].ssid[sizeof(raw_items[i].ssid) - 1] = '\0';
    if (raw_items[i].ssid[0] == '\0') {
      continue;
    }
    cJSON *item = cJSON_CreateObject();
    if (item == NULL) {
      continue;
    }
    char safe_ssid[sizeof(raw_items[i].ssid)];
    sanitize_utf8_string(raw_items[i].ssid, safe_ssid, sizeof(safe_ssid));
    cJSON_AddStringToObject(item, "ssid", safe_ssid);
    cJSON_AddNumberToObject(item, "rssi", raw_items[i].rssi);
    cJSON_AddNumberToObject(item, "authmode", raw_items[i].authmode);
    cJSON_AddBoolToObject(item, "secure", raw_items[i].authmode > 0U);
    cJSON_AddItemToArray(arr, item);
  }

  cJSON_AddBoolToObject(root, "ok", true);
  cJSON_AddItemToObject(root, "networks", arr);
  return send_json_response(req, "200 OK", root);
}

static esp_err_t wifi_connect_post_handler(httpd_req_t *req) {
  if (validate_http_api_request(req, true) != ESP_OK) {
    return ESP_FAIL;
  }
  if (!wifi_manager_is_ap_active()) {
    return send_json_error_closing(
        req, "403 Forbidden",
        "Wi-Fi setup is locked on LAN. Hold BOOT for 5 s to activate Setup AP.");
  }
  wifi_manager_notify_portal_activity();

  if (req->content_len == 0 || req->content_len > WIFI_API_MAX_BODY_LEN) {
    return send_json_error_closing(
        req, "400 Bad Request", "Invalid Wi-Fi configuration request size.");
  }

  char body[WIFI_API_MAX_BODY_LEN + 1];
  esp_err_t recv_err = recv_bounded_body(req, body, WIFI_API_MAX_BODY_LEN);
  if (recv_err != ESP_OK) {
    secure_zero_memory(body, sizeof(body));
    return send_json_error_closing(
        req,
        (recv_err == ESP_ERR_TIMEOUT) ? "408 Request Timeout"
                                      : "400 Bad Request",
        "Failed to read request body.");
  }

  if (!web_json_depth_within_limit(body, JSON_MAX_NESTING_DEPTH)) {
    secure_zero_memory(body, sizeof(body));
    return send_json_error(req, "400 Bad Request",
                           "JSON nesting depth exceeds limit.");
  }

  cJSON *root = cJSON_Parse(body);
  secure_zero_memory(body, sizeof(body));
  if (!cJSON_IsObject(root)) {
    cJSON_Delete(root);
    return send_json_error(req, "400 Bad Request", "Malformed JSON body.");
  }

  const cJSON *ssid_item = cJSON_GetObjectItem(root, "ssid");
  const cJSON *pass_item = cJSON_GetObjectItem(root, "password");

  if (!cJSON_IsString(ssid_item) || ssid_item->valuestring == NULL) {
    wipe_cjson_string(pass_item);
    cJSON_Delete(root);
    return send_json_error(req, "400 Bad Request", "Missing Wi-Fi SSID.");
  }

  const char *ssid_str = ssid_item->valuestring;
  size_t ssid_len = strlen(ssid_str);
  if (ssid_len < 1U || ssid_len > 32U) {
    wipe_cjson_string(pass_item);
    cJSON_Delete(root);
    return send_json_error(req, "400 Bad Request",
                           "SSID must be 1 to 32 characters.");
  }

  const char *pass_str = "";
  if (pass_item != NULL && !cJSON_IsNull(pass_item)) {
    if (!cJSON_IsString(pass_item) || pass_item->valuestring == NULL) {
      cJSON_Delete(root);
      return send_json_error(req, "400 Bad Request",
                             "Invalid Wi-Fi password type.");
    }
    pass_str = pass_item->valuestring;
  }

  size_t pass_len = strlen(pass_str);
  if (pass_len > 0U && (pass_len < 8U || pass_len > 63U)) {
    wipe_cjson_string(pass_item);
    cJSON_Delete(root);
    return send_json_error(
        req, "400 Bad Request",
        "Password must be empty (open network) or 8 to 63 characters.");
  }

  esp_err_t save_err = wifi_manager_save_and_connect(ssid_str, pass_str);
  wipe_cjson_string(pass_item);
  cJSON_Delete(root);

  if (save_err != ESP_OK) {
    return send_json_error(req, "400 Bad Request",
                           "Failed to initiate Wi-Fi connection.");
  }

  cJSON *resp = cJSON_CreateObject();
  if (resp == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }
  cJSON_AddBoolToObject(resp, "ok", true);
  return send_json_response(req, "200 OK", resp);
}

static esp_err_t wifi_reset_post_handler(httpd_req_t *req) {
  if (validate_http_api_request(req, true) != ESP_OK) {
    return ESP_FAIL;
  }
  if (!wifi_manager_is_ap_active()) {
    return send_json_error_closing(
        req, "403 Forbidden",
        "Wi-Fi setup is locked on LAN. Hold BOOT for 5 s to activate Setup AP.");
  }

  if (req->content_len > 64U) {
    return send_json_error_closing(req, "400 Bad Request",
                                   "Unexpected request body.");
  }
  if (req->content_len > 0U) {
    char discard[65];
    esp_err_t recv_err = recv_bounded_body(req, discard, 64U);
    if (recv_err != ESP_OK) {
      return send_json_error_closing(
          req,
          (recv_err == ESP_ERR_TIMEOUT) ? "408 Request Timeout"
                                        : "400 Bad Request",
          "Failed to read request body.");
    }
  }

  esp_err_t err = wifi_manager_reset_credentials();
  if (err != ESP_OK) {
    return send_json_error(req, "500 Internal Server Error",
                           "Failed to erase saved Wi-Fi credentials.");
  }

  cJSON *resp = cJSON_CreateObject();
  if (resp == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }
  cJSON_AddBoolToObject(resp, "ok", true);
  return send_json_response(req, "200 OK", resp);
}

/* ========================================================================== *
 * 5b. LAN HTTP OTA Firmware Update Endpoints                                 *
 * ========================================================================== */

static void ota_reboot_timer_cb(void *arg) {
  (void)arg;
  ESP_LOGI(TAG, "Closing active HTTP/WS sessions and rebooting into updated "
                "OTA firmware partition...");
  web_server_close_all_clients();
  esp_restart();
}

bool web_server_is_ota_in_progress(void) {
  bool busy = false;
  if (s_bcast_mutex != NULL &&
      xSemaphoreTake(s_bcast_mutex, portMAX_DELAY) == pdTRUE) {
    busy = s_ota_in_progress;
    xSemaphoreGive(s_bcast_mutex);
  }
  return busy;
}

static esp_err_t ota_info_get_handler(httpd_req_t *req) {
  if (validate_lan_http_api_request(req, false) != ESP_OK) {
    return ESP_OK;
  }
  power_control_notify_activity();
  wifi_manager_notify_client_activity();

  const esp_app_desc_t *app_desc = esp_app_get_description();
  const esp_partition_t *running = esp_ota_get_running_partition();
  const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);

  cJSON *root = cJSON_CreateObject();
  if (root == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }

  cJSON_AddBoolToObject(root, "ok", true);
  cJSON_AddStringToObject(root, "project_name",
                          (app_desc != NULL) ? app_desc->project_name : "");
  cJSON_AddStringToObject(root, "version",
                          (app_desc != NULL) ? app_desc->version : "");
  cJSON_AddStringToObject(root, "idf_ver",
                          (app_desc != NULL) ? app_desc->idf_ver : "");
  cJSON_AddStringToObject(root, "build_date",
                          (app_desc != NULL) ? app_desc->date : "");
  cJSON_AddStringToObject(root, "build_time",
                          (app_desc != NULL) ? app_desc->time : "");
  cJSON_AddStringToObject(root, "running_partition",
                          (running != NULL) ? running->label : "");
  cJSON_AddStringToObject(root, "next_partition",
                          (next != NULL) ? next->label : "");
  cJSON_AddNumberToObject(root, "max_size",
                          (next != NULL) ? (double)next->size : 0.0);
  cJSON_AddBoolToObject(root, "relay_on", power_control_is_powered_on());
  cJSON_AddNumberToObject(root, "power_mode", (double)power_control_get_mode());
  cJSON_AddBoolToObject(root, "ota_in_progress",
                        web_server_is_ota_in_progress());
  return send_json_response(req, "200 OK", root);
}

static esp_err_t diag_get_handler(httpd_req_t *req) {
  if (validate_lan_http_api_request(req, false) != ESP_OK) {
    return ESP_OK;
  }

  /* Intentionally does NOT call power_control_notify_activity() so periodic
   * /api/diag polling never inhibits Eco Trigger Sleep. */
  bool include_pm = false;
  char query[64] = {0};
  char pm_val[8] = {0};
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
      httpd_query_key_value(query, "pm", pm_val, sizeof(pm_val)) == ESP_OK &&
      strcmp(pm_val, "1") == 0) {
    include_pm = true;
  }

  cJSON *root = diag_build_json(include_pm);
  if (root == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }
  return send_json_response(req, "200 OK", root);
}

static esp_err_t hostname_post_handler(httpd_req_t *req) {
  if (validate_lan_http_api_request(req, true) != ESP_OK) {
    return ESP_FAIL;
  }

  char content_type[64] = {0};
  if (httpd_req_get_hdr_value_str(req, "Content-Type", content_type,
                                  sizeof(content_type)) != ESP_OK ||
      strncasecmp(content_type, "application/json", 16) != 0) {
    return send_json_error_closing(req, "400 Bad Request",
                                   "Content-Type must be application/json.");
  }

  if (req->content_len == 0 || req->content_len > 128U) {
    return send_json_error_closing(req, "400 Bad Request",
                                   "Invalid hostname request size.");
  }

  char body[129];
  esp_err_t recv_err = recv_bounded_body(req, body, 128U);
  if (recv_err != ESP_OK) {
    return send_json_error_closing(
        req,
        (recv_err == ESP_ERR_TIMEOUT) ? "408 Request Timeout"
                                      : "400 Bad Request",
        "Failed to read request body.");
  }

  if (!web_json_depth_within_limit(body, JSON_MAX_NESTING_DEPTH)) {
    return send_json_error(req, "400 Bad Request",
                           "JSON nesting depth exceeds limit.");
  }

  cJSON *root = cJSON_Parse(body);
  if (!cJSON_IsObject(root)) {
    cJSON_Delete(root);
    return send_json_error(req, "400 Bad Request", "Malformed JSON body.");
  }

  const cJSON *host_item = cJSON_GetObjectItem(root, "hostname");
  if (!cJSON_IsString(host_item) || host_item->valuestring == NULL) {
    cJSON_Delete(root);
    return send_json_error(req, "400 Bad Request", "Missing hostname field.");
  }

  char normalized[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  esp_err_t err = wifi_manager_set_hostname(host_item->valuestring, normalized,
                                            sizeof(normalized));
  cJSON_Delete(root);

  if (err == ESP_ERR_INVALID_ARG) {
    return send_json_error(
        req, "400 Bad Request",
        "Hostname must be 1-32 characters (a-z, 0-9, '-'), cannot start or "
        "end with '-', and cannot be reserved \"localhost\".");
  }
  if (err != ESP_OK) {
    return send_json_error(req, "500 Internal Server Error",
                           "Failed to persist hostname.");
  }

  power_control_notify_activity();
  wifi_manager_notify_client_activity();

  cJSON *resp = cJSON_CreateObject();
  if (resp == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }
  char url[WIFI_HOSTNAME_MAX_LEN + 20U] = {0};
  snprintf(url, sizeof(url), "http://%s.local/", normalized);
  char sta_ip[20] = {0};
  (void)wifi_manager_get_ip_str(sta_ip, sizeof(sta_ip));
  cJSON_AddBoolToObject(resp, "ok", true);
  cJSON_AddStringToObject(resp, "hostname", normalized);
  cJSON_AddStringToObject(resp, "url", url);
  cJSON_AddStringToObject(resp, "sta_ip", sta_ip);
  return send_json_response(req, "200 OK", resp);
}

static esp_err_t power_off_post_handler(httpd_req_t *req) {
  if (validate_lan_http_api_request(req, true) != ESP_OK) {
    return ESP_FAIL;
  }

  char content_type[64] = {0};
  if (httpd_req_get_hdr_value_str(req, "Content-Type", content_type,
                                  sizeof(content_type)) != ESP_OK ||
      strncasecmp(content_type, "application/json", 16) != 0) {
    return send_json_error_closing(req, "400 Bad Request",
                                   "Content-Type must be application/json.");
  }

  if (req->content_len > 64U) {
    return send_json_error_closing(req, "400 Bad Request",
                                   "Unexpected request body.");
  }
  if (req->content_len > 0U) {
    char discard[65];
    esp_err_t recv_err = recv_bounded_body(req, discard, 64U);
    if (recv_err != ESP_OK) {
      return send_json_error_closing(
          req,
          (recv_err == ESP_ERR_TIMEOUT) ? "408 Request Timeout"
                                        : "400 Bad Request",
          "Failed to read request body.");
    }
  }

  esp_err_t err = power_control_set_mode(POWER_MODE_FORCE_OFF);
  if (err != ESP_OK) {
    return send_json_error(req, "500 Internal Server Error",
                           "Failed to switch amplifier off.");
  }

  power_control_notify_activity();
  wifi_manager_notify_client_activity();

  cJSON *resp = cJSON_CreateObject();
  if (resp == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }
  cJSON_AddBoolToObject(resp, "ok", true);
  return send_json_response(req, "200 OK", resp);
}

static bool parse_webhook_selector(const cJSON *root, uint8_t *out_trigger,
                                   bool *out_active) {
  const cJSON *trigger_item = cJSON_GetObjectItem(root, "trigger");
  const cJSON *event_item = cJSON_GetObjectItem(root, "event");
  int trigger_val = 0;
  if (!cJSON_IsNumber(trigger_item) ||
      !web_parse_bounded_double_int(trigger_item->valuedouble, 1,
                                    (int)WEBHOOK_TRIGGER_COUNT, &trigger_val)) {
    return false;
  }
  if (!cJSON_IsString(event_item) || event_item->valuestring == NULL) {
    return false;
  }
  bool active = false;
  if (strcmp(event_item->valuestring, "on") == 0) {
    active = true;
  } else if (strcmp(event_item->valuestring, "off") == 0) {
    active = false;
  } else {
    return false;
  }
  *out_trigger = (uint8_t)trigger_val;
  *out_active = active;
  return true;
}

static esp_err_t webhooks_get_handler(httpd_req_t *req) {
  if (validate_lan_http_api_request(req, false) != ESP_OK) {
    return ESP_OK;
  }

  /* Intentionally does NOT call power_control_notify_activity(). */
  webhook_status_t status;
  webhook_get_status(&status);
  int64_t now_us = esp_timer_get_time();

  cJSON *root = cJSON_CreateObject();
  cJSON *hooks = cJSON_CreateArray();
  cJSON *stats = cJSON_CreateObject();
  if (root == NULL || hooks == NULL || stats == NULL) {
    cJSON_Delete(root);
    cJSON_Delete(hooks);
    cJSON_Delete(stats);
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }

  cJSON_AddNumberToObject(root, "url_max_len", (double)WEBHOOK_URL_MAX_LEN);
  cJSON_AddItemToObject(root, "hooks", hooks);
  cJSON_AddItemToObject(root, "stats", stats);

  for (uint8_t trigger = 1U; trigger <= WEBHOOK_TRIGGER_COUNT; trigger++) {
    for (int active_i = 1; active_i >= 0; active_i--) {
      bool active = (active_i != 0);
      int idx = webhook_hook_index(trigger, active);
      webhook_config_t cfg;
      memset(&cfg, 0, sizeof(cfg));
      (void)webhook_get_config(trigger, active, &cfg);

      cJSON *item = cJSON_CreateObject();
      if (item == NULL) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Out of memory");
      }
      cJSON_AddNumberToObject(item, "trigger", (double)trigger);
      cJSON_AddStringToObject(item, "event", active ? "on" : "off");
      cJSON_AddBoolToObject(item, "enabled", cfg.enabled);
      cJSON_AddStringToObject(item, "url", cfg.url);

      const webhook_result_t *res =
          (idx >= 0 && idx < (int)WEBHOOK_HOOK_COUNT) ? &status.last[idx] : NULL;
      if (res != NULL && res->has_result) {
        cJSON *last = cJSON_CreateObject();
        if (last == NULL) {
          cJSON_Delete(item);
          cJSON_Delete(root);
          return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                     "Out of memory");
        }
        int64_t age_s = (now_us > res->timestamp_us)
                            ? ((now_us - res->timestamp_us) / 1000000LL)
                            : 0LL;
        cJSON_AddNumberToObject(last, "age_s", (double)age_s);
        cJSON_AddBoolToObject(last, "ok", res->ok);
        cJSON_AddNumberToObject(last, "http_status", (double)res->http_status);
        cJSON_AddStringToObject(last, "error", res->error);
        cJSON_AddNumberToObject(last, "attempts", (double)res->attempts);
        cJSON_AddItemToObject(item, "last", last);
      } else {
        cJSON_AddNullToObject(item, "last");
      }

      cJSON_AddItemToArray(hooks, item);
    }
  }

  cJSON_AddNumberToObject(stats, "sent", (double)status.sent);
  cJSON_AddNumberToObject(stats, "failed", (double)status.failed);
  cJSON_AddNumberToObject(stats, "dropped", (double)status.dropped);
  return send_json_response(req, "200 OK", root);
}

static esp_err_t webhooks_post_handler(httpd_req_t *req) {
  if (validate_lan_http_api_request(req, true) != ESP_OK) {
    return ESP_FAIL;
  }

  char content_type[64] = {0};
  if (httpd_req_get_hdr_value_str(req, "Content-Type", content_type,
                                  sizeof(content_type)) != ESP_OK ||
      strncasecmp(content_type, "application/json", 16) != 0) {
    return send_json_error_closing(req, "400 Bad Request",
                                   "Content-Type must be application/json.");
  }

  if (req->content_len == 0 || req->content_len > WEBHOOK_API_MAX_BODY_LEN) {
    return send_json_error_closing(req, "400 Bad Request",
                                   "Invalid webhook request size.");
  }

  char body[WEBHOOK_API_MAX_BODY_LEN + 1U];
  esp_err_t recv_err = recv_bounded_body(req, body, WEBHOOK_API_MAX_BODY_LEN);
  if (recv_err != ESP_OK) {
    return send_json_error_closing(
        req,
        (recv_err == ESP_ERR_TIMEOUT) ? "408 Request Timeout"
                                      : "400 Bad Request",
        "Failed to read request body.");
  }

  if (!web_json_depth_within_limit(body, JSON_MAX_NESTING_DEPTH)) {
    return send_json_error(req, "400 Bad Request",
                           "JSON nesting depth exceeds limit.");
  }

  cJSON *root = cJSON_Parse(body);
  if (!cJSON_IsObject(root)) {
    cJSON_Delete(root);
    return send_json_error(req, "400 Bad Request", "Malformed JSON body.");
  }

  uint8_t trigger = 0U;
  bool active = false;
  if (!parse_webhook_selector(root, &trigger, &active)) {
    cJSON_Delete(root);
    return send_json_error(
        req, "400 Bad Request",
        "Expected trigger (1-3) and event (\"on\" or \"off\").");
  }

  const cJSON *enabled_item = cJSON_GetObjectItem(root, "enabled");
  const cJSON *url_item = cJSON_GetObjectItem(root, "url");
  if (!cJSON_IsBool(enabled_item) || !cJSON_IsString(url_item) ||
      url_item->valuestring == NULL) {
    cJSON_Delete(root);
    return send_json_error(req, "400 Bad Request",
                           "Expected boolean enabled and string url.");
  }

  bool enabled = cJSON_IsTrue(enabled_item);
  bool empty_url = (url_item->valuestring[0] == '\0');
  esp_err_t err =
      webhook_set_config(trigger, active, enabled, url_item->valuestring);
  cJSON_Delete(root);

  if (err == ESP_ERR_INVALID_ARG) {
    if (enabled && empty_url) {
      return send_json_error(req, "400 Bad Request",
                             "An enabled webhook requires a URL.");
    }
    return send_json_error(
        req, "400 Bad Request",
        "Invalid URL. Expected http://<host>[:<port>][<path>] with lowercase "
        "host, at most 256 characters, and no '#'.");
  }
  if (err != ESP_OK) {
    return send_json_error(req, "500 Internal Server Error",
                           "Failed to persist webhook.");
  }

  power_control_notify_activity();
  wifi_manager_notify_client_activity();

  cJSON *resp = cJSON_CreateObject();
  if (resp == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }
  cJSON_AddBoolToObject(resp, "ok", true);
  return send_json_response(req, "200 OK", resp);
}

static esp_err_t webhooks_test_post_handler(httpd_req_t *req) {
  if (validate_lan_http_api_request(req, true) != ESP_OK) {
    return ESP_FAIL;
  }

  char content_type[64] = {0};
  if (httpd_req_get_hdr_value_str(req, "Content-Type", content_type,
                                  sizeof(content_type)) != ESP_OK ||
      strncasecmp(content_type, "application/json", 16) != 0) {
    return send_json_error_closing(req, "400 Bad Request",
                                   "Content-Type must be application/json.");
  }

  if (req->content_len == 0 || req->content_len > WEBHOOK_API_MAX_BODY_LEN) {
    return send_json_error_closing(req, "400 Bad Request",
                                   "Invalid webhook test request size.");
  }

  char body[WEBHOOK_API_MAX_BODY_LEN + 1U];
  esp_err_t recv_err = recv_bounded_body(req, body, WEBHOOK_API_MAX_BODY_LEN);
  if (recv_err != ESP_OK) {
    return send_json_error_closing(
        req,
        (recv_err == ESP_ERR_TIMEOUT) ? "408 Request Timeout"
                                      : "400 Bad Request",
        "Failed to read request body.");
  }

  if (!web_json_depth_within_limit(body, JSON_MAX_NESTING_DEPTH)) {
    return send_json_error(req, "400 Bad Request",
                           "JSON nesting depth exceeds limit.");
  }

  cJSON *root = cJSON_Parse(body);
  if (!cJSON_IsObject(root)) {
    cJSON_Delete(root);
    return send_json_error(req, "400 Bad Request", "Malformed JSON body.");
  }

  uint8_t trigger = 0U;
  bool active = false;
  if (!parse_webhook_selector(root, &trigger, &active)) {
    cJSON_Delete(root);
    return send_json_error(
        req, "400 Bad Request",
        "Expected trigger (1-3) and event (\"on\" or \"off\").");
  }
  cJSON_Delete(root);

  esp_err_t err = webhook_test(trigger, active);
  if (err == ESP_ERR_INVALID_STATE) {
    return send_json_error(req, "400 Bad Request",
                           "Webhook has no URL configured.");
  }
  if (err == ESP_ERR_NO_MEM) {
    return send_json_error(req, "503 Service Unavailable",
                           "Webhook queue is full.");
  }
  if (err != ESP_OK) {
    return send_json_error(req, "400 Bad Request",
                           "Failed to queue webhook test.");
  }

  power_control_notify_activity();
  wifi_manager_notify_client_activity();

  cJSON *resp = cJSON_CreateObject();
  if (resp == NULL) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                               "Out of memory");
  }
  cJSON_AddBoolToObject(resp, "ok", true);
  return send_json_response(req, "200 OK", resp);
}

static esp_err_t ota_upload_post_handler(httpd_req_t *req) {
  if (validate_lan_http_api_request(req, true) != ESP_OK) {
    return ESP_FAIL;
  }

  /* Require non-simple Content-Type (defense-in-depth alongside Host/Origin
   * validation against cross-origin browser form/fetch posts). */
  char content_type[64] = {0};
  if (httpd_req_get_hdr_value_str(req, "Content-Type", content_type,
                                  sizeof(content_type)) != ESP_OK ||
      strncasecmp(content_type, "application/octet-stream", 24) != 0) {
    return send_json_error_closing(
        req, "400 Bad Request",
        "Content-Type must be application/octet-stream.");
  }

  if (power_control_is_powered_on()) {
    return send_json_error_closing(
        req, "409 Conflict",
        "Turn amplifier OFF before starting a firmware update.");
  }
  if (blind_test_is_active()) {
    return send_json_error_closing(
        req, "409 Conflict",
        "Stop active blind test before starting a firmware update.");
  }

  bool acquired = false;
  if (s_bcast_mutex != NULL &&
      xSemaphoreTake(s_bcast_mutex, portMAX_DELAY) == pdTRUE) {
    if (!s_ota_in_progress) {
      s_ota_in_progress = true;
      acquired = true;
    }
    xSemaphoreGive(s_bcast_mutex);
  }
  if (!acquired) {
    return send_json_error_closing(req, "409 Conflict",
                                   "Firmware update already in progress.");
  }

  const char *http_status = "500 Internal Server Error";
  const char *err_msg = "Firmware update failed.";
  bool pm_locked = false;
  bool power_ota_locked = false;
  bool ota_started = false;
  esp_ota_handle_t ota_hdl = 0;
  uint8_t *rx_buf = NULL;
  char new_version[32] = {0};

  /* Atomically confirm relay is OFF and inhibit energize_relay() under
   * s_power_mutex to eliminate any TOCTOU window with trigger_monitor_task. */
  if (!power_control_try_acquire_ota_lock()) {
    http_status = "409 Conflict";
    err_msg = "Turn amplifier OFF before starting a firmware update.";
    goto fail;
  }
  power_ota_locked = true;

  const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
  const esp_app_desc_t *running_desc = esp_app_get_description();
  if (update_part == NULL || running_desc == NULL) {
    http_status = "500 Internal Server Error";
    err_msg = "No OTA update partition available.";
    goto fail;
  }

  if (req->content_len < WEB_OTA_MIN_HEADER_LEN) {
    http_status = "400 Bad Request";
    err_msg = "Firmware image is empty or too small.";
    goto fail;
  }
  if (req->content_len > update_part->size) {
    http_status = "413 Payload Too Large";
    err_msg = "Firmware binary exceeds OTA partition size.";
    goto fail;
  }

  rx_buf = (uint8_t *)malloc(OTA_RX_BUF_SIZE);
  if (rx_buf == NULL) {
    http_status = "500 Internal Server Error";
    err_msg = "Out of memory allocating OTA buffer.";
    goto fail;
  }

  /* Hold 240 MHz / No-Light-Sleep during flash writes and keep Eco Sleep away */
  if (s_ota_no_ls_lock != NULL) {
    (void)esp_pm_lock_acquire(s_ota_no_ls_lock);
  }
  if (s_ota_cpu_lock != NULL) {
    (void)esp_pm_lock_acquire(s_ota_cpu_lock);
  }
  pm_locked = true;
  power_control_notify_activity();
  wifi_manager_notify_client_activity();

  ESP_LOGI(TAG, "Starting LAN OTA upload (%zu bytes -> partition '%s')...",
           req->content_len, update_part->label);

  uint8_t hdr_buf[WEB_OTA_MIN_HEADER_LEN];
  size_t hdr_len = 0U;
  size_t total_rx = 0U;
  size_t since_notify = 0U;
  unsigned consec_timeouts = 0U;
  int64_t start_us = esp_timer_get_time();

  while (total_rx < req->content_len) {
    if ((esp_timer_get_time() - start_us) >= OTA_UPLOAD_DEADLINE_US) {
      http_status = "408 Request Timeout";
      err_msg = "Firmware upload timed out.";
      goto fail;
    }

    size_t remaining = req->content_len - total_rx;
    size_t want = (remaining < OTA_RX_BUF_SIZE) ? remaining : OTA_RX_BUF_SIZE;
    int ret = httpd_req_recv(req, (char *)rx_buf, want);
    if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
      if (++consec_timeouts >= OTA_MAX_CONSECUTIVE_TIMEOUTS) {
        http_status = "408 Request Timeout";
        err_msg = "Firmware upload stalled.";
        goto fail;
      }
      continue;
    }
    if (ret <= 0) {
      http_status = "400 Bad Request";
      err_msg = "Connection interrupted during firmware upload.";
      goto fail;
    }

    consec_timeouts = 0U;
    size_t chunk_len = (size_t)ret;
    total_rx += chunk_len;
    since_notify += chunk_len;

    if (!ota_started) {
      size_t hdr_need = WEB_OTA_MIN_HEADER_LEN - hdr_len;
      size_t hdr_take = (chunk_len < hdr_need) ? chunk_len : hdr_need;
      memcpy(&hdr_buf[hdr_len], rx_buf, hdr_take);
      hdr_len += hdr_take;

      if (hdr_len == WEB_OTA_MIN_HEADER_LEN) {
        if (!web_validate_ota_image_header(hdr_buf, hdr_len,
                                           ESP_CHIP_ID_ESP32S3,
                                           running_desc->project_name,
                                           new_version, sizeof(new_version))) {
          ESP_LOGW(TAG, "Rejected invalid OTA image header.");
          http_status = "400 Bad Request";
          err_msg =
              "Invalid firmware binary (expected ESP32-S3 usb_amp_control image).";
          goto fail;
        }

        esp_err_t begin_err = esp_ota_begin(
            update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_hdl);
        if (begin_err != ESP_OK) {
          ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(begin_err));
          http_status = "500 Internal Server Error";
          err_msg = "Failed to initialize OTA flash partition.";
          goto fail;
        }
        ota_started = true;

        esp_err_t w_err = esp_ota_write(ota_hdl, hdr_buf, hdr_len);
        if (w_err != ESP_OK) {
          ESP_LOGE(TAG, "esp_ota_write (header) failed: %s",
                   esp_err_to_name(w_err));
          http_status = "500 Internal Server Error";
          err_msg = "Failed writing firmware header to flash.";
          goto fail;
        }

        size_t tail_len = chunk_len - hdr_take;
        if (tail_len > 0U) {
          w_err = esp_ota_write(ota_hdl, rx_buf + hdr_take, tail_len);
          if (w_err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write (tail) failed: %s",
                     esp_err_to_name(w_err));
            http_status = "500 Internal Server Error";
            err_msg = "Failed writing firmware chunk to flash.";
            goto fail;
          }
        }
      }
    } else {
      esp_err_t w_err = esp_ota_write(ota_hdl, rx_buf, chunk_len);
      if (w_err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_write failed at %zu bytes: %s", total_rx,
                 esp_err_to_name(w_err));
        http_status = "500 Internal Server Error";
        err_msg = "Failed writing firmware to flash.";
        goto fail;
      }
    }

    if (since_notify >= 65536U) {
      since_notify = 0U;
      power_control_notify_activity();
      wifi_manager_notify_client_activity();
      vTaskDelay(1);
    }
  }

  /* Guard against a 12V trigger turning the mains relay ON mid-upload */
  if (power_control_is_powered_on()) {
    ESP_LOGW(TAG, "Amplifier powered on during OTA upload; aborting reboot.");
    http_status = "409 Conflict";
    err_msg = "Amplifier powered on during upload; update canceled.";
    goto fail;
  }

  esp_err_t end_err = esp_ota_end(ota_hdl);
  ota_started = false; /* esp_ota_end always releases handle */
  if (end_err != ESP_OK) {
    ESP_LOGE(TAG, "esp_ota_end verification failed: %s",
             esp_err_to_name(end_err));
    http_status = "400 Bad Request";
    err_msg = (end_err == ESP_ERR_OTA_VALIDATE_FAILED)
                  ? "Firmware image checksum/validation failed."
                  : "Failed to finalize OTA firmware image.";
    goto fail;
  }

  /* Final relay-OFF check immediately before committing the boot partition */
  if (power_control_is_powered_on()) {
    ESP_LOGW(TAG,
             "Amplifier powered on during OTA verification; aborting reboot.");
    http_status = "409 Conflict";
    err_msg = "Amplifier powered on during verification; update canceled.";
    goto fail;
  }

  esp_err_t boot_err = esp_ota_set_boot_partition(update_part);
  if (boot_err != ESP_OK) {
    ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s",
             esp_err_to_name(boot_err));
    http_status = "500 Internal Server Error";
    err_msg = "Failed to switch boot partition.";
    goto fail;
  }

  free(rx_buf);
  rx_buf = NULL;
  if (pm_locked) {
    if (s_ota_cpu_lock != NULL) {
      (void)esp_pm_lock_release(s_ota_cpu_lock);
    }
    if (s_ota_no_ls_lock != NULL) {
      (void)esp_pm_lock_release(s_ota_no_ls_lock);
    }
  }

  ESP_LOGI(TAG,
           "LAN OTA complete (%zu bytes, version '%s' -> '%s'); rebooting in "
           "800 ms.",
           total_rx, new_version, update_part->label);

  char safe_ver[32];
  sanitize_utf8_string(new_version, safe_ver, sizeof(safe_ver));

  cJSON *resp = cJSON_CreateObject();
  if (resp != NULL) {
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "partition", update_part->label);
    cJSON_AddStringToObject(resp, "version", safe_ver);
    cJSON_AddNumberToObject(resp, "bytes", (double)total_rx);
    cJSON_AddBoolToObject(resp, "rebooting", true);
    (void)httpd_resp_set_hdr(req, "Connection", "close");
    (void)send_json_response(req, "200 OK", resp);
  } else {
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    set_common_security_headers(req, "no-store");
    (void)httpd_resp_set_hdr(req, "Connection", "close");
    (void)httpd_resp_send(req, "{\"ok\":true,\"rebooting\":true}",
                          HTTPD_RESP_USE_STRLEN);
  }

  /* Keep s_ota_in_progress and power_control OTA lock latched until reboot */
  if (s_ota_reboot_timer != NULL &&
      esp_timer_start_once(s_ota_reboot_timer, OTA_REBOOT_DELAY_US) == ESP_OK) {
    return ESP_OK;
  }
  /* Fallback runs on the httpd task where httpd_sess_trigger_close() cannot
   * execute before restart; pause briefly for the HTTP response to flush. */
  vTaskDelay(pdMS_TO_TICKS(500));
  esp_restart();
  return ESP_OK;

fail:
  if (ota_started) {
    (void)esp_ota_abort(ota_hdl);
  }
  free(rx_buf);
  if (pm_locked) {
    if (s_ota_cpu_lock != NULL) {
      (void)esp_pm_lock_release(s_ota_cpu_lock);
    }
    if (s_ota_no_ls_lock != NULL) {
      (void)esp_pm_lock_release(s_ota_no_ls_lock);
    }
  }
  if (s_bcast_mutex != NULL &&
      xSemaphoreTake(s_bcast_mutex, portMAX_DELAY) == pdTRUE) {
    s_ota_in_progress = false;
    xSemaphoreGive(s_bcast_mutex);
  }
  if (power_ota_locked) {
    power_control_release_ota_lock();
  }
  return send_json_error_closing(req, http_status, err_msg);
}

/* ========================================================================== *
 * 6. Static Embedded Asset HTTP Handlers & Server Lifecycle                  *
 * ========================================================================== */

static esp_err_t send_gzip_asset(httpd_req_t *req, const char *content_type,
                                 const char *cache_control, bool use_etag,
                                 const uint8_t *body, size_t body_len) {
  set_common_security_headers(req, cache_control);
  (void)httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");
  if (use_etag && s_asset_etag[0] != '\0') {
    (void)httpd_resp_set_hdr(req, "ETag", s_asset_etag);
    char inm_hdr[64] = {0};
    if (httpd_req_get_hdr_value_str(req, "If-None-Match", inm_hdr,
                                    sizeof(inm_hdr)) == ESP_OK &&
        strstr(inm_hdr, s_asset_etag) != NULL) {
      httpd_resp_set_status(req, "304 Not Modified");
      return httpd_resp_send(req, NULL, 0);
    }
  }
  httpd_resp_set_type(req, content_type);
  (void)httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  return httpd_resp_send(req, (const char *)body, (ssize_t)body_len);
}

static esp_err_t favicon_get_handler(httpd_req_t *req) {
  return send_gzip_asset(req, "image/x-icon", "public, max-age=86400", false,
                         favicon_ico_gz_start,
                         (size_t)(favicon_ico_gz_end - favicon_ico_gz_start));
}

static esp_err_t root_get_handler(httpd_req_t *req) {
  if (wifi_manager_is_ap_active()) {
    char host_hdr[96] = {0};
    bool has_host =
        (httpd_req_get_hdr_value_str(req, "Host", host_hdr,
                                     sizeof(host_hdr)) == ESP_OK);
    bool is_ap_host = has_host &&
                      web_is_allowed_host_authority(
                          host_hdr, NULL, WIFI_SETUP_AP_IP_STR, true, NULL);
    bool foreign_probe_host = has_host && !is_allowed_host_authority(host_hdr);
    if (!wifi_manager_is_connected() || is_ap_host || foreign_probe_host) {
      return send_captive_redirect(req);
    }
  }

  power_control_notify_activity();
  wifi_manager_notify_client_activity();
  return send_gzip_asset(req, "text/html; charset=utf-8", "no-cache", true,
                         index_html_gz_start,
                         (size_t)(index_html_gz_end - index_html_gz_start));
}

static esp_err_t root_css_get_handler(httpd_req_t *req) {
  return send_gzip_asset(req, "text/css; charset=utf-8", "no-cache", true,
                         index_css_gz_start,
                         (size_t)(index_css_gz_end - index_css_gz_start));
}

static esp_err_t root_js_get_handler(httpd_req_t *req) {
  return send_gzip_asset(req, "application/javascript; charset=utf-8",
                         "no-cache", true, index_js_gz_start,
                         (size_t)(index_js_gz_end - index_js_gz_start));
}

esp_err_t web_server_init(void) {
  s_bcast_mutex = xSemaphoreCreateMutexStatic(&s_bcast_mutex_buf);
  if (s_bcast_mutex == NULL) {
    return ESP_ERR_NO_MEM;
  }
  memset(&s_pending_snapshot, 0, sizeof(s_pending_snapshot));
  s_has_pending_bcast = false;
  s_bcast_work_queued = false;
  s_prev_masked_state = false;
  s_ota_in_progress = false;

  const esp_app_desc_t *app_desc = esp_app_get_description();
  if (app_desc != NULL) {
    (void)snprintf(s_asset_etag, sizeof(s_asset_etag),
                   "\"%02x%02x%02x%02x%02x%02x%02x%02x\"",
                   app_desc->app_elf_sha256[0], app_desc->app_elf_sha256[1],
                   app_desc->app_elf_sha256[2], app_desc->app_elf_sha256[3],
                   app_desc->app_elf_sha256[4], app_desc->app_elf_sha256[5],
                   app_desc->app_elf_sha256[6], app_desc->app_elf_sha256[7]);
  }

  (void)esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "ota_ls",
                           &s_ota_no_ls_lock);
  (void)esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "ota_cpu", &s_ota_cpu_lock);
  if (s_ota_reboot_timer == NULL) {
    const esp_timer_create_args_t reboot_timer_args = {
        .callback = ota_reboot_timer_cb,
        .name = "ota_reboot",
    };
    (void)esp_timer_create(&reboot_timer_args, &s_ota_reboot_timer);
  }
  return ESP_OK;
}

esp_err_t web_server_start(void) {
  if (s_server != NULL) {
    return ESP_OK;
  }

  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.core_id = HTTPD_SERVER_CORE_ID;
  config.stack_size = HTTPD_SERVER_STACK_SIZE;
  config.max_open_sockets = HTTPD_EFFECTIVE_OPEN_SOCKETS;
  config.max_uri_handlers = HTTPD_MAX_URI_HANDLERS;
  config.lru_purge_enable = true;
  config.recv_wait_timeout = 5;
  config.send_wait_timeout = 5;
  config.keep_alive_enable = true;
  config.keep_alive_idle = 45;
  config.keep_alive_interval = 10;
  config.keep_alive_count = 4;

  esp_err_t err = httpd_start(&s_server, &config);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to start HTTP server: %s", esp_err_to_name(err));
    return err;
  }

  static const httpd_uri_t ws_uri = {
      .uri = "/ws",
      .method = HTTP_GET,
      .handler = websocket_handler,
      .is_websocket = true,
#if CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT
      .ws_pre_handshake_cb = ws_pre_handshake_cb,
#endif
  };
  static const httpd_uri_t k_routes[] = {
      {.uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get_handler},
      {.uri = "/index.css", .method = HTTP_GET, .handler = root_css_get_handler},
      {.uri = "/index.js", .method = HTTP_GET, .handler = root_js_get_handler},
      {.uri = "/", .method = HTTP_GET, .handler = root_get_handler},
      {.uri = "/settings", .method = HTTP_GET, .handler = settings_get_handler},
      {.uri = "/setup", .method = HTTP_GET, .handler = settings_get_handler},
      {.uri = "/api/power/off",
       .method = HTTP_POST,
       .handler = power_off_post_handler},
      {.uri = "/api/wifi/status",
       .method = HTTP_GET,
       .handler = wifi_status_get_handler},
      {.uri = "/api/wifi/scan",
       .method = HTTP_GET,
       .handler = wifi_scan_get_handler},
      {.uri = "/api/wifi/connect",
       .method = HTTP_POST,
       .handler = wifi_connect_post_handler},
      {.uri = "/api/wifi/reset",
       .method = HTTP_POST,
       .handler = wifi_reset_post_handler},
      {.uri = "/api/ota/info",
       .method = HTTP_GET,
       .handler = ota_info_get_handler},
      {.uri = "/api/diag",
       .method = HTTP_GET,
       .handler = diag_get_handler},
      {.uri = "/api/hostname",
       .method = HTTP_POST,
       .handler = hostname_post_handler},
      {.uri = "/api/webhooks",
       .method = HTTP_GET,
       .handler = webhooks_get_handler},
      {.uri = "/api/webhooks",
       .method = HTTP_POST,
       .handler = webhooks_post_handler},
      {.uri = "/api/webhooks/test",
       .method = HTTP_POST,
       .handler = webhooks_test_post_handler},
      {.uri = "/api/ota/upload",
       .method = HTTP_POST,
       .handler = ota_upload_post_handler},
      {.uri = "/generate_204",
       .method = HTTP_GET,
       .handler = captive_probe_get_handler},
      {.uri = "/gen_204",
       .method = HTTP_GET,
       .handler = captive_probe_get_handler},
      {.uri = "/hotspot-detect.html",
       .method = HTTP_GET,
       .handler = captive_probe_get_handler},
      {.uri = "/library/test/success.html",
       .method = HTTP_GET,
       .handler = captive_probe_get_handler},
      {.uri = "/connecttest.txt",
       .method = HTTP_GET,
       .handler = captive_probe_get_handler},
      {.uri = "/ncsi.txt",
       .method = HTTP_GET,
       .handler = captive_probe_get_handler},
      {.uri = "/redirect",
       .method = HTTP_GET,
       .handler = captive_probe_get_handler},
  };

  ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &ws_uri));
  for (size_t i = 0; i < (sizeof(k_routes) / sizeof(k_routes[0])); i++) {
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &k_routes[i]));
  }
  ESP_ERROR_CHECK(httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND,
                                             captive_404_err_handler));

  ESP_LOGI(TAG,
           "HTTP & WebSocket server started on port %u (max sockets=%u, max WS=%d)",
           config.server_port, (unsigned)config.max_open_sockets,
           MAX_WS_CLIENTS);
  return ESP_OK;
}

static void httpd_liveness_work_cb(void *arg) {
  (void)arg;
  atomic_fetch_add_explicit(&s_httpd_liveness_count, 1U, memory_order_relaxed);
}

bool web_server_liveness_wake(void) {
  httpd_handle_t srv = s_server;
  if (srv == NULL) {
    return false;
  }
  return httpd_queue_work(srv, httpd_liveness_work_cb, NULL) == ESP_OK;
}

uint32_t web_server_get_liveness_count(void) {
  return atomic_load_explicit(&s_httpd_liveness_count, memory_order_relaxed);
}
