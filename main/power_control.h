#ifndef POWER_CONTROL_H
#define POWER_CONTROL_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "soc/gpio_num.h"

/* Hardware GPIO assignments (Rev 2.2–2.4 ESP32-S3-WROOM-1-N16R8 PCB) */
#define POWER_TRIGGER_PIN_PRESET_1 GPIO_NUM_1  /**< U7 Pin 39: Preset 1 12V trigger (active-low) */
#define POWER_TRIGGER_PIN_PRESET_2 GPIO_NUM_2  /**< U7 Pin 38: Preset 2 12V trigger (active-low) */
#define POWER_TRIGGER_PIN_PRESET_3 GPIO_NUM_42 /**< U7 Pin 35: Preset 3 12V trigger (active-low) */
#define POWER_RELAY_PIN GPIO_NUM_14            /**< U7 Pin 22: Mains power relay K1 (active-high) */
#define POWER_VBUS_FAULT_PIN GPIO_NUM_13       /**< U7 Pin 21: U9 TPS2553 /VBUS_FLT_N (active-low open-drain) */
#define POWER_VBUS_EN_PIN GPIO_NUM_21          /**< U7 Pin 23: U9 TPS2553 /VBUS_EN (active-high, Rev 2.3+) */

/**
 * @brief Operating mode for amplifier mains relay control.
 */
typedef enum {
  POWER_MODE_AUTO = 0,      /**< Follow active-low 12V triggers (GPIO 1/2/42) */
  POWER_MODE_FORCE_ON = 1,  /**< Force amplifier ON from Web UI (respects cooldown) */
  POWER_MODE_FORCE_OFF = 2, /**< Force amplifier OFF immediately from Web UI */
} power_mode_t;

/**
 * @brief High-level lifecycle state of the amplifier mains power stage.
 */
typedef enum {
  POWER_STATE_OFF = 0,           /**< Relay OFF, cooldown elapsed */
  POWER_STATE_COOLDOWN = 1,      /**< Relay OFF, 45 s SMPS NTC cooldown active */
  POWER_STATE_POWERING_ON = 2,   /**< Relay ON, waiting for Hypex USB connection */
  POWER_STATE_ON = 3,            /**< Relay ON, operational */
  POWER_STATE_SHUTTING_DOWN = 4, /**< Relay ON, 10 s auto-off delay (>0 ms) or USB standby shutdown (0 ms) */
} power_state_t;

/**
 * @brief Snapshot of power/trigger telemetry for WebSocket state broadcasts.
 */
typedef struct {
  power_mode_t mode;
  power_state_t state;
  bool relay_on;
  bool vbus_fault;                 /**< True while latched U9 VBUS fault is active */
  bool crash_lockout;              /**< True while relay is locked out after repeated crashes */
  bool eco_sleep_enabled;          /**< Persisted NVS toggle: stop Wi-Fi after 60 s in AUTO off */
  bool eco_sleep_active;           /**< True while Wi-Fi is suspended in Eco Trigger Sleep */
  uint8_t active_trigger_preset;   /**< 0 when no trigger is asserted, else 1..3 */
  uint32_t off_delay_remaining_ms; /**< Remaining ms of 10 s auto-off delay (0 during USB standby shutdown) */
  uint32_t cooldown_remaining_ms;  /**< Remaining ms before relay may turn on */
} power_status_t;

/**
 * @brief Notification callback invoked when power/trigger telemetry changes.
 */
typedef void (*power_state_change_cb_t)(void *ctx);

/**
 * @brief Configure GPIO 14 (relay) and GPIO 21 (VBUS_EN) safely low as early as possible on boot.
 */
void power_control_early_gpio_init(void);

/**
 * @brief Initialize power control synchronization primitives and register state callback.
 */
esp_err_t power_control_init(power_state_change_cb_t on_change, void *cb_ctx);

/**
 * @brief Spawn the hardware trigger & relay monitor FreeRTOS task.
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
 * @brief Copy the latest power/relay/trigger telemetry snapshot.
 */
void power_control_get_status(power_status_t *out_status);

/**
 * @brief Return true if the amplifier mains relay output is currently energized.
 */
bool power_control_is_powered_on(void);

/**
 * @brief Return true while a latched USB VBUS overcurrent/thermal fault is active.
 */
bool power_control_has_vbus_fault(void);

/**
 * @brief Return the number of mains relay energize transitions since boot.
 */
uint32_t power_control_get_relay_cycles(void);

/**
 * @brief Return the current consecutive crash-reset streak count.
 */
uint8_t power_control_get_crash_streak(void);

/**
 * @brief Return true if the mains relay is currently locked out after repeated crashes.
 */
bool power_control_is_crash_locked_out(void);

/**
 * @brief Clear an active crash lockout (sets streak to 2 so one more crash re-locks).
 */
void power_control_clear_crash_lockout(void);

/**
 * @brief Atomically inhibit mains relay energize for an OTA update if the relay is OFF.
 *
 * Returns true if the OTA relay-inhibit lock was acquired (caller must call
 * power_control_release_ota_lock() on abort/error, or leave it latched through reboot).
 */
bool power_control_try_acquire_ota_lock(void);

/**
 * @brief Release a previously acquired OTA relay-inhibit lock and wake trigger_monitor.
 */
void power_control_release_ota_lock(void);

/**
 * @brief Enable or inhibit the dedicated USB VBUS switch (GPIO 21, Rev 2.3+).
 *
 * Used by usb_driver during root-port power-cycle recovery so VBUS can be
 * hard-cycled without interrupting the 230 V AC mains relay. Re-enabling is
 * ignored while the relay is OFF or a VBUS overcurrent fault is latched.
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
