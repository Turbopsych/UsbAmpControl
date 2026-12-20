#ifndef WEB_SECURITY_H
#define WEB_SECURITY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WEB_OTA_MIN_HEADER_LEN 288U /* 24B image_hdr + 8B seg_hdr + 256B app_desc */
#define WEB_HOSTNAME_MAX_LEN 32U

/**
 * @brief Normalize (lowercase) and validate a user-configured mDNS hostname.
 *        Valid hostnames are 1..32 ASCII characters from [a-z0-9-], must not
 *        start or end with '-', and must not be the reserved "localhost".
 */
bool web_normalize_hostname(const char *input, char *out, size_t out_size);

/**
 * @brief Validate an HTTP Host / Origin authority against mDNS hostname
 *        (including mDNS collision-mangled B-<1..3 digits> forms),
 *        optional active SoftAP IP, or current STA IPv4 to block DNS-rebinding
 *        and cross-origin attacks (bracketed IPv6 literals are rejected).
 */
bool web_is_allowed_host_authority(const char *authority,
                                   const char *mdns_hostname,
                                   const char *ap_ip_str, bool ap_active,
                                   const char *sta_ip_str);

/**
 * @brief Validate an HTTP/WebSocket Origin header against allowed local hosts.
 */
bool web_is_allowed_origin_header(const char *origin_hdr,
                                  const char *mdns_hostname,
                                  const char *ap_ip_str, bool ap_active,
                                  const char *sta_ip_str);

/**
 * @brief Validate that a privileged LAN-only endpoint (/ws, /api/ota/...) is
 *        accessed strictly over STA LAN (not while Setup SoftAP is active,
 *        not while STA is disconnected, and never via the SoftAP IP).
 *
 * @p origin_hdr may be NULL when no Origin header was sent (non-browser clients).
 */
bool web_is_allowed_lan_only_request(const char *host_hdr,
                                     const char *origin_hdr,
                                     const char *mdns_hostname,
                                     const char *ap_ip_str, bool ap_active,
                                     bool sta_connected,
                                     const char *sta_ip_str);

/**
 * @brief Validate that an IEEE-754 double represents an exact integer in
 *        [@p min_val .. @p max_val] (rejecting NaN, Inf, fractions, and out-of-range).
 */
bool web_parse_bounded_double_int(double d, int min_val, int max_val,
                                  int *out_val);

/**
 * @brief Validate the leading 288 bytes of an ESP-IDF firmware binary
 *        (esp_image_header_t + esp_image_segment_header_t + esp_app_desc_t)
 *        against expected chip ID and project name before erasing OTA flash.
 */
bool web_validate_ota_image_header(const uint8_t *buf, size_t len,
                                   uint16_t expected_chip_id,
                                   const char *expected_project_name,
                                   char *out_version, size_t out_version_size);

/**
 * @brief Verify in O(n) time that JSON container ('{' / '[') nesting depth does
 *        not exceed @p max_depth, ignoring brackets inside quoted strings and
 *        handling backslash escapes safely. Returns false if @p json is NULL or
 *        if nesting exceeds @p max_depth.
 */
bool web_json_depth_within_limit(const char *json, size_t max_depth);

#endif  // WEB_SECURITY_H
