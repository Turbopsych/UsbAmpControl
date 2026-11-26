#include "power_control.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "blind_test.h"
#include "driver/gpio.h"
#include "driver/gpio_filter.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb_driver.h"

/* Hardware GPIO assignments */
#define POWER_TRIGGER_PIN_PRESET_1 GPIO_NUM_4
#define POWER_TRIGGER_PIN_PRESET_2 GPIO_NUM_5
#define POWER_TRIGGER_PIN_PRESET_3 GPIO_NUM_6
#define POWER_RELAY_PIN GPIO_NUM_14

/* Timing constants */
#define POWER_OFF_COOLDOWN_MS 10000U
#define POWER_OFF_DELAY_MS 10000U
#define USB_CONNECT_TIMEOUT_MS 10000U
#define TRIGGER_POLL_INTERVAL_MS 25U
#define TRIGGER_DEBOUNCE_SAMPLES 3U

/* Persistent RTC state across warm/WDT/panic resets to protect Hypex SMPS NTC */
#define POWER_RTC_MAGIC 0x55414350UL

typedef struct {
  uint32_t magic;
  bool relay_was_on;
  bool cooldown_was_active;
} power_rtc_state_t;

static RTC_NOINIT_ATTR power_rtc_state_t s_rtc_state;
static bool s_boot_force_cooldown = false;

static const char *TAG = "POWER_CTRL";

static SemaphoreHandle_t s_power_mutex = NULL;
static StaticSemaphore_t s_power_mutex_buf;
static TaskHandle_t s_trigger_task_hdl = NULL;
static gpio_glitch_filter_handle_t s_glitch_filters[3] = {NULL, NULL, NULL};

static power_state_change_cb_t s_on_change_cb = NULL;
static void *s_on_change_ctx = NULL;
static power_status_t s_status = {
    .mode = POWER_MODE_AUTO,
    .state = POWER_STATE_OFF,
    .relay_on = false,
    .active_trigger_preset = 0,
    .off_delay_remaining_ms = 0,
    .cooldown_remaining_ms = 0,
};

static int64_t now_ms(void) { return esp_timer_get_time() / 1000LL; }

static void notify_power_changed(void) {
  if (s_on_change_cb != NULL) {
    s_on_change_cb(s_on_change_ctx);
  }
}

static void set_relay_level(bool on) {
  gpio_set_level(POWER_RELAY_PIN, on ? 1 : 0);
}

static uint8_t sample_raw_trigger_preset(bool *out_multi_active) {
  bool p1 = (gpio_get_level(POWER_TRIGGER_PIN_PRESET_1) == 0);
  bool p2 = (gpio_get_level(POWER_TRIGGER_PIN_PRESET_2) == 0);
  bool p3 = (gpio_get_level(POWER_TRIGGER_PIN_PRESET_3) == 0);

  unsigned active_count = (p1 ? 1U : 0U) + (p2 ? 1U : 0U) + (p3 ? 1U : 0U);
  if (out_multi_active != NULL) {
    *out_multi_active = (active_count > 1U);
  }

  if (p1) {
    return 1;
  }
  if (p2) {
    return 2;
  }
  if (p3) {
    return 3;
  }
  return 0;
}

static void configure_trigger_gpios(void) {
  const uint64_t trigger_pin_mask = (1ULL << POWER_TRIGGER_PIN_PRESET_1) |
                                    (1ULL << POWER_TRIGGER_PIN_PRESET_2) |
                                    (1ULL << POWER_TRIGGER_PIN_PRESET_3);
  /* Active-low open-collector optocoupler inputs require internal pull-ups so
   * optional or unwired channels cannot float and false-trigger on AC/RF noise. */
  gpio_config_t trigger_io_conf = {
      .pin_bit_mask = trigger_pin_mask,
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&trigger_io_conf));

  static const gpio_num_t k_trigger_pins[3] = {
      POWER_TRIGGER_PIN_PRESET_1,
      POWER_TRIGGER_PIN_PRESET_2,
      POWER_TRIGGER_PIN_PRESET_3,
  };

  for (size_t i = 0; i < 3; i++) {
    gpio_pin_glitch_filter_config_t filt_cfg = {
        .clk_src = GLITCH_FILTER_CLK_SRC_DEFAULT,
        .gpio_num = k_trigger_pins[i],
    };
    if (gpio_new_pin_glitch_filter(&filt_cfg, &s_glitch_filters[i]) == ESP_OK) {
      (void)gpio_glitch_filter_enable(s_glitch_filters[i]);
    }
  }
}

