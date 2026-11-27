#include "web_security.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static char ascii_tolower(char c) {
  if (c >= 'A' && c <= 'Z') {
    return (char)(c + ('a' - 'A'));
  }
  return c;
}

static bool ascii_ieq(const char *a, const char *b) {
  if (a == NULL || b == NULL) {
    return false;
  }
  while (*a != '\0' && *b != '\0') {
    if (ascii_tolower(*a) != ascii_tolower(*b)) {
      return false;
    }
    a++;
    b++;
  }
  return (*a == '\0' && *b == '\0');
}

static bool ascii_istartswith(const char *str, const char *prefix) {
  if (str == NULL || prefix == NULL) {
    return false;
  }
  while (*prefix != '\0') {
    if (*str == '\0' || ascii_tolower(*str) != ascii_tolower(*prefix)) {
      return false;
    }
    str++;
    prefix++;
  }
  return true;
}

static bool is_valid_port_suffix(const char *colon) {
  if (colon == NULL || colon[0] != ':') {
    return false;
  }
  const char *p = colon + 1;
  if (*p == '\0') {
    return false;
  }
  uint32_t port = 0U;
  while (*p != '\0') {
    if (*p < '0' || *p > '9') {
      return false;
    }
    port = port * 10U + (uint32_t)(*p - '0');
    if (port > 65535U) {
      return false;
    }
    p++;
  }
  return port >= 1U;
}

bool web_is_allowed_host_authority(const char *authority,
                                   const char *mdns_hostname,
                                   const char *ap_ip_str, bool ap_active,
                                   const char *sta_ip_str) {
  if (authority == NULL || authority[0] == '\0') {
    return false;
  }

  /* Allow bracketed IPv6 literal addresses (cannot be forged via DNS rebinding) */
  if (authority[0] == '[') {
    const char *close_bracket = strchr(authority, ']');
    if (close_bracket == NULL || close_bracket == authority + 1) {
      return false;
    }
    if (close_bracket[1] == '\0') {
      return true;
    }
    return is_valid_port_suffix(&close_bracket[1]);
  }

  const char *colon = strchr(authority, ':');
  if (colon != NULL && !is_valid_port_suffix(colon)) {
    return false;
  }
  size_t host_len =
      (colon != NULL) ? (size_t)(colon - authority) : strlen(authority);
  /* Strip optional single trailing DNS dot (e.g. amp.local.) */
  if (host_len > 0U && authority[host_len - 1U] == '.') {
    host_len--;
  }
  if (host_len == 0U || host_len >= 64U) {
    return false;
  }

  char host[64];
  memcpy(host, authority, host_len);
  host[host_len] = '\0';

  if (mdns_hostname != NULL && mdns_hostname[0] != '\0') {
    if (ascii_ieq(host, mdns_hostname)) {
      return true;
    }
    size_t mdns_len = strlen(mdns_hostname);
    if (mdns_len + 6U < sizeof(host)) {
      char fqdn[64];
      memcpy(fqdn, mdns_hostname, mdns_len);
      memcpy(&fqdn[mdns_len], ".local", 7U);
      if (ascii_ieq(host, fqdn)) {
        return true;
      }
    }
  }

  if (ap_active && ap_ip_str != NULL && ap_ip_str[0] != '\0' &&
      strcmp(host, ap_ip_str) == 0) {
    return true;
  }

  if (sta_ip_str != NULL && sta_ip_str[0] != '\0' &&
      strcmp(host, sta_ip_str) == 0) {
    return true;
  }

  return false;
}

bool web_is_allowed_origin_header(const char *origin_hdr,
                                  const char *mdns_hostname,
                                  const char *ap_ip_str, bool ap_active,
                                  const char *sta_ip_str) {
  if (origin_hdr == NULL || origin_hdr[0] == '\0') {
    return false;
  }

  const char *authority = NULL;
  if (ascii_istartswith(origin_hdr, "http://")) {
    authority = origin_hdr + 7;
  } else if (ascii_istartswith(origin_hdr, "https://")) {
    authority = origin_hdr + 8;
  } else {
    return false;
  }

  /* RFC 6454 serialized Origin headers carry scheme://host[:port] with no path
   * or userinfo; allow at most a single trailing '/' with nothing after it. */
  if (strchr(authority, '@') != NULL) {
    return false;
  }
  const char *slash = strchr(authority, '/');
  if (slash != NULL && slash[1] != '\0') {
    return false;
  }

  size_t auth_len =
      (slash != NULL) ? (size_t)(slash - authority) : strlen(authority);
  if (auth_len == 0U || auth_len >= 96U) {
    return false;
  }

  char origin_auth[96];
  memcpy(origin_auth, authority, auth_len);
  origin_auth[auth_len] = '\0';

  return web_is_allowed_host_authority(origin_auth, mdns_hostname, ap_ip_str,
                                       ap_active, sta_ip_str);
}

bool web_parse_bounded_double_int(double d, int min_val, int max_val,
                                  int *out_val) {
  if (out_val == NULL || !isfinite(d) || d < (double)min_val ||
      d > (double)max_val) {
    return false;
  }
  int iv = (int)d;
  if ((double)iv != d) {
    return false;
  }
  *out_val = iv;
  return true;
}
