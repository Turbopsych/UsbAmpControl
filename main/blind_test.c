#include "blind_test.h"
#include "blind_test_math.h"

#include <inttypes.h>
#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb_driver.h"

#define BLIND_TEST_TASK_STACK_SIZE 4096
#define BLIND_TEST_TASK_PRIORITY 3
#define BLIND_TEST_TASK_CORE_ID 0

#define BLIND_TEST_MAX_AB_TIME_S 3600U
/* n = 5 is the mathematical floor where P(X = n | p=0.5) = 0.03125 <= 0.05 */
#define BLIND_TEST_MIN_ABX_TRIALS 5U
#define BLIND_TEST_MAX_ABX_TRIALS 100U
#define BLIND_TEST_MAX_SESSION_MS (4LL * 3600LL * 1000LL) /* 4 h safety cap */
#define AB_MAX_CONSECUTIVE_SAME 2U

/* Atomic masked preset transition timings (ms):
 * 200 ms pre-mute exceeds usb_driver's 150 ms write pacing so mute commits on
 * the Hypex DSP before ACTION_SET_PRESET is transmitted. */
#define SWITCH_PRE_MUTE_SETTLE_MS 200U
#define SWITCH_POST_PRESET_SETTLE_MS 650U
#define AB_WORKER_POLL_INTERVAL_MS 200U

static const char *TAG = "BLIND_TEST";

/* Lock ordering invariant (never invert):
 *   blind_test::s_mutex -> usb_driver::s_state_mutex -> usb_driver::s_cmd_mux
 * Verified: usb_driver never holds s_state_mutex or s_cmd_mux when calling
 * blind_test_*(). Holding s_mutex across non-blocking ACTION_SET_MUTE /
 * ACTION_SET_PRESET enqueues prevents priority-preemption reordering between
 * httpd (prio 5) and blind_test_worker_task (prio 3). Always release s_mutex
 * before wait_switch_phase(), usb_driver_unblock_client(),
 * usb_driver_refresh_filter_name(), wake_worker_task(), and
 * notify_blind_test_changed(). */
static SemaphoreHandle_t s_mutex = NULL;
static StaticSemaphore_t s_mutex_buf;
static TaskHandle_t s_worker_task_hdl = NULL;

static blind_test_change_cb_t s_on_change_cb = NULL;
static void *s_on_change_ctx = NULL;

/* Guarded by s_mutex */
static blind_test_status_t s_status = {0};
static blind_ab_config_t s_ab_config = {0};
static blind_abx_config_t s_abx_config = {0};

static uint32_t s_session_gen = 0;
static uint32_t s_switch_seq = 0;
static bool s_switch_pending = false;
static uint8_t s_pending_preset = PRESET_NONE;
static bool s_pending_mute_mask = true;

static uint8_t s_current_playing_preset = PRESET_NONE;
static uint8_t s_secret_abx_preset_x = PRESET_NONE;
static bool s_muted_by_blind_test = false;
static bool s_segment_liked = false;
static uint8_t s_ab_last_picked_preset = PRESET_NONE;
static uint8_t s_ab_consecutive_count = 0U;

static bool s_has_saved_pre_test_state = false;
static uint8_t s_saved_pre_test_preset = PRESET_NONE;
static bool s_saved_pre_test_muted = false;

static int64_t s_test_start_ms = 0;
static int64_t s_exposure_start_ms = 0;
static bool s_exposure_tracking_active = false;
static int64_t s_next_ab_switch_ms = 0;

/* ========================================================================== *
 * 1. Internal Helpers & Overflow-Safe Binomial Statistics                    *
 * ========================================================================== */

static int64_t bt_now_ms(void) { return esp_timer_get_time() / 1000LL; }

static uint32_t clamp_u32_ms(int64_t delta_ms) {
  return blind_test_clamp_u32_ms(delta_ms);
}

static uint32_t sat_add_u32(uint32_t a, uint32_t b) {
  return blind_test_sat_add_u32(a, b);
}

static void notify_blind_test_changed(void) {
  if (s_on_change_cb != NULL) {
    s_on_change_cb(s_on_change_ctx);
  }
}

