#ifndef WIFI_PS_LOGIC_H
#define WIFI_PS_LOGIC_H

#include <stdbool.h>

/**
 * @brief Portable Wi-Fi modem power-save policy mirroring esp_wifi wifi_ps_type_t.
 */
typedef enum {
  WIFI_PS_POLICY_NONE = 0,
  WIFI_PS_POLICY_MIN_MODEM = 1,
  WIFI_PS_POLICY_MAX_MODEM = 2,
} wifi_ps_policy_t;

/**
 * @brief Select the Wi-Fi modem power-save mode from Setup AP, standby, and
 *        recent client-activity state.
 *
 * - Setup AP active:                     WIFI_PS_POLICY_NONE
 * - STA, amp in standby, client active:  WIFI_PS_POLICY_MIN_MODEM
 * - STA, amp in standby, client idle:    WIFI_PS_POLICY_MAX_MODEM
 * - STA, amp active, client active:      WIFI_PS_POLICY_NONE
 * - STA, amp active, client idle:        WIFI_PS_POLICY_MIN_MODEM
 */
static inline wifi_ps_policy_t wifi_select_ps_policy(bool ap_active,
                                                     bool amp_standby,
                                                     bool client_active) {
  if (ap_active) {
    return WIFI_PS_POLICY_NONE;
  }
  if (amp_standby) {
    return client_active ? WIFI_PS_POLICY_MIN_MODEM : WIFI_PS_POLICY_MAX_MODEM;
  }
  return client_active ? WIFI_PS_POLICY_NONE : WIFI_PS_POLICY_MIN_MODEM;
}

#endif  // WIFI_PS_LOGIC_H
