#include "power_control.h"
#include "power_logic.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "blind_test.h"
#include "driver/gpio.h"
#include "driver/gpio_filter.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "usb_driver.h"
#include "web_server.h"
#include "webhook.h"
#include "wifi_manager.h"

/* Timing constants */
#define POWER_OFF_COOLDOWN_MS 3000U
#define POWER_OFF_DELAY_MS 10000U
#define USB_STANDBY_READY_WAIT_MS 7000U
#define USB_STANDBY_SHUTDOWN_TIMEOUT_MS 2000U
#define USB_STANDBY_POST_DETACH_SETTLE_MS 150U
#define USB_CONNECT_TIMEOUT_MS 10000U
#define WAKE_PRESET_SETTLE_MS 1000U
#define PRESET_CONFIRM_TIMEOUT_MS 1500U
#define PRESET_MAX_ATTEMPTS 4U
#define TRIGGER_POLL_INTERVAL_MS 25U
#define TRIGGER_DEBOUNCE_SAMPLES 3U
#define ECO_SLEEP_IDLE_GRACE_MS 60000U
#define VBUS_FAULT_BLANKING_MS 250U
#define VBUS_FAULT_DEBOUNCE_SAMPLES 3U
#define POWER_CRASH_STREAK_RESET_MS 3600000U /* 60 min healthy uptime */

/* NVS storage for persisted power settings */
#define POWER_NVS_NAMESPACE "power_cfg"
#define POWER_NVS_KEY_ECO_SLEEP "eco_sleep"
#define POWER_NVS_KEY_MODE "mode"

/* Persistent noinit guard proving idle standby across clean software/EN resets;
 * cold power-on (invalid guards) or active power/cooldown enforces 3 s settle cooldown. */
static RTC_NOINIT_ATTR power_rtc_guard_t s_rtc_state;
static __NOINIT_ATTR power_rtc_guard_t s_dram_state;
static RTC_NOINIT_ATTR power_crash_guard_t s_rtc_crash_guard;
static __NOINIT_ATTR power_crash_guard_t s_dram_crash_guard;
static bool s_boot_force_cooldown = false;

static void set_persisted_power_guard(bool relay_on, bool cooldown_active) {
  power_rtc_guard_store(&s_rtc_state, relay_on, cooldown_active);
  power_rtc_guard_store(&s_dram_state, relay_on, cooldown_active);
}

static void set_persisted_crash_guard(uint8_t streak, bool lockout) {
  power_crash_guard_store(&s_rtc_crash_guard, streak, lockout);
  power_crash_guard_store(&s_dram_crash_guard, streak, lockout);
}

static const char *TAG = "POWER_CTRL";

static const gpio_num_t k_trigger_pins[3] = {
    POWER_TRIGGER_PIN_PRESET_1,
    POWER_TRIGGER_PIN_PRESET_2,
    POWER_TRIGGER_PIN_PRESET_3,
};

static SemaphoreHandle_t s_power_mutex = NULL;
static StaticSemaphore_t s_power_mutex_buf;
/* Serializes NVS persistence separately from leaf s_power_mutex (lock order:
 * s_power_nvs_mutex -> s_power_mutex; s_power_mutex is never held across NVS). */
static SemaphoreHandle_t s_power_nvs_mutex = NULL;
static StaticSemaphore_t s_power_nvs_mutex_buf;
static TaskHandle_t s_trigger_task_hdl = NULL;
static _Atomic uint32_t s_liveness_count = 0U;
static gpio_glitch_filter_handle_t s_glitch_filters[3] = {NULL, NULL, NULL};
static bool s_glitch_filters_enabled = false;
static esp_pm_lock_handle_t s_no_ls_lock = NULL;
static esp_pm_lock_handle_t s_cpu_max_lock = NULL;
static bool s_pm_locks_held = false;
static esp_timer_handle_t s_crash_streak_timer = NULL;

static power_state_change_cb_t s_on_change_cb = NULL;
static void *s_on_change_ctx = NULL;
static int64_t s_last_activity_ms = 0;
static uint32_t s_activity_seq = 0U;

/* Rev 3.0 USB VBUS power switch (GPIO 21 / U9.EN) coordination state (mutex-guarded) */
static _Atomic bool s_amp_powered_on = false;
static bool s_vbus_host_inhibit = false;
static bool s_vbus_fault_latched = false;
static bool s_vbus_rearm_blanking = false;
static bool s_ota_power_inhibit = false;
static uint32_t s_relay_cycles = 0U;
static uint8_t s_crash_streak = 0U;
static bool s_crash_lockout = false;