static bool is_valid_preset_pair(uint8_t preset_a, uint8_t preset_b) {
  return blind_test_is_valid_preset_pair(preset_a, preset_b);
}

/* Strictly i.i.d. Bernoulli(0.5) draw required for ABX binomial validity */
static uint8_t pick_random_preset(uint8_t preset_a, uint8_t preset_b) {
  return ((esp_random() & 1U) == 0U) ? preset_a : preset_b;
}

/* Run-length-bounded draw for Timed A/B (allows single repeats so transitions
 * remain unpredictable while preventing 6:0 / 5:1 starvation on short runs). */
static uint8_t pick_balanced_ab_preset_locked(uint8_t preset_a,
                                              uint8_t preset_b) {
  return blind_test_pick_balanced_preset(
      preset_a, preset_b, (uint8_t)(esp_random() & 1U), AB_MAX_CONSECUTIVE_SAME,
      &s_ab_last_picked_preset, &s_ab_consecutive_count);
}

static int64_t compute_next_ab_switch_ms(const blind_ab_config_t *cfg,
                                         int64_t base_ms) {
  uint32_t span = cfg->max_time_s - cfg->min_time_s + 1U;
  uint32_t delay_s = cfg->min_time_s + (esp_random() % span);
  return base_ms + (int64_t)delay_s * 1000LL;
}

static double compute_abx_p_value(uint16_t n, uint16_t k) {
  return blind_test_compute_abx_p_value(n, k);
}

/* Must be called with s_mutex held */
static void flush_ab_exposure_locked(int64_t now_ms) {
  if (!s_exposure_tracking_active || s_status.mode != BLIND_TEST_MODE_AB) {
    return;
  }
  uint32_t delta_ms = clamp_u32_ms(now_ms - s_exposure_start_ms);
  if (s_current_playing_preset == s_status.preset_a) {
    s_status.exposure_a_ms = sat_add_u32(s_status.exposure_a_ms, delta_ms);
  } else if (s_current_playing_preset == s_status.preset_b) {
    s_status.exposure_b_ms = sat_add_u32(s_status.exposure_b_ms, delta_ms);
  }
  s_exposure_start_ms = now_ms;
}

/* Must be called with s_mutex held */
static void schedule_switch_locked(uint8_t target_preset, bool mute_mask) {
  s_pending_preset = target_preset;
  s_pending_mute_mask = mute_mask;
  s_switch_pending = true;
  s_switch_seq++;
  /* Only mark is_switching when audio is muted so unmuted Timed A/B switches
   * remain completely invisible on the client UI and WebSocket stream. */
  s_status.is_switching = mute_mask;
}

/* Must be called with s_mutex held; returns true if caller must send unmute */
static bool cancel_active_session_locked(int64_t now_ms, bool mark_finished) {
  flush_ab_exposure_locked(now_ms);
  s_exposure_tracking_active = false;

  if (s_status.is_running) {
    s_status.elapsed_ms = clamp_u32_ms(now_ms - s_test_start_ms);
  }

  if (mark_finished && s_status.mode == BLIND_TEST_MODE_ABX) {
    /* Only compute and publish a binomial p-value when all planned trials are
     * completed; omitting p_value on early termination prevents optional-stopping
     * inflation of statistical significance. */
    if (s_status.total_trials >= BLIND_TEST_MIN_ABX_TRIALS &&
        s_status.completed_trials >= s_status.total_trials) {
      s_status.p_value = compute_abx_p_value(s_status.completed_trials,
                                             s_status.correct_guesses);
      s_status.has_p_value = true;
    } else {
      s_status.p_value = NAN;
      s_status.has_p_value = false;
    }
  }

  s_session_gen++;
  s_switch_seq++;
  s_switch_pending = false;
  s_status.is_running = false;
  s_status.is_switching = false;
  if (mark_finished) {
    s_status.is_finished = true;
  }

  bool need_unmute = s_muted_by_blind_test;
  s_muted_by_blind_test = false;
  return need_unmute;
}

static void enqueue_mute_command(bool mute) {
  control_action_t cmd = {
      .action = ACTION_SET_MUTE,
      .value = mute ? 1 : 0,
  };
  (void)usb_driver_enqueue_command(cmd);
}

