#include "wifi_manager.h"
#include "boot_btn_logic.h"
#include "web_security.h"
#include "wifi_ps_logic.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "nvs.h"

/* NVS storage configuration */
#define WIFI_NVS_NAMESPACE "wifi_cfg"
#define WIFI_NVS_KEY_CRED_BLOB "cred_blob"
#define WIFI_NVS_KEY_SSID "ssid"
#define WIFI_NVS_KEY_PASS "password"
#define WIFI_CRED_BLOB_MAGIC 0x57434231UL /* "WCB1" */
#define WIFI_CRED_BLOB_VERSION 1U
#define WIFI_NET_NVS_NAMESPACE "net_cfg"
#define WIFI_NET_NVS_KEY_HOSTNAME "hostname"

typedef struct {
  uint32_t magic;
  uint8_t version;
  uint8_t ssid_len;
  uint8_t pass_len;
  uint8_t reserved;
  char ssid[32];
  char pass[64];
} wifi_cred_blob_t;

_Static_assert(sizeof(wifi_cred_blob_t) == 104U,
               "unexpected wifi_cred_blob_t layout");

/* SoftAP & Captive DNS parameters */
#define WIFI_AP_SSID_PREFIX "UsbAmpControl-"
#define WIFI_AP_CHANNEL 1U
#define WIFI_AP_MAX_STA_CONN 4U
#define CAPTIVE_DNS_PORT 53U
#define CAPTIVE_DNS_MAX_PKT 512U

/* Timing constants */
#define WIFI_RECONNECT_INITIAL_MS 1000U
#define WIFI_RECONNECT_MAX_MS 30000U
#define WIFI_AP_IDLE_STA_RETRY_MS 30000U
#define WIFI_AP_SAVED_CREDS_EXPIRE_MS 600000U /* 10 min idle recovery */
#define WIFI_AP_UNPROV_EXPIRE_MS 600000U      /* 10 min unprovisioned AP off */
#define WIFI_NO_IP_RESTART_MS 600000U         /* 10 min without IP -> restart */
#define WIFI_PROVISION_TIMEOUT_MS 15000U
#define WIFI_AP_GRACE_SHUTDOWN_MS 8000U
#define WIFI_AP_MODE_RETRY_MS 1000U           /* Retry deferred AP->STA switch */
#define WIFI_RESET_DEFER_MS 250U

/* Physical BOOT button (GPIO 0, active-low) debounce & 5 s factory reset */
#define WIFI_RESET_BUTTON_GPIO GPIO_NUM_0
#define WIFI_WORKER_POLL_MS 100U
#define WIFI_BTN_DEBOUNCE_POLL_MS 10U
#define WIFI_STA_LISTEN_INTERVAL 3U
#define WIFI_CLIENT_ACTIVE_WINDOW_MS 65000U /* Hold MIN_MODEM while UI open */

/* Worker task notification bits */
#define WIFI_EVT_ENABLE_AP (1UL << 0)
#define WIFI_EVT_DISABLE_AP (1UL << 1)
#define WIFI_EVT_RECONNECT_STA (1UL << 2)
#define WIFI_EVT_PROVISION_START (1UL << 3)
#define WIFI_EVT_PROVISION_TIMEOUT (1UL << 4)
#define WIFI_EVT_DO_RESET (1UL << 5)
#define WIFI_EVT_BOOT_BTN (1UL << 6)
#define WIFI_EVT_SYNC_POWER (1UL << 7)
#define WIFI_EVT_EXPIRE_SAVED_AP (1UL << 8)
#define WIFI_EVT_COMMIT_NVS (1UL << 9)
#define WIFI_EVT_RESTORE_SAVED_STA (1UL << 10)
#define WIFI_EVT_EXPIRE_UNPROV_AP (1UL << 11)
#define WIFI_EVT_REOPEN_UNPROV_AP (1UL << 12)
#define WIFI_EVT_NO_IP_RESTART (1UL << 13)
#define WIFI_EVT_UPDATE_HOSTNAME (1UL << 14)
#define WIFI_EVT_LIVENESS (1UL << 15)

static const char *TAG = "WIFI_MGR";

/* Lock order: s_scan_mutex -> s_wifi_mutex; s_nvs_mutex -> s_wifi_mutex.
 * Never hold s_wifi_mutex across esp_wifi_* or NVS I/O calls, and never hold
 * s_scan_mutex and s_nvs_mutex simultaneously. */
static StaticSemaphore_t s_wifi_mutex_buf;
static SemaphoreHandle_t s_wifi_mutex = NULL;

static StaticSemaphore_t s_scan_mutex_buf;
static SemaphoreHandle_t s_scan_mutex = NULL;

static StaticSemaphore_t s_nvs_mutex_buf;
static SemaphoreHandle_t s_nvs_mutex = NULL;

static StaticSemaphore_t s_dns_done_sem_buf;
static SemaphoreHandle_t s_dns_done_sem = NULL;

static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif = NULL;

static TaskHandle_t s_worker_task_hdl = NULL;
static _Atomic uint32_t s_wifi_liveness_count = 0U;
static TaskHandle_t s_dns_task_hdl = NULL;
static volatile bool s_dns_running = false;

static esp_pm_lock_handle_t s_wifi_pm_lock = NULL;
static bool s_wifi_pm_lock_held = false;
static bool s_mdns_running = false;
static wifi_wake_activity_cb_t s_activity_cb = NULL;
static void *s_activity_ctx = NULL;
static wifi_network_ready_cb_t s_network_ready_cb = NULL;
static void *s_network_ready_ctx = NULL;
static wifi_boot_btn_cb_t s_boot_btn_cb = NULL;
static void *s_boot_btn_ctx = NULL;

static esp_timer_handle_t s_reconnect_timer = NULL;
static esp_timer_handle_t s_ap_idle_timer = NULL;
static esp_timer_handle_t s_unprov_ap_timer = NULL;
static esp_timer_handle_t s_ap_shutdown_timer = NULL;
static esp_timer_handle_t s_provision_timer = NULL;
static esp_timer_handle_t s_reset_defer_timer = NULL;
static esp_timer_handle_t s_client_ps_timer = NULL;
static esp_timer_handle_t s_no_ip_timer = NULL;
static esp_timer_handle_t s_eco_wake_retry_timer = NULL;

/* Protected by s_wifi_mutex */
static bool s_ap_active = false;
static bool s_unprov_ap_off = false;
static bool s_sta_connected = false;
static bool s_has_saved_creds = false;
static bool s_active_provision_attempt = false;
static bool s_provision_sta_applied = false;
static bool s_pending_nvs_commit = false;
static bool s_nvs_commit_needed = false;
static bool s_ignoring_intentional_disc = false;
static bool s_scan_in_progress = false;
static bool s_amp_standby = false;
static bool s_client_recently_active = false;
static bool s_eco_desired = false;
static bool s_eco_suspended = false;
static bool s_boot_btn_pressed = false;
static uint8_t s_provision_retries_left = 0;
static uint8_t s_ap_sta_count = 0;
static uint32_t s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
static uint32_t s_eco_wake_retry_ms = WIFI_RECONNECT_INITIAL_MS;
static uint32_t s_diag_disconnects = 0U;
static uint8_t s_diag_last_disc_reason = 0U;
static uint32_t s_diag_connect_errors = 0U;
static uint32_t s_diag_restarts = 0U;
static wifi_onboard_state_t s_state = WIFI_ONBOARD_STATE_IDLE;
static char s_ap_ssid[33] = {0};
static char s_configured_ssid[33] = {0};
static char s_configured_pass[64] = {0};
static char s_pending_ssid[33] = {0};
static char s_pending_pass[64] = {0};
static char s_last_attempt_ssid[33] = {0};
static char s_sta_ip[16] = {0};
static char s_fail_reason[48] = {0};
static char s_hostname[WIFI_HOSTNAME_MAX_LEN + 1U] = WIFI_MDNS_HOSTNAME;

/* ========================================================================== *
 * 1. Helpers & NVS Credential Persistence                                    *
 * ========================================================================== */

static void secure_zero_memory(void *ptr, size_t len) {
  volatile uint8_t *p = (volatile uint8_t *)ptr;
  while (len-- > 0U) {
    *p++ = 0U;
  }
}

static void notify_worker(uint32_t bits) {
  if (s_worker_task_hdl != NULL) {
    xTaskNotify(s_worker_task_hdl, bits, eSetBits);
  }
}

static void notify_network_ready(void) {
  if (s_network_ready_cb != NULL) {
    s_network_ready_cb(s_network_ready_ctx);
  }
}

static void format_disconnect_reason(uint8_t reason, char *out, size_t len) {
  switch (reason) {
  case WIFI_REASON_AUTH_EXPIRE:
  case WIFI_REASON_AUTH_FAIL:
  case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
  case WIFI_REASON_HANDSHAKE_TIMEOUT:
  case WIFI_REASON_MIC_FAILURE:
  case WIFI_REASON_802_1X_AUTH_FAILED:
    strlcpy(out, "Incorrect Wi-Fi password or auth failed", len);
    break;
  case WIFI_REASON_NO_AP_FOUND:
    strlcpy(out, "Network (SSID) not found in range", len);
    break;
  case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
  case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
  case WIFI_REASON_AKMP_INVALID:
  case WIFI_REASON_CIPHER_SUITE_REJECTED:
    strlcpy(out, "Unsupported Wi-Fi security mode", len);
    break;
  case WIFI_REASON_ASSOC_FAIL:
  case WIFI_REASON_ASSOC_TOOMANY:
    strlcpy(out, "Access point rejected association", len);
    break;
  case WIFI_REASON_BEACON_TIMEOUT:
    strlcpy(out, "Weak signal (beacon timeout)", len);
    break;
  default:
    snprintf(out, len, "Connection failed (reason %u)", (unsigned)reason);
    break;
  }
}

static bool validate_credentials(const char *ssid, const char *password) {
  if (ssid == NULL) {
    return false;
  }
  size_t ssid_len = strlen(ssid);
  if (ssid_len < 1U || ssid_len > 32U) {
    return false;
  }
  size_t pass_len = (password != NULL) ? strlen(password) : 0U;
  if (pass_len != 0U && (pass_len < 8U || pass_len > 63U)) {
    return false;
  }
  return true;
}

static bool load_credentials_from_nvs(char *out_ssid, size_t ssid_sz,
                                      char *out_pass, size_t pass_sz) {
  if (out_ssid == NULL || ssid_sz == 0U || out_pass == NULL || pass_sz == 0U) {
    return false;
  }
  out_ssid[0] = '\0';
  secure_zero_memory(out_pass, pass_sz);

  nvs_handle_t nvs_hdl = 0;
  esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READONLY, &nvs_hdl);
  if (err != ESP_OK) {
    return false;
  }

  /* Prefer single atomic credential blob; fall back to legacy ssid/password
   * string keys only when cred_blob is absent. */
  wifi_cred_blob_t blob;
  memset(&blob, 0, sizeof(blob));
  size_t blob_len = sizeof(blob);
  err = nvs_get_blob(nvs_hdl, WIFI_NVS_KEY_CRED_BLOB, &blob, &blob_len);
  if (err == ESP_OK) {
    nvs_close(nvs_hdl);
    bool valid =
        (blob_len == sizeof(blob)) && (blob.magic == WIFI_CRED_BLOB_MAGIC) &&
        (blob.version == WIFI_CRED_BLOB_VERSION) && (blob.reserved == 0U) &&
        (blob.ssid_len >= 1U) && (blob.ssid_len <= sizeof(blob.ssid)) &&
        ((size_t)blob.ssid_len < ssid_sz) &&
        (blob.pass_len <= sizeof(blob.pass) - 1U) &&
        ((size_t)blob.pass_len < pass_sz) &&
        (memchr(blob.ssid, '\0', blob.ssid_len) == NULL) &&
        (blob.pass_len == 0U ||
         memchr(blob.pass, '\0', blob.pass_len) == NULL);
    if (valid) {
      memcpy(out_ssid, blob.ssid, blob.ssid_len);
      out_ssid[blob.ssid_len] = '\0';
      if (blob.pass_len > 0U) {
        memcpy(out_pass, blob.pass, blob.pass_len);
      }
      out_pass[blob.pass_len] = '\0';
    }
    secure_zero_memory(&blob, sizeof(blob));
    if (!valid || !validate_credentials(out_ssid, out_pass)) {
      ESP_LOGW(TAG, "Corrupt Wi-Fi credential blob in NVS; rejecting.");
      out_ssid[0] = '\0';
      secure_zero_memory(out_pass, pass_sz);
      return false;
    }
    return true;
  }
  secure_zero_memory(&blob, sizeof(blob));
  if (err != ESP_ERR_NVS_NOT_FOUND) {
    ESP_LOGW(TAG,
             "Failed to read Wi-Fi credential blob from NVS (%s); rejecting.",
             esp_err_to_name(err));
    nvs_close(nvs_hdl);
    return false;
  }

  /* Backward-compatible fallback to legacy split keys ("ssid" + "password"). */
  size_t ssid_len = ssid_sz;
  err = nvs_get_str(nvs_hdl, WIFI_NVS_KEY_SSID, out_ssid, &ssid_len);
  if (err != ESP_OK || out_ssid[0] == '\0') {
    nvs_close(nvs_hdl);
    out_ssid[0] = '\0';
    return false;
  }

  size_t pass_len = pass_sz;
  err = nvs_get_str(nvs_hdl, WIFI_NVS_KEY_PASS, out_pass, &pass_len);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    secure_zero_memory(out_pass, pass_sz);
  } else if (err != ESP_OK) {
    ESP_LOGW(TAG,
             "Failed to read Wi-Fi password from NVS (%s); rejecting saved "
             "credentials.",
             esp_err_to_name(err));
    nvs_close(nvs_hdl);
    out_ssid[0] = '\0';
    secure_zero_memory(out_pass, pass_sz);
    return false;
  }

  nvs_close(nvs_hdl);
  if (!validate_credentials(out_ssid, out_pass)) {
    out_ssid[0] = '\0';
    secure_zero_memory(out_pass, pass_sz);
    return false;
  }
  return true;
}