static power_status_t s_status = {
    .mode = POWER_MODE_AUTO,
    .state = POWER_STATE_OFF,
    .relay_on = false,
    .vbus_fault = false,
    .crash_lockout = false,
    .eco_sleep_enabled = false,
    .eco_sleep_active = false,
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

static bool load_eco_sleep_from_nvs(void) {
  nvs_handle_t hdl = 0;
  if (nvs_open(POWER_NVS_NAMESPACE, NVS_READONLY, &hdl) != ESP_OK) {
    return false;
  }
  uint8_t val = 0;
  esp_err_t err = nvs_get_u8(hdl, POWER_NVS_KEY_ECO_SLEEP, &val);
  nvs_close(hdl);
  return (err == ESP_OK && val != 0U);
}

static esp_err_t save_eco_sleep_to_nvs(bool enable) {
  nvs_handle_t hdl = 0;
  esp_err_t err = nvs_open(POWER_NVS_NAMESPACE, NVS_READWRITE, &hdl);
  if (err != ESP_OK) {
    return err;
  }
  err = nvs_set_u8(hdl, POWER_NVS_KEY_ECO_SLEEP, enable ? 1U : 0U);
  if (err == ESP_OK) {
    err = nvs_commit(hdl);
  }
  nvs_close(hdl);
  return err;
}

static power_mode_t load_power_mode_from_nvs(void) {
  nvs_handle_t hdl = 0;
  if (nvs_open(POWER_NVS_NAMESPACE, NVS_READONLY, &hdl) != ESP_OK) {
    return POWER_MODE_AUTO;
  }
  uint8_t val = 0U;
  esp_err_t err = nvs_get_u8(hdl, POWER_NVS_KEY_MODE, &val);
  nvs_close(hdl);
  if (err != ESP_OK) {
    return POWER_MODE_AUTO;
  }
  return (power_mode_t)power_mode_from_stored_byte(val);
}

static esp_err_t save_power_mode_to_nvs(power_mode_t mode) {
  nvs_handle_t hdl = 0;
  esp_err_t err = nvs_open(POWER_NVS_NAMESPACE, NVS_READWRITE, &hdl);
  if (err != ESP_OK) {
    return err;
  }
  err = nvs_set_u8(hdl, POWER_NVS_KEY_MODE, (uint8_t)mode);
  if (err == ESP_OK) {
    err = nvs_commit(hdl);
  }
  nvs_close(hdl);
  return err;
}

static void set_active_pm_locks(bool active) {
  if (active && !s_pm_locks_held) {
    if (s_no_ls_lock != NULL) {
      (void)esp_pm_lock_acquire(s_no_ls_lock);
    }
    if (s_cpu_max_lock != NULL) {
      (void)esp_pm_lock_acquire(s_cpu_max_lock);
    }
    s_pm_locks_held = true;
  } else if (!active && s_pm_locks_held) {
    if (s_cpu_max_lock != NULL) {
      (void)esp_pm_lock_release(s_cpu_max_lock);
    }
    if (s_no_ls_lock != NULL) {
      (void)esp_pm_lock_release(s_no_ls_lock);
    }
    s_pm_locks_held = false;
  }
}

static int8_t s_vbus_en_cached_level = -1;

static void set_vbus_en_level(bool on) {
  int8_t target = on ? 1 : 0;
  if (s_vbus_en_cached_level == target) {
    return;
  }
  /* Unlatch pad hold before toggling; re-latch low when OFF so Light Sleep
   * transitions can never glitch GPIO 21 (U9 /VBUS_EN). */
  (void)gpio_hold_dis(POWER_VBUS_EN_PIN);
  gpio_set_level(POWER_VBUS_EN_PIN, (uint32_t)target);
  if (!on) {
    (void)gpio_hold_en(POWER_VBUS_EN_PIN);
  }
  s_vbus_en_cached_level = target;
}

static bool apply_vbus_output_locked(bool amp_on) {
  bool enable =
      power_vbus_should_enable(amp_on, s_vbus_fault_latched, s_vbus_host_inhibit);
  set_vbus_en_level(enable);
  return enable;
}

static uint8_t sample_trigger_pins(int out_levels[3], bool *out_multi_active) {
  int l0 = gpio_get_level(k_trigger_pins[0]);
  int l1 = gpio_get_level(k_trigger_pins[1]);
  int l2 = gpio_get_level(k_trigger_pins[2]);
  if (out_levels != NULL) {
    out_levels[0] = l0;
    out_levels[1] = l1;
    out_levels[2] = l2;
  }
  return power_encode_trigger_priority(l0 == 0, l1 == 0, l2 == 0,
                                       out_multi_active);
}

static void trigger_gpio_isr_handler(void *arg) {
  gpio_num_t pin = (gpio_num_t)(uintptr_t)arg;
  gpio_intr_disable(pin);
  BaseType_t hp_woken = pdFALSE;
  if (s_trigger_task_hdl != NULL) {
    vTaskNotifyGiveFromISR(s_trigger_task_hdl, &hp_woken);
  }
  if (hp_woken == pdTRUE) {
    portYIELD_FROM_ISR();
  }
}

static void set_glitch_filters_enabled(bool enable) {
  if (enable == s_glitch_filters_enabled) {
    return;
  }
  for (size_t i = 0; i < 3; i++) {
    if (s_glitch_filters[i] == NULL) {
      continue;
    }
    if (enable) {
      (void)gpio_glitch_filter_enable(s_glitch_filters[i]);
    } else {
      /* Must disable during standby because ESP-IDF's pin glitch filter holds
       * an internal ESP_PM_NO_LIGHT_SLEEP / ESP_PM_APB_FREQ_MAX lock. */
      (void)gpio_glitch_filter_disable(s_glitch_filters[i]);
    }
  }
  s_glitch_filters_enabled = enable;
}

static bool arm_trigger_standby_wakeups(const int expected_levels[3]) {
  for (size_t i = 0; i < 3; i++) {
    if (gpio_get_level(k_trigger_pins[i]) != expected_levels[i]) {
      return false;
    }
  }

  for (size_t i = 0; i < 3; i++) {
    gpio_num_t pin = k_trigger_pins[i];
    /* Wake on the opposite of each pin's settled level so inactive triggers
     * wake on LOW assertion while a held trigger under FORCE_OFF wakes only
     * when released HIGH (preventing low-level interrupt spin loops). */
    gpio_int_type_t wake_type =
        (expected_levels[i] == 0) ? GPIO_INTR_HIGH_LEVEL : GPIO_INTR_LOW_LEVEL;
    (void)gpio_set_intr_type(pin, wake_type);
    (void)gpio_wakeup_enable(pin, wake_type);
    (void)gpio_intr_enable(pin);
  }

  for (size_t i = 0; i < 3; i++) {
    if (gpio_get_level(k_trigger_pins[i]) != expected_levels[i]) {
      return false;
    }
  }
  return true;
}

static void disarm_trigger_standby_wakeups(void) {
  for (size_t i = 0; i < 3; i++) {
    (void)gpio_intr_disable(k_trigger_pins[i]);
    (void)gpio_wakeup_disable(k_trigger_pins[i]);
  }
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

  for (size_t i = 0; i < 3; i++) {
    gpio_num_t pin = k_trigger_pins[i];
    /* Preserve pull-up & input path across Light Sleep on both RTC (GPIO 1/2)
     * and digital (GPIO 42) trigger pins. */
    (void)gpio_sleep_sel_dis(pin);
    (void)gpio_isr_handler_add(pin, trigger_gpio_isr_handler,
                               (void *)(uintptr_t)pin);

    gpio_pin_glitch_filter_config_t filt_cfg = {
        .clk_src = GLITCH_FILTER_CLK_SRC_DEFAULT,
        .gpio_num = pin,
    };
    (void)gpio_new_pin_glitch_filter(&filt_cfg, &s_glitch_filters[i]);
  }
  set_glitch_filters_enabled(true);
}

static void configure_vbus_fault_gpio(void) {
  /* Active-low open-drain FAULT output from U9 (TPS2553DBVR) with external
   * 10 kOhm pull-up to +3V3 (internal pull-up enabled as backup).
   * Intentionally not configured as a Light Sleep wakeup source. */
  gpio_config_t fault_io_conf = {
      .pin_bit_mask = (1ULL << POWER_VBUS_FAULT_PIN),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&fault_io_conf));
}

static void update_cached_status(power_state_t state, bool relay_on,
                                 bool vbus_fault, bool eco_sleep_active,
                                 uint8_t active_trigger, uint32_t off_delay_ms,
                                 uint32_t cooldown_ms) {
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    s_status.state = state;
    s_status.relay_on = relay_on;
    s_status.vbus_fault = vbus_fault;
    s_status.eco_sleep_active = eco_sleep_active;
    s_status.active_trigger_preset = active_trigger;
    s_status.off_delay_remaining_ms = off_delay_ms;
    s_status.cooldown_remaining_ms = cooldown_ms;
    xSemaphoreGive(s_power_mutex);
  }
}

static int64_t get_last_activity_ms(void) {
  int64_t ts = 0;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    ts = s_last_activity_ms;
    xSemaphoreGive(s_power_mutex);
  }
  return ts;
}

static uint32_t get_activity_seq(void) {
  uint32_t seq = 0U;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    seq = s_activity_seq;
    xSemaphoreGive(s_power_mutex);
  }
  return seq;
}

static void crash_streak_timer_cb(void *arg) {
  (void)arg;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    if (!s_crash_lockout && s_crash_streak > 0U) {
      s_crash_streak = 0U;
      set_persisted_crash_guard(0U, false);
      ESP_LOGI(TAG, "60 min healthy uptime reached; crash reset streak cleared.");
    }
    xSemaphoreGive(s_power_mutex);
  }
}

static bool energize_amp(int64_t now, bool *amp_on, bool *usb_wait_active,
                         int64_t *usb_wait_end_ms, bool *usb_timeout_logged) {
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    if (s_ota_power_inhibit || s_crash_lockout) {
      xSemaphoreGive(s_power_mutex);
      return false;
    }
    set_persisted_power_guard(true, false);
    s_vbus_fault_latched = false;
    s_vbus_host_inhibit = false;
    s_vbus_rearm_blanking = true;
    atomic_store_explicit(&s_amp_powered_on, true, memory_order_release);
    set_vbus_en_level(true);
    s_relay_cycles++;
    xSemaphoreGive(s_power_mutex);
  } else {
    return false;
  }

  set_active_pm_locks(true);
  wifi_manager_set_low_power_standby(false);
  wifi_manager_exit_eco_sleep();
  usb_driver_set_host_enabled(true);
  *amp_on = true;
  *usb_wait_active = true;
  *usb_wait_end_ms = now + (int64_t)USB_CONNECT_TIMEOUT_MS;
  *usb_timeout_logged = false;
  return true;
}

