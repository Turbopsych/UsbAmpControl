#ifndef USB_DRIVER_H
#define USB_DRIVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "hypex_protocol.h"

/**
 * @brief Callback invoked whenever cached Hypex USB state or connection changes.
 */
typedef void (*usb_state_change_cb_t)(void *ctx);

/**
 * @brief Return the bitmask of input sources supported by the connected amp
 *        (defaults to HYPEX_SOURCE_MASK_ALL when unknown).
 */
uint8_t usb_driver_get_supported_sources_mask(void);

/**
 * @brief Return true if @p source is valid and supported by the connected amp.
 */
bool usb_driver_is_source_supported(int source);

/**
 * @brief Initialize USB driver queues, mutexes, and state-change callback.
 *
 * Must be called before spawning tasks that invoke usb_driver_enqueue_command()
 * or usb_driver_get_state().
 */
esp_err_t usb_driver_init(usb_state_change_cb_t on_state_change, void *cb_ctx);

/**
 * @brief Start the USB Host library task and Hypex class driver task on @p core_id.
 */
esp_err_t usb_driver_start(UBaseType_t host_lib_prio,
                           UBaseType_t class_driver_prio,
                           BaseType_t core_id);

/**
 * @brief Validate and enqueue an amplifier control command.
 */
esp_err_t usb_driver_enqueue_command(control_action_t command);

/**
 * @brief Request a high-priority Hypex USB standby command (OUT 0x08 0x00) to
 *        put Master and linked Slave speakers cleanly into standby before
 *        opening the mains relay.
 *
 * Latches standby mode on acceptance (flushing queued user commands, rejecting
 * further OUT writes, and suppressing post-standby endpoint/port recovery).
 * Returns ESP_ERR_INVALID_STATE if USB is not connected, valid state has not
 * arrived, cold-boot settle is still active, or standby is already latched.
 */
esp_err_t usb_driver_request_standby(void);

/**
 * @brief Populate @p out_state with an atomic snapshot of the cached amplifier state.
 */
void usb_driver_get_state(usb_amp_state_t *out_state);

/**
 * @brief Return the cached active preset (PRESET_1..PRESET_3) from the latest
 *        confirmed IN 0x05 report, or PRESET_NONE when state is not yet valid.
 */
preset_t usb_driver_get_active_preset(void);

/**
 * @brief Copy the cached active DSP filter name into @p out_name (NUL-terminated).
 */
void usb_driver_get_filter_name(char *out_name, size_t max_len);

/**
 * @brief Request an asynchronous 0x03 0x08 filter-name refresh from the DSP
 *        (e.g. when exiting blind-test identity masking).
 */
void usb_driver_refresh_filter_name(void);

/**
 * @brief Discard any coalesced/deferred volume update before restoring mute or
 *        preset state (e.g. when exiting a muted blind-test switch).
 */
void usb_driver_clear_pending_volume(void);

/**
 * @brief Wake the USB class driver loop (e.g. to flush any volume update that
 *        was deferred during a blind-test switch-mute window).
 */
void usb_driver_unblock_client(void);

/**
 * @brief Enable or suspend the USB-OTG Host root port, internal FSLS analog PHY
 *        pads, and USB_WRAP peripheral clock (gated on amplifier relay power).
 */
void usb_driver_set_host_enabled(bool enable);

/**
 * @brief Return true if the Hypex USB device is currently enumerated and open.
 */
bool usb_driver_is_connected(void);

/**
 * @brief Return true once at least one valid 0x05 status report has been cached.
 */
bool usb_driver_has_valid_state(void);

/**
 * @brief Diagnostic counters for USB recovery events since boot.
 */
typedef struct {
  uint32_t port_cycles;
  uint32_t reopens;
  uint32_t ep_recoveries;
} usb_diag_stats_t;

/**
 * @brief Copy USB recovery counters since boot into @p out_stats.
 */
void usb_driver_get_diag_stats(usb_diag_stats_t *out_stats);

/**
 * @brief Lock-free liveness probe wake-ups and loop counters for usb_driver
 *        and usb_host tasks.
 */
void usb_driver_liveness_wake_driver(void);
uint32_t usb_driver_get_driver_liveness_count(void);
void usb_driver_liveness_wake_host(void);
uint32_t usb_driver_get_host_liveness_count(void);

#endif  // USB_DRIVER_H