static void capture_pre_test_amp_state(uint8_t preset_a, uint8_t preset_b,
                                       bool *out_currently_muted) {
  usb_amp_state_t amp = {0};
  usb_driver_get_state(&amp);
  if (out_currently_muted != NULL) {
    *out_currently_muted = amp.is_muted;
  }

  if (amp.has_valid_state && is_valid_preset_pair(preset_a, preset_b)) {
    int16_t off_a = amp.preset_offset_centi_db[preset_a - 1U];
    int16_t off_b = amp.preset_offset_centi_db[preset_b - 1U];
    if (off_a != off_b) {
      ESP_LOGW(TAG,
               "Blind test presets %u (%+.2f dB) and %u (%+.2f dB) have "
               "unequal HFD gain offsets!",
               (unsigned)preset_a, (double)off_a / 100.0, (unsigned)preset_b,
               (double)off_b / 100.0);
    }
  }

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (!s_has_saved_pre_test_state && amp.has_valid_state) {
    s_saved_pre_test_preset = (uint8_t)amp.preset;
    s_saved_pre_test_muted = amp.is_muted;
    s_has_saved_pre_test_state = true;
  }
  xSemaphoreGive(s_mutex);
}

static void wake_worker_task(void) {
  if (s_worker_task_hdl != NULL) {
    xTaskNotifyGive(s_worker_task_hdl);
  }
}

/* ========================================================================== *
 * 2. Persistent Core-0 Blind Test State Machine & Masked Switch Executor     *
 * ========================================================================== */

/**
 * @brief Wait for @p delay_ms unless woken early by a session/switch change.
 *
 * Returns true if the current (session_gen, switch_seq) remains active and
 * un-superseded; false if cancelled or superseded.
 */
static bool wait_switch_phase(uint32_t delay_ms, uint32_t expected_gen,
                              uint32_t expected_seq) {
  int64_t start_ms = bt_now_ms();
  int64_t target_ms = (delay_ms > 0U) ? (int64_t)delay_ms : 1LL;

  while (1) {
    int64_t elapsed_ms = bt_now_ms() - start_ms;
    if (elapsed_ms >= target_ms) {
      break;
    }
    TickType_t rem_ticks = pdMS_TO_TICKS((uint32_t)(target_ms - elapsed_ms));
    if (rem_ticks == 0) {
      rem_ticks = 1;
    }
    (void)ulTaskNotifyTake(pdTRUE, rem_ticks);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool valid = (s_status.is_running && s_session_gen == expected_gen &&
                  s_switch_seq == expected_seq);
    xSemaphoreGive(s_mutex);
    if (!valid) {
      return false;
    }
  }

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  bool still_valid = (s_status.is_running && s_session_gen == expected_gen &&
                      s_switch_seq == expected_seq);
  xSemaphoreGive(s_mutex);
  return still_valid;
}

