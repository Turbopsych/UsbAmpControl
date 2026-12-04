#ifndef WEBHOOK_HTTP_H
#define WEBHOOK_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WEBHOOK_URL_MAX_LEN 256U
#define WEBHOOK_HOST_MAX_LEN 249U

/**
 * @brief Validate a webhook URL and optionally extract its host and port.
 *
 * @param url       NUL-terminated URL string.
 * @param host      Optional output buffer for the lowercase host (may be NULL).
 * @param host_size Size of @p host in bytes (ignored when @p host is NULL).
 * @param port      Optional output for the TCP port (defaults to 80; may be NULL).
 * @return true if @p url satisfies all rules and @p host (if non-NULL) fits.
 */
bool webhook_http_parse_url(const char *url, char *host, size_t host_size,
                            uint16_t *port);

/**
 * @brief Validate a webhook URL without producing parsed outputs.
 */
bool webhook_http_url_is_valid(const char *url);

/**
 * @brief Build the HTTP/1.1 GET request for a validated webhook URL.
 *
 * @param buf  Output buffer receiving the request plus a terminating NUL.
 * @param size Size of @p buf in bytes.
 * @param url  Webhook URL.
 * @return Length of the request in bytes (excluding NUL), or -1 on invalid URL
 *         or insufficient buffer size.
 */
int webhook_http_build_request(char *buf, size_t size, const char *url);

/**
 * @brief Parse the HTTP/1.x status code from the leading bytes of a response.
 *
 * @param buf Response buffer (need not be NUL-terminated).
 * @param len Number of valid bytes in @p buf.
 * @return Status code in [100, 599], or 0 if invalid or incomplete.
 */
int webhook_http_parse_status(const char *buf, size_t len);

#endif  // WEBHOOK_HTTP_H