static void update_cached_status(power_state_t state, bool relay_on,
                                 uint8_t active_trigger, uint32_t off_delay_ms,
                                 uint32_t cooldown_ms) {
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    s_status.state = state;
    s_status.relay_on = relay_on;
    s_status.active_trigger_preset = active_trigger;
    s_status.off_delay_remaining_ms = off_delay_ms;
    s_status.cooldown_remaining_ms = cooldown_ms;
    xSemaphoreGive(s_power_mutex);
  }
}

static void energize_relay(int64_t now, bool *relay_on, bool *usb_wait_active,
                           int64_t *usb_wait_end_ms, bool *usb_timeout_logged) {
  set_relay_level(true);
  *relay_on = true;
  *usb_wait_active = true;
  *usb_wait_end_ms = now + (int64_t)USB_CONNECT_TIMEOUT_MS;
  *usb_timeout_logged = false;
  s_rtc_state.relay_was_on = true;
  s_rtc_state.cooldown_was_active = false;
}

static void deenergize_relay(int64_t now, bool *relay_on,
                             bool *off_delay_active, bool *cooldown_active,
                             int64_t *cooldown_end_ms, bool *usb_wait_active,
                             uint8_t *pending_preset) {
  set_relay_level(false);
  *relay_on = false;
  *off_delay_active = false;
  *cooldown_active = true;
  *cooldown_end_ms = now + (int64_t)POWER_OFF_COOLDOWN_MS;
  *usb_wait_active = false;
  *pending_preset = 0;
  s_rtc_state.relay_was_on = false;
  s_rtc_state.cooldown_was_active = true;

  if (blind_test_is_active()) {
    (void)blind_test_stop();
  }
}