static esp_err_t save_credentials_to_nvs(const char *ssid,
                                         const char *password) {
  const char *safe_pass = (password != NULL) ? password : "";
  if (!validate_credentials(ssid, safe_pass)) {
    return ESP_ERR_INVALID_ARG;
  }

  size_t ssid_len = strlen(ssid);
  size_t pass_len = strlen(safe_pass);

  wifi_cred_blob_t blob;
  memset(&blob, 0, sizeof(blob));
  blob.magic = WIFI_CRED_BLOB_MAGIC;
  blob.version = WIFI_CRED_BLOB_VERSION;
  blob.ssid_len = (uint8_t)ssid_len;
  blob.pass_len = (uint8_t)pass_len;
  blob.reserved = 0U;
  memcpy(blob.ssid, ssid, ssid_len);
  if (pass_len > 0U) {
    memcpy(blob.pass, safe_pass, pass_len);
  }

  nvs_handle_t nvs_hdl = 0;
  esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &nvs_hdl);
  if (err != ESP_OK) {
    secure_zero_memory(&blob, sizeof(blob));
    return err;
  }

  err = nvs_set_blob(nvs_hdl, WIFI_NVS_KEY_CRED_BLOB, &blob, sizeof(blob));
  secure_zero_memory(&blob, sizeof(blob));
  if (err == ESP_OK) {
    err = nvs_commit(nvs_hdl);
  }
  if (err == ESP_OK) {
    /* Best-effort cleanup of legacy split keys after atomic blob commit. */
    esp_err_t e1 = nvs_erase_key(nvs_hdl, WIFI_NVS_KEY_SSID);
    esp_err_t e2 = nvs_erase_key(nvs_hdl, WIFI_NVS_KEY_PASS);
    if (e1 == ESP_OK || e2 == ESP_OK) {
      (void)nvs_commit(nvs_hdl);
    }
  }
  nvs_close(nvs_hdl);
  return err;
}

static esp_err_t erase_credentials_in_nvs(void) {
  nvs_handle_t nvs_hdl = 0;
  esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &nvs_hdl);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    return ESP_OK;
  }
  if (err != ESP_OK) {
    return err;
  }
  const char *const keys[3] = {
      WIFI_NVS_KEY_CRED_BLOB,
      WIFI_NVS_KEY_SSID,
      WIFI_NVS_KEY_PASS,
  };
  err = ESP_OK;
  for (size_t i = 0U; i < 3U; i++) {
    esp_err_t erase_err = nvs_erase_key(nvs_hdl, keys[i]);
    if (erase_err != ESP_OK && erase_err != ESP_ERR_NVS_NOT_FOUND) {
      err = erase_err;
      break;
    }
  }
  if (err == ESP_OK) {
    err = nvs_commit(nvs_hdl);
  }
  nvs_close(nvs_hdl);
  return err;
}

static void load_hostname_from_nvs(void) {
  char raw[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  char norm[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  nvs_handle_t nvs_hdl = 0;
  esp_err_t err = nvs_open(WIFI_NET_NVS_NAMESPACE, NVS_READONLY, &nvs_hdl);
  if (err == ESP_OK) {
    size_t len = sizeof(raw);
    err = nvs_get_str(nvs_hdl, WIFI_NET_NVS_KEY_HOSTNAME, raw, &len);
    nvs_close(nvs_hdl);
    if (err == ESP_OK && web_normalize_hostname(raw, norm, sizeof(norm))) {
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      strlcpy(s_hostname, norm, sizeof(s_hostname));
      xSemaphoreGive(s_wifi_mutex);
      return;
    }
  }
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  strlcpy(s_hostname, WIFI_MDNS_HOSTNAME, sizeof(s_hostname));
  xSemaphoreGive(s_wifi_mutex);
}

static esp_err_t save_hostname_to_nvs(const char *hostname) {
  nvs_handle_t nvs_hdl = 0;
  esp_err_t err = nvs_open(WIFI_NET_NVS_NAMESPACE, NVS_READWRITE, &nvs_hdl);
  if (err != ESP_OK) {
    return err;
  }
  err = nvs_set_str(nvs_hdl, WIFI_NET_NVS_KEY_HOSTNAME, hostname);
  if (err == ESP_OK) {
    err = nvs_commit(nvs_hdl);
  }
  nvs_close(nvs_hdl);
  return err;
}

static esp_err_t apply_sta_config(const char *ssid, const char *password) {
  wifi_config_t sta_cfg = {0};
  size_t ssid_len = strlen(ssid);
  size_t pass_len = (password != NULL) ? strlen(password) : 0U;

  if (ssid_len == sizeof(sta_cfg.sta.ssid)) {
    /* IEEE 802.11 allows a full 32-octet SSID without NUL termination */
    memcpy(sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid));
  } else if (ssid_len > 0U) {
    strlcpy((char *)sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid));
  }

  if (pass_len > 0U) {
    strlcpy((char *)sta_cfg.sta.password, password,
            sizeof(sta_cfg.sta.password));
    sta_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
  } else {
    sta_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
  }
  sta_cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
  sta_cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
  sta_cfg.sta.listen_interval = WIFI_STA_LISTEN_INTERVAL;
  sta_cfg.sta.pmf_cfg.capable = true;
  sta_cfg.sta.pmf_cfg.required = false;

  esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
  secure_zero_memory(&sta_cfg, sizeof(sta_cfg));
  return err;
}

static void sync_wifi_pm_and_ps(void) {
  bool need_no_ls = false;
  bool ap_active = false;
  bool eco_suspended = false;
  bool unprov_ap_off = false;
  bool amp_standby = false;
  bool client_active = false;

  if (s_wifi_mutex == NULL) {
    return;
  }

  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  ap_active = s_ap_active;
  eco_suspended = s_eco_suspended;
  unprov_ap_off = s_unprov_ap_off;
  amp_standby = s_amp_standby;
  client_active = s_client_recently_active;
  /* Hold ESP_PM_NO_LIGHT_SLEEP while SoftAP/Captive-DNS is serving clients or
   * while GPIO 0 is actively held down for the 5 s credential reset timer. */
  need_no_ls = s_ap_active || s_boot_btn_pressed;
  if (s_wifi_pm_lock != NULL) {
    if (need_no_ls && !s_wifi_pm_lock_held) {
      (void)esp_pm_lock_acquire(s_wifi_pm_lock);
      s_wifi_pm_lock_held = true;
    } else if (!need_no_ls && s_wifi_pm_lock_held) {
      (void)esp_pm_lock_release(s_wifi_pm_lock);
      s_wifi_pm_lock_held = false;
    }
  }
  xSemaphoreGive(s_wifi_mutex);

  if (!eco_suspended && !unprov_ap_off) {
    wifi_ps_policy_t policy =
        wifi_select_ps_policy(ap_active, amp_standby, client_active);
    wifi_ps_type_t ps_mode = WIFI_PS_NONE;
    if (policy == WIFI_PS_POLICY_MIN_MODEM) {
      ps_mode = WIFI_PS_MIN_MODEM;
    } else if (policy == WIFI_PS_POLICY_MAX_MODEM) {
      ps_mode = WIFI_PS_MAX_MODEM;
    }
    (void)esp_wifi_set_ps(ps_mode);
  }
}

static void build_softap_config(wifi_config_t *out_ap_cfg) {
  memset(out_ap_cfg, 0, sizeof(*out_ap_cfg));
  strlcpy((char *)out_ap_cfg->ap.ssid, s_ap_ssid, sizeof(out_ap_cfg->ap.ssid));
  out_ap_cfg->ap.ssid_len = (uint8_t)strlen(s_ap_ssid);
  out_ap_cfg->ap.channel = WIFI_AP_CHANNEL;
  out_ap_cfg->ap.authmode = WIFI_AUTH_OPEN;
  out_ap_cfg->ap.max_connection = WIFI_AP_MAX_STA_CONN;
  out_ap_cfg->ap.pmf_cfg.required = false;
}

/* ========================================================================== *
 * 2. Lightweight Captive-Portal DNS Responder (UDP 192.168.4.1:53)           *
 * ========================================================================== */