static void deenergize_amp(int64_t now, bool *amp_on, bool *off_delay_active,
                           bool *cooldown_active, int64_t *cooldown_end_ms,
                           bool *usb_wait_active,
                           power_preset_delivery_t *preset_delivery) {
  /* Cut dedicated VBUS switch (GPIO 21) and clear logical power state under
   * s_power_mutex so OTA lock & VBUS recovery observe the transition atomically. */
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    s_vbus_fault_latched = false;
    s_vbus_host_inhibit = false;
    s_vbus_rearm_blanking = false;
    atomic_store_explicit(&s_amp_powered_on, false, memory_order_release);
    set_vbus_en_level(false);
    xSemaphoreGive(s_power_mutex);
  } else {
    atomic_store_explicit(&s_amp_powered_on, false, memory_order_release);
    set_vbus_en_level(false);
  }

  usb_driver_set_host_enabled(false);
  *amp_on = false;
  *off_delay_active = false;
  *cooldown_active = true;
  *cooldown_end_ms = now + (int64_t)POWER_OFF_COOLDOWN_MS;
  *usb_wait_active = false;
  power_preset_delivery_reset(preset_delivery);
  set_persisted_power_guard(false, true);

  if (blind_test_is_active()) {
    (void)blind_test_stop();
  }
}

static void begin_amp_shutdown(int64_t now, const char *reason,
                               bool usb_timed_out,
                               power_usb_shutdown_t *usb_shutdown,
                               bool *amp_on, bool *off_delay_active,
                               bool *cooldown_active, int64_t *cooldown_end_ms,
                               bool *usb_wait_active,
                               power_preset_delivery_t *preset_delivery) {
  *off_delay_active = false;
  *usb_wait_active = false;
  power_preset_delivery_reset(preset_delivery);

  /* If VBUS is already latched off by a U9 overcurrent/thermal fault, USB
   * cannot deliver OUT 0x08 0x00; finish powering off immediately. */
  if (power_control_has_vbus_fault()) {
    ESP_LOGW(TAG, "%s; VBUS fault latched, disabling USB power immediately.",
             reason);
    power_usb_shutdown_reset(usb_shutdown);
    deenergize_amp(now, amp_on, off_delay_active, cooldown_active,
                   cooldown_end_ms, usb_wait_active, preset_delivery);
    return;
  }

  /* Request USB standby (OUT 0x08 0x00) before dropping VBUS so the Master
   * FusionAmp transmits POWER OFF to linked Slave speakers and enters standby
   * cleanly. */
  if (usb_driver_request_standby() == ESP_OK) {
    power_usb_shutdown_start(usb_shutdown, now,
                             USB_STANDBY_SHUTDOWN_TIMEOUT_MS);
    ESP_LOGI(TAG,
             "%s; requested USB standby for Master & Slaves, waiting up to "
             "%u ms for USB detach before disabling VBUS.",
             reason, (unsigned)USB_STANDBY_SHUTDOWN_TIMEOUT_MS);
    return;
  }

  /* If the initial 10 s USB connect timeout already elapsed with no amplifier
   * attached (e.g. cable unplugged or rear mains switch off), skip WAIT_READY
   * and disable VBUS immediately. */
  if (usb_timed_out && !usb_driver_is_connected()) {
    ESP_LOGW(TAG,
             "%s; amplifier never connected on USB, disabling VBUS immediately.",
             reason);
    power_usb_shutdown_reset(usb_shutdown);
    deenergize_amp(now, amp_on, off_delay_active, cooldown_active,
                   cooldown_end_ms, usb_wait_active, preset_delivery);
    return;
  }

  /* On relay-less hardware, dropping VBUS while USB is still waking/settling
   * would leave Master & Slaves ON. Hold VBUS HIGH for a bounded window so
   * OUT 0x08 0x00 is sent as soon as USB settles. */
  power_usb_shutdown_start_wait_ready(usb_shutdown, now,
                                      USB_STANDBY_READY_WAIT_MS);
  ESP_LOGI(TAG,
           "%s; USB still waking/settling, holding VBUS up to %u ms to send "
           "standby command.",
           reason, (unsigned)USB_STANDBY_READY_WAIT_MS);
}

