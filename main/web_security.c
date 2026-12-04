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

  /* Reject bracketed IPv6 literals: the firmware never assigns or advertises an
   * IPv6 address, and accepting arbitrary literals let any page served from an
   * IPv6 host (Origin: http://[2001:db8::x]) pass the cross-origin check and
   * take over /ws. */
  if (authority[0] == '[') {
    return false;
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

bool web_is_allowed_lan_only_request(const char *host_hdr,
                                     const char *origin_hdr,
                                     const char *mdns_hostname,
                                     const char *ap_ip_str, bool ap_active,
                                     bool sta_connected,
                                     const char *sta_ip_str) {
  if (ap_active || !sta_connected) {
    return false;
  }
  if (ap_ip_str != NULL && ap_ip_str[0] != '\0' &&
      web_is_allowed_host_authority(host_hdr, NULL, ap_ip_str, true, NULL)) {
    return false;
  }
  if (!web_is_allowed_host_authority(host_hdr, mdns_hostname, NULL, false,
                                     sta_ip_str)) {
    return false;
  }
  if (origin_hdr != NULL) {
    if (ap_ip_str != NULL && ap_ip_str[0] != '\0' &&
        web_is_allowed_origin_header(origin_hdr, NULL, ap_ip_str, true, NULL)) {
      return false;
    }
    if (!web_is_allowed_origin_header(origin_hdr, mdns_hostname, NULL, false,
                                      sta_ip_str)) {
      return false;
    }
  }
  return true;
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

bool web_validate_ota_image_header(const uint8_t *buf, size_t len,
                                   uint16_t expected_chip_id,
                                   const char *expected_project_name,
                                   char *out_version, size_t out_version_size) {
  if (out_version != NULL && out_version_size > 0U) {
    out_version[0] = '\0';
  }
  if (buf == NULL || len < WEB_OTA_MIN_HEADER_LEN ||
      expected_project_name == NULL || expected_project_name[0] == '\0') {
    return false;
  }

  /* Byte 0: ESP_IMAGE_HEADER_MAGIC (0xE9) */
  if (buf[0] != 0xE9U) {
    return false;
  }

  /* Bytes 12..13: little-endian esp_chip_id_t (e.g., 9 = ESP32-S3) */
  uint16_t chip_id = (uint16_t)buf[12] | ((uint16_t)buf[13] << 8);
  if (chip_id != expected_chip_id) {
    return false;
  }

  /* Bytes 32..35: ESP_APP_DESC_MAGIC_WORD (0xABCD5432 little-endian) */
  uint32_t app_magic = (uint32_t)buf[32] | ((uint32_t)buf[33] << 8) |
                       ((uint32_t)buf[34] << 16) | ((uint32_t)buf[35] << 24);
  if (app_magic != 0xABCD5432UL) {
    return false;
  }

  /* Bytes 80..111: project_name[32] — must be NUL-terminated and exact match */
  const char *proj_field = (const char *)&buf[80];
  size_t proj_len = 0U;
  while (proj_len < 32U && proj_field[proj_len] != '\0') {
    proj_len++;
  }
  if (proj_len == 32U || strlen(expected_project_name) != proj_len ||
      memcmp(proj_field, expected_project_name, proj_len) != 0) {
    return false;
  }

  /* Bytes 48..79: version[32] */
  if (out_version != NULL && out_version_size > 0U) {
    const char *ver_field = (const char *)&buf[48];
    size_t ver_len = 0U;
    while (ver_len < 32U && ver_field[ver_len] != '\0') {
      ver_len++;
    }
    size_t copy_len =
        (ver_len < (out_version_size - 1U)) ? ver_len : (out_version_size - 1U);
    memcpy(out_version, ver_field, copy_len);
    out_version[copy_len] = '\0';
  }

  return true;
}