static void trigger_monitor_task(void *arg) {
  (void)arg;
  ESP_LOGI(TAG, "Power & trigger monitor task started.");

  configure_trigger_gpios();

  esp_err_t wdt_err = esp_task_wdt_add(NULL);
  if (wdt_err != ESP_OK) {
    ESP_LOGW(TAG, "Failed to subscribe trigger_monitor to TWDT: %s",
             esp_err_to_name(wdt_err));
  }

  int64_t start_ms = now_ms();
  int64_t last_sample_ms = start_ms;

  bool multi_active = false;
  uint8_t debounced_trigger = sample_raw_trigger_preset(&multi_active);
  uint8_t candidate_trigger = debounced_trigger;
  uint8_t stable_samples = TRIGGER_DEBOUNCE_SAMPLES;
  bool multi_trigger_logged = false;

  bool relay_on = power_control_is_powered_on();
  bool cooldown_active = s_boot_force_cooldown;
  int64_t cooldown_end_ms =
      cooldown_active ? (start_ms + (int64_t)POWER_OFF_COOLDOWN_MS) : 0;
  bool off_delay_active = false;
  int64_t off_delay_end_ms = 0;
  bool usb_wait_active = false;
  int64_t usb_wait_end_ms = 0;
  bool usb_timeout_logged = false;
  bool cooldown_suppressed_logged = false;

  uint8_t last_acted_trigger = 0;
  uint8_t pending_preset = 0;
  power_mode_t prev_mode = power_control_get_mode();

  power_state_t prev_notified_state =
      cooldown_active ? POWER_STATE_COOLDOWN : POWER_STATE_OFF;
  bool prev_notified_relay = relay_on;
  uint8_t prev_notified_trigger = debounced_trigger;
  power_mode_t prev_notified_mode = prev_mode;
  uint32_t prev_notified_off_sec = 0;
  uint32_t prev_notified_cool_sec =
      cooldown_active ? (POWER_OFF_COOLDOWN_MS / 1000U) : 0U;

  if (cooldown_active) {
    ESP_LOGW(TAG, "Warm reset detected after active power/cooldown; enforcing "
                  "10 s SMPS NTC cooldown.");
  }

  while (1) {
    (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TRIGGER_POLL_INTERVAL_MS));
    (void)esp_task_wdt_reset();

    int64_t now = now_ms();

    /* Sample & debounce active-low optocoupler inputs on regular poll ticks */
    if ((now - last_sample_ms) >= (int64_t)(TRIGGER_POLL_INTERVAL_MS - 5U)) {
      last_sample_ms = now;
      bool raw_multi = false;
      uint8_t raw_trigger = sample_raw_trigger_preset(&raw_multi);

      if (raw_multi && !multi_trigger_logged) {
        ESP_LOGW(TAG, "Multiple 12V trigger inputs asserted simultaneously; "
                      "prioritizing lowest preset number.");
        multi_trigger_logged = true;
      } else if (!raw_multi) {
        multi_trigger_logged = false;
      }

      if (raw_trigger == candidate_trigger) {
        if (stable_samples < TRIGGER_DEBOUNCE_SAMPLES) {
          stable_samples++;
        }
        if (stable_samples >= TRIGGER_DEBOUNCE_SAMPLES) {
          debounced_trigger = candidate_trigger;
        }
      } else {
        candidate_trigger = raw_trigger;
        stable_samples = 1U;
      }
    }

    power_mode_t mode = power_control_get_mode();
    if (mode != prev_mode) {
      ESP_LOGI(TAG, "Power mode changed: %d -> %d", (int)prev_mode, (int)mode);
      cooldown_suppressed_logged = false;
      if (mode == POWER_MODE_AUTO) {
        /* Re-evaluate current hardware trigger state on returning to AUTO */
        last_acted_trigger = 0;
      }
      prev_mode = mode;
    }

    /* Expire SMPS NTC cooldown when elapsed */
    if (!relay_on && cooldown_active && now >= cooldown_end_ms) {
      cooldown_active = false;
      cooldown_suppressed_logged = false;
      s_rtc_state.cooldown_was_active = false;
      ESP_LOGI(TAG, "Power-off cooldown complete.");
    }

    /* Unified mode & trigger state machine */
    if (mode == POWER_MODE_FORCE_OFF) {
      off_delay_active = false;
      pending_preset = 0;
      last_acted_trigger = 0;
      if (relay_on) {
        ESP_LOGI(TAG, "Force-off active; disabling amplifier mains relay.");
        deenergize_relay(now, &relay_on, &off_delay_active, &cooldown_active,
                         &cooldown_end_ms, &usb_wait_active, &pending_preset);
      }
    } else if (mode == POWER_MODE_FORCE_ON) {
      off_delay_active = false;
      if (!relay_on) {
        if (cooldown_active) {
          if (!cooldown_suppressed_logged) {
            uint32_t rem = (uint32_t)(cooldown_end_ms - now);
            ESP_LOGW(TAG,
                     "Force-on waiting for power-off cooldown (%" PRIu32
                     " ms remaining).",
                     rem);
            cooldown_suppressed_logged = true;
          }
        } else {
          ESP_LOGI(TAG, "Force-on active; enabling amplifier mains relay.");
          energize_relay(now, &relay_on, &usb_wait_active, &usb_wait_end_ms,
                         &usb_timeout_logged);
        }
      }
    } else {
      /* POWER_MODE_AUTO: follow active-low 12V triggers (GPIO 4/5/6) */
      if (debounced_trigger == 0) {
        last_acted_trigger = 0;
        pending_preset = 0;
        cooldown_suppressed_logged = false;

        if (relay_on) {
          if (!off_delay_active) {
            off_delay_active = true;
            off_delay_end_ms = now + (int64_t)POWER_OFF_DELAY_MS;
            ESP_LOGI(TAG, "No 12V trigger active; starting 10 s off-delay.");
          } else if (now >= off_delay_end_ms) {
            ESP_LOGI(TAG, "10 s off-delay elapsed; powering off amplifier.");
            deenergize_relay(now, &relay_on, &off_delay_active,
                             &cooldown_active, &cooldown_end_ms,
                             &usb_wait_active, &pending_preset);
          }
        }
      } else {
        /* Any asserted trigger immediately cancels a pending off-delay */
        if (off_delay_active) {
          ESP_LOGI(TAG, "12V trigger %u re-asserted; canceling off-delay.",
                   (unsigned)debounced_trigger);
          off_delay_active = false;
        }

        if (!relay_on) {
          if (cooldown_active) {
            if (!cooldown_suppressed_logged) {
              uint32_t rem = (uint32_t)(cooldown_end_ms - now);
              ESP_LOGW(TAG,
                       "Trigger %u active; waiting for cooldown (%" PRIu32
                       " ms remaining).",
                       (unsigned)debounced_trigger, rem);
              cooldown_suppressed_logged = true;
            }
          } else {
            ESP_LOGI(TAG, "Powering on amplifier (12V trigger %u active).",
                     (unsigned)debounced_trigger);
            energize_relay(now, &relay_on, &usb_wait_active, &usb_wait_end_ms,
                           &usb_timeout_logged);
            last_acted_trigger = debounced_trigger;
            if (!blind_test_is_active()) {
              pending_preset = debounced_trigger;
            }
          }
        } else if (debounced_trigger != last_acted_trigger) {
          last_acted_trigger = debounced_trigger;
          if (blind_test_is_active()) {
            ESP_LOGW(TAG,
                     "Ignoring 12V trigger preset %u override during active "
                     "blind test.",
                     (unsigned)debounced_trigger);
          } else {
            pending_preset = debounced_trigger;
          }
        }
      }
    }

    /* Non-blocking USB readiness check & deferred preset application */
    bool usb_ready =
        usb_driver_is_connected() && usb_driver_has_valid_state();
    if (relay_on) {
      if (usb_ready) {
        if (usb_wait_active) {
          ESP_LOGI(TAG, "Amplifier connected and initial state synchronized.");
          usb_wait_active = false;
          usb_timeout_logged = false;
        }
        if (pending_preset != 0) {
          if (blind_test_is_active()) {
            ESP_LOGW(TAG,
                     "Dropping queued trigger preset %u because blind test is "
                     "active.",
                     (unsigned)pending_preset);
            pending_preset = 0;
          } else {
            control_action_t cmd = {
                .action = ACTION_SET_PRESET,
                .value = (int16_t)pending_preset,
            };
            if (usb_driver_enqueue_command(cmd) == ESP_OK) {
              ESP_LOGI(TAG, "Selected preset %u from 12V trigger.",
                       (unsigned)pending_preset);
              pending_preset = 0;
            }
          }
        }
      } else if (usb_wait_active && !usb_timeout_logged &&
                 now >= usb_wait_end_ms) {
        ESP_LOGE(TAG, "Amplifier not detected via USB within 10 s timeout.");
        usb_timeout_logged = true;
      }
    }

    /* Compute current high-level state & remaining countdown timers */
    uint32_t off_delay_rem_ms = 0;
    uint32_t cooldown_rem_ms = 0;
    power_state_t current_state;

    if (!relay_on) {
      if (cooldown_active && now < cooldown_end_ms) {
        cooldown_rem_ms = (uint32_t)(cooldown_end_ms - now);
        current_state = POWER_STATE_COOLDOWN;
      } else {
        current_state = POWER_STATE_OFF;
      }
    } else if (off_delay_active && now < off_delay_end_ms) {
      off_delay_rem_ms = (uint32_t)(off_delay_end_ms - now);
      current_state = POWER_STATE_SHUTTING_DOWN;
    } else if (usb_ready) {
      current_state = POWER_STATE_ON;
    } else {
      current_state = POWER_STATE_POWERING_ON;
    }

    update_cached_status(current_state, relay_on, debounced_trigger,
                         off_delay_rem_ms, cooldown_rem_ms);

    /* Notify immediately on discrete transitions and at 1 Hz during countdowns */
    uint32_t off_sec = (off_delay_rem_ms + 999U) / 1000U;
    uint32_t cool_sec = (cooldown_rem_ms + 999U) / 1000U;

    if (current_state != prev_notified_state ||
        relay_on != prev_notified_relay ||
        debounced_trigger != prev_notified_trigger ||
        mode != prev_notified_mode || off_sec != prev_notified_off_sec ||
        cool_sec != prev_notified_cool_sec) {
      prev_notified_state = current_state;
      prev_notified_relay = relay_on;
      prev_notified_trigger = debounced_trigger;
      prev_notified_mode = mode;
      prev_notified_off_sec = off_sec;
      prev_notified_cool_sec = cool_sec;
      notify_power_changed();
    }
  }
}