static void execute_pending_switch(uint32_t gen, uint32_t seq,
                                   uint8_t target_preset, bool mute_mask) {
  /* Only broadcast transition start when muted so unmuted Timed A/B switches
   * emit zero WebSocket frames and remain visually undetectable. */
  if (mute_mask) {
    notify_blind_test_changed();
  }

  if (!usb_driver_is_connected()) {
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_status.is_running && s_session_gen == gen) {
      ESP_LOGW(TAG, "USB disconnected during blind test; stopping session.");
      if (cancel_active_session_locked(bt_now_ms(), true)) {
        enqueue_mute_command(false);
      }
    }
    xSemaphoreGive(s_mutex);
    notify_blind_test_changed();
    return;
  }

  if (mute_mask) {
    bool send_mute = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_status.is_running && s_session_gen == gen && s_switch_seq == seq) {
      flush_ab_exposure_locked(bt_now_ms());
      s_exposure_tracking_active = false;
      /* Clear playing preset during mute window so late clicks cannot be
       * misattributed to an unheard preset. */
      s_current_playing_preset = PRESET_NONE;
      s_muted_by_blind_test = true;
      enqueue_mute_command(true);
      send_mute = true;
    }
    xSemaphoreGive(s_mutex);

    if (!send_mute) {
      return;
    }

    if (!wait_switch_phase(SWITCH_PRE_MUTE_SETTLE_MS, gen, seq)) {
      return;
    }
  }

  /* Always transmit ACTION_SET_PRESET even on same-preset repeats so USB
   * activity and switching latency remain indistinguishable. Re-check
   * (is_running, gen, seq) under s_mutex across the non-blocking enqueue so a
   * higher-priority stop/reset/disable cannot be overwritten by a stale write. */
  bool sent_preset = false;
  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (s_status.is_running && s_session_gen == gen && s_switch_seq == seq) {
    if (!mute_mask) {
      flush_ab_exposure_locked(bt_now_ms());
      s_exposure_tracking_active = false;
    }
    control_action_t preset_cmd = {
        .action = ACTION_SET_PRESET,
        .value = (int16_t)target_preset,
    };
    (void)usb_driver_enqueue_command(preset_cmd);
    sent_preset = true;
  }
  xSemaphoreGive(s_mutex);

  if (!sent_preset) {
    return;
  }

  if (mute_mask) {
    if (!wait_switch_phase(SWITCH_POST_PRESET_SETTLE_MS, gen, seq)) {
      return;
    }
  }

  bool did_unmute = false;
  bool notify_done = false;

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (s_status.is_running && s_session_gen == gen && s_switch_seq == seq) {
    int64_t now_ms = bt_now_ms();
    did_unmute = s_muted_by_blind_test;
    s_muted_by_blind_test = false;
    s_current_playing_preset = target_preset;
    s_segment_liked = false;
    s_status.segment_liked = false;
    s_status.is_switching = false;
    if (s_status.mode == BLIND_TEST_MODE_AB) {
      s_exposure_start_ms = now_ms;
      s_exposure_tracking_active = true;
      s_next_ab_switch_ms = compute_next_ab_switch_ms(&s_ab_config, now_ms);
    }
    if (did_unmute) {
      enqueue_mute_command(false);
    }
    notify_done = mute_mask;
  }
  xSemaphoreGive(s_mutex);

  if (!did_unmute) {
    usb_driver_unblock_client();
  }
  if (notify_done) {
    notify_blind_test_changed();
  }
}

static void blind_test_worker_task(void *arg) {
  (void)arg;

  while (1) {
    bool has_switch = false;
    bool is_running = false;
    bool is_ab_mode = false;
    uint32_t gen = 0;
    uint32_t seq = 0;
    uint8_t target_preset = PRESET_NONE;
    bool mute_mask = true;
    TickType_t sleep_ticks = portMAX_DELAY;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    is_running = s_status.is_running;
    if (is_running) {
      int64_t now_ms = bt_now_ms();
      s_status.elapsed_ms = clamp_u32_ms(now_ms - s_test_start_ms);

      if (!usb_driver_is_connected()) {
        ESP_LOGW(TAG, "Amplifier USB disconnected; ending active blind test.");
        if (cancel_active_session_locked(now_ms, true)) {
          enqueue_mute_command(false);
        }
        xSemaphoreGive(s_mutex);
        usb_driver_refresh_filter_name();
        notify_blind_test_changed();
        continue;
      }

      if ((now_ms - s_test_start_ms) >= BLIND_TEST_MAX_SESSION_MS) {
        ESP_LOGW(TAG, "Blind test auto-stopped after 4-hour safety timeout.");
        if (cancel_active_session_locked(now_ms, true)) {
          enqueue_mute_command(false);
        }
        xSemaphoreGive(s_mutex);
        usb_driver_refresh_filter_name();
        notify_blind_test_changed();
        continue;
      }

      if (!s_switch_pending && s_status.mode == BLIND_TEST_MODE_AB &&
          now_ms >= s_next_ab_switch_ms) {
        uint8_t next_preset = pick_balanced_ab_preset_locked(
            s_ab_config.preset_a, s_ab_config.preset_b);
        ESP_LOGD(TAG, "A/B interval elapsed; queuing transition.");
        schedule_switch_locked(next_preset, s_ab_config.mute_on_switch);
      }

      if (s_switch_pending) {
        s_switch_pending = false;
        has_switch = true;
        gen = s_session_gen;
        seq = s_switch_seq;
        target_preset = s_pending_preset;
        mute_mask = s_pending_mute_mask;
      } else {
        is_ab_mode = (s_status.mode == BLIND_TEST_MODE_AB);
        if (is_ab_mode) {
          int64_t remaining_ms = s_next_ab_switch_ms - now_ms;
          uint32_t wait_ms =
              (remaining_ms <= 0)
                  ? 1U
                  : ((remaining_ms < (int64_t)AB_WORKER_POLL_INTERVAL_MS)
                         ? (uint32_t)remaining_ms
                         : AB_WORKER_POLL_INTERVAL_MS);
          sleep_ticks = pdMS_TO_TICKS(wait_ms);
          if (sleep_ticks == 0) {
            sleep_ticks = 1;
          }
        } else {
          sleep_ticks = pdMS_TO_TICKS(AB_WORKER_POLL_INTERVAL_MS);
          if (sleep_ticks == 0) {
            sleep_ticks = 1;
          }
        }
      }
    }
    xSemaphoreGive(s_mutex);

    if (has_switch) {
      execute_pending_switch(gen, seq, target_preset, mute_mask);
      continue;
    }

    (void)ulTaskNotifyTake(pdTRUE, sleep_ticks);
  }
}