static void captive_dns_task(void *arg) {
  (void)arg;
  int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
  if (sock < 0) {
    ESP_LOGE(TAG, "Captive DNS socket() failed.");
    s_dns_running = false;
    s_dns_task_hdl = NULL;
    xSemaphoreGive(s_dns_done_sem);
    vTaskDelete(NULL);
    return;
  }

  int reuse = 1;
  (void)setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

  struct timeval tv = {.tv_sec = 0, .tv_usec = 250000};
  (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

  struct sockaddr_in bind_addr = {0};
  bind_addr.sin_family = AF_INET;
  bind_addr.sin_port = htons(CAPTIVE_DNS_PORT);
  /* Bind strictly to the SoftAP gateway IP so LAN queries are never answered */
  bind_addr.sin_addr.s_addr = inet_addr(WIFI_SETUP_AP_IP_STR);

  if (bind(sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
    ESP_LOGE(TAG, "Captive DNS bind(%s:%u) failed.", WIFI_SETUP_AP_IP_STR,
             (unsigned)CAPTIVE_DNS_PORT);
    close(sock);
    s_dns_running = false;
    s_dns_task_hdl = NULL;
    xSemaphoreGive(s_dns_done_sem);
    vTaskDelete(NULL);
    return;
  }

  const uint32_t ap_ip_net = inet_addr(WIFI_SETUP_AP_IP_STR);
  uint8_t rx_buf[CAPTIVE_DNS_MAX_PKT];
  uint8_t tx_buf[CAPTIVE_DNS_MAX_PKT];

  ESP_LOGI(TAG, "Captive DNS responder listening on %s:%u",
           WIFI_SETUP_AP_IP_STR, (unsigned)CAPTIVE_DNS_PORT);

  while (s_dns_running) {
    struct sockaddr_in client_addr = {0};
    socklen_t addr_len = sizeof(client_addr);
    int rx_len = recvfrom(sock, rx_buf, sizeof(rx_buf), 0,
                          (struct sockaddr *)&client_addr, &addr_len);
    if (rx_len < 12) {
      continue;
    }

    /* Only answer standard queries (QR == 0, OPCODE == 0) with >= 1 question */
    if ((rx_buf[2] & 0xF8U) != 0U) {
      continue;
    }
    uint16_t qdcount = ((uint16_t)rx_buf[4] << 8) | rx_buf[5];
    if (qdcount == 0U) {
      continue;
    }

    /* Validate first QNAME cleanly without compression pointer loops */
    size_t pos = 12U;
    bool valid_qname = false;
    while (pos < (size_t)rx_len) {
      uint8_t label_len = rx_buf[pos];
      if (label_len == 0U) {
        pos += 1U;
        valid_qname = true;
        break;
      }
      if ((label_len & 0xC0U) != 0U || label_len > 63U ||
          (pos + 1U + label_len) >= (size_t)rx_len) {
        break;
      }
      pos += 1U + label_len;
    }

    if (!valid_qname || (pos + 4U) > (size_t)rx_len) {
      continue;
    }

    uint16_t qtype = ((uint16_t)rx_buf[pos] << 8) | rx_buf[pos + 1U];
    uint16_t qclass = ((uint16_t)rx_buf[pos + 2U] << 8) | rx_buf[pos + 3U];
    size_t question_end = pos + 4U;

    if (question_end + 16U > sizeof(tx_buf)) {
      continue;
    }

    bool answer_a =
        (qtype == 1U || qtype == 255U) && (qclass == 1U || qclass == 255U);

    /* Construct DNS header + single echoed Question */
    tx_buf[0] = rx_buf[0];
    tx_buf[1] = rx_buf[1];
    tx_buf[2] = 0x84U | (rx_buf[2] & 0x01U); /* QR=1, AA=1, copy RD */
    tx_buf[3] = 0x80U;                       /* RA=1, RCODE=0 (NOERROR) */
    tx_buf[4] = 0x00U;
    tx_buf[5] = 0x01U; /* QDCOUNT = 1 */
    tx_buf[6] = 0x00U;
    tx_buf[7] = answer_a ? 0x01U : 0x00U; /* ANCOUNT = 1 for A, 0 for AAAA */
    tx_buf[8] = 0x00U;
    tx_buf[9] = 0x00U;
    tx_buf[10] = 0x00U;
    tx_buf[11] = 0x00U;

    memcpy(&tx_buf[12], &rx_buf[12], question_end - 12U);
    size_t tx_len = question_end;

    if (answer_a) {
      /* Pointer to QNAME at offset 12 (0xC00C), TYPE A, CLASS IN, TTL 60s */
      tx_buf[tx_len + 0] = 0xC0U;
      tx_buf[tx_len + 1] = 0x0CU;
      tx_buf[tx_len + 2] = 0x00U;
      tx_buf[tx_len + 3] = 0x01U;
      tx_buf[tx_len + 4] = 0x00U;
      tx_buf[tx_len + 5] = 0x01U;
      tx_buf[tx_len + 6] = 0x00U;
      tx_buf[tx_len + 7] = 0x00U;
      tx_buf[tx_len + 8] = 0x00U;
      tx_buf[tx_len + 9] = 0x3CU;
      tx_buf[tx_len + 10] = 0x00U;
      tx_buf[tx_len + 11] = 0x04U;
      memcpy(&tx_buf[tx_len + 12], &ap_ip_net, 4U);
      tx_len += 16U;
    }

    (void)sendto(sock, tx_buf, tx_len, 0, (struct sockaddr *)&client_addr,
                 addr_len);
  }

  close(sock);
  ESP_LOGI(TAG, "Captive DNS responder stopped.");
  s_dns_task_hdl = NULL;
  xSemaphoreGive(s_dns_done_sem);
  vTaskDelete(NULL);
}

static void start_captive_dns(void) {
  if (s_dns_running || s_dns_task_hdl != NULL) {
    return;
  }
  (void)xSemaphoreTake(s_dns_done_sem, 0);
  s_dns_running = true;
  BaseType_t ok = xTaskCreatePinnedToCore(captive_dns_task, "captive_dns", 3584,
                                          NULL, 2, &s_dns_task_hdl, 0);
  if (ok != pdTRUE) {
    s_dns_running = false;
    s_dns_task_hdl = NULL;
    ESP_LOGE(TAG, "Failed to spawn captive_dns task.");
  }
}

static void stop_captive_dns(void) {
  if (!s_dns_running && s_dns_task_hdl == NULL) {
    return;
  }
  s_dns_running = false;
  (void)xSemaphoreTake(s_dns_done_sem, pdMS_TO_TICKS(600));
}

/* ========================================================================== *
 * 3. Timers, SoftAP Lifecycle, & Wi-Fi / IP Event Handling                   *
 * ========================================================================== */

static void reconnect_timer_cb(void *arg) {
  (void)arg;
  notify_worker(WIFI_EVT_RECONNECT_STA);
}

static void ap_idle_timer_cb(void *arg) {
  (void)arg;
  notify_worker(WIFI_EVT_EXPIRE_SAVED_AP);
}

static void unprov_ap_timer_cb(void *arg) {
  (void)arg;
  notify_worker(WIFI_EVT_EXPIRE_UNPROV_AP);
}

static void restart_unprov_ap_timer(void) {
  if (s_unprov_ap_timer != NULL) {
    (void)esp_timer_stop(s_unprov_ap_timer);
    (void)esp_timer_start_once(
        s_unprov_ap_timer, (uint64_t)WIFI_AP_UNPROV_EXPIRE_MS * 1000ULL);
  }
}

static void ap_shutdown_timer_cb(void *arg) {
  (void)arg;
  notify_worker(WIFI_EVT_DISABLE_AP);
}

static void provision_timer_cb(void *arg) {
  (void)arg;
  notify_worker(WIFI_EVT_PROVISION_TIMEOUT);
}

static void reset_defer_timer_cb(void *arg) {
  (void)arg;
  notify_worker(WIFI_EVT_DO_RESET);
}

static void client_ps_timer_cb(void *arg) {
  (void)arg;
  if (s_wifi_mutex != NULL &&
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    s_client_recently_active = false;
    xSemaphoreGive(s_wifi_mutex);
  }
  notify_worker(WIFI_EVT_SYNC_POWER);
}

static void no_ip_timer_cb(void *arg) {
  (void)arg;
  notify_worker(WIFI_EVT_NO_IP_RESTART);
}

static void eco_wake_retry_timer_cb(void *arg) {
  (void)arg;
  notify_worker(WIFI_EVT_SYNC_POWER);
}

static void sync_no_ip_timer(void) {
  if (s_wifi_mutex == NULL || s_no_ip_timer == NULL) {
    return;
  }
  bool should_run = false;
  if (xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    should_run = s_has_saved_creds && !s_sta_connected && !s_eco_suspended &&
                 !s_ap_active && !s_active_provision_attempt &&
                 !s_unprov_ap_off;
    xSemaphoreGive(s_wifi_mutex);
  }
  if (should_run) {
    if (!esp_timer_is_active(s_no_ip_timer)) {
      (void)esp_timer_start_once(s_no_ip_timer,
                                 (uint64_t)WIFI_NO_IP_RESTART_MS * 1000ULL);
    }
  } else {
    (void)esp_timer_stop(s_no_ip_timer);
  }
}

static void schedule_connect_error_retry(esp_err_t err, const char *where) {
  bool schedule_retry = false;
  uint32_t delay_ms = 0U;

  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  s_diag_connect_errors++;
  if (!s_sta_connected && !s_eco_suspended && !s_unprov_ap_off) {
    if (s_active_provision_attempt) {
      delay_ms = 500U;
      schedule_retry = true;
    } else if (s_has_saved_creds) {
      if (!s_ap_active) {
        delay_ms = s_retry_delay_ms;
        s_retry_delay_ms = (s_retry_delay_ms * 2U > WIFI_RECONNECT_MAX_MS)
                               ? WIFI_RECONNECT_MAX_MS
                               : (s_retry_delay_ms * 2U);
        schedule_retry = true;
      } else if (s_ap_sta_count == 0U) {
        delay_ms = WIFI_AP_IDLE_STA_RETRY_MS;
        schedule_retry = true;
      }
    }
  }
  xSemaphoreGive(s_wifi_mutex);

  if (schedule_retry && s_reconnect_timer != NULL) {
    ESP_LOGW(TAG, "%s: esp_wifi_connect() failed (%s); retry in %" PRIu32 " ms.",
             where, esp_err_to_name(err), delay_ms);
    (void)esp_timer_stop(s_reconnect_timer);
    (void)esp_timer_start_once(s_reconnect_timer, (uint64_t)delay_ms * 1000ULL);
  } else {
    ESP_LOGW(TAG, "%s: esp_wifi_connect() failed (%s).", where,
             esp_err_to_name(err));
  }
}

/* Caller must hold s_scan_mutex. */
static void enable_setup_ap_locked(void) {
  bool already_active = false;
  bool should_arm_idle_retry = false;
  bool has_saved_creds = false;

  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  already_active = s_ap_active;
  has_saved_creds = s_has_saved_creds;
  if (!s_ap_active) {
    s_ap_active = true;
    s_ap_sta_count = 0;
    if (!s_sta_connected && !s_active_provision_attempt &&
        s_state != WIFI_ONBOARD_STATE_FAILED) {
      s_state = WIFI_ONBOARD_STATE_AP_ACTIVE;
    }
    should_arm_idle_retry =
        (s_has_saved_creds && !s_sta_connected && !s_active_provision_attempt);
  }
  xSemaphoreGive(s_wifi_mutex);

  sync_no_ip_timer();

  if (has_saved_creds) {
    if (s_ap_idle_timer != NULL) {
      (void)esp_timer_stop(s_ap_idle_timer);
      (void)esp_timer_start_once(
          s_ap_idle_timer, (uint64_t)WIFI_AP_SAVED_CREDS_EXPIRE_MS * 1000ULL);
    }
  } else {
    restart_unprov_ap_timer();
  }

  if (already_active) {
    start_captive_dns();
    return;
  }

  wifi_config_t ap_cfg;
  build_softap_config(&ap_cfg);

  esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
  if (err == ESP_OK) {
    err = esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
  }
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to enable Setup SoftAP: %s", esp_err_to_name(err));
    if (s_ap_idle_timer != NULL) {
      (void)esp_timer_stop(s_ap_idle_timer);
    }
    if (s_unprov_ap_timer != NULL) {
      (void)esp_timer_stop(s_unprov_ap_timer);
    }
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    s_ap_active = false;
    if (!s_sta_connected && !s_active_provision_attempt &&
        s_state == WIFI_ONBOARD_STATE_AP_ACTIVE) {
      s_state = s_has_saved_creds ? WIFI_ONBOARD_STATE_CONNECTING
                                  : WIFI_ONBOARD_STATE_IDLE;
    }
    xSemaphoreGive(s_wifi_mutex);
    sync_wifi_pm_and_ps();
    sync_no_ip_timer();
    return;
  }

  (void)esp_wifi_set_ps(WIFI_PS_NONE);
  sync_wifi_pm_and_ps();
  start_captive_dns();

  if (should_arm_idle_retry && s_reconnect_timer != NULL) {
    (void)esp_timer_stop(s_reconnect_timer);
    (void)esp_timer_start_once(s_reconnect_timer,
                               (uint64_t)WIFI_AP_IDLE_STA_RETRY_MS * 1000ULL);
  }

  ESP_LOGI(TAG, "Setup SoftAP active: SSID=\"%s\" Portal=http://%s/setup",
           s_ap_ssid, WIFI_SETUP_AP_IP_STR);
}

static void disable_setup_ap_if_connected(void) {
  if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
    bool still_needed = false;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    still_needed =
        s_ap_active && s_sta_connected && !s_active_provision_attempt;
    xSemaphoreGive(s_wifi_mutex);
    if (still_needed && s_ap_shutdown_timer != NULL) {
      ESP_LOGW(TAG,
               "Setup SoftAP disable deferred (scan busy); retrying in %u ms.",
               (unsigned)WIFI_AP_MODE_RETRY_MS);
      (void)esp_timer_stop(s_ap_shutdown_timer);
      (void)esp_timer_start_once(s_ap_shutdown_timer,
                                 (uint64_t)WIFI_AP_MODE_RETRY_MS * 1000ULL);
    }
    return;
  }

  bool proceed = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  proceed = s_ap_active && s_sta_connected && !s_active_provision_attempt;
  xSemaphoreGive(s_wifi_mutex);

  if (!proceed) {
    xSemaphoreGive(s_scan_mutex);
    return;
  }

  /* Switch driver to STA-only BEFORE clearing s_ap_active so LAN-only HTTP
   * checks can never unlock while the open SoftAP is still broadcasting. */
  esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Failed to switch to WIFI_MODE_STA (%s); retrying in %u ms.",
             esp_err_to_name(err), (unsigned)WIFI_AP_MODE_RETRY_MS);
    bool still_needed = false;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    still_needed =
        s_ap_active && s_sta_connected && !s_active_provision_attempt;
    xSemaphoreGive(s_wifi_mutex);
    xSemaphoreGive(s_scan_mutex);
    if (still_needed && s_ap_shutdown_timer != NULL) {
      (void)esp_timer_stop(s_ap_shutdown_timer);
      (void)esp_timer_start_once(s_ap_shutdown_timer,
                                 (uint64_t)WIFI_AP_MODE_RETRY_MS * 1000ULL);
    }
    return;
  }

  if (s_ap_idle_timer != NULL) {
    (void)esp_timer_stop(s_ap_idle_timer);
  }
  if (s_unprov_ap_timer != NULL) {
    (void)esp_timer_stop(s_unprov_ap_timer);
  }
  stop_captive_dns();

  bool need_reconnect = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  s_ap_active = false;
  s_ap_sta_count = 0;
  if (!s_sta_connected && s_has_saved_creds && !s_active_provision_attempt) {
    s_state = WIFI_ONBOARD_STATE_CONNECTING;
    s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
    need_reconnect = true;
  }
  xSemaphoreGive(s_wifi_mutex);

  xSemaphoreGive(s_scan_mutex);

  sync_wifi_pm_and_ps();
  sync_no_ip_timer();
  if (need_reconnect) {
    notify_worker(WIFI_EVT_RECONNECT_STA);
  }
  char host[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  wifi_manager_get_hostname(host, sizeof(host));
  ESP_LOGI(TAG, "Setup SoftAP disabled; running in STA mode (http://%s.local)",
           host);
}

