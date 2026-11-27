#ifndef POWER_CONTROL_H
#define POWER_CONTROL_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "soc/gpio_num.h"

/* Hardware GPIO assignments (Option 1 PCB header mapping) */
#define POWER_TRIGGER_PIN_PRESET_1 GPIO_NUM_1  /**< J3 Pin 4: Preset 1 12V trigger (active-low) */
#define POWER_TRIGGER_PIN_PRESET_2 GPIO_NUM_2  /**< J3 Pin 5: Preset 2 12V trigger (active-low) */
#define POWER_TRIGGER_PIN_PRESET_3 GPIO_NUM_42 /**< J3 Pin 6: Preset 3 12V trigger (active-low) */
#define POWER_RELAY_PIN GPIO_NUM_14            /**< J1 Pin 20: Mains power relay (active-high) */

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
  POWER_STATE_COOLDOWN = 1,      /**< Relay OFF, 10 s SMPS NTC cooldown active */
  POWER_STATE_POWERING_ON = 2,   /**< Relay ON, waiting for Hypex USB connection */
  POWER_STATE_ON = 3,            /**< Relay ON, operational */
  POWER_STATE_SHUTTING_DOWN = 4, /**< Relay ON, 10 s trigger-loss off-delay active */
} power_state_t;

/**
 * @brief Snapshot of power/trigger telemetry for WebSocket state broadcasts.
 */
typedef struct {
  power_mode_t mode;
  power_state_t state;
  bool relay_on;
  bool eco_sleep_enabled;          /**< Persisted NVS toggle: stop Wi-Fi after 60 s in AUTO off */
  bool eco_sleep_active;           /**< True while Wi-Fi is suspended in Eco Trigger Sleep */
  uint8_t active_trigger_preset;   /**< 0 when no trigger is asserted, else 1..3 */
  uint32_t off_delay_remaining_ms; /**< Remaining ms before relay turns off */
  uint32_t cooldown_remaining_ms;  /**< Remaining ms before relay may turn on */
} power_status_t;

/**
 * @brief Notification callback invoked when power/trigger telemetry changes.
 */
typedef void (*power_state_change_cb_t)(void *ctx);

/**
 * @brief Configure the GPIO 14 mains relay pin safely low as early as possible on boot.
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
 * @brief Notify the power supervisor that USB amplifier connectivity changed
 *        (e.g. externally powered bench amplifier attached or detached).
 */
void power_control_notify_usb_change(void);

#endif  // POWER_CONTROL_H
