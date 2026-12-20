#include "diag.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_core_dump.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "liveness.h"
#include "nvs.h"
#include "power_control.h"
#include "sdkconfig.h"
#include "usb_driver.h"
#include "utf8_sanitize.h"
#include "wifi_manager.h"

#define DIAG_NVS_NAMESPACE "diag"
#define DIAG_NVS_KEY_STATS "boot_stats"
#define DIAG_STATS_VERSION 1U

typedef enum {
  DIAG_RST_UNKNOWN = 0,
  DIAG_RST_POWERON,
  DIAG_RST_EXT,
  DIAG_RST_SW,
  DIAG_RST_PANIC,
  DIAG_RST_INT_WDT,
  DIAG_RST_TASK_WDT,
  DIAG_RST_WDT,
  DIAG_RST_DEEPSLEEP,
  DIAG_RST_BROWNOUT,
  DIAG_RST_SDIO,
  DIAG_RST_USB,
  DIAG_RST_JTAG,
  DIAG_RST_EFUSE,
  DIAG_RST_PWR_GLITCH,
  DIAG_RST_CPU_LOCKUP,
  DIAG_RST_OTHER,
  DIAG_RST_COUNT
} diag_reason_idx_t;

static const char *const k_reason_names[DIAG_RST_COUNT] = {
    [DIAG_RST_UNKNOWN] = "unknown",
    [DIAG_RST_POWERON] = "poweron",
    [DIAG_RST_EXT] = "ext",
    [DIAG_RST_SW] = "sw",
    [DIAG_RST_PANIC] = "panic",
    [DIAG_RST_INT_WDT] = "int_wdt",
    [DIAG_RST_TASK_WDT] = "task_wdt",
    [DIAG_RST_WDT] = "wdt",
    [DIAG_RST_DEEPSLEEP] = "deepsleep",
    [DIAG_RST_BROWNOUT] = "brownout",
    [DIAG_RST_SDIO] = "sdio",
    [DIAG_RST_USB] = "usb",
    [DIAG_RST_JTAG] = "jtag",
    [DIAG_RST_EFUSE] = "efuse",
    [DIAG_RST_PWR_GLITCH] = "pwr_glitch",
    [DIAG_RST_CPU_LOCKUP] = "cpu_lockup",
    [DIAG_RST_OTHER] = "other",
};

typedef struct {
  uint32_t version;
  uint32_t boots;
  uint32_t counts[DIAG_RST_COUNT];
} diag_nvs_stats_t;

static const char *TAG = "DIAG";
static diag_nvs_stats_t s_boot_stats = {0};
static diag_reason_idx_t s_this_boot_reason = DIAG_RST_UNKNOWN;

static diag_reason_idx_t map_reset_reason(esp_reset_reason_t reason) {
  switch (reason) {
  case ESP_RST_UNKNOWN:
    return DIAG_RST_UNKNOWN;
  case ESP_RST_POWERON:
    return DIAG_RST_POWERON;
  case ESP_RST_EXT:
    return DIAG_RST_EXT;
  case ESP_RST_SW:
    return DIAG_RST_SW;
  case ESP_RST_PANIC:
    return DIAG_RST_PANIC;
  case ESP_RST_INT_WDT:
    return DIAG_RST_INT_WDT;
  case ESP_RST_TASK_WDT:
    return DIAG_RST_TASK_WDT;
  case ESP_RST_WDT:
    return DIAG_RST_WDT;
  case ESP_RST_DEEPSLEEP:
    return DIAG_RST_DEEPSLEEP;
  case ESP_RST_BROWNOUT:
    return DIAG_RST_BROWNOUT;
  case ESP_RST_SDIO:
    return DIAG_RST_SDIO;
  case ESP_RST_USB:
    return DIAG_RST_USB;
  case ESP_RST_JTAG:
    return DIAG_RST_JTAG;
  case ESP_RST_EFUSE:
    return DIAG_RST_EFUSE;
  case ESP_RST_PWR_GLITCH:
    return DIAG_RST_PWR_GLITCH;
  case ESP_RST_CPU_LOCKUP:
    return DIAG_RST_CPU_LOCKUP;
  default:
    return DIAG_RST_OTHER;
  }
}