static void trigger_monitor_task(void *arg) {
  (void)arg;
  ESP_LOGI(TAG, "Power & trigger monitor task started.");

  set_active_pm_locks(true);
  configure_trigger_gpios();
  configure_vbus_fault_gpio();

  bool wdt_subscribed = false;
  if (esp_task_wdt_add(NULL) == ESP_OK) {
    wdt_subscribed = true;
  } else {
    ESP_LOGW(TAG, "Failed to subscribe trigger_monitor to TWDT.");
  }

  int64_t start_ms = now_ms();
  int64_t last_sample_ms = start_ms;
  int64_t last_standby_entry_ms = start_ms;
  int64_t eco_entered_at_ms = 0;
  uint32_t eco_activity_seq = 0U;

  bool multi_active = false;
  int sampled_levels[3] = {1, 1, 1};
  uint8_t raw_boot = sample_trigger_pins(sampled_levels, &multi_active);
  /* Require full 3-sample debounce before acting on an active trigger at boot
   * so an optocoupler power-up glitch cannot wake the amplifier. */
  uint8_t debounced_trigger = 0U;
  uint8_t candidate_trigger = raw_boot;
  uint8_t stable_samples = (raw_boot == 0U) ? TRIGGER_DEBOUNCE_SAMPLES : 1U;
  uint8_t debounced_hook_mask = 0U;
  uint8_t candidate_hook_mask = power_trigger_mask_from_levels(sampled_levels);
  uint8_t hook_stable_samples =
      (candidate_hook_mask == 0U) ? TRIGGER_DEBOUNCE_SAMPLES : 1U;
  bool multi_trigger_logged = false;

  bool amp_on = power_control_is_powered_on();
  usb_driver_set_host_enabled(amp_on);
  bool cooldown_active = s_boot_force_cooldown;
  int64_t cooldown_end_ms =
      cooldown_active ? (start_ms + (int64_t)POWER_OFF_COOLDOWN_MS) : 0;
  bool off_delay_active = false;
  int64_t off_delay_end_ms = 0;
  power_usb_shutdown_t usb_shutdown;
  power_usb_shutdown_reset(&usb_shutdown);
  bool usb_wait_active = false;
  int64_t usb_wait_end_ms = 0;
  bool usb_timeout_logged = false;
  bool cooldown_suppressed_logged = false;
  bool ota_suppressed_logged = false;
  bool eco_sleep_active = false;
  bool immediate_rescan = true;
  power_vbus_fault_state_t vbus_fault_state;
  power_vbus_fault_init(&vbus_fault_state);
  power_wake_preset_gate_t wake_preset_gate;
  power_wake_preset_gate_reset(&wake_preset_gate);
  power_preset_delivery_t preset_delivery;
  power_preset_delivery_reset(&preset_delivery);

  uint8_t last_acted_trigger = 0;
  power_mode_t prev_mode = power_control_get_mode();
  bool prev_eco_cfg = power_control_get_eco_sleep();

  power_state_t prev_notified_state =
      cooldown_active ? POWER_STATE_COOLDOWN : POWER_STATE_OFF;
  bool prev_notified_amp_on = amp_on;
  bool prev_notified_vbus_fault = false;
  bool prev_notified_lockout = power_control_is_crash_locked_out();
  bool prev_notified_eco_cfg = prev_eco_cfg;
  bool prev_notified_eco_act = false;
  uint8_t prev_notified_trigger = debounced_trigger;
  power_mode_t prev_notified_mode = prev_mode;
  uint32_t prev_notified_off_sec = 0;
  uint32_t prev_notified_cool_sec =
      cooldown_active ? (POWER_OFF_COOLDOWN_MS / 1000U) : 0U;

  if (cooldown_active) {
    ESP_LOGW(TAG, "Reset detected after active power/cooldown; enforcing "
                  "3 s USB settle cooldown.");
  }

  while (1) {
    if (!immediate_rescan) {
      (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TRIGGER_POLL_INTERVAL_MS));
    }
    immediate_rescan = false;

    atomic_fetch_add_explicit(&s_liveness_count, 1U, memory_order_relaxed);

    if (wdt_subscribed) {
      (void)esp_task_wdt_reset();
    }

    int64_t now = now_ms();

    /* Sample & debounce active-low optocoupler inputs on poll ticks or wake */
    bool sample_tick =
        ((now - last_sample_ms) >= (int64_t)(TRIGGER_POLL_INTERVAL_MS - 5U));
    if (sample_tick) {
      last_sample_ms = now;
      bool raw_multi = false;
      uint8_t raw_trigger = sample_trigger_pins(sampled_levels, &raw_multi);

      if (raw_multi && !multi_trigger_logged) {
        ESP_LOGW(TAG, "Multiple 12V trigger inputs asserted simultaneously; "
                      "prioritizing lowest preset number.");
        multi_trigger_logged = true;
      } else if (!raw_multi) {
        multi_trigger_logged = false;
      }

      (void)power_debounce_step(raw_trigger, TRIGGER_DEBOUNCE_SAMPLES,
                                &debounced_trigger, &candidate_trigger,
                                &stable_samples);

      uint8_t prev_hook_mask = debounced_hook_mask;
      uint8_t raw_hook_mask = power_trigger_mask_from_levels(sampled_levels);
      (void)power_debounce_step(raw_hook_mask, TRIGGER_DEBOUNCE_SAMPLES,
                                &debounced_hook_mask, &candidate_hook_mask,
                                &hook_stable_samples);
      if (debounced_hook_mask != prev_hook_mask) {
        uint8_t cleared_mask =
            (uint8_t)(prev_hook_mask & ~debounced_hook_mask);
        uint8_t set_mask = (uint8_t)(debounced_hook_mask & ~prev_hook_mask);
        for (uint8_t i = 0U; i < 3U; i++) {
          if ((cleared_mask & (uint8_t)(1U << i)) != 0U) {
            webhook_notify_trigger((uint8_t)(i + 1U), false);
          }
        }
        for (uint8_t i = 0U; i < 3U; i++) {
          if ((set_mask & (uint8_t)(1U << i)) != 0U) {
            webhook_notify_trigger((uint8_t)(i + 1U), true);
          }
        }
      }
    }

    power_mode_t mode = power_control_get_mode();
    bool crash_lockout = power_control_is_crash_locked_out();
    power_mode_t eff_mode = crash_lockout ? POWER_MODE_FORCE_OFF : mode;
    bool eco_cfg = power_control_get_eco_sleep();
    bool ota_active = web_server_is_ota_in_progress();
    if (!ota_active) {
      ota_suppressed_logged = false;
    }
    if (mode != prev_mode) {
      ESP_LOGI(TAG, "Power mode changed: %d -> %d", (int)prev_mode, (int)mode);
      cooldown_suppressed_logged = false;
      ota_suppressed_logged = false;
      last_standby_entry_ms = now;
      if (mode == POWER_MODE_AUTO) {
        /* Re-evaluate current hardware trigger state on returning to AUTO */
        last_acted_trigger = 0;
      }
      prev_mode = mode;
    }
    if (eco_cfg != prev_eco_cfg) {
      last_standby_entry_ms = now;
      prev_eco_cfg = eco_cfg;
    }

    /* Expire USB VBUS settle cooldown when elapsed */
    if (!amp_on && cooldown_active && now >= cooldown_end_ms) {
      cooldown_active = false;
      cooldown_suppressed_logged = false;
      set_persisted_power_guard(false, false);
      last_standby_entry_ms = now;
      ESP_LOGI(TAG, "USB settle cooldown complete; entering low-power standby.");
    }

    /* Before OUT 0x08 0x00 has been sent (WAIT_READY), an explicit return to
     * Force On or an active Auto trigger cancels the pending shutdown cleanly;
     * once OUT 0x08 0x00 has been sent, always finish disabling VBUS so a
     * sleeping amp is never left stranded with VBUS HIGH. */
    if (amp_on && usb_shutdown.active && !usb_shutdown.standby_sent &&
        ((eff_mode == POWER_MODE_FORCE_ON) ||
         (eff_mode == POWER_MODE_AUTO && debounced_trigger != 0U))) {
      ESP_LOGI(TAG, "Power-on requested before USB standby was sent; canceling "
                    "pending shutdown.");
      power_usb_shutdown_reset(&usb_shutdown);
      usb_wait_active =
          !(usb_driver_is_connected() && usb_driver_has_valid_state());
      if (usb_wait_active) {
        usb_wait_end_ms = now + (int64_t)USB_CONNECT_TIMEOUT_MS;
        usb_timeout_logged = false;
      }
    }

    /* Complete an in-flight USB standby shutdown before processing new modes */
    if (amp_on && usb_shutdown.active) {
      off_delay_active = false;
      power_preset_delivery_reset(&preset_delivery);
      if (!usb_shutdown.standby_sent) {
        if (power_control_has_vbus_fault()) {
          ESP_LOGW(TAG, "VBUS fault asserted during standby wait; disabling "
                        "USB power immediately.");
          power_usb_shutdown_reset(&usb_shutdown);
          deenergize_amp(now, &amp_on, &off_delay_active, &cooldown_active,
                         &cooldown_end_ms, &usb_wait_active, &preset_delivery);
        } else if (usb_driver_request_standby() == ESP_OK) {
          power_usb_shutdown_mark_sent(&usb_shutdown, now,
                                       USB_STANDBY_SHUTDOWN_TIMEOUT_MS);
          ESP_LOGI(TAG,
                   "USB ready during shutdown; requested USB standby for Master "
                   "& Slaves, waiting up to %u ms for detach.",
                   (unsigned)USB_STANDBY_SHUTDOWN_TIMEOUT_MS);
        } else {
          power_usb_shutdown_result_t res = power_usb_shutdown_step(
              &usb_shutdown, usb_driver_is_connected(), now,
              USB_STANDBY_POST_DETACH_SETTLE_MS);
          if (res == POWER_USB_SHUTDOWN_READY_TIMEOUT) {
            ESP_LOGW(TAG,
                     "USB not ready within %u ms during shutdown; disabling "
                     "VBUS without standby confirmation.",
                     (unsigned)USB_STANDBY_READY_WAIT_MS);
            deenergize_amp(now, &amp_on, &off_delay_active, &cooldown_active,
                           &cooldown_end_ms, &usb_wait_active,
                           &preset_delivery);
          }
        }
      } else {
        power_usb_shutdown_result_t res = power_usb_shutdown_step(
            &usb_shutdown, usb_driver_is_connected(), now,
            USB_STANDBY_POST_DETACH_SETTLE_MS);
        if (res != POWER_USB_SHUTDOWN_PENDING) {
          if (res == POWER_USB_SHUTDOWN_DONE_DETACHED) {
            ESP_LOGI(TAG, "USB detached after standby; disabling USB VBUS.");
          } else {
            ESP_LOGW(TAG,
                     "USB standby detach timed out (%u ms); disabling USB VBUS.",
                     (unsigned)USB_STANDBY_SHUTDOWN_TIMEOUT_MS);
          }
          deenergize_amp(now, &amp_on, &off_delay_active, &cooldown_active,
                         &cooldown_end_ms, &usb_wait_active, &preset_delivery);
        }
      }
    } else if (eff_mode == POWER_MODE_FORCE_OFF) {
      off_delay_active = false;
      power_preset_delivery_reset(&preset_delivery);
      last_acted_trigger = 0;
      if (amp_on) {
        begin_amp_shutdown(now, "Force-off active", usb_timeout_logged,
                           &usb_shutdown, &amp_on, &off_delay_active,
                           &cooldown_active, &cooldown_end_ms, &usb_wait_active,
                           &preset_delivery);
      }
    } else if (eff_mode == POWER_MODE_FORCE_ON) {
      off_delay_active = false;
      power_preset_delivery_reset(&preset_delivery);
      if (!amp_on) {
        if (ota_active) {
          if (!ota_suppressed_logged) {
            ESP_LOGW(TAG, "Force-on deferred while OTA update is in progress.");
            ota_suppressed_logged = true;
          }
        } else if (cooldown_active) {
          if (!cooldown_suppressed_logged) {
            uint32_t rem = (uint32_t)(cooldown_end_ms - now);
            ESP_LOGW(TAG,
                     "Force-on waiting for USB settle cooldown (%" PRIu32
                     " ms remaining).",
                     rem);
            cooldown_suppressed_logged = true;
          }
        } else {
          if (energize_amp(now, &amp_on, &usb_wait_active, &usb_wait_end_ms,
                           &usb_timeout_logged)) {
            ESP_LOGI(TAG, "Force-on active; enabling USB VBUS to wake amplifier.");
            eco_sleep_active = false;
          } else if (!ota_suppressed_logged) {
            ESP_LOGW(TAG, "Force-on deferred while OTA update is in progress.");
            ota_suppressed_logged = true;
          }
        }
      }
    } else {
      /* POWER_MODE_AUTO: follow active-low 12V triggers (GPIO 1/2/42) */
      if (debounced_trigger == 0) {
        last_acted_trigger = 0;
        power_preset_delivery_reset(&preset_delivery);
        cooldown_suppressed_logged = false;

        if (amp_on) {
          if (!off_delay_active) {
            off_delay_active = true;
            off_delay_end_ms = now + (int64_t)POWER_OFF_DELAY_MS;
            ESP_LOGI(TAG, "No 12V trigger active; starting 10 s off-delay.");
          } else if (now >= off_delay_end_ms) {
            begin_amp_shutdown(now, "10 s off-delay elapsed",
                               usb_timeout_logged, &usb_shutdown, &amp_on,
                               &off_delay_active, &cooldown_active,
                               &cooldown_end_ms, &usb_wait_active,
                               &preset_delivery);
          }
        }
      } else {
        /* Any asserted trigger immediately cancels a pending off-delay */
        if (off_delay_active) {
          ESP_LOGI(TAG, "12V trigger %u re-asserted; canceling off-delay.",
                   (unsigned)debounced_trigger);
          off_delay_active = false;
        }

        if (!amp_on) {
          if (ota_active) {
            if (!ota_suppressed_logged) {
              ESP_LOGW(TAG,
                       "Trigger %u deferred while OTA update is in progress.",
                       (unsigned)debounced_trigger);
              ota_suppressed_logged = true;
            }
          } else if (cooldown_active) {
            if (!cooldown_suppressed_logged) {
              uint32_t rem = (uint32_t)(cooldown_end_ms - now);
              ESP_LOGW(TAG,
                       "Trigger %u active; waiting for cooldown (%" PRIu32
                       " ms remaining).",
                       (unsigned)debounced_trigger, rem);
              cooldown_suppressed_logged = true;
            }
          } else {
            if (energize_amp(now, &amp_on, &usb_wait_active, &usb_wait_end_ms,
                             &usb_timeout_logged)) {
              ESP_LOGI(TAG, "Waking amplifier via USB VBUS (12V trigger %u active).",
                       (unsigned)debounced_trigger);
              eco_sleep_active = false;
              last_acted_trigger = debounced_trigger;
              if (!blind_test_is_active()) {
                power_preset_delivery_arm(&preset_delivery, debounced_trigger);
              }
            } else if (!ota_suppressed_logged) {
              ESP_LOGW(TAG,
                       "Trigger %u deferred while OTA update is in progress.",
                       (unsigned)debounced_trigger);
              ota_suppressed_logged = true;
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
            power_preset_delivery_arm(&preset_delivery, debounced_trigger);
          }
        }
      }
    }

    /* Drive dedicated USB VBUS switch (GPIO 21 / U9.EN) and monitor active-low
     * /VBUS_FLT_N on GPIO 13. On a debounced fault, latch GPIO 21 LOW immediately
     * until amplifier power transitions OFF. */
    bool vbus_monitor_active = false;
    bool rearm_blanking = false;
    if (s_power_mutex != NULL &&
        xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
      if (s_vbus_rearm_blanking) {
        rearm_blanking = true;
        s_vbus_rearm_blanking = false;
      }
      bool vbus_en_now = apply_vbus_output_locked(amp_on);
      vbus_monitor_active = amp_on && (vbus_en_now || s_vbus_fault_latched);
      xSemaphoreGive(s_power_mutex);
    } else {
      vbus_monitor_active = amp_on;
    }

    if (rearm_blanking) {
      power_vbus_fault_rearm_blanking(&vbus_fault_state, now);
    }

    if (sample_tick || vbus_monitor_active != vbus_fault_state.relay_was_on) {
      bool raw_vbus_fault =
          vbus_monitor_active && (gpio_get_level(POWER_VBUS_FAULT_PIN) == 0);
      power_vbus_fault_event_t fault_ev = power_vbus_fault_step_ex(
          &vbus_fault_state, vbus_monitor_active, raw_vbus_fault, now,
          VBUS_FAULT_BLANKING_MS, VBUS_FAULT_DEBOUNCE_SAMPLES, true);
      if (fault_ev == POWER_VBUS_FAULT_EVENT_ASSERTED) {
        if (s_power_mutex != NULL &&
            xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
          s_vbus_fault_latched = true;
          (void)apply_vbus_output_locked(amp_on);
          xSemaphoreGive(s_power_mutex);
        } else {
          set_vbus_en_level(false);
        }
        ESP_LOGE(TAG,
                 "USB VBUS overcurrent/thermal fault detected (GPIO %d low); "
                 "latching GPIO %d (U9 VBUS_EN) OFF until power-cycle.",
                 (int)POWER_VBUS_FAULT_PIN, (int)POWER_VBUS_EN_PIN);
      } else if (fault_ev == POWER_VBUS_FAULT_EVENT_CLEARED) {
        ESP_LOGI(TAG, "USB VBUS fault latch cleared (amp off).");
      }
    }

    /* Non-blocking USB readiness check & confirmed trigger preset delivery */
    bool usb_connected = usb_driver_is_connected();
    bool usb_ready = usb_connected && usb_driver_has_valid_state();
    bool amp_active = amp_on && !usb_shutdown.active;
    bool wake_preset_ready = power_wake_preset_gate_step(
        &wake_preset_gate, amp_active, usb_ready, now, WAKE_PRESET_SETTLE_MS);
    if (amp_active) {
      if (usb_ready) {
        if (usb_wait_active) {
          ESP_LOGI(TAG, "Amplifier connected and initial state synchronized.");
          usb_wait_active = false;
          usb_timeout_logged = false;
        }
      } else if (usb_wait_active && !usb_timeout_logged &&
                 now >= usb_wait_end_ms) {
        ESP_LOGE(TAG, "Amplifier not detected via USB within 10 s timeout.");
        usb_timeout_logged = true;
      }
    }

    uint8_t active_preset = 0U;
    bool blind_active = false;
    if (preset_delivery.target_preset != 0U) {
      blind_active = blind_test_is_active();
      if (usb_ready && !blind_active) {
        active_preset = (uint8_t)usb_driver_get_active_preset();
      }
    }
    uint8_t target_preset = preset_delivery.target_preset;
    bool was_dispatched = preset_delivery.dispatched;
    uint8_t prev_attempts = preset_delivery.attempts;
    power_preset_action_t preset_act = power_preset_delivery_step(
        &preset_delivery, amp_active, usb_ready, wake_preset_ready,
        blind_active, active_preset, now, PRESET_CONFIRM_TIMEOUT_MS,
        PRESET_MAX_ATTEMPTS);
    if (preset_act == POWER_PRESET_ACTION_DROP_BLIND) {
      ESP_LOGW(TAG,
               "Dropping queued trigger preset %u because blind test is "
               "active.",
               (unsigned)target_preset);
    } else if (preset_act == POWER_PRESET_ACTION_CONFIRMED) {
      if (was_dispatched || prev_attempts > 0U) {
        ESP_LOGI(TAG, "Confirmed preset %u from 12V trigger.",
                 (unsigned)target_preset);
      } else {
        ESP_LOGI(TAG, "Amplifier already on trigger preset %u.",
                 (unsigned)target_preset);
      }
    } else if (preset_act == POWER_PRESET_ACTION_GIVE_UP) {
      ESP_LOGW(TAG,
               "Trigger preset %u not confirmed after %u attempts; giving up.",
               (unsigned)target_preset, (unsigned)PRESET_MAX_ATTEMPTS);
    } else if (preset_act == POWER_PRESET_ACTION_SEND) {
      control_action_t cmd = {
          .action = ACTION_SET_PRESET,
          .value = (int16_t)target_preset,
      };
      if (usb_driver_enqueue_command(cmd) == ESP_OK) {
        power_preset_delivery_mark_sent(&preset_delivery, now);
        ESP_LOGI(TAG, "Selected preset %u from 12V trigger (attempt %u/%u).",
                 (unsigned)target_preset, (unsigned)preset_delivery.attempts,
                 (unsigned)PRESET_MAX_ATTEMPTS);
      }
    }

    /* Compute current high-level state & remaining countdown timers */
    uint32_t off_delay_rem_ms = 0;
    uint32_t cooldown_rem_ms = 0;
    power_state_t current_state;

    if (!amp_on) {
      if (cooldown_active && now < cooldown_end_ms) {
        cooldown_rem_ms = (uint32_t)(cooldown_end_ms - now);
        current_state = POWER_STATE_COOLDOWN;
      } else {
        current_state = POWER_STATE_OFF;
      }
    } else if (usb_shutdown.active) {
      current_state = POWER_STATE_SHUTTING_DOWN;
    } else if (off_delay_active && now < off_delay_end_ms) {
      off_delay_rem_ms = (uint32_t)(off_delay_end_ms - now);
      current_state = POWER_STATE_SHUTTING_DOWN;
    } else if (usb_ready) {
      current_state = POWER_STATE_ON;
    } else {
      current_state = POWER_STATE_POWERING_ON;
    }

    /* Manage active vs low-power standby transitions */
    if (current_state != POWER_STATE_OFF) {
      set_active_pm_locks(true);
      wifi_manager_set_low_power_standby(false);
      if (eco_sleep_active) {
        eco_sleep_active = false;
        wifi_manager_exit_eco_sleep();
      }
      last_standby_entry_ms = now;
    } else if (eco_sleep_active) {
      int64_t act_ms = get_last_activity_ms();
      if (!eco_cfg || mode != POWER_MODE_AUTO || act_ms > eco_entered_at_ms ||
          get_activity_seq() != eco_activity_seq) {
        eco_sleep_active = false;
        last_standby_entry_ms = now;
        wifi_manager_exit_eco_sleep();
      }
    }

    update_cached_status(current_state, amp_on, vbus_fault_state.active,
                         eco_sleep_active, debounced_trigger, off_delay_rem_ms,
                         cooldown_rem_ms);

    /* Notify immediately on discrete transitions and at 1 Hz during countdowns */
    uint32_t off_sec = (off_delay_rem_ms + 999U) / 1000U;
    uint32_t cool_sec = (cooldown_rem_ms + 999U) / 1000U;

    if (current_state != prev_notified_state ||
        amp_on != prev_notified_amp_on ||
        vbus_fault_state.active != prev_notified_vbus_fault ||
        crash_lockout != prev_notified_lockout ||
        eco_cfg != prev_notified_eco_cfg ||
        eco_sleep_active != prev_notified_eco_act ||
        debounced_trigger != prev_notified_trigger ||
        mode != prev_notified_mode || off_sec != prev_notified_off_sec ||
        cool_sec != prev_notified_cool_sec) {
      prev_notified_state = current_state;
      prev_notified_amp_on = amp_on;
      prev_notified_vbus_fault = vbus_fault_state.active;
      prev_notified_lockout = crash_lockout;
      prev_notified_eco_cfg = eco_cfg;
      prev_notified_eco_act = eco_sleep_active;
      prev_notified_trigger = debounced_trigger;
      prev_notified_mode = mode;
      prev_notified_off_sec = off_sec;
      prev_notified_cool_sec = cool_sec;
      notify_power_changed();
    }

    /* Park in zero-polling event-driven Light Sleep when settled in OFF */
    bool can_park_standby =
        (current_state == POWER_STATE_OFF) &&
        !ota_active &&
        (stable_samples >= TRIGGER_DEBOUNCE_SAMPLES) &&
        (hook_stable_samples >= TRIGGER_DEBOUNCE_SAMPLES) &&
        (eff_mode != POWER_MODE_FORCE_ON) &&
        (eff_mode != POWER_MODE_AUTO || debounced_trigger == 0U);

    if (can_park_standby) {
      int current_levels[3] = {
          gpio_get_level(k_trigger_pins[0]),
          gpio_get_level(k_trigger_pins[1]),
          gpio_get_level(k_trigger_pins[2]),
      };
      int expected_levels[3] = {1, 1, 1};
      if (!power_compute_standby_expected_levels(
              eff_mode == POWER_MODE_AUTO, debounced_trigger, sampled_levels,
              current_levels, expected_levels)) {
        last_sample_ms = now_ms() - (int64_t)TRIGGER_POLL_INTERVAL_MS;
        immediate_rescan = true;
        continue;
      }

      uint32_t pre_eco_seq = get_activity_seq();
      int64_t act_ms = get_last_activity_ms();
      int64_t idle_since_ms =
          (act_ms > last_standby_entry_ms) ? act_ms : last_standby_entry_ms;
      int64_t idle_elapsed_ms = now - idle_since_ms;

      /* Prepare radio-off Eco Trigger Sleep once 60 s idle grace elapses.
       * Defer wifi_manager_enter_eco_sleep() until after the final standby
       * level & OTA check so a trigger or OTA arriving during the flush/close
       * window never suspends Wi-Fi on an aborted standby entry. */
      bool eco_entry_pending = false;
      if (eco_cfg && !eco_sleep_active && !crash_lockout &&
          eff_mode == POWER_MODE_AUTO &&
          idle_elapsed_ms >= (int64_t)ECO_SLEEP_IDLE_GRACE_MS) {
        if (wifi_manager_can_eco_sleep() &&
            get_activity_seq() == pre_eco_seq) {
          eco_sleep_active = true;
          eco_entered_at_ms = now;
          eco_activity_seq = pre_eco_seq;
          prev_notified_eco_act = true;
          update_cached_status(current_state, amp_on, false, true,
                               debounced_trigger, 0U, 0U);
          notify_power_changed();
          web_server_flush_for_eco_sleep();

          bool trigger_asserted =
              (gpio_get_level(k_trigger_pins[0]) == 0) ||
              (gpio_get_level(k_trigger_pins[1]) == 0) ||
              (gpio_get_level(k_trigger_pins[2]) == 0);
          bool still_eco_ok = !trigger_asserted &&
                              !web_server_is_ota_in_progress() &&
                              !power_control_is_crash_locked_out() &&
                              (power_control_get_mode() == POWER_MODE_AUTO) &&
                              power_control_get_eco_sleep() &&
                              (get_activity_seq() == eco_activity_seq) &&
                              wifi_manager_can_eco_sleep();
          if (still_eco_ok) {
            web_server_close_all_clients();
            eco_entry_pending = true;
          } else {
            eco_sleep_active = false;
            prev_notified_eco_act = false;
            last_standby_entry_ms = now_ms();
            idle_since_ms = last_standby_entry_ms;
            update_cached_status(current_state, amp_on, false, false,
                                 debounced_trigger, 0U, 0U);
            notify_power_changed();
          }
        } else {
          last_standby_entry_ms = now;
          idle_since_ms = now;
        }
      }

      /* Re-verify pin levels & OTA state after any Eco Sleep prep wait so a
       * trigger or OTA starting during the 60..80 ms flush/close window aborts
       * both Eco Sleep and Light Sleep entry cleanly. */
      current_levels[0] = gpio_get_level(k_trigger_pins[0]);
      current_levels[1] = gpio_get_level(k_trigger_pins[1]);
      current_levels[2] = gpio_get_level(k_trigger_pins[2]);
      bool ota_now = web_server_is_ota_in_progress();
      if (!power_compute_standby_expected_levels(
              eff_mode == POWER_MODE_AUTO, debounced_trigger, sampled_levels,
              current_levels, expected_levels) ||
          ota_now) {
        if (eco_entry_pending || (eco_sleep_active && ota_now)) {
          wifi_manager_exit_eco_sleep();
          eco_sleep_active = false;
          prev_notified_eco_act = false;
          last_standby_entry_ms = now_ms();
          update_cached_status(current_state, amp_on, false, false,
                               debounced_trigger, 0U, 0U);
          notify_power_changed();
        }
        last_sample_ms = now_ms() - (int64_t)TRIGGER_POLL_INTERVAL_MS;
        immediate_rescan = true;
        continue;
      }

      if (eco_entry_pending) {
        bool post_close_ok =
            !power_control_is_crash_locked_out() &&
            (power_control_get_mode() == POWER_MODE_AUTO) &&
            power_control_get_eco_sleep() &&
            (get_activity_seq() == eco_activity_seq) &&
            (wifi_manager_enter_eco_sleep() == ESP_OK);
        if (!post_close_ok) {
          wifi_manager_exit_eco_sleep();
          eco_sleep_active = false;
          prev_notified_eco_act = false;
          last_standby_entry_ms = now_ms();
          idle_since_ms = last_standby_entry_ms;
          update_cached_status(current_state, amp_on, false, false,
                               debounced_trigger, 0U, 0U);
          notify_power_changed();
        }
      }

      wifi_manager_set_low_power_standby(true);

      if (wdt_subscribed) {
        (void)esp_task_wdt_delete(NULL);
        wdt_subscribed = false;
      }

      set_glitch_filters_enabled(false);
      set_active_pm_locks(false);

      if (arm_trigger_standby_wakeups(expected_levels)) {
        TickType_t sleep_ticks = portMAX_DELAY;
        if (eco_sleep_active && get_activity_seq() != eco_activity_seq) {
          sleep_ticks = 0;
        } else if (eco_cfg && !eco_sleep_active && !crash_lockout &&
                   eff_mode == POWER_MODE_AUTO) {
          int64_t rem_ms =
              (int64_t)ECO_SLEEP_IDLE_GRACE_MS - (now_ms() - idle_since_ms);
          if (rem_ms <= 0) {
            sleep_ticks = 1;
          } else {
            sleep_ticks = pdMS_TO_TICKS((uint32_t)rem_ms);
            if (sleep_ticks == 0) {
              sleep_ticks = 1;
            }
          }
        }
        (void)ulTaskNotifyTake(pdTRUE, sleep_ticks);
      }

      disarm_trigger_standby_wakeups();
      set_active_pm_locks(true);
      set_glitch_filters_enabled(true);

      if (!wdt_subscribed && esp_task_wdt_add(NULL) == ESP_OK) {
        wdt_subscribed = true;
      }

      /* Sample trigger pins immediately on wakeup without an extra 25 ms wait */
      last_sample_ms = now_ms() - (int64_t)TRIGGER_POLL_INTERVAL_MS;
      immediate_rescan = true;
    }
  }
}

