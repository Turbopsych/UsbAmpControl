#include "web_server.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"
#include "wifi_manager.h"

#define HTTPD_SERVER_CORE_ID 0
#define HTTPD_SERVER_STACK_SIZE 8192
#define HTTPD_DESIRED_OPEN_SOCKETS 10
#define MAX_WS_CLIENTS 6
#define WS_MAX_RX_FRAME_LEN 256
#define WS_MAX_CONTROL_FRAME_LEN 125

#if defined(CONFIG_LWIP_MAX_SOCKETS) && \
    ((CONFIG_LWIP_MAX_SOCKETS - 3) < HTTPD_DESIRED_OPEN_SOCKETS)
#define HTTPD_EFFECTIVE_OPEN_SOCKETS (CONFIG_LWIP_MAX_SOCKETS - 3)
#else
#define HTTPD_EFFECTIVE_OPEN_SOCKETS HTTPD_DESIRED_OPEN_SOCKETS
#endif

static const char *TAG = "WEB_SERVER";

static httpd_handle_t s_server = NULL;

/* Coalesced HTTPD work-queue broadcast slot (prevents UDP ctrl_sock overflow,
 * preserves include_amp_state across rapid multi-source updates, and runs all
 * cJSON serialization + WebSocket writes on the 8 KB HTTPD thread). */
static SemaphoreHandle_t s_bcast_mutex = NULL;
static StaticSemaphore_t s_bcast_mutex_buf;
static system_state_snapshot_t s_pending_snapshot = {0};
static bool s_has_pending_bcast = false;
static bool s_bcast_work_queued = false;
static bool s_prev_masked_state = false;

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[] asm("_binary_index_html_end");
extern const uint8_t index_css_start[] asm("_binary_index_css_start");
extern const uint8_t index_css_end[] asm("_binary_index_css_end");
extern const uint8_t index_js_start[] asm("_binary_index_js_start");
extern const uint8_t index_js_end[] asm("_binary_index_js_end");
extern const uint8_t favicon_ico_start[] asm("_binary_favicon_ico_start");
extern const uint8_t favicon_ico_end[] asm("_binary_favicon_ico_end");

/* ========================================================================== *
 * 1. Origin / Host Security & UTF-8 Validation Helpers                       *
 * ========================================================================== */

/**
 * @brief Sanitize an arbitrary C-string so it contains only valid UTF-8 and
 * printable characters, preventing RFC 6455 1007 WebSocket disconnects.
 */
static void sanitize_utf8_string(const char *src, char *dst, size_t dst_size) {
  if (dst_size == 0) {
    return;
  }
  if (src == NULL) {
    dst[0] = '\0';
    return;
  }

  size_t i = 0;
  size_t o = 0;
  while (src[i] != '\0' && o + 1 < dst_size) {
    uint8_t b0 = (uint8_t)src[i];
    if (b0 < 0x80U) {
      dst[o++] = (b0 >= 0x20U && b0 != 0x7FU) ? (char)b0 : '?';
      i += 1;
    } else if ((b0 & 0xE0U) == 0xC0U && b0 >= 0xC2U) {
      uint8_t b1 = (uint8_t)src[i + 1];
      if ((b1 & 0xC0U) == 0x80U && o + 2 < dst_size) {
        dst[o++] = (char)b0;
        dst[o++] = (char)b1;
        i += 2;
      } else {
        dst[o++] = '?';
        i += 1;
      }
    } else if ((b0 & 0xF0U) == 0xE0U) {
      uint8_t b1 = (uint8_t)src[i + 1];
      if ((b1 & 0xC0U) == 0x80U) {
        uint8_t b2 = (uint8_t)src[i + 2];
        bool valid = ((b2 & 0xC0U) == 0x80U) &&
                     !(b0 == 0xE0U && b1 < 0xA0U) &&
                     !(b0 == 0xEDU && b1 >= 0xA0U);
        if (valid && o + 3 < dst_size) {
          dst[o++] = (char)b0;
          dst[o++] = (char)b1;
          dst[o++] = (char)b2;
          i += 3;
        } else {
          dst[o++] = '?';
          i += 1;
        }
      } else {
        dst[o++] = '?';
        i += 1;
      }
    } else if ((b0 & 0xF8U) == 0xF0U && b0 <= 0xF4U) {
      uint8_t b1 = (uint8_t)src[i + 1];
      if ((b1 & 0xC0U) == 0x80U) {
        uint8_t b2 = (uint8_t)src[i + 2];
        if ((b2 & 0xC0U) == 0x80U) {
          uint8_t b3 = (uint8_t)src[i + 3];
          bool valid = ((b3 & 0xC0U) == 0x80U) &&
                       !(b0 == 0xF0U && b1 < 0x90U) &&
                       !(b0 == 0xF4U && b1 >= 0x90U);
          if (valid && o + 4 < dst_size) {
            dst[o++] = (char)b0;
            dst[o++] = (char)b1;
            dst[o++] = (char)b2;
            dst[o++] = (char)b3;
            i += 4;
          } else {
            dst[o++] = '?';
            i += 1;
          }
        } else {
          dst[o++] = '?';
          i += 1;
        }
      } else {
        dst[o++] = '?';
        i += 1;
      }
    } else {
      dst[o++] = '?';
      i += 1;
    }
  }
  dst[o] = '\0';
}