void diag_init(void) {
  s_this_boot_reason = map_reset_reason(esp_reset_reason());
  memset(&s_boot_stats, 0, sizeof(s_boot_stats));
  s_boot_stats.version = DIAG_STATS_VERSION;

  nvs_handle_t hdl = 0;
  esp_err_t err = nvs_open(DIAG_NVS_NAMESPACE, NVS_READWRITE, &hdl);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Failed to open NVS namespace '%s': %s", DIAG_NVS_NAMESPACE,
             esp_err_to_name(err));
    s_boot_stats.boots = 1U;
    s_boot_stats.counts[s_this_boot_reason] = 1U;
    return;
  }

  diag_nvs_stats_t stored = {0};
  size_t len = sizeof(stored);
  err = nvs_get_blob(hdl, DIAG_NVS_KEY_STATS, &stored, &len);
  if (err == ESP_OK && len == sizeof(stored) &&
      stored.version == DIAG_STATS_VERSION) {
    s_boot_stats = stored;
  } else if (err != ESP_ERR_NVS_NOT_FOUND && err != ESP_OK) {
    ESP_LOGW(TAG, "Failed to read NVS boot stats (%s); starting fresh.",
             esp_err_to_name(err));
  }

  s_boot_stats.version = DIAG_STATS_VERSION;
  s_boot_stats.boots++;
  s_boot_stats.counts[s_this_boot_reason]++;

  err = nvs_set_blob(hdl, DIAG_NVS_KEY_STATS, &s_boot_stats,
                     sizeof(s_boot_stats));
  if (err == ESP_OK) {
    err = nvs_commit(hdl);
  }
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Failed to persist NVS boot stats: %s", esp_err_to_name(err));
  }
  nvs_close(hdl);

  ESP_LOGI(TAG, "Boot #%" PRIu32 " (reset reason: %s).", s_boot_stats.boots,
           k_reason_names[s_this_boot_reason]);
}

static void add_stack_margins(cJSON *root) {
  cJSON *stacks = cJSON_AddObjectToObject(root, "stack_min_free");
  if (stacks == NULL) {
    return;
  }

  /* Omit ephemeral tasks such as "mdns" (deleted/recreated across Eco Sleep
   * via mdns_free()) so unsynchronized xTaskGetHandle() + HWM queries cannot
   * race with task deletion. */
  static const char *const k_task_names[] = {
      "main",   "trigger_monitor", "usb_host", "usb_driver", "wifi_mgr",
      "blind_test", "httpd",       "sys_evt",  "esp_timer",  "tiT",
      "wifi",   "liveness",        "webhook",
  };

  TaskHandle_t self_hdl = xTaskGetCurrentTaskHandle();
  const char *self_name = pcTaskGetName(self_hdl);

  for (size_t i = 0; i < (sizeof(k_task_names) / sizeof(k_task_names[0]));
       i++) {
    const char *name = k_task_names[i];
    TaskHandle_t hdl = NULL;
    if (strcmp(name, "httpd") == 0 && self_name != NULL &&
        strcmp(self_name, "httpd") == 0) {
      hdl = self_hdl;
    } else {
      hdl = xTaskGetHandle(name);
    }
    if (hdl != NULL) {
      UBaseType_t hwm = uxTaskGetStackHighWaterMark(hdl);
      cJSON_AddNumberToObject(stacks, name,
                              (double)((uint32_t)hwm * sizeof(StackType_t)));
    }
  }
}