static void handle_expire_saved_ap(void) {
  if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
    bool still_needed = false;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    still_needed =
        s_ap_active && s_has_saved_creds && !s_active_provision_attempt;
    xSemaphoreGive(s_wifi_mutex);
    if (still_needed && s_ap_idle_timer != NULL) {
      ESP_LOGW(TAG,
               "Saved-creds SoftAP expire deferred (scan busy); retrying in %u "
               "ms.",
               (unsigned)WIFI_AP_MODE_RETRY_MS);
      (void)esp_timer_stop(s_ap_idle_timer);
      (void)esp_timer_start_once(s_ap_idle_timer,
                                 (uint64_t)WIFI_AP_MODE_RETRY_MS * 1000ULL);
    }
    return;
  }

  bool close_idle_ap = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  close_idle_ap =
      s_ap_active && s_has_saved_creds && !s_active_provision_attempt;
  xSemaphoreGive(s_wifi_mutex);

  if (!close_idle_ap) {
    xSemaphoreGive(s_scan_mutex);
    return;
  }

  /* Switch driver to STA-only BEFORE clearing s_ap_active so s_ap_active can
   * never desynchronize from the Wi-Fi driver mode. */
  esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
  if (err != ESP_OK) {
    ESP_LOGW(TAG,
             "Failed to expire SoftAP to WIFI_MODE_STA (%s); retrying in %u "
             "ms.",
             esp_err_to_name(err), (unsigned)WIFI_AP_MODE_RETRY_MS);
    bool still_needed = false;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    still_needed =
        s_ap_active && s_has_saved_creds && !s_active_provision_attempt;
    xSemaphoreGive(s_wifi_mutex);
    xSemaphoreGive(s_scan_mutex);
    if (still_needed && s_ap_idle_timer != NULL) {
      (void)esp_timer_stop(s_ap_idle_timer);
      (void)esp_timer_start_once(s_ap_idle_timer,
                                 (uint64_t)WIFI_AP_MODE_RETRY_MS * 1000ULL);
    }
    return;
  }

  stop_captive_dns();

  bool need_reconnect = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  s_ap_active = false;
  s_ap_sta_count = 0;
  if (!s_sta_connected && s_has_saved_creds && !s_active_provision_attempt) {
    s_state = WIFI_ONBOARD_STATE_CONNECTING;
    s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
    need_reconnect = true;
  }
  xSemaphoreGive(s_wifi_mutex);

  xSemaphoreGive(s_scan_mutex);

  ESP_LOGI(TAG, "Setup SoftAP idle for 10 min with saved credentials; "
                "returning to STA mode.");
  sync_wifi_pm_and_ps();
  sync_no_ip_timer();
  if (need_reconnect) {
    notify_worker(WIFI_EVT_RECONNECT_STA);
  }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
  (void)arg;

  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
    bool should_connect = false;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    should_connect =
        !s_eco_suspended && !s_unprov_ap_off &&
        (s_has_saved_creds || s_active_provision_attempt) &&
        !(s_ap_active && s_ap_sta_count > 0U && !s_active_provision_attempt);
    s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
    if (should_connect) {
      s_ignoring_intentional_disc = false;
    }
    xSemaphoreGive(s_wifi_mutex);

    if (should_connect) {
      esp_err_t conn_err = esp_wifi_connect();
      if (conn_err != ESP_OK) {
        schedule_connect_error_retry(conn_err, "STA_START");
      }
    }
    sync_no_ip_timer();
    return;
  }

  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STACONNECTED) {
    bool pause_retries = false;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (s_ap_sta_count < 255U) {
      s_ap_sta_count++;
    }
    pause_retries = !s_active_provision_attempt;
    uint8_t count = s_ap_sta_count;
    xSemaphoreGive(s_wifi_mutex);

    if (pause_retries && s_reconnect_timer != NULL) {
      /* Pause background STA scans/retries so SoftAP never channel-hops
       * while a phone is using the captive portal. */
      (void)esp_timer_stop(s_reconnect_timer);
    }
    ESP_LOGI(TAG, "Setup AP station connected (clients=%u).", (unsigned)count);
    return;
  }

  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STADISCONNECTED) {
    bool arm_idle_retry = false;
    uint8_t count = 0;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (s_ap_sta_count > 0U) {
      s_ap_sta_count--;
    }
    count = s_ap_sta_count;
    arm_idle_retry =
        (s_ap_active && s_ap_sta_count == 0U && s_has_saved_creds &&
         !s_sta_connected && !s_active_provision_attempt);
    xSemaphoreGive(s_wifi_mutex);

    if (arm_idle_retry && s_reconnect_timer != NULL) {
      (void)esp_timer_stop(s_reconnect_timer);
      (void)esp_timer_start_once(s_reconnect_timer,
                                 (uint64_t)WIFI_AP_IDLE_STA_RETRY_MS * 1000ULL);
    }
    ESP_LOGI(TAG, "Setup AP station disconnected (clients=%u).",
             (unsigned)count);
    return;
  }

  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
    const wifi_event_sta_disconnected_t *disc =
        (const wifi_event_sta_disconnected_t *)event_data;
    uint8_t reason = (disc != NULL) ? disc->reason : 0U;

    bool schedule_retry = false;
    bool open_ap_now = false;
    bool restore_saved_sta = false;
    bool arm_ap_idle_timer = false;
    uint32_t delay_ms = 0U;

    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    s_sta_connected = false;
    s_sta_ip[0] = '\0';

    if (s_scan_in_progress || s_eco_suspended || s_unprov_ap_off) {
      if (reason == WIFI_REASON_ASSOC_LEAVE) {
        s_ignoring_intentional_disc = false;
      }
      xSemaphoreGive(s_wifi_mutex);
      sync_no_ip_timer();
      return;
    }

    if (reason == WIFI_REASON_ASSOC_LEAVE && s_ignoring_intentional_disc) {
      /* Intentional disconnect from provisioning, timeout, credential reset,
       * or scan abort; consume the async ASSOC_LEAVE without clobbering
       * s_fail_reason or arming a competing reconnect. */
      s_ignoring_intentional_disc = false;
      xSemaphoreGive(s_wifi_mutex);
      sync_no_ip_timer();
      return;
    }
    s_ignoring_intentional_disc = false;
    s_diag_disconnects++;
    s_diag_last_disc_reason = reason;

    format_disconnect_reason(reason, s_fail_reason, sizeof(s_fail_reason));

    if (s_active_provision_attempt) {
      if (s_provision_retries_left > 0U && reason != WIFI_REASON_NO_AP_FOUND) {
        s_provision_retries_left--;
        schedule_retry = true;
        delay_ms = 500U;
      } else {
        s_active_provision_attempt = false;
        s_provision_sta_applied = false;
        s_pending_nvs_commit = false;
        s_pending_ssid[0] = '\0';
        secure_zero_memory(s_pending_pass, sizeof(s_pending_pass));
        s_state = WIFI_ONBOARD_STATE_FAILED;
        if (s_provision_timer != NULL) {
          (void)esp_timer_stop(s_provision_timer);
        }
        restore_saved_sta = s_has_saved_creds;
        if (!s_ap_active) {
          open_ap_now = true;
        } else if (s_has_saved_creds) {
          arm_ap_idle_timer = true;
          if (s_ap_sta_count == 0U) {
            schedule_retry = true;
            delay_ms = WIFI_AP_IDLE_STA_RETRY_MS;
          }
        }
      }
    } else if (s_has_saved_creds) {
      if (!s_ap_active) {
        /* 24/7 Resilience: Never open an unencrypted SoftAP on routine router
         * reboots or post-blackout boots when saved credentials exist. Retry
         * silently in STA mode with 1..30 s backoff (Light Sleep between tries). */
        s_state = WIFI_ONBOARD_STATE_CONNECTING;
        delay_ms = s_retry_delay_ms;
        s_retry_delay_ms = (s_retry_delay_ms * 2U > WIFI_RECONNECT_MAX_MS)
                               ? WIFI_RECONNECT_MAX_MS
                               : (s_retry_delay_ms * 2U);
        schedule_retry = true;
      } else {
        if (s_state != WIFI_ONBOARD_STATE_FAILED) {
          s_state = WIFI_ONBOARD_STATE_AP_ACTIVE;
        }
        arm_ap_idle_timer = true;
        /* Only retry every 30 s when no mobile client is on SoftAP */
        if (s_ap_sta_count == 0U) {
          schedule_retry = true;
          delay_ms = WIFI_AP_IDLE_STA_RETRY_MS;
        }
      }
    }
    xSemaphoreGive(s_wifi_mutex);

    if (s_ap_shutdown_timer != NULL) {
      (void)esp_timer_stop(s_ap_shutdown_timer);
    }
    if (arm_ap_idle_timer && s_ap_idle_timer != NULL &&
        !esp_timer_is_active(s_ap_idle_timer)) {
      (void)esp_timer_start_once(
          s_ap_idle_timer, (uint64_t)WIFI_AP_SAVED_CREDS_EXPIRE_MS * 1000ULL);
    }
    if (restore_saved_sta) {
      notify_worker(WIFI_EVT_RESTORE_SAVED_STA);
    }
    if (open_ap_now) {
      notify_worker(WIFI_EVT_ENABLE_AP);
    }
    if (schedule_retry && s_reconnect_timer != NULL) {
      ESP_LOGW(TAG, "STA disconnected (reason=%u); retry in %" PRIu32 " ms.",
               (unsigned)reason, delay_ms);
      (void)esp_timer_stop(s_reconnect_timer);
      (void)esp_timer_start_once(s_reconnect_timer,
                                 (uint64_t)delay_ms * 1000ULL);
    } else {
      ESP_LOGW(TAG, "STA disconnected (reason=%u); background retry paused.",
               (unsigned)reason);
    }
    sync_no_ip_timer();
    return;
  }

  if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)event_data;
    wifi_ap_record_t ap_info;
    memset(&ap_info, 0, sizeof(ap_info));
    bool have_ap_info = (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK);
    char ap_ssid[33] = {0};
    if (have_ap_info) {
      memcpy(ap_ssid, ap_info.ssid, 32U);
      ap_ssid[32] = '\0';
    }

    bool ignore_stale = false;
    bool keep_ap_grace = false;
    bool commit_nvs = false;
    char ip_copy[16] = {0};
    size_t ap_len = have_ap_info ? strlen(ap_ssid) : 0U;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    bool pending_ssid_matches = false;
    if (s_pending_nvs_commit && s_pending_ssid[0] != '\0') {
      size_t pend_len = strlen(s_pending_ssid);
      pending_ssid_matches = have_ap_info && (ap_len == pend_len) &&
                             (memcmp(ap_ssid, s_pending_ssid, pend_len) == 0);
    }
    if (s_active_provision_attempt) {
      if (!s_provision_sta_applied ||
          (s_pending_nvs_commit && s_pending_ssid[0] != '\0' &&
           !pending_ssid_matches)) {
        ignore_stale = true;
      }
    }
    if (!ignore_stale) {
      snprintf(s_sta_ip, sizeof(s_sta_ip), IPSTR, IP2STR(&event->ip_info.ip));
      strlcpy(ip_copy, s_sta_ip, sizeof(ip_copy));
      if (s_pending_nvs_commit && s_pending_ssid[0] != '\0' &&
          s_provision_sta_applied && pending_ssid_matches) {
        strlcpy(s_configured_ssid, s_pending_ssid, sizeof(s_configured_ssid));
        strlcpy(s_configured_pass, s_pending_pass, sizeof(s_configured_pass));
        s_has_saved_creds = true;
        s_pending_nvs_commit = false;
        s_pending_ssid[0] = '\0';
        secure_zero_memory(s_pending_pass, sizeof(s_pending_pass));
        s_nvs_commit_needed = true;
        commit_nvs = true;
      }
      s_last_attempt_ssid[0] = '\0';
      s_sta_connected = true;
      s_active_provision_attempt = false;
      s_provision_sta_applied = false;
      s_ignoring_intentional_disc = false;
      s_provision_retries_left = 0;
      s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
      s_fail_reason[0] = '\0';
      s_state = WIFI_ONBOARD_STATE_CONNECTED;
      keep_ap_grace = s_ap_active;
    }
    xSemaphoreGive(s_wifi_mutex);

    if (ignore_stale) {
      ESP_LOGW(TAG,
               "Ignoring stale IP_EVENT_STA_GOT_IP during provisioning "
               "(ap_info=%s).",
               have_ap_info ? ap_ssid : "unavailable");
      return;
    }

    if (s_reconnect_timer != NULL) {
      (void)esp_timer_stop(s_reconnect_timer);
    }
    if (s_ap_idle_timer != NULL) {
      (void)esp_timer_stop(s_ap_idle_timer);
    }
    if (s_unprov_ap_timer != NULL) {
      (void)esp_timer_stop(s_unprov_ap_timer);
    }
    if (s_provision_timer != NULL) {
      (void)esp_timer_stop(s_provision_timer);
    }
    if (s_no_ip_timer != NULL) {
      (void)esp_timer_stop(s_no_ip_timer);
    }

    if (commit_nvs) {
      notify_worker(WIFI_EVT_COMMIT_NVS);
    }

    char host[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
    wifi_manager_get_hostname(host, sizeof(host));
    ESP_LOGI(TAG, "STA connected — IPv4: %s (http://%s.local)", ip_copy, host);
    sync_wifi_pm_and_ps();
    notify_network_ready();

    if (keep_ap_grace && s_ap_shutdown_timer != NULL) {
      ESP_LOGI(TAG,
               "Keeping Setup SoftAP alive for %u ms so portal receives IP...",
               (unsigned)WIFI_AP_GRACE_SHUTDOWN_MS);
      (void)esp_timer_stop(s_ap_shutdown_timer);
      (void)esp_timer_start_once(s_ap_shutdown_timer,
                                 (uint64_t)WIFI_AP_GRACE_SHUTDOWN_MS * 1000ULL);
    }
    return;
  }

  if (event_base == IP_EVENT && event_id == IP_EVENT_STA_LOST_IP) {
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    s_sta_connected = false;
    s_sta_ip[0] = '\0';
    if (!s_ap_active) {
      s_state = WIFI_ONBOARD_STATE_CONNECTING;
    }
    xSemaphoreGive(s_wifi_mutex);
    sync_no_ip_timer();
    ESP_LOGW(TAG, "Lost STA IPv4 address.");
  }
}

/* ========================================================================== *
 * 4. Worker Task (Async Mode Transitions + GPIO 0 5s Hold Recovery)          *
 * ========================================================================== */

static void boot_btn_isr_handler(void *arg) {
  (void)arg;
  gpio_intr_disable(WIFI_RESET_BUTTON_GPIO);
  BaseType_t hp_woken = pdFALSE;
  if (s_worker_task_hdl != NULL) {
    xTaskNotifyFromISR(s_worker_task_hdl, WIFI_EVT_BOOT_BTN, eSetBits,
                       &hp_woken);
  }
  if (hp_woken == pdTRUE) {
    portYIELD_FROM_ISR();
  }
}

static void arm_boot_btn_wakeup(void) {
  (void)gpio_set_intr_type(WIFI_RESET_BUTTON_GPIO, GPIO_INTR_LOW_LEVEL);
  (void)gpio_wakeup_enable(WIFI_RESET_BUTTON_GPIO, GPIO_INTR_LOW_LEVEL);
  (void)gpio_intr_enable(WIFI_RESET_BUTTON_GPIO);
}

static void disarm_boot_btn_wakeup(void) {
  (void)gpio_intr_disable(WIFI_RESET_BUTTON_GPIO);
  (void)gpio_wakeup_disable(WIFI_RESET_BUTTON_GPIO);
}

static esp_err_t start_mdns_service(void);
static void stop_mdns_service(void);
static void apply_mdns_hostname_update(void);

static void execute_credential_reset_hw(void) {
  if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
    ESP_LOGW(TAG, "Credential reset deferred (scan busy); retrying in %u ms.",
             (unsigned)WIFI_AP_MODE_RETRY_MS);
    if (s_reset_defer_timer != NULL) {
      (void)esp_timer_stop(s_reset_defer_timer);
      (void)esp_timer_start_once(s_reset_defer_timer,
                                 (uint64_t)WIFI_AP_MODE_RETRY_MS * 1000ULL);
    } else {
      notify_worker(WIFI_EVT_DO_RESET);
    }
    return;
  }

  if (s_reconnect_timer != NULL) {
    (void)esp_timer_stop(s_reconnect_timer);
  }
  if (s_ap_idle_timer != NULL) {
    (void)esp_timer_stop(s_ap_idle_timer);
  }
  if (s_unprov_ap_timer != NULL) {
    (void)esp_timer_stop(s_unprov_ap_timer);
  }
  if (s_ap_shutdown_timer != NULL) {
    (void)esp_timer_stop(s_ap_shutdown_timer);
  }
  if (s_provision_timer != NULL) {
    (void)esp_timer_stop(s_provision_timer);
  }
  if (s_no_ip_timer != NULL) {
    (void)esp_timer_stop(s_no_ip_timer);
  }
  if (s_eco_wake_retry_timer != NULL) {
    (void)esp_timer_stop(s_eco_wake_retry_timer);
  }

  bool was_eco = false;
  bool was_unprov_off = false;
  bool was_radio_stopped = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  was_eco = s_eco_suspended;
  was_unprov_off = s_unprov_ap_off;
  was_radio_stopped = was_eco || was_unprov_off;
  s_eco_desired = false;
  s_eco_suspended = false;
  s_unprov_ap_off = false;
  s_eco_wake_retry_ms = WIFI_RECONNECT_INITIAL_MS;
  s_ignoring_intentional_disc = true;
  xSemaphoreGive(s_wifi_mutex);

  if (was_radio_stopped) {
    esp_err_t start_err = esp_wifi_start();
    if (start_err != ESP_OK) {
      ESP_LOGE(TAG,
               "Credential reset: esp_wifi_start() failed (%s); retrying in "
               "%u ms.",
               esp_err_to_name(start_err), (unsigned)WIFI_AP_MODE_RETRY_MS);
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      s_eco_suspended = was_eco;
      s_unprov_ap_off = was_unprov_off;
      s_sta_connected = false;
      s_sta_ip[0] = '\0';
      s_state = WIFI_ONBOARD_STATE_IDLE;
      s_diag_connect_errors++;
      xSemaphoreGive(s_wifi_mutex);
      xSemaphoreGive(s_scan_mutex);
      sync_wifi_pm_and_ps();
      if (s_reset_defer_timer != NULL) {
        (void)esp_timer_stop(s_reset_defer_timer);
        (void)esp_timer_start_once(s_reset_defer_timer,
                                   (uint64_t)WIFI_AP_MODE_RETRY_MS * 1000ULL);
      }
      return;
    }
    (void)start_mdns_service();
  }

  (void)esp_wifi_disconnect();
  wifi_config_t empty_sta = {0};
  (void)esp_wifi_set_config(WIFI_IF_STA, &empty_sta);

  enable_setup_ap_locked();

  bool ap_now = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  s_sta_connected = false;
  s_sta_ip[0] = '\0';
  ap_now = s_ap_active;
  s_state = ap_now ? WIFI_ONBOARD_STATE_AP_ACTIVE : WIFI_ONBOARD_STATE_IDLE;
  xSemaphoreGive(s_wifi_mutex);

  xSemaphoreGive(s_scan_mutex);

  if (ap_now) {
    notify_network_ready();
  }
}

