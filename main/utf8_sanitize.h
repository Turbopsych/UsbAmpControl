#ifndef UTF8_SANITIZE_H
#define UTF8_SANITIZE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Copy and sanitize a raw byte buffer (stopping at NUL or @p max_src_len)
 *        into valid printable UTF-8 (RFC 3629), replacing control bytes or
 *        ill-formed sequences with '?' and never splitting multi-byte
 *        codepoints across the destination buffer boundary.
 */
void utf8_sanitize_bytes(const uint8_t *src, size_t max_src_len, char *dst,
                         size_t dst_size);

/**
 * @brief Sanitize a NUL-terminated C string into valid printable UTF-8 so
 *        outbound WebSocket JSON frames never violate RFC 6455 UTF-8 rules.
 */
void utf8_sanitize_cstr(const char *src, char *dst, size_t dst_size);

#endif  // UTF8_SANITIZE_H
