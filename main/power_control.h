#ifndef POWER_CONTROL_H
#define POWER_CONTROL_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "soc/gpio_num.h"

/* Hardware GPIO assignments (Rev 3.0 ESP32-S3-WROOM-1-N16R8 relay-less 5V SELV PCB) */
#define POWER_TRIGGER_PIN_PRESET_1 GPIO_NUM_1  /**< U7 Pin 39: Preset 1 12V trigger (active-low) */
#define POWER_TRIGGER_PIN_PRESET_2 GPIO_NUM_2  /**< U7 Pin 38: Preset 2 12V trigger (active-low) */
#define POWER_TRIGGER_PIN_PRESET_3 GPIO_NUM_42 /**< U7 Pin 35: Preset 3 12V trigger (active-low) */
#define POWER_VBUS_FAULT_PIN GPIO_NUM_13       /**< U7 Pin 21: U9 TPS2553 /VBUS_FLT_N (active-low open-drain) */
#define POWER_VBUS_EN_PIN GPIO_NUM_21          /**< U7 Pin 23: U9 TPS2553 /VBUS_EN (active-high, sole amp wake/power output) */

/**
 * @brief Operating mode for amplifier USB VBUS wake/standby power control.
 */
typedef enum {
  POWER_MODE_AUTO = 0,      /**< Follow active-low 12V triggers (GPIO 1/2/42) */
  POWER_MODE_FORCE_ON = 1,  /**< Force amplifier ON from Web UI (respects cooldown) */
  POWER_MODE_FORCE_OFF = 2, /**< Force amplifier OFF immediately from Web UI */
} power_mode_t;

/**
 * @brief High-level lifecycle state of the amplifier USB power stage.
 */
typedef enum {
  POWER_STATE_OFF = 0,           /**< USB VBUS OFF, settle cooldown elapsed */
  POWER_STATE_COOLDOWN = 1,      /**< USB VBUS OFF, 3 s VBUS discharge & DSP standby settle active */
  POWER_STATE_POWERING_ON = 2,   /**< USB VBUS ON, waking FusionAmp & waiting for USB ready */
  POWER_STATE_ON = 3,            /**< USB VBUS ON, operational */
  POWER_STATE_SHUTTING_DOWN = 4, /**< USB VBUS ON, 10 s auto-off delay (>0 ms) or USB standby shutdown (0 ms) */
} power_state_t;

/**
 * @brief Snapshot of power/trigger telemetry for WebSocket state broadcasts.
 */
typedef struct {
  power_mode_t mode;
  power_state_t state;
  bool relay_on;                   /**< Logical amp power state (JSON key kept for API compatibility) */
  bool vbus_fault;                 /**< True while latched U9 VBUS fault is active */
  bool crash_lockout;              /**< True while amplifier output is locked out after repeated crashes */
  bool eco_sleep_enabled;          /**< Persisted NVS toggle: stop Wi-Fi after 60 s in AUTO off */
  bool eco_sleep_active;           /**< True while Wi-Fi is suspended in Eco Trigger Sleep */
  uint8_t active_trigger_preset;   /**< 0 when no trigger is asserted, else 1..3 */
  uint32_t off_delay_remaining_ms; /**< Remaining ms of 10 s auto-off delay (0 during USB standby shutdown) */
  uint32_t cooldown_remaining_ms;  /**< Remaining ms before USB VBUS may turn on */
} power_status_t;

/**
 * @brief Notification callback invoked when power/trigger telemetry changes.
 */
typedef void (*power_state_change_cb_t)(void *ctx);

/**
 * @brief Configure GPIO 21 (U9 VBUS_EN) safely low as early as possible on boot.
 */
void power_control_early_gpio_init(void);

/**
 * @brief Initialize power control synchronization primitives and register state callback.
 */
esp_err_t power_control_init(power_state_change_cb_t on_change, void *cb_ctx);

/**
 * @brief Spawn the hardware trigger & USB power monitor FreeRTOS task.
 */
esp_err_t power_control_start(UBaseType_t task_prio, BaseType_t core_id);

/**
 * @brief Set the power control mode (Auto 12V trigger, Force On, or Force Off).
 */
esp_err_t power_control_set_mode(power_mode_t mode);

/**
 * @brief Return the currently configured power control mode.
 */
power_mode_t power_control_get_mode(void);

/**
 * @brief Copy the latest power/trigger telemetry snapshot.
 */
void power_control_get_status(power_status_t *out_status);

/**
 * @brief Return true if the amplifier USB power output is currently energized.
 */
bool power_control_is_powered_on(void);

/**
 * @brief Return true while a latched USB VBUS overcurrent/thermal fault is active.
 */
bool power_control_has_vbus_fault(void);

/**
 * @brief Return the number of amplifier power-on transitions since boot.
 */
uint32_t power_control_get_relay_cycles(void);

/**
 * @brief Return the current consecutive crash-reset streak count.
 */
uint8_t power_control_get_crash_streak(void);

/**
 * @brief Return true if amplifier output is currently locked out after repeated crashes.
 */
bool power_control_is_crash_locked_out(void);

/**
 * @brief Clear an active crash lockout (sets streak to 2 so one more crash re-locks).
 */
void power_control_clear_crash_lockout(void);

/**
 * @brief Atomically inhibit amplifier power-on for an OTA update if currently OFF.
 *
 * Returns true if the OTA power-inhibit lock was acquired (caller must call
 * power_control_release_ota_lock() on abort/error, or leave it latched through reboot).
 */
bool power_control_try_acquire_ota_lock(void);

/**
 * @brief Release a previously acquired OTA power-inhibit lock and wake trigger_monitor.
 */
void power_control_release_ota_lock(void);

/**
 * @brief Enable or inhibit the dedicated USB VBUS switch (GPIO 21 / U9.EN).
 *
 * Used by usb_driver during root-port power-cycle recovery so VBUS can be
 * hard-cycled without changing logical amplifier power state. Re-enabling is
 * ignored while the amplifier is logically OFF or a VBUS fault is latched.
 */
void power_control_set_vbus_enabled(bool enable);

/**
 * @brief Enable or disable Eco Trigger Sleep (persisted in NVS "power_cfg").
 */
esp_err_t power_control_set_eco_sleep(bool enable);

/**
 * @brief Return whether Eco Trigger Sleep is enabled.
 */
bool power_control_get_eco_sleep(void);

/**
 * @brief Reset the 60 s Eco Sleep idle grace timer (e.g. on HTTP/WS or BOOT tap)
 *        and resume Wi-Fi immediately if currently Eco-suspended.
 */
void power_control_notify_activity(void);

/**
 * @brief Lock-free liveness probe wake-up and loop counter for trigger_monitor.
 */
void power_control_liveness_wake(void);
uint32_t power_control_get_liveness_count(void);

#endif  // POWER_CONTROL_H