static bool is_allowed_host_authority(const char *authority) {
  if (authority == NULL || authority[0] == '\0') {
    return false;
  }

  /* Allow bracketed IPv6 literal addresses (cannot be forged via DNS rebinding) */
  if (authority[0] == '[') {
    const char *close_bracket = strchr(authority, ']');
    return (close_bracket != NULL &&
            (close_bracket[1] == '\0' || close_bracket[1] == ':'));
  }

  const char *colon = strchr(authority, ':');
  size_t host_len = (colon != NULL) ? (size_t)(colon - authority)
                                    : strlen(authority);
  /* Strip optional trailing DNS dot (e.g. amp.local.) */
  if (host_len > 0 && authority[host_len - 1] == '.') {
    host_len--;
  }
  if (host_len == 0 || host_len >= 64) {
    return false;
  }

  char host[64];
  memcpy(host, authority, host_len);
  host[host_len] = '\0';

  if (strcasecmp(host, WIFI_MDNS_HOSTNAME ".local") == 0 ||
      strcasecmp(host, WIFI_MDNS_HOSTNAME) == 0) {
    return true;
  }

  char sta_ip[20] = {0};
  if (wifi_manager_get_ip_str(sta_ip, sizeof(sta_ip)) == ESP_OK &&
      sta_ip[0] != '\0' && strcmp(host, sta_ip) == 0) {
    return true;
  }

  return false;
}

static esp_err_t validate_ws_handshake_headers(httpd_req_t *req) {
  char host_hdr[96] = {0};
  esp_err_t host_err =
      httpd_req_get_hdr_value_str(req, "Host", host_hdr, sizeof(host_hdr));
  if (host_err != ESP_OK || !is_allowed_host_authority(host_hdr)) {
    ESP_LOGW(TAG, "Rejected WS handshake with untrusted Host header: '%s'",
             host_hdr);
    return ESP_ERR_INVALID_STATE;
  }

  char origin_hdr[128] = {0};
  esp_err_t origin_err = httpd_req_get_hdr_value_str(
      req, "Origin", origin_hdr, sizeof(origin_hdr));
  if (origin_err == ESP_ERR_NOT_FOUND) {
    /* Non-browser LAN clients (e.g. CLI/automation) omit Origin */
    return ESP_OK;
  }
  if (origin_err != ESP_OK) {
    ESP_LOGW(TAG, "Rejected WS handshake with oversized/invalid Origin header.");
    return ESP_ERR_INVALID_STATE;
  }

  const char *authority = NULL;
  if (strncasecmp(origin_hdr, "http://", 7) == 0) {
    authority = origin_hdr + 7;
  } else if (strncasecmp(origin_hdr, "https://", 8) == 0) {
    authority = origin_hdr + 8;
  } else {
    ESP_LOGW(TAG, "Rejected WS handshake from disallowed Origin: '%s'",
             origin_hdr);
    return ESP_ERR_INVALID_STATE;
  }

  /* Strip any trailing slash in Origin */
  char origin_auth[96] = {0};
  const char *slash = strchr(authority, '/');
  size_t auth_len =
      (slash != NULL) ? (size_t)(slash - authority) : strlen(authority);
  if (auth_len == 0 || auth_len >= sizeof(origin_auth)) {
    return ESP_ERR_INVALID_STATE;
  }
  memcpy(origin_auth, authority, auth_len);
  origin_auth[auth_len] = '\0';

  if (!is_allowed_host_authority(origin_auth)) {
    ESP_LOGW(TAG, "Rejected cross-origin WS handshake from Origin: '%s'",
             origin_hdr);
    return ESP_ERR_INVALID_STATE;
  }

  return ESP_OK;
}