void power_control_early_gpio_init(void) {
  /* Pre-set output register low and enable GPIO 21 (U9 /VBUS_EN) output driver
   * BEFORE releasing any warm-reset pad hold so VBUS_EN transitions directly
   * from held-low to driven-low without ever floating. */
  gpio_set_level(POWER_VBUS_EN_PIN, 0);
  gpio_config_t out_io_conf = {
      .pin_bit_mask = (1ULL << POWER_VBUS_EN_PIN),
      .mode = GPIO_MODE_INPUT_OUTPUT,
      .pull_up_en = GPIO_PULLUP_DISABLE,
      .pull_down_en = GPIO_PULLDOWN_ENABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&out_io_conf));
  gpio_set_level(POWER_VBUS_EN_PIN, 0);
  (void)gpio_hold_dis(POWER_VBUS_EN_PIN);
  gpio_set_level(POWER_VBUS_EN_PIN, 0);
  (void)gpio_sleep_sel_dis(POWER_VBUS_EN_PIN);
  (void)gpio_hold_en(POWER_VBUS_EN_PIN);
  s_vbus_en_cached_level = 0;
  atomic_store_explicit(&s_amp_powered_on, false, memory_order_release);

  esp_reset_reason_t reason = esp_reset_reason();
  bool abnormal_reset =
      (reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT ||
       reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT ||
       reason == ESP_RST_BROWNOUT || reason == ESP_RST_PWR_GLITCH ||
       reason == ESP_RST_CPU_LOCKUP);
  /* Enforce the 3 s USB VBUS settle cooldown on every cold power-on (wiped
   * noinit guards), abnormal reset, or reset while power/cooldown was active.
   * Only an intact guard proving idle standby skips the boot cooldown. */
  s_boot_force_cooldown =
      power_boot_cooldown_required(&s_rtc_state, &s_dram_state, abnormal_reset);
  set_persisted_power_guard(false, s_boot_force_cooldown);

  power_crash_evaluate_boot(&s_rtc_crash_guard, &s_dram_crash_guard,
                            abnormal_reset, &s_crash_streak, &s_crash_lockout);
  set_persisted_crash_guard(s_crash_streak, s_crash_lockout);

  s_status.state =
      s_boot_force_cooldown ? POWER_STATE_COOLDOWN : POWER_STATE_OFF;
  s_status.relay_on = false;
  s_status.vbus_fault = false;
  s_status.crash_lockout = s_crash_lockout;
  s_status.cooldown_remaining_ms =
      s_boot_force_cooldown ? POWER_OFF_COOLDOWN_MS : 0U;
}