void power_control_early_gpio_init(void) {
  /* Pre-set output register low BEFORE enabling GPIO 14 output driver */
  set_relay_level(false);
  gpio_config_t relay_io_conf = {
      .pin_bit_mask = (1ULL << POWER_RELAY_PIN),
      .mode = GPIO_MODE_INPUT_OUTPUT,
      .pull_up_en = GPIO_PULLUP_DISABLE,
      .pull_down_en = GPIO_PULLDOWN_ENABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&relay_io_conf));
  set_relay_level(false);

  esp_reset_reason_t reason = esp_reset_reason();
  bool abnormal_reset =
      (reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT ||
       reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT ||
       reason == ESP_RST_BROWNOUT || reason == ESP_RST_PWR_GLITCH ||
       reason == ESP_RST_CPU_LOCKUP);
  bool warm_active = (reason != ESP_RST_POWERON) &&
                     (s_rtc_state.magic == POWER_RTC_MAGIC) &&
                     (s_rtc_state.relay_was_on || s_rtc_state.cooldown_was_active);

  s_boot_force_cooldown = abnormal_reset || warm_active;
  s_rtc_state.magic = POWER_RTC_MAGIC;
  s_rtc_state.relay_was_on = false;
  s_rtc_state.cooldown_was_active = s_boot_force_cooldown;

  s_status.state =
      s_boot_force_cooldown ? POWER_STATE_COOLDOWN : POWER_STATE_OFF;
  s_status.relay_on = false;
  s_status.cooldown_remaining_ms =
      s_boot_force_cooldown ? POWER_OFF_COOLDOWN_MS : 0U;
}