/* ========================================================================== *
 * 3. Public Blind Test Control & Query API                                   *
 * ========================================================================== */

esp_err_t blind_test_init(blind_test_change_cb_t on_change, void *cb_ctx) {
  s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);
  if (s_mutex == NULL) {
    return ESP_ERR_NO_MEM;
  }

  s_on_change_cb = on_change;
  s_on_change_ctx = cb_ctx;
  memset(&s_status, 0, sizeof(s_status));

  if (s_worker_task_hdl == NULL) {
    BaseType_t created = xTaskCreatePinnedToCore(
        blind_test_worker_task, "blind_test", BLIND_TEST_TASK_STACK_SIZE, NULL,
        BLIND_TEST_TASK_PRIORITY, &s_worker_task_hdl, BLIND_TEST_TASK_CORE_ID);
    if (created != pdTRUE) {
      ESP_LOGE(TAG, "Failed to create blind_test worker task.");
      return ESP_ERR_NO_MEM;
    }
  }

  return ESP_OK;
}

bool blind_test_is_active(void) {
  bool active = false;
  if (s_mutex != NULL && xSemaphoreTake(s_mutex, portMAX_DELAY) == pdTRUE) {
    active = s_status.is_running;
    xSemaphoreGive(s_mutex);
  }
  return active;
}

bool blind_test_should_mask_state(void) {
  return blind_test_is_active();
}

bool blind_test_is_mute_switching(void) {
  bool switching = false;
  if (s_mutex != NULL && xSemaphoreTake(s_mutex, portMAX_DELAY) == pdTRUE) {
    switching =
        s_status.is_running && (s_status.is_switching || s_muted_by_blind_test);
    xSemaphoreGive(s_mutex);
  }
  return switching;
}

void blind_test_get_status(blind_test_status_t *out_status) {
  if (out_status == NULL) {
    return;
  }
  if (s_mutex != NULL && xSemaphoreTake(s_mutex, portMAX_DELAY) == pdTRUE) {
    *out_status = s_status;
    if (s_status.is_running) {
      out_status->elapsed_ms = clamp_u32_ms(bt_now_ms() - s_test_start_ms);
    }
    xSemaphoreGive(s_mutex);
  } else {
    memset(out_status, 0, sizeof(*out_status));
  }
}