static void handle_eco_power_transition(void) {
  bool do_enter = false;
  bool do_exit = false;
  char ssid_copy[33] = {0};
  char pass_copy[64] = {0};

  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  if (s_eco_desired && !s_eco_suspended && s_has_saved_creds && !s_ap_active &&
      !s_active_provision_attempt && !s_scan_in_progress &&
      !s_boot_btn_pressed) {
    do_enter = true;
  } else if (!s_eco_desired && s_eco_suspended) {
    do_exit = true;
  }
  xSemaphoreGive(s_wifi_mutex);

  if (do_enter) {
    if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
      /* Re-verify all Eco Sleep eligibility flags after waiting on s_scan_mutex
       * so late activity, SoftAP activation, provisioning, or BOOT press aborts
       * cleanly without suspending Wi-Fi. */
      bool still_eligible = false;
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      still_eligible = s_eco_desired && !s_eco_suspended &&
                       s_has_saved_creds && !s_ap_active &&
                       !s_active_provision_attempt && !s_scan_in_progress &&
                       !s_boot_btn_pressed;
      if (still_eligible) {
        s_eco_suspended = true;
        s_client_recently_active = false;
        s_sta_connected = false;
        s_sta_ip[0] = '\0';
        s_state = WIFI_ONBOARD_STATE_IDLE;
      }
      xSemaphoreGive(s_wifi_mutex);

      if (still_eligible) {
        if (s_reconnect_timer != NULL) {
          (void)esp_timer_stop(s_reconnect_timer);
        }
        if (s_ap_idle_timer != NULL) {
          (void)esp_timer_stop(s_ap_idle_timer);
        }
        if (s_ap_shutdown_timer != NULL) {
          (void)esp_timer_stop(s_ap_shutdown_timer);
        }
        if (s_client_ps_timer != NULL) {
          (void)esp_timer_stop(s_client_ps_timer);
        }
        if (s_no_ip_timer != NULL) {
          (void)esp_timer_stop(s_no_ip_timer);
        }
        if (s_eco_wake_retry_timer != NULL) {
          (void)esp_timer_stop(s_eco_wake_retry_timer);
        }

        /* Stop mDNS periodic timer before stopping Wi-Fi so Eco Sleep achieves
         * true 0 Hz background timer wakeups. */
        stop_mdns_service();
        (void)esp_wifi_disconnect();
        esp_err_t stop_err = esp_wifi_stop();
        if (stop_err != ESP_OK) {
          uint32_t retry_ms = WIFI_RECONNECT_INITIAL_MS;
          bool arm_retry = false;
          bool need_reconnect = false;
          xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
          s_eco_suspended = false;
          s_diag_connect_errors++;
          if (s_eco_desired && s_has_saved_creds && !s_ap_active &&
              !s_active_provision_attempt) {
            retry_ms = s_eco_wake_retry_ms;
            s_eco_wake_retry_ms =
                (s_eco_wake_retry_ms * 2U > WIFI_RECONNECT_MAX_MS)
                    ? WIFI_RECONNECT_MAX_MS
                    : (s_eco_wake_retry_ms * 2U);
            arm_retry = true;
          } else if (s_has_saved_creds && !s_ap_active &&
                     !s_active_provision_attempt) {
            s_state = WIFI_ONBOARD_STATE_CONNECTING;
            s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
            need_reconnect = true;
          }
          xSemaphoreGive(s_wifi_mutex);

          (void)start_mdns_service();
          sync_no_ip_timer();
          ESP_LOGW(TAG, "esp_wifi_stop() for Eco Sleep failed (%s); %s",
                   esp_err_to_name(stop_err),
                   arm_retry ? "rolled back and retrying with backoff"
                             : "rolled back");
          if (arm_retry && s_eco_wake_retry_timer != NULL) {
            (void)esp_timer_stop(s_eco_wake_retry_timer);
            (void)esp_timer_start_once(s_eco_wake_retry_timer,
                                       (uint64_t)retry_ms * 1000ULL);
          } else if (need_reconnect) {
            notify_worker(WIFI_EVT_RECONNECT_STA);
          }
        } else {
          xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
          s_eco_wake_retry_ms = WIFI_RECONNECT_INITIAL_MS;
          xSemaphoreGive(s_wifi_mutex);
          ESP_LOGI(TAG, "Wi-Fi & mDNS suspended for Eco Trigger Sleep.");
        }
      }
      xSemaphoreGive(s_scan_mutex);
    } else {
      vTaskDelay(pdMS_TO_TICKS(250));
      notify_worker(WIFI_EVT_SYNC_POWER);
    }
    sync_wifi_pm_and_ps();
    secure_zero_memory(pass_copy, sizeof(pass_copy));
    return;
  }

  if (do_exit) {
    if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(5000)) == pdTRUE) {
      bool still_exit = false;
      bool has_creds = false;
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      still_exit = (!s_eco_desired && s_eco_suspended);
      if (still_exit) {
        s_eco_suspended = false;
        s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
        s_state = s_has_saved_creds ? WIFI_ONBOARD_STATE_CONNECTING
                                    : WIFI_ONBOARD_STATE_AP_ACTIVE;
        has_creds = s_has_saved_creds;
        if (has_creds) {
          strlcpy(ssid_copy, s_configured_ssid, sizeof(ssid_copy));
          strlcpy(pass_copy, s_configured_pass, sizeof(pass_copy));
        }
      }
      xSemaphoreGive(s_wifi_mutex);

      if (still_exit) {
        esp_err_t start_err = ESP_OK;
        if (has_creds) {
          (void)esp_wifi_set_mode(WIFI_MODE_STA);
          (void)apply_sta_config(ssid_copy, pass_copy);
          start_err = esp_wifi_start();
          if (start_err == ESP_OK) {
            ESP_LOGI(TAG, "Resumed Wi-Fi STA from Eco Trigger Sleep.");
            (void)start_mdns_service();
          }
        } else {
          start_err = esp_wifi_start();
          if (start_err == ESP_OK) {
            (void)start_mdns_service();
            enable_setup_ap_locked();
          }
        }

        if (start_err != ESP_OK) {
          uint32_t retry_ms = WIFI_RECONNECT_INITIAL_MS;
          bool arm_retry = false;
          xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
          s_diag_connect_errors++;
          s_eco_suspended = true;
          s_state = WIFI_ONBOARD_STATE_IDLE;
          if (!s_eco_desired) {
            retry_ms = s_eco_wake_retry_ms;
            s_eco_wake_retry_ms =
                (s_eco_wake_retry_ms * 2U > WIFI_RECONNECT_MAX_MS)
                    ? WIFI_RECONNECT_MAX_MS
                    : (s_eco_wake_retry_ms * 2U);
            arm_retry = true;
          }
          xSemaphoreGive(s_wifi_mutex);

          ESP_LOGW(TAG,
                   "esp_wifi_start() on Eco wake failed (%s); %s",
                   esp_err_to_name(start_err),
                   arm_retry ? "retrying with backoff" : "Eco re-entered");
          if (arm_retry && s_eco_wake_retry_timer != NULL) {
            (void)esp_timer_stop(s_eco_wake_retry_timer);
            (void)esp_timer_start_once(s_eco_wake_retry_timer,
                                       (uint64_t)retry_ms * 1000ULL);
          }
        } else {
          xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
          s_eco_wake_retry_ms = WIFI_RECONNECT_INITIAL_MS;
          xSemaphoreGive(s_wifi_mutex);
          if (s_eco_wake_retry_timer != NULL) {
            (void)esp_timer_stop(s_eco_wake_retry_timer);
          }
          sync_no_ip_timer();
        }
      }
      xSemaphoreGive(s_scan_mutex);
    }
    secure_zero_memory(pass_copy, sizeof(pass_copy));
    sync_wifi_pm_and_ps();
    return;
  }

  secure_zero_memory(pass_copy, sizeof(pass_copy));
  sync_wifi_pm_and_ps();
}

static void handle_unprov_ap_expire(void) {
  if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
    restart_unprov_ap_timer();
    return;
  }

  bool do_close = false;
  bool do_restart = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  if (s_ap_active && !s_has_saved_creds && !s_unprov_ap_off) {
    if (s_ap_sta_count > 0U || s_active_provision_attempt ||
        s_boot_btn_pressed) {
      do_restart = true;
    } else {
      s_ap_active = false;
      s_ap_sta_count = 0;
      s_unprov_ap_off = true;
      s_state = WIFI_ONBOARD_STATE_IDLE;
      do_close = true;
    }
  }
  xSemaphoreGive(s_wifi_mutex);

  if (do_close) {
    if (s_unprov_ap_timer != NULL) {
      (void)esp_timer_stop(s_unprov_ap_timer);
    }
    if (s_ap_idle_timer != NULL) {
      (void)esp_timer_stop(s_ap_idle_timer);
    }
    if (s_ap_shutdown_timer != NULL) {
      (void)esp_timer_stop(s_ap_shutdown_timer);
    }
    if (s_reconnect_timer != NULL) {
      (void)esp_timer_stop(s_reconnect_timer);
    }
    if (s_client_ps_timer != NULL) {
      (void)esp_timer_stop(s_client_ps_timer);
    }
    stop_captive_dns();
    stop_mdns_service();
    esp_err_t stop_err = esp_wifi_stop();
    if (stop_err != ESP_OK) {
      ESP_LOGW(TAG, "esp_wifi_stop() for unprovisioned AP idle returned %s",
               esp_err_to_name(stop_err));
    } else {
      ESP_LOGI(TAG, "Setup SoftAP idle for 10 min with no saved credentials; "
                    "radio stopped (tap BOOT to reopen).");
    }
    sync_wifi_pm_and_ps();
  } else if (do_restart) {
    restart_unprov_ap_timer();
  }

  xSemaphoreGive(s_scan_mutex);
}

static void handle_unprov_ap_reopen(void) {
  if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
    return;
  }

  bool do_reopen = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  do_reopen = (s_unprov_ap_off && !s_has_saved_creds);
  xSemaphoreGive(s_wifi_mutex);

  if (do_reopen) {
    esp_err_t start_err = esp_wifi_start();
    if (start_err != ESP_OK) {
      ESP_LOGW(TAG, "esp_wifi_start() on unprovisioned AP reopen returned %s",
               esp_err_to_name(start_err));
    } else {
      (void)start_mdns_service();
      enable_setup_ap_locked();
      bool ap_active = false;
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      ap_active = s_ap_active;
      if (ap_active) {
        s_unprov_ap_off = false;
      }
      xSemaphoreGive(s_wifi_mutex);
      if (ap_active) {
        sync_wifi_pm_and_ps();
        restart_unprov_ap_timer();
      } else {
        if (s_unprov_ap_timer != NULL) {
          (void)esp_timer_stop(s_unprov_ap_timer);
        }
        stop_mdns_service();
        (void)esp_wifi_stop();
        sync_wifi_pm_and_ps();
        ESP_LOGW(TAG, "Unprovisioned Setup AP reopen failed; keeping radio off "
                      "for next BOOT press.");
      }
    }
  }

  xSemaphoreGive(s_scan_mutex);
}

static void handle_no_ip_restart(void) {
  if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
    sync_no_ip_timer();
    return;
  }

  bool do_restart = false;
  char ssid_copy[33] = {0};
  char pass_copy[64] = {0};

  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  if (s_has_saved_creds && !s_sta_connected && !s_eco_suspended &&
      !s_ap_active && !s_active_provision_attempt && !s_unprov_ap_off) {
    do_restart = true;
    s_ignoring_intentional_disc = true;
    s_diag_restarts++;
    s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
    s_state = WIFI_ONBOARD_STATE_CONNECTING;
    strlcpy(ssid_copy, s_configured_ssid, sizeof(ssid_copy));
    strlcpy(pass_copy, s_configured_pass, sizeof(pass_copy));
  }
  xSemaphoreGive(s_wifi_mutex);

  if (do_restart) {
    if (s_reconnect_timer != NULL) {
      (void)esp_timer_stop(s_reconnect_timer);
    }
    ESP_LOGW(TAG, "No STA IP for 10 min; performing full Wi-Fi STA restart.");
    (void)esp_wifi_disconnect();
    (void)esp_wifi_stop();
    (void)esp_wifi_set_mode(WIFI_MODE_STA);
    (void)apply_sta_config(ssid_copy, pass_copy);
    esp_err_t start_err = esp_wifi_start();
    if (start_err != ESP_OK) {
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      s_diag_connect_errors++;
      xSemaphoreGive(s_wifi_mutex);
      ESP_LOGW(TAG, "No-IP restart: esp_wifi_start() failed (%s).",
               esp_err_to_name(start_err));
    }
    sync_wifi_pm_and_ps();
  }

  secure_zero_memory(pass_copy, sizeof(pass_copy));
  xSemaphoreGive(s_scan_mutex);
  sync_no_ip_timer();
}