esp_err_t power_control_init(power_state_change_cb_t on_change, void *cb_ctx) {
  s_power_mutex = xSemaphoreCreateMutexStatic(&s_power_mutex_buf);
  if (s_power_mutex == NULL) {
    return ESP_ERR_NO_MEM;
  }
  s_on_change_cb = on_change;
  s_on_change_ctx = cb_ctx;
  return ESP_OK;
}

esp_err_t power_control_start(UBaseType_t task_prio, BaseType_t core_id) {
  BaseType_t created = xTaskCreatePinnedToCore(
      trigger_monitor_task, "trigger_monitor", 4096, NULL, task_prio,
      &s_trigger_task_hdl, core_id);
  return (created == pdTRUE) ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t power_control_set_mode(power_mode_t mode) {
  if ((int)mode < (int)POWER_MODE_AUTO ||
      (int)mode > (int)POWER_MODE_FORCE_OFF) {
    return ESP_ERR_INVALID_ARG;
  }
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    s_status.mode = mode;
    xSemaphoreGive(s_power_mutex);
  }
  if (s_trigger_task_hdl != NULL) {
    xTaskNotifyGive(s_trigger_task_hdl);
  } else {
    notify_power_changed();
  }
  return ESP_OK;
}

power_mode_t power_control_get_mode(void) {
  power_mode_t mode = POWER_MODE_AUTO;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    mode = s_status.mode;
    xSemaphoreGive(s_power_mutex);
  }
  return mode;
}

void power_control_get_status(power_status_t *out_status) {
  if (out_status == NULL) {
    return;
  }
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    *out_status = s_status;
    out_status->relay_on = power_control_is_powered_on();
    xSemaphoreGive(s_power_mutex);
  } else {
    memset(out_status, 0, sizeof(*out_status));
  }
}

bool power_control_is_powered_on(void) {
  return gpio_get_level(POWER_RELAY_PIN) != 0;
}