esp_err_t blind_test_start_ab(const blind_ab_config_t *cfg) {
  if (cfg == NULL || !is_valid_preset_pair(cfg->preset_a, cfg->preset_b) ||
      cfg->min_time_s < 1U || cfg->max_time_s <= cfg->min_time_s ||
      cfg->max_time_s > BLIND_TEST_MAX_AB_TIME_S) {
    ESP_LOGW(TAG, "Invalid A/B test configuration rejected.");
    return ESP_ERR_INVALID_ARG;
  }
  if (!usb_driver_is_connected()) {
    ESP_LOGW(TAG, "Cannot start A/B test: Hypex USB not connected.");
    return ESP_ERR_INVALID_STATE;
  }
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  bool amp_was_muted = false;
  capture_pre_test_amp_state(cfg->preset_a, cfg->preset_b, &amp_was_muted);

  bool need_unmute = false;
  int64_t now_ms = bt_now_ms();

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  need_unmute = cancel_active_session_locked(now_ms, false);

  s_ab_config = *cfg;
  memset(&s_status, 0, sizeof(s_status));
  s_status.mode = BLIND_TEST_MODE_AB;
  s_status.is_running = true;
  s_status.is_finished = false;
  s_status.mute_on_switch = cfg->mute_on_switch;
  s_status.segment_liked = false;
  s_status.preset_a = cfg->preset_a;
  s_status.preset_b = cfg->preset_b;
  s_status.p_value = 1.0;

  s_test_start_ms = now_ms;
  s_exposure_start_ms = now_ms;
  s_exposure_tracking_active = false;
  s_current_playing_preset = PRESET_NONE;
  s_segment_liked = false;
  s_ab_last_picked_preset = PRESET_NONE;
  s_ab_consecutive_count = 0U;
  s_next_ab_switch_ms = compute_next_ab_switch_ms(&s_ab_config, now_ms);

  uint8_t initial_preset =
      pick_balanced_ab_preset_locked(cfg->preset_a, cfg->preset_b);
  schedule_switch_locked(initial_preset, cfg->mute_on_switch);
  if (!cfg->mute_on_switch && (need_unmute || amp_was_muted)) {
    enqueue_mute_command(false);
  }
  xSemaphoreGive(s_mutex);

  ESP_LOGI(TAG,
           "Started blind A/B test (presets %u vs %u, %" PRIu32 "..%" PRIu32
           " s, mute=%d).",
           (unsigned)cfg->preset_a, (unsigned)cfg->preset_b, cfg->min_time_s,
           cfg->max_time_s, (int)cfg->mute_on_switch);
  wake_worker_task();
  notify_blind_test_changed();
  return ESP_OK;
}

esp_err_t blind_test_record_ab_like(void) {
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  bool notify = false;
  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (s_status.mode != BLIND_TEST_MODE_AB || !s_status.is_running ||
      s_status.is_switching || s_muted_by_blind_test ||
      s_current_playing_preset == PRESET_NONE) {
    xSemaphoreGive(s_mutex);
    return ESP_ERR_INVALID_STATE;
  }

  /* Count at most 1 preference vote per listening interval to prevent chorus
   * multi-click skew. In unmuted mode, suppress live WS responses so repeated
   * taps cannot probe hidden switch boundaries. */
  if (!s_segment_liked) {
    if (s_current_playing_preset == s_status.preset_a) {
      s_status.likes_a++;
    } else if (s_current_playing_preset == s_status.preset_b) {
      s_status.likes_b++;
    } else {
      xSemaphoreGive(s_mutex);
      return ESP_ERR_INVALID_STATE;
    }
    s_segment_liked = true;
    s_status.segment_liked = true;
    s_status.likes_total = s_status.likes_a + s_status.likes_b;
    notify = s_status.mute_on_switch;
  }
  xSemaphoreGive(s_mutex);

  if (notify) {
    notify_blind_test_changed();
  }
  return ESP_OK;
}