static void wifi_worker_task(void *arg) {
  (void)arg;

  gpio_config_t boot_btn_cfg = {
      .pin_bit_mask = (1ULL << WIFI_RESET_BUTTON_GPIO),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  (void)gpio_config(&boot_btn_cfg);
  /* Retain internal pull-up across Light Sleep on boards without external R11 */
  (void)gpio_sleep_sel_dis(WIFI_RESET_BUTTON_GPIO);
  (void)gpio_isr_handler_add(WIFI_RESET_BUTTON_GPIO, boot_btn_isr_handler,
                             NULL);
  arm_boot_btn_wakeup();

  boot_btn_sm_t boot_sm = {0};

  while (1) {
    bool pin_low = (gpio_get_level(WIFI_RESET_BUTTON_GPIO) == 0);
    TickType_t wait_ticks;
    if (pin_low && boot_sm.tracking) {
      wait_ticks = boot_sm.debounced
                       ? pdMS_TO_TICKS(WIFI_WORKER_POLL_MS)
                       : pdMS_TO_TICKS(WIFI_BTN_DEBOUNCE_POLL_MS);
    } else if (pin_low != boot_sm.tracking) {
      /* Edge occurred while worker was busy (press-down or release): service
       * immediately without waiting. */
      wait_ticks = 0;
    } else {
      wait_ticks = portMAX_DELAY;
    }
    uint32_t bits = 0U;
    (void)xTaskNotifyWait(0U, UINT32_MAX, &bits, wait_ticks);
    atomic_fetch_add_explicit(&s_wifi_liveness_count, 1U, memory_order_relaxed);

    /* Event-driven GPIO 0 (BOOT button, active-low, >= 50 ms debounce):
     * - Debounced press-down (>= 50 ms): wakes Wi-Fi from Eco Trigger Sleep
     *   for 60 s or reopens/refreshes the unprovisioned Setup SoftAP
     * - Short-press release ([50 ms, 5 s), !reset_latched): emits
     *   WIFI_BOOT_BTN_EVENT_PRESS (clears 3-crash relay lockout safely)
     * - 5-second hold (measured via esp_timer_get_time): resets Wi-Fi creds */
    bool boot_low = (gpio_get_level(WIFI_RESET_BUTTON_GPIO) == 0);
    bool boot_evt = ((bits & WIFI_EVT_BOOT_BTN) != 0U);
    if (boot_low) {
      disarm_boot_btn_wakeup();
      int64_t now_us = esp_timer_get_time();
      boot_btn_actions_t act = boot_btn_sm_step(&boot_sm, true, now_us);

      bool prev_pressed = false;
      bool need_reopen_unprov = false;
      bool need_refresh_unprov = false;
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      prev_pressed = s_boot_btn_pressed;
      s_boot_btn_pressed = true;
      if (act.debounced_press_down) {
        need_reopen_unprov = (s_unprov_ap_off && !s_has_saved_creds);
        need_refresh_unprov = (s_ap_active && !s_has_saved_creds);
      }
      xSemaphoreGive(s_wifi_mutex);
      if (!prev_pressed) {
        sync_wifi_pm_and_ps();
      }

      if (act.debounced_press_down) {
        if (s_activity_cb != NULL) {
          s_activity_cb(s_activity_ctx);
        }
        if (need_reopen_unprov) {
          bits |= WIFI_EVT_REOPEN_UNPROV_AP;
        } else if (need_refresh_unprov) {
          restart_unprov_ap_timer();
        }
      }

      if (act.hold_5s_triggered) {
        ESP_LOGW(TAG, "BOOT button (GPIO 0) held for 5 s — resetting Wi-Fi "
                      "credentials!");
        if (s_boot_btn_cb != NULL) {
          s_boot_btn_cb(WIFI_BOOT_BTN_EVENT_HOLD_5S, s_boot_btn_ctx);
        }
        (void)wifi_manager_reset_credentials();
      }
    } else {
      int64_t now_us = esp_timer_get_time();
      boot_btn_actions_t act = boot_btn_sm_step(&boot_sm, false, now_us);
      if (act.tracking_ended) {
        bool retry_eco = false;
        xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
        s_boot_btn_pressed = false;
        retry_eco = (s_eco_desired && !s_eco_suspended);
        xSemaphoreGive(s_wifi_mutex);
        sync_wifi_pm_and_ps();
        if (retry_eco) {
          notify_worker(WIFI_EVT_SYNC_POWER);
        }
      }
      if (act.short_press_release && s_boot_btn_cb != NULL) {
        s_boot_btn_cb(WIFI_BOOT_BTN_EVENT_PRESS, s_boot_btn_ctx);
      }
      if (act.tracking_ended || boot_evt) {
        arm_boot_btn_wakeup();
        if (gpio_get_level(WIFI_RESET_BUTTON_GPIO) == 0) {
          notify_worker(WIFI_EVT_BOOT_BTN);
        }
      }
    }

    if ((bits & WIFI_EVT_SYNC_POWER) != 0U) {
      handle_eco_power_transition();
    }

    if ((bits & WIFI_EVT_DO_RESET) != 0U) {
      execute_credential_reset_hw();
    }

    if ((bits & WIFI_EVT_COMMIT_NVS) != 0U) {
      xSemaphoreTake(s_nvs_mutex, portMAX_DELAY);
      char commit_ssid[33] = {0};
      char commit_pass[64] = {0};
      bool do_save = false;
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      if (s_nvs_commit_needed && s_has_saved_creds &&
          s_configured_ssid[0] != '\0') {
        strlcpy(commit_ssid, s_configured_ssid, sizeof(commit_ssid));
        strlcpy(commit_pass, s_configured_pass, sizeof(commit_pass));
        s_nvs_commit_needed = false;
        do_save = true;
      } else {
        s_nvs_commit_needed = false;
      }
      xSemaphoreGive(s_wifi_mutex);

      if (do_save) {
        esp_err_t save_err = save_credentials_to_nvs(commit_ssid, commit_pass);
        secure_zero_memory(commit_pass, sizeof(commit_pass));
        if (save_err == ESP_OK) {
          ESP_LOGI(TAG, "Verified Wi-Fi SSID \"%s\" persisted to NVS.",
                   commit_ssid);
        } else {
          ESP_LOGE(TAG, "Failed to persist verified Wi-Fi credentials: %s",
                   esp_err_to_name(save_err));
        }
      }
      xSemaphoreGive(s_nvs_mutex);
    }

    if ((bits & WIFI_EVT_RESTORE_SAVED_STA) != 0U) {
      char saved_ssid[33] = {0};
      char saved_pass[64] = {0};
      bool should_restore = false;
      bool rearm_ap_idle = false;
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      if (s_has_saved_creds && !s_active_provision_attempt &&
          !s_sta_connected && s_configured_ssid[0] != '\0') {
        strlcpy(saved_ssid, s_configured_ssid, sizeof(saved_ssid));
        strlcpy(saved_pass, s_configured_pass, sizeof(saved_pass));
        should_restore = true;
        rearm_ap_idle = s_ap_active;
      }
      xSemaphoreGive(s_wifi_mutex);

      if (should_restore &&
          xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
        (void)apply_sta_config(saved_ssid, saved_pass);
        xSemaphoreGive(s_scan_mutex);
        if (rearm_ap_idle && s_ap_idle_timer != NULL) {
          (void)esp_timer_stop(s_ap_idle_timer);
          (void)esp_timer_start_once(
              s_ap_idle_timer,
              (uint64_t)WIFI_AP_SAVED_CREDS_EXPIRE_MS * 1000ULL);
        }
      }
      secure_zero_memory(saved_pass, sizeof(saved_pass));
    }

    if ((bits & WIFI_EVT_PROVISION_START) != 0U) {
      char ssid_copy[33] = {0};
      char pass_copy[64] = {0};
      bool do_provision = false;
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      if (s_active_provision_attempt &&
          ((s_pending_nvs_commit && s_pending_ssid[0] != '\0') ||
           s_configured_ssid[0] != '\0')) {
        do_provision = true;
      }
      xSemaphoreGive(s_wifi_mutex);

      if (do_provision) {
        if (s_reconnect_timer != NULL) {
          (void)esp_timer_stop(s_reconnect_timer);
        }
        if (s_ap_idle_timer != NULL) {
          (void)esp_timer_stop(s_ap_idle_timer);
        }
        if (s_ap_shutdown_timer != NULL) {
          (void)esp_timer_stop(s_ap_shutdown_timer);
        }
        if (s_no_ip_timer != NULL) {
          (void)esp_timer_stop(s_no_ip_timer);
        }
        if (s_provision_timer != NULL) {
          (void)esp_timer_stop(s_provision_timer);
          (void)esp_timer_start_once(
              s_provision_timer, (uint64_t)WIFI_PROVISION_TIMEOUT_MS * 1000ULL);
        }

        /* Avoid interrupting an in-flight scan */
        if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(5000)) == pdTRUE) {
          bool was_eco = false;
          bool still_provisioning = false;
          xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
          if (s_active_provision_attempt) {
            if (s_pending_nvs_commit && s_pending_ssid[0] != '\0') {
              strlcpy(ssid_copy, s_pending_ssid, sizeof(ssid_copy));
              strlcpy(pass_copy, s_pending_pass, sizeof(pass_copy));
              still_provisioning = true;
            } else if (s_configured_ssid[0] != '\0') {
              strlcpy(ssid_copy, s_configured_ssid, sizeof(ssid_copy));
              strlcpy(pass_copy, s_configured_pass, sizeof(pass_copy));
              still_provisioning = true;
            }
          }
          if (still_provisioning) {
            was_eco = s_eco_suspended;
            s_eco_desired = false;
            s_eco_suspended = false;
            s_provision_sta_applied = false;
            s_ignoring_intentional_disc = true;
          }
          xSemaphoreGive(s_wifi_mutex);

          if (still_provisioning) {
            esp_err_t start_err = ESP_OK;
            if (was_eco) {
              start_err = esp_wifi_start();
              if (start_err == ESP_OK) {
                (void)start_mdns_service();
              } else {
                ESP_LOGW(TAG, "PROVISION_START: esp_wifi_start() failed (%s).",
                         esp_err_to_name(start_err));
              }
            }
            esp_err_t disc_err =
                (start_err == ESP_OK) ? esp_wifi_disconnect() : start_err;
            esp_err_t cfg_err = (disc_err == ESP_OK)
                                    ? apply_sta_config(ssid_copy, pass_copy)
                                    : disc_err;
            secure_zero_memory(pass_copy, sizeof(pass_copy));
            if (cfg_err == ESP_OK) {
              bool should_connect = false;
              xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
              if (s_active_provision_attempt &&
                  (!s_pending_nvs_commit ||
                   strcmp(s_pending_ssid, ssid_copy) == 0)) {
                s_provision_sta_applied = true;
                should_connect = true;
              }
              xSemaphoreGive(s_wifi_mutex);
              if (should_connect) {
                esp_err_t conn_err = esp_wifi_connect();
                if (conn_err != ESP_OK) {
                  schedule_connect_error_retry(conn_err, "PROVISION_START");
                }
              }
            } else {
              bool restore_saved = false;
              if (s_provision_timer != NULL) {
                (void)esp_timer_stop(s_provision_timer);
              }
              xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
              if (was_eco && start_err != ESP_OK) {
                s_eco_suspended = true;
              }
              s_active_provision_attempt = false;
              s_provision_sta_applied = false;
              s_pending_nvs_commit = false;
              s_pending_ssid[0] = '\0';
              secure_zero_memory(s_pending_pass, sizeof(s_pending_pass));
              s_state = WIFI_ONBOARD_STATE_FAILED;
              restore_saved = s_has_saved_creds && !s_eco_suspended;
              strlcpy(s_fail_reason,
                      (disc_err != ESP_OK) ? "Wi-Fi station restart failed"
                                           : "Invalid Wi-Fi station parameters",
                      sizeof(s_fail_reason));
              xSemaphoreGive(s_wifi_mutex);
              if (restore_saved) {
                notify_worker(WIFI_EVT_RESTORE_SAVED_STA);
              }
            }
          } else {
            secure_zero_memory(pass_copy, sizeof(pass_copy));
          }
          xSemaphoreGive(s_scan_mutex);
        } else {
          secure_zero_memory(pass_copy, sizeof(pass_copy));
        }
      } else {
        secure_zero_memory(pass_copy, sizeof(pass_copy));
      }
    }

    if ((bits & WIFI_EVT_PROVISION_TIMEOUT) != 0U) {
      bool timed_out = false;
      bool need_ap = false;
      bool restore_saved = false;
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      if (s_active_provision_attempt && !s_sta_connected) {
        s_active_provision_attempt = false;
        s_provision_sta_applied = false;
        s_provision_retries_left = 0;
        s_pending_nvs_commit = false;
        s_pending_ssid[0] = '\0';
        secure_zero_memory(s_pending_pass, sizeof(s_pending_pass));
        s_state = WIFI_ONBOARD_STATE_FAILED;
        s_ignoring_intentional_disc = true;
        if (s_fail_reason[0] == '\0') {
          strlcpy(s_fail_reason, "Timed out waiting for Wi-Fi / DHCP",
                  sizeof(s_fail_reason));
        }
        need_ap = !s_ap_active;
        restore_saved = s_has_saved_creds;
        timed_out = true;
      }
      xSemaphoreGive(s_wifi_mutex);

      if (timed_out) {
        ESP_LOGW(TAG, "Provisioning attempt timed out.");
        if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(5000)) == pdTRUE) {
          (void)esp_wifi_disconnect();
          bool still_need_ap = false;
          xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
          still_need_ap = need_ap && !s_ap_active && !s_sta_connected;
          xSemaphoreGive(s_wifi_mutex);
          if (still_need_ap) {
            enable_setup_ap_locked();
          }
          xSemaphoreGive(s_scan_mutex);
        } else if (need_ap) {
          notify_worker(WIFI_EVT_ENABLE_AP);
        }
        if (restore_saved) {
          notify_worker(WIFI_EVT_RESTORE_SAVED_STA);
        }
      }
    }

    if ((bits & WIFI_EVT_ENABLE_AP) != 0U) {
      if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
        bool should_enable = false;
        xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
        should_enable = !s_sta_connected && !s_ap_active;
        if (should_enable && s_fail_reason[0] == '\0' && s_has_saved_creds) {
          strlcpy(s_fail_reason, "Saved Wi-Fi network unreachable",
                  sizeof(s_fail_reason));
        }
        xSemaphoreGive(s_wifi_mutex);

        if (should_enable) {
          ESP_LOGW(TAG, "Provisioning failed; opening Setup SoftAP.");
          enable_setup_ap_locked();
        }
        xSemaphoreGive(s_scan_mutex);
      } else {
        vTaskDelay(pdMS_TO_TICKS(200));
        notify_worker(WIFI_EVT_ENABLE_AP);
      }
    }

    if ((bits & WIFI_EVT_EXPIRE_SAVED_AP) != 0U) {
      handle_expire_saved_ap();
    }

    if ((bits & WIFI_EVT_EXPIRE_UNPROV_AP) != 0U) {
      handle_unprov_ap_expire();
    }

    if ((bits & WIFI_EVT_REOPEN_UNPROV_AP) != 0U) {
      handle_unprov_ap_reopen();
    }

    if ((bits & WIFI_EVT_NO_IP_RESTART) != 0U) {
      handle_no_ip_restart();
    }

    if ((bits & WIFI_EVT_UPDATE_HOSTNAME) != 0U) {
      apply_mdns_hostname_update();
    }

    if ((bits & WIFI_EVT_DISABLE_AP) != 0U) {
      disable_setup_ap_if_connected();
    }

    if ((bits & WIFI_EVT_RECONNECT_STA) != 0U) {
      bool can_connect = false;
      bool eco_suspended = false;
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
      can_connect =
          !s_sta_connected && !s_scan_in_progress && !s_unprov_ap_off &&
          (s_active_provision_attempt ||
           (s_has_saved_creds && (!s_ap_active || s_ap_sta_count == 0U)));
      eco_suspended = s_eco_suspended;
      xSemaphoreGive(s_wifi_mutex);

      if (can_connect) {
        if (xSemaphoreTake(s_scan_mutex, 0) == pdTRUE) {
          bool radio_stopped = false;
          xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
          radio_stopped = s_eco_suspended || s_unprov_ap_off;
          if (!radio_stopped) {
            s_ignoring_intentional_disc = false;
          }
          xSemaphoreGive(s_wifi_mutex);
          if (!radio_stopped) {
            esp_err_t err = esp_wifi_connect();
            if (err != ESP_OK) {
              schedule_connect_error_retry(err, "RECONNECT_STA");
            }
          }
          xSemaphoreGive(s_scan_mutex);
        } else if (!eco_suspended && s_reconnect_timer != NULL) {
          (void)esp_timer_stop(s_reconnect_timer);
          (void)esp_timer_start_once(
              s_reconnect_timer, (uint64_t)WIFI_RECONNECT_INITIAL_MS * 1000ULL);
        }
      }
    }
  }
}