#if CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT
static esp_err_t ws_pre_handshake_cb(httpd_req_t *req) {
  return validate_ws_handshake_headers(req);
}
#endif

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
    schedule_work = true;
  }
  xSemaphoreGive(s_bcast_mutex);

  if (schedule_work) {
    esp_err_t err = httpd_queue_work(s_server, ws_broadcast_work_cb, NULL);
    if (err != ESP_OK) {
      ESP_LOGW(TAG, "Failed to queue WS broadcast work: %s",
               esp_err_to_name(err));
      xSemaphoreTake(s_bcast_mutex, portMAX_DELAY);
      s_has_pending_bcast = false;
      s_pending_snapshot.include_amp_state = false;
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
  cJSON_AddNumberToObject(amp_json, "amp_channels", amp->amp_channels);
  uint8_t src_mask = (amp->supported_sources_mask != 0U)
                         ? amp->supported_sources_mask
                         : HYPEX_SOURCE_MASK_ALL;
  cJSON_AddNumberToObject(amp_json, "supported_sources", src_mask);
  cJSON_AddNumberToObject(amp_json, "volume_db", amp->volume_db);
  cJSON_AddBoolToObject(amp_json, "is_muted", amp->is_muted);
  cJSON_AddNumberToObject(amp_json, "current_source", amp->current_source);

  if (!mask_identity) {
    cJSON_AddNumberToObject(amp_json, "preset", amp->preset);

    cJSON *source_array = cJSON_CreateArray();
    cJSON *eq_on_array = cJSON_CreateArray();
    if (source_array == NULL || eq_on_array == NULL) {
      cJSON_Delete(source_array);
      cJSON_Delete(eq_on_array);
      cJSON_Delete(amp_json);
      return NULL;
    }
    for (int i = 0; i < 3; i++) {
      cJSON_AddItemToArray(source_array,
                           cJSON_CreateNumber(amp->preset_source[i]));
      cJSON_AddItemToArray(eq_on_array, cJSON_CreateBool(amp->is_eq_on[i]));
    }
    cJSON_AddItemToObject(amp_json, "preset_source", source_array);
    cJSON_AddItemToObject(amp_json, "eq_on", eq_on_array);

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
  cJSON_AddNumberToObject(bt_json, "elapsed_ms", bt->elapsed_ms);
  cJSON_AddNumberToObject(bt_json, "preset_a", bt->preset_a);
  cJSON_AddNumberToObject(bt_json, "preset_b", bt->preset_b);
  cJSON_AddNumberToObject(bt_json, "likes_total", bt->likes_total);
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
    cJSON_AddNumberToObject(bt_json, "p_value",
                            isfinite(bt->p_value) ? bt->p_value : 1.0);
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

static void send_unicast_state_to_client(httpd_req_t *req) {
  system_state_snapshot_t snapshot = {0};
  snapshot.include_amp_state = true;
  usb_driver_get_state(&snapshot.amp);
  power_control_get_status(&snapshot.power);
  blind_test_get_status(&snapshot.blind_test);

  bool mask_identity = blind_test_should_mask_state();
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
  if (!cJSON_IsNumber(item) || out_val == NULL) {
    return false;
  }
  double d = item->valuedouble;
  if (!isfinite(d) || d < (double)min_val || d > (double)max_val) {
    return false;
  }
  int iv = (int)d;
  if ((double)iv != d) {
    return false;
  }
  *out_val = iv;
  return true;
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
        json_parse_bounded_int(cJSON_GetObjectItem(value_json, "trials"), 1,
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

  /* Block direct preset/EQ/source mutations while a blind test is running */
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
    return ESP_OK;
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
 * 5. Static Embedded Asset HTTP Handlers & Server Lifecycle                  *
 * ========================================================================== */

static void set_common_security_headers(httpd_req_t *req,
                                        const char *cache_control) {
  httpd_resp_set_hdr(req, "Cache-Control", cache_control);
  httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
}

static esp_err_t favicon_get_handler(httpd_req_t *req) {
  httpd_resp_set_type(req, "image/x-icon");
  set_common_security_headers(req, "public, max-age=86400");
  return httpd_resp_send(req, (const char *)favicon_ico_start,
                         favicon_ico_end - favicon_ico_start);
}

static esp_err_t root_get_handler(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  set_common_security_headers(req, "no-cache");
  return httpd_resp_send(req, (const char *)index_html_start,
                         index_html_end - index_html_start - 1);
}

static esp_err_t root_css_get_handler(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/css; charset=utf-8");
  set_common_security_headers(req, "public, max-age=600");
  return httpd_resp_send(req, (const char *)index_css_start,
                         index_css_end - index_css_start - 1);
}

static esp_err_t root_js_get_handler(httpd_req_t *req) {
  httpd_resp_set_type(req, "application/javascript; charset=utf-8");
  set_common_security_headers(req, "public, max-age=600");
  return httpd_resp_send(req, (const char *)index_js_start,
                         index_js_end - index_js_start - 1);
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
  config.lru_purge_enable = true;
  config.recv_wait_timeout = 5;
  config.send_wait_timeout = 2;
  config.keep_alive_enable = true;
  config.keep_alive_idle = 15;
  config.keep_alive_interval = 5;
  config.keep_alive_count = 3;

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
  static const httpd_uri_t favicon_uri = {
      .uri = "/favicon.ico",
      .method = HTTP_GET,
      .handler = favicon_get_handler,
  };
  static const httpd_uri_t css_uri = {
      .uri = "/index.css",
      .method = HTTP_GET,
      .handler = root_css_get_handler,
  };
  static const httpd_uri_t js_uri = {
      .uri = "/index.js",
      .method = HTTP_GET,
      .handler = root_js_get_handler,
  };
  static const httpd_uri_t root_uri = {
      .uri = "/",
      .method = HTTP_GET,
      .handler = root_get_handler,
  };

  ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &ws_uri));
  ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &favicon_uri));
  ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &css_uri));
  ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &js_uri));
  ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &root_uri));

  ESP_LOGI(TAG,
           "HTTP & WebSocket server started on port %u (max sockets=%u, max WS=%d)",
           config.server_port, (unsigned)config.max_open_sockets,
           MAX_WS_CLIENTS);
  return ESP_OK;
}