cJSON *diag_build_json(bool include_pm) {
  (void)include_pm;

  cJSON *root = cJSON_CreateObject();
  if (root == NULL) {
    return NULL;
  }

  int64_t uptime_s = esp_timer_get_time() / 1000000LL;
  cJSON_AddNumberToObject(root, "uptime_s", (double)uptime_s);

  cJSON *reset = cJSON_AddObjectToObject(root, "reset");
  if (reset != NULL) {
    cJSON_AddStringToObject(reset, "reason",
                            k_reason_names[s_this_boot_reason]);
    cJSON_AddNumberToObject(reset, "boots", (double)s_boot_stats.boots);
    cJSON *counts = cJSON_AddObjectToObject(reset, "counts");
    if (counts != NULL) {
      for (size_t i = 0; i < (size_t)DIAG_RST_COUNT; i++) {
        if (s_boot_stats.counts[i] > 0U || i == (size_t)s_this_boot_reason) {
          cJSON_AddNumberToObject(counts, k_reason_names[i],
                                  (double)s_boot_stats.counts[i]);
        }
      }
    }
  }

  cJSON *heap = cJSON_AddObjectToObject(root, "heap");
  if (heap != NULL) {
    cJSON_AddNumberToObject(heap, "free", (double)esp_get_free_heap_size());
    cJSON_AddNumberToObject(heap, "min_free",
                            (double)esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(
        heap, "largest_block",
        (double)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT));
  }

  add_stack_margins(root);

  cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
  if (wifi != NULL) {
    bool connected = wifi_manager_is_connected();
    cJSON_AddBoolToObject(wifi, "connected", connected);
    if (connected) {
      wifi_ap_record_t ap_info;
      memset(&ap_info, 0, sizeof(ap_info));
      if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        cJSON_AddNumberToObject(wifi, "rssi", (double)ap_info.rssi);
        cJSON_AddNumberToObject(wifi, "channel", (double)ap_info.primary);
      }
    }
    wifi_diag_stats_t wstats;
    wifi_manager_get_diag_stats(&wstats);
    cJSON_AddNumberToObject(wifi, "disconnects", (double)wstats.disconnects);
    cJSON_AddNumberToObject(wifi, "last_disconnect_reason",
                            (double)wstats.last_disconnect_reason);
    cJSON_AddNumberToObject(wifi, "connect_errors",
                            (double)wstats.connect_errors);
    cJSON_AddNumberToObject(wifi, "restarts", (double)wstats.restarts);
  }

  cJSON *usb = cJSON_AddObjectToObject(root, "usb");
  if (usb != NULL) {
    usb_diag_stats_t ustats;
    usb_driver_get_diag_stats(&ustats);
    cJSON_AddNumberToObject(usb, "port_cycles", (double)ustats.port_cycles);
    cJSON_AddNumberToObject(usb, "reopens", (double)ustats.reopens);
    cJSON_AddNumberToObject(usb, "ep_recoveries", (double)ustats.ep_recoveries);
  }

  cJSON *power = cJSON_AddObjectToObject(root, "power");
  if (power != NULL) {
    cJSON_AddNumberToObject(power, "relay_cycles",
                            (double)power_control_get_relay_cycles());
    cJSON_AddNumberToObject(power, "crash_streak",
                            (double)power_control_get_crash_streak());
    cJSON_AddBoolToObject(power, "crash_lockout",
                          power_control_is_crash_locked_out());
  }

  cJSON *net = cJSON_AddObjectToObject(root, "net");
  if (net != NULL) {
    char hostname[WIFI_HOSTNAME_MAX_LEN + 1U] = {0};
    wifi_manager_get_hostname(hostname, sizeof(hostname));
    cJSON_AddStringToObject(net, "hostname", hostname);
  }

  cJSON *liveness = cJSON_AddObjectToObject(root, "liveness");
  if (liveness != NULL) {
    liveness_diag_stats_t lstats;
    liveness_get_diag_stats(&lstats);
    cJSON_AddNumberToObject(liveness, "rounds", (double)lstats.rounds);
    cJSON *max_ms = cJSON_AddObjectToObject(liveness, "max_answer_ms");
    if (max_ms != NULL) {
      for (int i = 0; i < (int)LIVENESS_TASK_COUNT; i++) {
        cJSON_AddNumberToObject(max_ms,
                                liveness_task_name((liveness_task_id_t)i),
                                (double)lstats.max_answer_ms[i]);
      }
    }
  }

  cJSON *coredump = cJSON_AddObjectToObject(root, "coredump");
  if (coredump != NULL) {
    bool present = (esp_core_dump_image_check() == ESP_OK);
    cJSON_AddBoolToObject(coredump, "present", present);
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF
    if (present) {
      esp_core_dump_summary_t *summary =
          (esp_core_dump_summary_t *)calloc(1, sizeof(esp_core_dump_summary_t));
      if (summary != NULL) {
        if (esp_core_dump_get_summary(summary) == ESP_OK) {
          char safe_task[sizeof(summary->exc_task) + 1];
          utf8_sanitize_bytes((const uint8_t *)summary->exc_task,
                              sizeof(summary->exc_task), safe_task,
                              sizeof(safe_task));
          cJSON_AddStringToObject(coredump, "task", safe_task);

          char pc_buf[16];
          snprintf(pc_buf, sizeof(pc_buf), "0x%08" PRIx32, summary->exc_pc);
          cJSON_AddStringToObject(coredump, "pc", pc_buf);

          cJSON *bt = cJSON_AddArrayToObject(coredump, "backtrace");
          if (bt != NULL) {
            uint32_t max_depth =
                (uint32_t)(sizeof(summary->exc_bt_info.bt) /
                           sizeof(summary->exc_bt_info.bt[0]));
            uint32_t depth = summary->exc_bt_info.depth;
            if (depth > max_depth) {
              depth = max_depth;
            }
            for (uint32_t i = 0U; i < depth; i++) {
              char frame_buf[16];
              snprintf(frame_buf, sizeof(frame_buf), "0x%08" PRIx32,
                       summary->exc_bt_info.bt[i]);
              cJSON_AddItemToArray(bt, cJSON_CreateString(frame_buf));
            }
          }

          char sha_buf[sizeof(summary->app_elf_sha256) + 1];
          utf8_sanitize_bytes((const uint8_t *)summary->app_elf_sha256,
                              sizeof(summary->app_elf_sha256), sha_buf,
                              sizeof(sha_buf));
          cJSON_AddStringToObject(coredump, "app_sha256", sha_buf);
        }
        free(summary);
      }
    }
#endif
  }

#if CONFIG_PM_PROFILING
  if (include_pm) {
    char *pm_buf = NULL;
    size_t pm_len = 0U;
    FILE *fp = open_memstream(&pm_buf, &pm_len);
    if (fp != NULL) {
      (void)esp_pm_dump_locks(fp);
      fclose(fp);
      if (pm_buf != NULL) {
        cJSON_AddStringToObject(root, "pm_locks", pm_buf);
        free(pm_buf);
      }
    }
  }
#endif

  return root;
}