/* ========================================================================== *
 * 5. mDNS & Public API                                                       *
 * ========================================================================== */

static esp_err_t start_mdns_service(void) {
  if (s_mdns_running) {
    return ESP_OK;
  }
  esp_err_t err = mdns_init();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "mDNS init failed: %s", esp_err_to_name(err));
    return err;
  }

  char host[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  wifi_manager_get_hostname(host, sizeof(host));
  err = mdns_hostname_set(host);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "mDNS hostname set failed: %s", esp_err_to_name(err));
    mdns_free();
    return err;
  }

  err = mdns_instance_name_set(WIFI_MDNS_INSTANCE_NAME);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "mDNS instance set failed: %s", esp_err_to_name(err));
    mdns_free();
    return err;
  }

  err = mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "mDNS _http._tcp service registration failed: %s",
             esp_err_to_name(err));
  }

  s_mdns_running = true;
  ESP_LOGI(TAG, "mDNS responder configured: http://%s.local", host);
  return ESP_OK;
}

static void stop_mdns_service(void) {
  if (!s_mdns_running) {
    return;
  }
  mdns_free();
  s_mdns_running = false;
}

static void apply_mdns_hostname_update(void) {
  if (!s_mdns_running) {
    return;
  }
  char host[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  wifi_manager_get_hostname(host, sizeof(host));
  esp_err_t err = mdns_hostname_set(host);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "mDNS hostname update to '%s' failed: %s", host,
             esp_err_to_name(err));
  } else {
    ESP_LOGI(TAG, "mDNS hostname updated: http://%s.local", host);
  }
}

static void apply_sta_netif_hostname(const char *host) {
  if (s_sta_netif == NULL || host == NULL || host[0] == '\0') {
    return;
  }
  esp_err_t err = esp_netif_set_hostname(s_sta_netif, host);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "esp_netif_set_hostname('%s') failed: %s", host,
             esp_err_to_name(err));
  }
}

static void configure_ap_netif_ip(void) {
  if (s_ap_netif == NULL) {
    return;
  }
  esp_netif_ip_info_t ip_info = {0};
  ip_info.ip.addr = inet_addr(WIFI_SETUP_AP_IP_STR);
  ip_info.gw.addr = inet_addr(WIFI_SETUP_AP_IP_STR);
  IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);

  (void)esp_netif_dhcps_stop(s_ap_netif);
  ESP_ERROR_CHECK(esp_netif_set_ip_info(s_ap_netif, &ip_info));
  ESP_ERROR_CHECK(esp_netif_dhcps_start(s_ap_netif));
}

esp_err_t wifi_manager_init_and_start(void) {
  s_wifi_mutex = xSemaphoreCreateMutexStatic(&s_wifi_mutex_buf);
  s_scan_mutex = xSemaphoreCreateMutexStatic(&s_scan_mutex_buf);
  s_nvs_mutex = xSemaphoreCreateMutexStatic(&s_nvs_mutex_buf);
  s_dns_done_sem = xSemaphoreCreateBinaryStatic(&s_dns_done_sem_buf);
  if (s_wifi_mutex == NULL || s_scan_mutex == NULL || s_nvs_mutex == NULL ||
      s_dns_done_sem == NULL) {
    return ESP_ERR_NO_MEM;
  }

  (void)esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "wifi_ap_btn",
                           &s_wifi_pm_lock);

  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());

  uint8_t mac[6] = {0};
  if (esp_read_mac(mac, ESP_MAC_EFUSE_FACTORY) != ESP_OK) {
    (void)esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
  }
  snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s%02X%02X", WIFI_AP_SSID_PREFIX,
           (unsigned)mac[4], (unsigned)mac[5]);

  const esp_timer_create_args_t reconn_args = {
      .callback = &reconnect_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_reconn",
  };
  const esp_timer_create_args_t ap_idle_args = {
      .callback = &ap_idle_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_ap_idl",
  };
  const esp_timer_create_args_t unprov_ap_args = {
      .callback = &unprov_ap_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_ap_unp",
  };
  const esp_timer_create_args_t shutdown_args = {
      .callback = &ap_shutdown_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_ap_off",
  };
  const esp_timer_create_args_t prov_args = {
      .callback = &provision_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_prov_to",
  };
  const esp_timer_create_args_t reset_args = {
      .callback = &reset_defer_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_rst",
  };
  const esp_timer_create_args_t client_ps_args = {
      .callback = &client_ps_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_cli_ps",
  };
  const esp_timer_create_args_t no_ip_args = {
      .callback = &no_ip_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_no_ip",
  };
  const esp_timer_create_args_t eco_wake_args = {
      .callback = &eco_wake_retry_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "wifi_eco_wk",
  };
  ESP_ERROR_CHECK(esp_timer_create(&reconn_args, &s_reconnect_timer));
  ESP_ERROR_CHECK(esp_timer_create(&ap_idle_args, &s_ap_idle_timer));
  ESP_ERROR_CHECK(esp_timer_create(&unprov_ap_args, &s_unprov_ap_timer));
  ESP_ERROR_CHECK(esp_timer_create(&shutdown_args, &s_ap_shutdown_timer));
  ESP_ERROR_CHECK(esp_timer_create(&prov_args, &s_provision_timer));
  ESP_ERROR_CHECK(esp_timer_create(&reset_args, &s_reset_defer_timer));
  ESP_ERROR_CHECK(esp_timer_create(&client_ps_args, &s_client_ps_timer));
  ESP_ERROR_CHECK(esp_timer_create(&no_ip_args, &s_no_ip_timer));
  ESP_ERROR_CHECK(esp_timer_create(&eco_wake_args, &s_eco_wake_retry_timer));

  s_sta_netif = esp_netif_create_default_wifi_sta();
  s_ap_netif = esp_netif_create_default_wifi_ap();
  configure_ap_netif_ip();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  /* Keep Wi-Fi driver storage in RAM so NVS "wifi_cfg" is the single truth */
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                             &wifi_event_handler, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                             &wifi_event_handler, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP,
                                             &wifi_event_handler, NULL));

  load_hostname_from_nvs();
  char host[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  wifi_manager_get_hostname(host, sizeof(host));
  apply_sta_netif_hostname(host);
  (void)start_mdns_service();

  s_has_saved_creds =
      load_credentials_from_nvs(s_configured_ssid, sizeof(s_configured_ssid),
                                s_configured_pass, sizeof(s_configured_pass));

  BaseType_t task_ok = xTaskCreatePinnedToCore(
      wifi_worker_task, "wifi_mgr", 4096, NULL, 2, &s_worker_task_hdl, 0);
  if (task_ok != pdTRUE) {
    return ESP_ERR_NO_MEM;
  }

  if (s_has_saved_creds) {
    ESP_LOGI(TAG, "Loaded saved Wi-Fi SSID \"%s\" from NVS; connecting...",
             s_configured_ssid);
    s_ap_active = false;
    s_state = WIFI_ONBOARD_STATE_CONNECTING;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(apply_sta_config(s_configured_ssid, s_configured_pass));
    ESP_ERROR_CHECK(esp_wifi_start());
    sync_wifi_pm_and_ps();
    sync_no_ip_timer();
  } else {
    ESP_LOGI(TAG, "No saved Wi-Fi credentials in NVS; starting Setup SoftAP.");
    s_ap_active = true;
    s_state = WIFI_ONBOARD_STATE_AP_ACTIVE;

    wifi_config_t ap_cfg;
    build_softap_config(&ap_cfg);
    wifi_config_t empty_sta = {0};

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &empty_sta));
    ESP_ERROR_CHECK(esp_wifi_start());
    sync_wifi_pm_and_ps();
    start_captive_dns();
    restart_unprov_ap_timer();
    notify_network_ready();

    ESP_LOGI(TAG, "Setup SoftAP active: SSID=\"%s\" Portal=http://%s/setup",
             s_ap_ssid, WIFI_SETUP_AP_IP_STR);
  }

  return ESP_OK;
}

void wifi_manager_register_activity_cb(wifi_wake_activity_cb_t cb, void *ctx) {
  s_activity_cb = cb;
  s_activity_ctx = ctx;
}

void wifi_manager_register_network_ready_cb(wifi_network_ready_cb_t cb,
                                            void *ctx) {
  s_network_ready_cb = cb;
  s_network_ready_ctx = ctx;
}

void wifi_manager_register_boot_btn_cb(wifi_boot_btn_cb_t cb, void *ctx) {
  s_boot_btn_cb = cb;
  s_boot_btn_ctx = ctx;
}

void wifi_manager_notify_portal_activity(void) {
  if (s_wifi_mutex == NULL) {
    return;
  }
  bool refresh_saved = false;
  bool refresh_unprov = false;
  if (xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    if (s_ap_active && !s_active_provision_attempt) {
      refresh_saved = s_has_saved_creds;
      refresh_unprov = !s_has_saved_creds;
    }
    xSemaphoreGive(s_wifi_mutex);
  }
  if (refresh_saved && s_ap_idle_timer != NULL) {
    (void)esp_timer_stop(s_ap_idle_timer);
    (void)esp_timer_start_once(
        s_ap_idle_timer, (uint64_t)WIFI_AP_SAVED_CREDS_EXPIRE_MS * 1000ULL);
  } else if (refresh_unprov) {
    restart_unprov_ap_timer();
  }
}

void wifi_manager_notify_client_activity(void) {
  if (s_wifi_mutex == NULL || s_client_ps_timer == NULL) {
    return;
  }
  bool need_sync = false;
  if (xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    if (s_eco_suspended || s_unprov_ap_off) {
      xSemaphoreGive(s_wifi_mutex);
      return;
    }
    if (!s_client_recently_active) {
      s_client_recently_active = true;
      need_sync = !s_ap_active;
    }
    xSemaphoreGive(s_wifi_mutex);
  } else {
    return;
  }
  (void)esp_timer_stop(s_client_ps_timer);
  (void)esp_timer_start_once(
      s_client_ps_timer, (uint64_t)WIFI_CLIENT_ACTIVE_WINDOW_MS * 1000ULL);
  if (need_sync) {
    notify_worker(WIFI_EVT_SYNC_POWER);
  }
}

void wifi_manager_set_low_power_standby(bool standby) {
  if (s_wifi_mutex == NULL) {
    return;
  }
  bool changed = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  if (s_amp_standby != standby) {
    s_amp_standby = standby;
    changed = true;
  }
  if (!standby && s_eco_desired) {
    s_eco_desired = false;
    changed = true;
  }
  xSemaphoreGive(s_wifi_mutex);

  if (changed) {
    notify_worker(WIFI_EVT_SYNC_POWER);
  }
}

bool wifi_manager_can_eco_sleep(void) {
  bool eligible = false;
  if (s_wifi_mutex != NULL &&
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    eligible = s_has_saved_creds && !s_ap_active &&
               !s_active_provision_attempt && !s_scan_in_progress &&
               !s_boot_btn_pressed;
    xSemaphoreGive(s_wifi_mutex);
  }
  return eligible;
}

bool wifi_manager_is_eco_suspended(void) {
  bool suspended = false;
  if (s_wifi_mutex != NULL &&
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    suspended = s_eco_suspended;
    xSemaphoreGive(s_wifi_mutex);
  }
  return suspended;
}

esp_err_t wifi_manager_enter_eco_sleep(void) {
  if (s_wifi_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }
  bool can_sleep = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  can_sleep = s_has_saved_creds && !s_ap_active &&
              !s_active_provision_attempt && !s_scan_in_progress &&
              !s_boot_btn_pressed;
  if (can_sleep) {
    s_eco_desired = true;
  }
  xSemaphoreGive(s_wifi_mutex);

  if (!can_sleep) {
    return ESP_ERR_INVALID_STATE;
  }
  notify_worker(WIFI_EVT_SYNC_POWER);
  return ESP_OK;
}

void wifi_manager_exit_eco_sleep(void) {
  if (s_wifi_mutex == NULL) {
    return;
  }
  bool need_wake = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  if (s_eco_desired || s_eco_suspended) {
    s_eco_desired = false;
    need_wake = true;
  }
  xSemaphoreGive(s_wifi_mutex);

  if (need_wake) {
    notify_worker(WIFI_EVT_SYNC_POWER);
  }
}

bool wifi_manager_is_connected(void) {
  bool connected = false;
  if (s_wifi_mutex != NULL &&
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    connected = s_sta_connected;
    xSemaphoreGive(s_wifi_mutex);
  }
  return connected;
}