esp_err_t blind_test_start_abx(const blind_abx_config_t *cfg) {
  if (cfg == NULL || !is_valid_preset_pair(cfg->preset_a, cfg->preset_b) ||
      cfg->total_trials < BLIND_TEST_MIN_ABX_TRIALS ||
      cfg->total_trials > BLIND_TEST_MAX_ABX_TRIALS) {
    ESP_LOGW(TAG, "Invalid ABX test configuration rejected.");
    return ESP_ERR_INVALID_ARG;
  }
  if (!usb_driver_is_connected()) {
    ESP_LOGW(TAG, "Cannot start ABX test: Hypex USB not connected.");
    return ESP_ERR_INVALID_STATE;
  }
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  capture_pre_test_amp_state(cfg->preset_a, cfg->preset_b, NULL);

  int64_t now_ms = bt_now_ms();

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  (void)cancel_active_session_locked(now_ms, false);

  s_abx_config = *cfg;
  /* Enforce mute-on-switch for all ABX sessions so DSP filter reload transients
   * (present only when switching to a different preset) can never reveal X. */
  s_abx_config.mute_on_switch = true;
  memset(&s_status, 0, sizeof(s_status));
  s_status.mode = BLIND_TEST_MODE_ABX;
  s_status.is_running = true;
  s_status.is_finished = false;
  s_status.mute_on_switch = true;
  s_status.preset_a = cfg->preset_a;
  s_status.preset_b = cfg->preset_b;
  s_status.active_slot = BLIND_ABX_SLOT_A;
  s_status.current_trial = 1U;
  s_status.completed_trials = 0U;
  s_status.total_trials = cfg->total_trials;
  s_status.correct_guesses = 0U;
  s_status.has_p_value = false;
  s_status.p_value = NAN;

  s_test_start_ms = now_ms;
  s_current_playing_preset = PRESET_NONE;
  s_secret_abx_preset_x = pick_random_preset(cfg->preset_a, cfg->preset_b);

  schedule_switch_locked(cfg->preset_a, true);
  xSemaphoreGive(s_mutex);

  ESP_LOGI(TAG, "Started blind ABX test (presets %u vs %u, %u trials, mute=1).",
           (unsigned)cfg->preset_a, (unsigned)cfg->preset_b,
           (unsigned)cfg->total_trials);
  wake_worker_task();
  notify_blind_test_changed();
  return ESP_OK;
}

esp_err_t blind_test_abx_select_slot(blind_abx_slot_t slot) {
  if (slot != BLIND_ABX_SLOT_A && slot != BLIND_ABX_SLOT_B &&
      slot != BLIND_ABX_SLOT_X) {
    return ESP_ERR_INVALID_ARG;
  }
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (s_status.mode != BLIND_TEST_MODE_ABX || !s_status.is_running) {
    xSemaphoreGive(s_mutex);
    return ESP_ERR_INVALID_STATE;
  }

  uint8_t target_preset = s_status.preset_a;
  if (slot == BLIND_ABX_SLOT_B) {
    target_preset = s_status.preset_b;
  } else if (slot == BLIND_ABX_SLOT_X) {
    target_preset = s_secret_abx_preset_x;
  }

  s_status.active_slot = slot;
  schedule_switch_locked(target_preset, true);
  xSemaphoreGive(s_mutex);

  wake_worker_task();
  notify_blind_test_changed();
  return ESP_OK;
}

esp_err_t blind_test_abx_submit_guess(bool guess_is_a) {
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  bool finished_now = false;
  uint16_t logged_correct = 0;
  uint16_t logged_completed = 0;

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (s_status.mode != BLIND_TEST_MODE_ABX || !s_status.is_running ||
      s_status.is_switching || s_muted_by_blind_test) {
    xSemaphoreGive(s_mutex);
    return ESP_ERR_INVALID_STATE;
  }

  uint8_t guessed_preset = guess_is_a ? s_status.preset_a : s_status.preset_b;
  if (guessed_preset == s_secret_abx_preset_x) {
    s_status.correct_guesses++;
  }
  s_status.completed_trials++;
  logged_correct = s_status.correct_guesses;
  logged_completed = s_status.completed_trials;

  if (s_status.completed_trials >= s_status.total_trials) {
    finished_now = true;
    s_status.current_trial = s_status.completed_trials;
    if (cancel_active_session_locked(bt_now_ms(), true)) {
      enqueue_mute_command(false);
    }
  } else {
    s_status.current_trial = (uint16_t)(s_status.completed_trials + 1U);
    s_secret_abx_preset_x =
        pick_random_preset(s_status.preset_a, s_status.preset_b);
    s_status.active_slot = BLIND_ABX_SLOT_A;
    schedule_switch_locked(s_status.preset_a, true);
  }
  xSemaphoreGive(s_mutex);

  if (!finished_now) {
    wake_worker_task();
  } else {
    ESP_LOGI(TAG, "ABX test completed (%u/%u correct).",
             (unsigned)logged_correct, (unsigned)logged_completed);
    usb_driver_refresh_filter_name();
  }

  notify_blind_test_changed();
  return ESP_OK;
}

