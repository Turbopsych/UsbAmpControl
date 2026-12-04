#include "webhook_http.h"

#include <stdio.h>
#include <string.h>

typedef struct {
  const char *host_start;
  size_t host_len;
  uint16_t port;
  bool has_explicit_port;
  const char *target_start;
  size_t target_len;
} webhook_parsed_url_t;

static bool is_valid_host_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
         c == '-';
}

static bool is_ascii_digit(unsigned char c) { return c >= '0' && c <= '9'; }

static bool parse_url_internal(const char *url, webhook_parsed_url_t *out) {
  if (url == NULL) {
    return false;
  }

  /* Rule 1 & Rule 2: length 1..WEBHOOK_URL_MAX_LEN, bytes 0x21..0x7E, no '#'. */
  size_t len = 0;
  while (url[len] != '\0') {
    if (len >= WEBHOOK_URL_MAX_LEN) {
      return false;
    }
    unsigned char c = (unsigned char)url[len];
    if (c < 0x21U || c > 0x7EU || c == '#') {
      return false;
    }
    len++;
  }
  if (len == 0U) {
    return false;
  }

  /* Rule 3: lowercase "http://" prefix. */
  static const char k_prefix[] = "http://";
  const size_t prefix_len = sizeof(k_prefix) - 1U;
  if (len <= prefix_len || memcmp(url, k_prefix, prefix_len) != 0) {
    return false;
  }

  /* Rule 4: host up to first ':', '/', '?', or end; >= 1 char from [a-z0-9.-]. */
  size_t pos = prefix_len;
  const size_t host_start = pos;
  while (pos < len && url[pos] != ':' && url[pos] != '/' && url[pos] != '?') {
    if (!is_valid_host_char((unsigned char)url[pos])) {
      return false;
    }
    pos++;
  }
  const size_t host_len = pos - host_start;
  if (host_len == 0U || host_len > WEBHOOK_HOST_MAX_LEN) {
    return false;
  }

  /* Rule 5: optional ":<port>" (1..5 digits, value 1..65535), followed by '/',
   * '?', or end. Default port is 80. */
  uint16_t port = 80U;
  bool has_explicit_port = false;
  if (pos < len && url[pos] == ':') {
    has_explicit_port = true;
    pos++;
    const size_t port_start = pos;
    uint32_t port_val = 0U;
    while (pos < len && url[pos] != '/' && url[pos] != '?') {
      unsigned char c = (unsigned char)url[pos];
      if (!is_ascii_digit(c)) {
        return false;
      }
      if ((pos - port_start) >= 5U) {
        return false;
      }
      port_val = port_val * 10U + (uint32_t)(c - '0');
      pos++;
    }
    const size_t port_digits = pos - port_start;
    if (port_digits == 0U || port_val < 1U || port_val > 65535U) {
      return false;
    }
    port = (uint16_t)port_val;
  }

  /* Rule 6: remainder is the request target (empty, starts with '/', or '?'). */
  if (pos < len && url[pos] != '/' && url[pos] != '?') {
    return false;
  }

  if (out != NULL) {
    out->host_start = url + host_start;
    out->host_len = host_len;
    out->port = port;
    out->has_explicit_port = has_explicit_port;
    out->target_start = url + pos;
    out->target_len = len - pos;
  }
  return true;
}

bool webhook_http_parse_url(const char *url, char *host, size_t host_size,
                            uint16_t *port) {
  webhook_parsed_url_t parsed;
  if (!parse_url_internal(url, &parsed)) {
    return false;
  }
  if (host != NULL) {
    if (host_size <= parsed.host_len) {
      return false;
    }
    memcpy(host, parsed.host_start, parsed.host_len);
    host[parsed.host_len] = '\0';
  }
  if (port != NULL) {
    *port = parsed.port;
  }
  return true;
}

bool webhook_http_url_is_valid(const char *url) {
  return webhook_http_parse_url(url, NULL, 0U, NULL);
}

int webhook_http_build_request(char *buf, size_t size, const char *url) {
  if (buf == NULL || size == 0U) {
    return -1;
  }

  webhook_parsed_url_t parsed;
  if (!parse_url_internal(url, &parsed)) {
    return -1;
  }

  const char *target_prefix = "";
  if (parsed.target_len == 0U || parsed.target_start[0] == '?') {
    target_prefix = "/";
  }

  int written;
  if (parsed.has_explicit_port) {
    written = snprintf(buf, size,
                       "GET %s%.*s HTTP/1.1\r\n"
                       "Host: %.*s:%u\r\n"
                       "User-Agent: UsbAmpControl\r\n"
                       "Connection: close\r\n"
                       "\r\n",
                       target_prefix, (int)parsed.target_len,
                       parsed.target_start, (int)parsed.host_len,
                       parsed.host_start, (unsigned)parsed.port);
  } else {
    written = snprintf(buf, size,
                       "GET %s%.*s HTTP/1.1\r\n"
                       "Host: %.*s\r\n"
                       "User-Agent: UsbAmpControl\r\n"
                       "Connection: close\r\n"
                       "\r\n",
                       target_prefix, (int)parsed.target_len,
                       parsed.target_start, (int)parsed.host_len,
                       parsed.host_start);
  }

  if (written < 0 || (size_t)written >= size) {
    return -1;
  }
  return written;
}

int webhook_http_parse_status(const char *buf, size_t len) {
  if (buf == NULL || len < 12U) {
    return 0;
  }
  if (memcmp(buf, "HTTP/1.", 7U) != 0) {
    return 0;
  }
  if (!is_ascii_digit((unsigned char)buf[7]) || buf[8] != ' ') {
    return 0;
  }
  if (!is_ascii_digit((unsigned char)buf[9]) ||
      !is_ascii_digit((unsigned char)buf[10]) ||
      !is_ascii_digit((unsigned char)buf[11])) {
    return 0;
  }

  int status = ((int)(buf[9] - '0') * 100) + ((int)(buf[10] - '0') * 10) +
               (int)(buf[11] - '0');
  if (status < 100 || status > 599) {
    return 0;
  }
  return status;
}