bool wifi_manager_is_ap_active(void) {
  bool active = false;
  if (s_wifi_mutex != NULL &&
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    active = s_ap_active;
    xSemaphoreGive(s_wifi_mutex);
  }
  return active;
}

esp_err_t wifi_manager_get_ip_str(char *buf, size_t buf_size) {
  if (buf == NULL || buf_size == 0U) {
    return ESP_ERR_INVALID_ARG;
  }
  buf[0] = '\0';
  if (s_wifi_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  esp_err_t ret = ESP_ERR_INVALID_STATE;
  if (xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    if (s_sta_connected && s_sta_ip[0] != '\0') {
      strlcpy(buf, s_sta_ip, buf_size);
      ret = ESP_OK;
    }
    xSemaphoreGive(s_wifi_mutex);
  }
  return ret;
}

void wifi_manager_get_status(wifi_manager_status_t *out_status) {
  if (out_status == NULL) {
    return;
  }
  memset(out_status, 0, sizeof(*out_status));
  if (s_wifi_mutex != NULL &&
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    out_status->ap_active = s_ap_active;
    out_status->sta_connected = s_sta_connected;
    out_status->has_saved_creds = s_has_saved_creds;
    out_status->state = s_state;
    strlcpy(out_status->ap_ssid, s_ap_ssid, sizeof(out_status->ap_ssid));
    const char *display_ssid =
        ((s_active_provision_attempt || s_state == WIFI_ONBOARD_STATE_FAILED) &&
         s_last_attempt_ssid[0] != '\0')
            ? s_last_attempt_ssid
            : s_configured_ssid;
    strlcpy(out_status->configured_ssid, display_ssid,
            sizeof(out_status->configured_ssid));
    strlcpy(out_status->sta_ip, s_sta_ip, sizeof(out_status->sta_ip));
    strlcpy(out_status->fail_reason, s_fail_reason,
            sizeof(out_status->fail_reason));
    xSemaphoreGive(s_wifi_mutex);
  }
}

void wifi_manager_get_diag_stats(wifi_diag_stats_t *out_stats) {
  if (out_stats == NULL) {
    return;
  }
  memset(out_stats, 0, sizeof(*out_stats));
  if (s_wifi_mutex != NULL &&
      xSemaphoreTake(s_wifi_mutex, portMAX_DELAY) == pdTRUE) {
    out_stats->disconnects = s_diag_disconnects;
    out_stats->last_disconnect_reason = s_diag_last_disc_reason;
    out_stats->connect_errors = s_diag_connect_errors;
    out_stats->restarts = s_diag_restarts;
    xSemaphoreGive(s_wifi_mutex);
  }
}

static int compare_scan_items_desc(const void *a, const void *b) {
  const wifi_scan_item_t *ia = (const wifi_scan_item_t *)a;
  const wifi_scan_item_t *ib = (const wifi_scan_item_t *)b;
  if (ia->rssi != ib->rssi) {
    return (ib->rssi > ia->rssi) ? 1 : -1;
  }
  return strcmp(ia->ssid, ib->ssid);
}

esp_err_t wifi_manager_scan_networks(wifi_scan_item_t *out_items,
                                     size_t max_items, size_t *out_count) {
  if (out_count == NULL || (max_items > 0U && out_items == NULL)) {
    return ESP_ERR_INVALID_ARG;
  }
  *out_count = 0U;
  if (max_items == 0U) {
    return ESP_OK;
  }
  if (s_scan_mutex == NULL || s_wifi_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  if (xSemaphoreTake(s_scan_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
    return ESP_ERR_TIMEOUT;
  }

  bool ap_active = false;
  bool abort_bg_connect = false;
  char own_ap_ssid[33] = {0};

  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  if (s_active_provision_attempt || s_eco_suspended || s_unprov_ap_off) {
    xSemaphoreGive(s_wifi_mutex);
    xSemaphoreGive(s_scan_mutex);
    return ESP_ERR_WIFI_STATE;
  }
  s_scan_in_progress = true;
  ap_active = s_ap_active;
  abort_bg_connect = !s_sta_connected;
  if (abort_bg_connect) {
    s_ignoring_intentional_disc = true;
  }
  strlcpy(own_ap_ssid, s_ap_ssid, sizeof(own_ap_ssid));
  xSemaphoreGive(s_wifi_mutex);

  if (abort_bg_connect) {
    if (s_reconnect_timer != NULL) {
      (void)esp_timer_stop(s_reconnect_timer);
    }
    (void)esp_wifi_disconnect();
  }

  wifi_scan_config_t scan_cfg = {0};
  scan_cfg.show_hidden = false;
  scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
  if (ap_active) {
    /* Return to SoftAP home channel between scanned channels so phones stay
     * associated smoothly while browsing /setup. */
    scan_cfg.scan_time.active.min = 40U;
    scan_cfg.scan_time.active.max = 90U;
    scan_cfg.home_chan_dwell_time = 60U;
  } else {
    scan_cfg.scan_time.active.min = 50U;
    scan_cfg.scan_time.active.max = 120U;
  }

  esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
  if (err == ESP_ERR_WIFI_STATE) {
    vTaskDelay(pdMS_TO_TICKS(200));
    err = esp_wifi_scan_start(&scan_cfg, true);
  }

  uint16_t raw_count = 48U;
  wifi_ap_record_t *records = NULL;
  if (err == ESP_OK) {
    records = (wifi_ap_record_t *)calloc(raw_count, sizeof(wifi_ap_record_t));
    if (records == NULL) {
      (void)esp_wifi_clear_ap_list();
      err = ESP_ERR_NO_MEM;
    } else {
      err = esp_wifi_scan_get_ap_records(&raw_count, records);
    }
  }

  bool resume_idle_retry = false;
  uint32_t retry_ms = WIFI_AP_IDLE_STA_RETRY_MS;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  s_scan_in_progress = false;
  if (err == ESP_OK) {
    s_ignoring_intentional_disc = false;
  }
  if (s_has_saved_creds && !s_sta_connected && !s_active_provision_attempt) {
    if (!s_ap_active) {
      resume_idle_retry = true;
      retry_ms = s_retry_delay_ms;
    } else if (s_ap_sta_count == 0U) {
      resume_idle_retry = true;
      retry_ms = WIFI_AP_IDLE_STA_RETRY_MS;
    }
  }
  xSemaphoreGive(s_wifi_mutex);

  if (resume_idle_retry && s_reconnect_timer != NULL) {
    (void)esp_timer_stop(s_reconnect_timer);
    (void)esp_timer_start_once(s_reconnect_timer, (uint64_t)retry_ms * 1000ULL);
  }
  sync_no_ip_timer();

  if (err != ESP_OK) {
    free(records);
    xSemaphoreGive(s_scan_mutex);
    return err;
  }

  /* Deduplicate by SSID keeping strongest RSSI, then sort descending.
   * Heap-allocate unique[] to preserve ~1.44 KB of httpd caller stack. */
  const size_t max_unique = WIFI_MAX_SCAN_RESULTS * 2U;
  wifi_scan_item_t *unique =
      (wifi_scan_item_t *)calloc(max_unique, sizeof(wifi_scan_item_t));
  if (unique == NULL) {
    free(records);
    xSemaphoreGive(s_scan_mutex);
    return ESP_ERR_NO_MEM;
  }
  size_t unique_len = 0U;

  for (uint16_t i = 0U; i < raw_count; i++) {
    char ssid_buf[33];
    memcpy(ssid_buf, records[i].ssid, 32U);
    ssid_buf[32] = '\0';

    if (ssid_buf[0] == '\0' || strcmp(ssid_buf, own_ap_ssid) == 0) {
      continue;
    }

    uint8_t auth = (uint8_t)records[i].authmode;
    int8_t rssi = records[i].rssi;

    bool found = false;
    for (size_t j = 0U; j < unique_len; j++) {
      if (strcmp(unique[j].ssid, ssid_buf) == 0) {
        if (rssi > unique[j].rssi) {
          unique[j].rssi = rssi;
          unique[j].authmode = auth;
        } else if (rssi == unique[j].rssi && auth > unique[j].authmode) {
          unique[j].authmode = auth;
        }
        found = true;
        break;
      }
    }

    if (!found && unique_len < max_unique) {
      strlcpy(unique[unique_len].ssid, ssid_buf,
              sizeof(unique[unique_len].ssid));
      unique[unique_len].rssi = rssi;
      unique[unique_len].authmode = auth;
      unique_len++;
    }
  }

  free(records);
  xSemaphoreGive(s_scan_mutex);

  if (unique_len > 1U) {
    qsort(unique, unique_len, sizeof(wifi_scan_item_t),
          compare_scan_items_desc);
  }

  size_t copy_count = (unique_len < max_items) ? unique_len : max_items;
  memcpy(out_items, unique, copy_count * sizeof(wifi_scan_item_t));
  free(unique);
  *out_count = copy_count;
  return ESP_OK;
}

esp_err_t wifi_manager_save_and_connect(const char *ssid,
                                        const char *password) {
  const char *safe_pass = (password != NULL) ? password : "";
  if (!validate_credentials(ssid, safe_pass)) {
    return ESP_ERR_INVALID_ARG;
  }
  if (s_wifi_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  /* Stage candidate credentials in RAM; persist to NVS only after STA obtains
   * an IPv4 lease (IP_EVENT_STA_GOT_IP) so a password typo never overwrites
   * previously working credentials or locks the controller out after AP idle. */
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  strlcpy(s_pending_ssid, ssid, sizeof(s_pending_ssid));
  strlcpy(s_pending_pass, safe_pass, sizeof(s_pending_pass));
  strlcpy(s_last_attempt_ssid, ssid, sizeof(s_last_attempt_ssid));
  s_pending_nvs_commit = true;
  s_eco_desired = false;
  s_sta_connected = false;
  s_sta_ip[0] = '\0';
  s_fail_reason[0] = '\0';
  s_state = WIFI_ONBOARD_STATE_CONNECTING;
  s_active_provision_attempt = true;
  s_provision_sta_applied = false;
  s_provision_retries_left = 1U;
  s_retry_delay_ms = WIFI_RECONNECT_INITIAL_MS;
  xSemaphoreGive(s_wifi_mutex);

  ESP_LOGI(TAG, "Testing Wi-Fi SSID \"%s\" (NVS commit deferred until DHCP)...",
           ssid);
  notify_worker(WIFI_EVT_PROVISION_START);
  return ESP_OK;
}

esp_err_t wifi_manager_reset_credentials(void) {
  if (s_wifi_mutex == NULL || s_nvs_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  xSemaphoreTake(s_nvs_mutex, portMAX_DELAY);
  esp_err_t err = erase_credentials_in_nvs();
  if (err != ESP_OK) {
    xSemaphoreGive(s_nvs_mutex);
    ESP_LOGE(TAG, "Failed to erase Wi-Fi credentials from NVS: %s",
             esp_err_to_name(err));
    return err;
  }

  bool defer_disconnect = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  defer_disconnect = s_sta_connected;
  s_eco_desired = false;
  s_has_saved_creds = false;
  s_active_provision_attempt = false;
  s_provision_sta_applied = false;
  s_pending_nvs_commit = false;
  s_nvs_commit_needed = false;
  s_provision_retries_left = 0U;
  s_configured_ssid[0] = '\0';
  secure_zero_memory(s_configured_pass, sizeof(s_configured_pass));
  s_pending_ssid[0] = '\0';
  secure_zero_memory(s_pending_pass, sizeof(s_pending_pass));
  s_last_attempt_ssid[0] = '\0';
  s_fail_reason[0] = '\0';
  s_state = WIFI_ONBOARD_STATE_AP_ACTIVE;
  xSemaphoreGive(s_wifi_mutex);
  xSemaphoreGive(s_nvs_mutex);

  ESP_LOGI(TAG, "Cleared saved Wi-Fi credentials; activating Setup SoftAP.");

  if (defer_disconnect && s_reset_defer_timer != NULL) {
    /* Allow any in-flight HTTP /api/wifi/reset 200 OK response to flush over
     * STA TCP before disconnecting STA and opening SoftAP. */
    (void)esp_timer_stop(s_reset_defer_timer);
    (void)esp_timer_start_once(s_reset_defer_timer,
                               (uint64_t)WIFI_RESET_DEFER_MS * 1000ULL);
  } else {
    notify_worker(WIFI_EVT_DO_RESET);
  }
  return ESP_OK;
}

void wifi_manager_get_hostname(char *buf, size_t buf_size) {
  if (buf == NULL || buf_size == 0U) {
    return;
  }
  if (s_wifi_mutex == NULL) {
    strlcpy(buf, WIFI_MDNS_HOSTNAME, buf_size);
    return;
  }
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  strlcpy(buf, (s_hostname[0] != '\0') ? s_hostname : WIFI_MDNS_HOSTNAME,
          buf_size);
  xSemaphoreGive(s_wifi_mutex);
}

esp_err_t wifi_manager_set_hostname(const char *hostname, char *out_normalized,
                                    size_t out_size) {
  if (out_normalized != NULL && out_size > 0U) {
    out_normalized[0] = '\0';
  }
  char norm[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
  if (!web_normalize_hostname(hostname, norm, sizeof(norm))) {
    return ESP_ERR_INVALID_ARG;
  }
  if (s_wifi_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  bool changed = false;
  xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
  changed = (strcmp(s_hostname, norm) != 0);
  xSemaphoreGive(s_wifi_mutex);

  if (changed) {
    esp_err_t err = save_hostname_to_nvs(norm);
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "Failed to persist hostname '%s' to NVS: %s", norm,
               esp_err_to_name(err));
      return err;
    }
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    strlcpy(s_hostname, norm, sizeof(s_hostname));
    xSemaphoreGive(s_wifi_mutex);
    apply_sta_netif_hostname(norm);
    notify_worker(WIFI_EVT_UPDATE_HOSTNAME);
  }

  if (out_normalized != NULL && out_size > 0U) {
    strlcpy(out_normalized, norm, out_size);
  }
  return ESP_OK;
}

void wifi_manager_liveness_wake(void) {
  notify_worker(WIFI_EVT_LIVENESS);
}

uint32_t wifi_manager_get_liveness_count(void) {
  return atomic_load_explicit(&s_wifi_liveness_count, memory_order_relaxed);
}