esp_err_t power_control_init(power_state_change_cb_t on_change, void *cb_ctx) {
  s_power_mutex = xSemaphoreCreateMutexStatic(&s_power_mutex_buf);
  if (s_power_mutex == NULL) {
    return ESP_ERR_NO_MEM;
  }
  s_power_nvs_mutex = xSemaphoreCreateMutexStatic(&s_power_nvs_mutex_buf);
  if (s_power_nvs_mutex == NULL) {
    return ESP_ERR_NO_MEM;
  }
  s_on_change_cb = on_change;
  s_on_change_ctx = cb_ctx;

  esp_err_t err = esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "amp_active",
                                     &s_no_ls_lock);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to create no-light-sleep PM lock: %s",
             esp_err_to_name(err));
    return err;
  }
  err = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "amp_cpu", &s_cpu_max_lock);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to create CPU max-freq PM lock: %s",
             esp_err_to_name(err));
    (void)esp_pm_lock_delete(s_no_ls_lock);
    s_no_ls_lock = NULL;
    return err;
  }

  const esp_timer_create_args_t crash_timer_args = {
      .callback = &crash_streak_timer_cb,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "pwr_crash",
  };
  err = esp_timer_create(&crash_timer_args, &s_crash_streak_timer);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to create crash streak timer: %s",
             esp_err_to_name(err));
    (void)esp_pm_lock_delete(s_cpu_max_lock);
    s_cpu_max_lock = NULL;
    (void)esp_pm_lock_delete(s_no_ls_lock);
    s_no_ls_lock = NULL;
    return err;
  }

  set_active_pm_locks(true);

  if (s_crash_lockout) {
    ESP_LOGE(TAG,
             "Amplifier output locked out after %u consecutive crash resets "
             "(clear via Web UI or BOOT button).",
             (unsigned)s_crash_streak);
  } else if (s_crash_streak > 0U && s_crash_streak_timer != NULL) {
    (void)esp_timer_start_once(
        s_crash_streak_timer, (uint64_t)POWER_CRASH_STREAK_RESET_MS * 1000ULL);
  }

  s_last_activity_ms = now_ms();
  s_status.mode = load_power_mode_from_nvs();
  s_status.eco_sleep_enabled = load_eco_sleep_from_nvs();
  s_status.eco_sleep_active = false;
  s_status.crash_lockout = s_crash_lockout;
  ESP_LOGI(TAG, "Persisted power NVS settings: mode=%d, eco_sleep=%s",
           (int)s_status.mode,
           s_status.eco_sleep_enabled ? "enabled" : "disabled");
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
  bool changed = false;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    changed = (s_status.mode != mode);
    s_status.mode = mode;
    s_last_activity_ms = now_ms();
    s_activity_seq++;
    xSemaphoreGive(s_power_mutex);
  }
  if (s_trigger_task_hdl != NULL) {
    xTaskNotifyGive(s_trigger_task_hdl);
  } else {
    notify_power_changed();
  }
  if (changed) {
    if (s_power_nvs_mutex != NULL &&
        xSemaphoreTake(s_power_nvs_mutex, portMAX_DELAY) == pdTRUE) {
      power_mode_t mode_to_persist = mode;
      if (s_power_mutex != NULL &&
          xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
        mode_to_persist = s_status.mode;
        xSemaphoreGive(s_power_mutex);
      }
      esp_err_t err = save_power_mode_to_nvs(mode_to_persist);
      xSemaphoreGive(s_power_nvs_mutex);
      if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to persist power mode %d in NVS: %s",
                 (int)mode_to_persist, esp_err_to_name(err));
      }
    } else {
      ESP_LOGW(TAG, "Failed to serialize power mode NVS persistence.");
    }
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

