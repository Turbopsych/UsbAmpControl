#include "utf8_sanitize.h"

void utf8_sanitize_bytes(const uint8_t *src, size_t max_src_len, char *dst,
                         size_t dst_size) {
  if (dst == NULL || dst_size == 0U) {
    return;
  }
  if (src == NULL) {
    dst[0] = '\0';
    return;
  }

  const size_t out_cap = dst_size - 1U;
  size_t out_idx = 0U;
  size_t i = 0U;

  while (i < max_src_len && out_idx < out_cap) {
    uint8_t b0 = src[i];
    if (b0 == 0x00U) {
      break;
    }

    /* Printable ASCII (0x20..0x7E) */
    if (b0 >= 0x20U && b0 <= 0x7EU) {
      dst[out_idx++] = (char)b0;
      i++;
      continue;
    }

    /* 2-byte UTF-8: C2..DF, 80..BF (rejects C0..C1 overlongs) */
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
      if ((i + 1U) < max_src_len) {
        uint8_t b1 = src[i + 1U];
        if ((b1 & 0xC0U) == 0x80U) {
          if ((out_idx + 2U) > out_cap) {
            break;
          }
          dst[out_idx++] = (char)b0;
          dst[out_idx++] = (char)b1;
          i += 2U;
          continue;
        }
      }
      dst[out_idx++] = '?';
      i++;
      continue;
    }

    /* 3-byte UTF-8: E0..EF, excluding E0 overlongs and ED UTF-16 surrogates.
     * Check each continuation byte sequentially so a NUL terminator (0x00) is
     * never read past when max_src_len == SIZE_MAX. */
    if (b0 >= 0xE0U && b0 <= 0xEFU) {
      if ((i + 2U) < max_src_len) {
        uint8_t b1 = src[i + 1U];
        if ((b1 & 0xC0U) == 0x80U && !(b0 == 0xE0U && b1 < 0xA0U) &&
            !(b0 == 0xEDU && b1 >= 0xA0U)) {
          uint8_t b2 = src[i + 2U];
          if ((b2 & 0xC0U) == 0x80U) {
            if ((out_idx + 3U) > out_cap) {
              break;
            }
            dst[out_idx++] = (char)b0;
            dst[out_idx++] = (char)b1;
            dst[out_idx++] = (char)b2;
            i += 3U;
            continue;
          }
        }
      }
      dst[out_idx++] = '?';
      i++;
      continue;
    }

    /* 4-byte UTF-8: F0..F4, excluding F0 overlongs and > U+10FFFF.
     * Check each continuation byte sequentially to avoid reading past NUL. */
    if (b0 >= 0xF0U && b0 <= 0xF4U) {
      if ((i + 3U) < max_src_len) {
        uint8_t b1 = src[i + 1U];
        if ((b1 & 0xC0U) == 0x80U && !(b0 == 0xF0U && b1 < 0x90U) &&
            !(b0 == 0xF4U && b1 >= 0x90U)) {
          uint8_t b2 = src[i + 2U];
          if ((b2 & 0xC0U) == 0x80U) {
            uint8_t b3 = src[i + 3U];
            if ((b3 & 0xC0U) == 0x80U) {
              if ((out_idx + 4U) > out_cap) {
                break;
              }
              dst[out_idx++] = (char)b0;
              dst[out_idx++] = (char)b1;
              dst[out_idx++] = (char)b2;
              dst[out_idx++] = (char)b3;
              i += 4U;
              continue;
            }
          }
        }
      }
      dst[out_idx++] = '?';
      i++;
      continue;
    }

    /* Control characters (0x01..0x1F, 0x7F) or invalid lead/continuation byte */
    dst[out_idx++] = '?';
    i++;
  }

  dst[out_idx] = '\0';
}

void utf8_sanitize_cstr(const char *src, char *dst, size_t dst_size) {
  utf8_sanitize_bytes((const uint8_t *)src, SIZE_MAX, dst, dst_size);
}
