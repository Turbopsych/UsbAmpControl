#ifndef BLIND_TEST_H
#define BLIND_TEST_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/**
 * @brief Active blind comparison mode managed on the ESP32.
 */
typedef enum {
  BLIND_TEST_MODE_NONE = 0, /**< Normal amplifier control mode */
  BLIND_TEST_MODE_AB = 1,   /**< Timed random A/B preference test */
  BLIND_TEST_MODE_ABX = 2,  /**< Listener-controlled A/B/X identification test */
} blind_test_mode_t;

/**
 * @brief Listening slot selection during an active ABX trial.
 */
typedef enum {
  BLIND_ABX_SLOT_A = 0,
  BLIND_ABX_SLOT_B = 1,
  BLIND_ABX_SLOT_X = 2,
} blind_abx_slot_t;

/**
 * @brief Configuration for a timed blind A/B preference test.
 */
typedef struct {
  uint8_t preset_a;
  uint8_t preset_b;
  uint32_t min_time_s;
  uint32_t max_time_s;
  bool mute_on_switch;
} blind_ab_config_t;

/**
 * @brief Configuration for a server-managed blind ABX test.
 */
typedef struct {
  uint8_t preset_a;
  uint8_t preset_b;
  uint16_t total_trials;
  bool mute_on_switch;
} blind_abx_config_t;

/**
 * @brief Snapshot of blind test state & results for WebSocket serialization.
 *
 * When is_running is true, web_server should mask identifying amp fields
 * (preset, filter_name, eq_on, preset_source) and withhold per-preset scores.
 */
typedef struct {
  blind_test_mode_t mode;
  bool is_running;
  bool is_finished;
  bool is_switching;
  bool mute_on_switch;
  bool segment_liked;
  uint32_t elapsed_ms;

  uint8_t preset_a;
  uint8_t preset_b;

  /* Timed A/B preference metrics */
  uint32_t likes_total;
  uint32_t likes_a;
  uint32_t likes_b;
  uint32_t exposure_a_ms;
  uint32_t exposure_b_ms;

  /* ABX trial metrics */
  blind_abx_slot_t active_slot;
  uint16_t current_trial;
  uint16_t completed_trials;
  uint16_t total_trials;
  uint16_t correct_guesses;
  bool has_p_value;
  double p_value;
} blind_test_status_t;

/**
 * @brief Notification callback invoked when blind test status changes.
 */
typedef void (*blind_test_change_cb_t)(void *ctx);

/**
 * @brief Initialize blind test synchronization primitives and register callback.
 */
esp_err_t blind_test_init(blind_test_change_cb_t on_change, void *cb_ctx);

/**
 * @brief Return true while an A/B or ABX blind test is actively running.
 */
bool blind_test_is_active(void);

/**
 * @brief Return true if WebSocket state broadcasts must redact preset identity.
 */
bool blind_test_should_mask_state(void);

/**
 * @brief Return true while an active blind test is inside a muted preset switch
 *        window (used to defer volume updates that would otherwise auto-unmute
 *        the Hypex DSP mid-reload).
 */
bool blind_test_is_mute_switching(void);

/**
 * @brief Copy a thread-safe snapshot of the current blind test status.
 */
void blind_test_get_status(blind_test_status_t *out_status);

/**
 * @brief Start a timed random A/B preference test.
 */
esp_err_t blind_test_start_ab(const blind_ab_config_t *cfg);

/**
 * @brief Record a listener "like" vote for the currently playing A/B preset.
 */
esp_err_t blind_test_record_ab_like(void);

/**
 * @brief Start a server-managed blind ABX test.
 */
esp_err_t blind_test_start_abx(const blind_abx_config_t *cfg);

/**
 * @brief Switch listening slot (A, B, or hidden X) during an active ABX test.
 */
esp_err_t blind_test_abx_select_slot(blind_abx_slot_t slot);

/**
 * @brief Submit a trial guess (true = X is A, false = X is B) in an ABX test.
 */
esp_err_t blind_test_abx_submit_guess(bool guess_is_a);

/**
 * @brief Stop the active A/B or ABX test and transition to finished results.
 */
esp_err_t blind_test_stop(void);

/**
 * @brief Clear finished test results and return server state to idle
 *        (BLIND_TEST_MODE_NONE); the initiating client remains on setup view.
 */
esp_err_t blind_test_reset(void);

/**
 * @brief Exit blind testing mode and return all clients to Main Control.
 */
esp_err_t blind_test_disable_mode(void);

#endif  // BLIND_TEST_H