esp_err_t power_control_set_eco_sleep(bool enable) {
  if (s_power_nvs_mutex == NULL || s_power_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  if (xSemaphoreTake(s_power_nvs_mutex, portMAX_DELAY) != pdTRUE) {
    return ESP_ERR_TIMEOUT;
  }

  bool already_set = false;
  if (xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    already_set = (s_status.eco_sleep_enabled == enable);
    xSemaphoreGive(s_power_mutex);
  }
  if (already_set) {
    xSemaphoreGive(s_power_nvs_mutex);
    power_control_notify_activity();
    return ESP_OK;
  }

  esp_err_t err = save_eco_sleep_to_nvs(enable);
  if (err != ESP_OK) {
    xSemaphoreGive(s_power_nvs_mutex);
    ESP_LOGW(TAG, "Failed to persist eco_sleep in NVS: %s",
             esp_err_to_name(err));
    return err;
  }

  if (xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    s_status.eco_sleep_enabled = enable;
    s_last_activity_ms = now_ms();
    s_activity_seq++;
    xSemaphoreGive(s_power_mutex);
  }
  xSemaphoreGive(s_power_nvs_mutex);

  ESP_LOGI(TAG, "Eco Trigger Sleep %s.", enable ? "enabled" : "disabled");
  if (!enable) {
    wifi_manager_exit_eco_sleep();
  }
  if (s_trigger_task_hdl != NULL) {
    xTaskNotifyGive(s_trigger_task_hdl);
  } else {
    notify_power_changed();
  }
  return ESP_OK;
}

bool power_control_get_eco_sleep(void) {
  bool enabled = false;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    enabled = s_status.eco_sleep_enabled;
    xSemaphoreGive(s_power_mutex);
  }
  return enabled;
}

