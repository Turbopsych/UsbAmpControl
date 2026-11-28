#ifndef WEB_SECURITY_H
#define WEB_SECURITY_H

#include <stdbool.h>

/**
 * @brief Validate an HTTP Host / Origin authority against mDNS hostname,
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
 * @brief Validate that an IEEE-754 double represents an exact integer in
 *        [@p min_val .. @p max_val] (rejecting NaN, Inf, fractions, and out-of-range).
 */
bool web_parse_bounded_double_int(double d, int min_val, int max_val,
                                  int *out_val);

#endif  // WEB_SECURITY_H