esp_err_t blind_test_stop(void) {
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  bool was_running = false;
  bool need_unmute = false;
  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (s_status.mode != BLIND_TEST_MODE_NONE && s_status.is_running) {
    was_running = true;
    need_unmute = cancel_active_session_locked(bt_now_ms(), true);
    if (need_unmute) {
      enqueue_mute_command(false);
    }
  }
  xSemaphoreGive(s_mutex);

  if (!was_running) {
    return ESP_OK;
  }

  if (!need_unmute) {
    usb_driver_unblock_client();
  }
  ESP_LOGI(TAG, "Stopped active blind test.");
  usb_driver_refresh_filter_name();
  wake_worker_task();
  notify_blind_test_changed();
  return ESP_OK;
}

esp_err_t blind_test_reset(void) {
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  bool was_running = false;
  bool need_unmute = false;
  xSemaphoreTake(s_mutex, portMAX_DELAY);
  was_running = s_status.is_running;
  need_unmute = cancel_active_session_locked(bt_now_ms(), false);
  memset(&s_status, 0, sizeof(s_status));
  s_status.mode = BLIND_TEST_MODE_NONE;
  s_status.has_p_value = false;
  s_status.p_value = NAN;
  memset(&s_ab_config, 0, sizeof(s_ab_config));
  memset(&s_abx_config, 0, sizeof(s_abx_config));
  s_current_playing_preset = PRESET_NONE;
  s_secret_abx_preset_x = PRESET_NONE;
  s_segment_liked = false;
  s_has_saved_pre_test_state = false;
  s_saved_pre_test_preset = PRESET_NONE;
  s_saved_pre_test_muted = false;
  if (need_unmute) {
    enqueue_mute_command(false);
  }
  xSemaphoreGive(s_mutex);

  if (!need_unmute) {
    usb_driver_unblock_client();
  }
  if (was_running) {
    usb_driver_refresh_filter_name();
  }
  wake_worker_task();
  notify_blind_test_changed();
  return ESP_OK;
}

esp_err_t blind_test_disable_mode(void) {
  if (s_mutex == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  bool was_running = false;
  bool restore_saved = false;
  bool enqueued_cmd = false;

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  was_running = s_status.is_running;
  /* Clear any deferred volume write BEFORE releasing the mute-switch gate so
   * Core 1 cannot auto-unmute the amp on the blind-test preset before the
   * pre-test preset/mute restore commands are dispatched. */
  if (s_has_saved_pre_test_state &&
      (s_saved_pre_test_muted || s_status.is_switching ||
       s_muted_by_blind_test)) {
    usb_driver_clear_pending_volume();
  }
  bool need_unmute = cancel_active_session_locked(bt_now_ms(), false);
  memset(&s_status, 0, sizeof(s_status));
  s_status.mode = BLIND_TEST_MODE_NONE;
  s_status.has_p_value = false;
  s_status.p_value = NAN;
  memset(&s_ab_config, 0, sizeof(s_ab_config));
  memset(&s_abx_config, 0, sizeof(s_abx_config));
  s_current_playing_preset = PRESET_NONE;
  s_secret_abx_preset_x = PRESET_NONE;
  s_segment_liked = false;

  uint8_t restore_preset = PRESET_NONE;
  bool restore_muted = false;
  if (s_has_saved_pre_test_state) {
    restore_saved = true;
    restore_preset = s_saved_pre_test_preset;
    restore_muted = s_saved_pre_test_muted;
    s_has_saved_pre_test_state = false;
    s_saved_pre_test_preset = PRESET_NONE;
    s_saved_pre_test_muted = false;
  }

  if (restore_saved && usb_driver_is_connected()) {
    if (restore_preset >= PRESET_1 && restore_preset <= PRESET_3) {
      control_action_t p_cmd = {
          .action = ACTION_SET_PRESET,
          .value = (int16_t)restore_preset,
      };
      (void)usb_driver_enqueue_command(p_cmd);
    }
    enqueue_mute_command(restore_muted);
    enqueued_cmd = true;
  } else if (need_unmute) {
    enqueue_mute_command(false);
    enqueued_cmd = true;
  }
  xSemaphoreGive(s_mutex);

  if (!enqueued_cmd) {
    usb_driver_unblock_client();
  }

  if (was_running || restore_saved) {
    usb_driver_refresh_filter_name();
  }
  wake_worker_task();
  notify_blind_test_changed();
  return ESP_OK;
}