void power_control_notify_activity(void) {
  bool was_eco = false;
  bool wake_standby_timer = false;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    s_last_activity_ms = now_ms();
    s_activity_seq++;
    was_eco = s_status.eco_sleep_active;
    wake_standby_timer =
        (s_status.state == POWER_STATE_OFF && s_status.eco_sleep_enabled);
    xSemaphoreGive(s_power_mutex);
  }

  if (was_eco || wifi_manager_is_eco_suspended()) {
    wifi_manager_exit_eco_sleep();
  }
  if (was_eco || wake_standby_timer || wifi_manager_is_eco_suspended()) {
    if (s_trigger_task_hdl != NULL) {
      xTaskNotifyGive(s_trigger_task_hdl);
    }
  }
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
  return atomic_load_explicit(&s_amp_powered_on, memory_order_acquire);
}

bool power_control_has_vbus_fault(void) {
  bool fault = false;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    fault = s_vbus_fault_latched;
    xSemaphoreGive(s_power_mutex);
  }
  return fault;
}

uint32_t power_control_get_relay_cycles(void) {
  uint32_t cycles = 0U;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    cycles = s_relay_cycles;
    xSemaphoreGive(s_power_mutex);
  }
  return cycles;
}

uint8_t power_control_get_crash_streak(void) {
  uint8_t streak = 0U;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    streak = s_crash_streak;
    xSemaphoreGive(s_power_mutex);
  }
  return streak;
}

bool power_control_is_crash_locked_out(void) {
  bool locked = false;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    locked = s_crash_lockout;
    xSemaphoreGive(s_power_mutex);
  }
  return locked;
}

void power_control_clear_crash_lockout(void) {
  bool cleared = false;
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    if (s_crash_lockout) {
      s_crash_lockout = false;
      s_crash_streak = 2U;
      s_status.crash_lockout = false;
      set_persisted_crash_guard(2U, false);
      s_last_activity_ms = now_ms();
      s_activity_seq++;
      cleared = true;
    }
    xSemaphoreGive(s_power_mutex);
  }
  if (!cleared) {
    return;
  }
  ESP_LOGW(TAG,
           "Crash lockout cleared; amplifier output re-armed (crash streak set "
           "to 2).");
  if (s_crash_streak_timer != NULL) {
    (void)esp_timer_stop(s_crash_streak_timer);
    (void)esp_timer_start_once(
        s_crash_streak_timer, (uint64_t)POWER_CRASH_STREAK_RESET_MS * 1000ULL);
  }
  if (s_trigger_task_hdl != NULL) {
    xTaskNotifyGive(s_trigger_task_hdl);
  } else {
    notify_power_changed();
  }
}

bool power_control_try_acquire_ota_lock(void) {
  if (s_power_mutex == NULL) {
    return false;
  }
  bool acquired = false;
  if (xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    if (!power_control_is_powered_on() && !s_ota_power_inhibit) {
      s_ota_power_inhibit = true;
      acquired = true;
    }
    xSemaphoreGive(s_power_mutex);
  }
  return acquired;
}

void power_control_release_ota_lock(void) {
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    s_ota_power_inhibit = false;
    xSemaphoreGive(s_power_mutex);
  }
  if (s_trigger_task_hdl != NULL) {
    xTaskNotifyGive(s_trigger_task_hdl);
  }
}

void power_control_set_vbus_enabled(bool enable) {
  if (s_power_mutex != NULL &&
      xSemaphoreTake(s_power_mutex, portMAX_DELAY) == pdTRUE) {
    bool amp_on = power_control_is_powered_on();
    s_vbus_host_inhibit = !enable;
    if (enable && amp_on && !s_vbus_fault_latched) {
      s_vbus_rearm_blanking = true;
    }
    (void)apply_vbus_output_locked(amp_on);
    xSemaphoreGive(s_power_mutex);
  } else if (!enable) {
    set_vbus_en_level(false);
  }
  if (s_trigger_task_hdl != NULL) {
    xTaskNotifyGive(s_trigger_task_hdl);
  }
}

void power_control_liveness_wake(void) {
  TaskHandle_t hdl = s_trigger_task_hdl;
  if (hdl != NULL) {
    xTaskNotifyGive(hdl);
  }
}

uint32_t power_control_get_liveness_count(void) {
  return atomic_load_explicit(&s_liveness_count, memory_order_relaxed);
}
