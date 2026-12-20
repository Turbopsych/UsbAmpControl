#include <stdlib.h>
#include <string.h>

#include "test_harness.h"
#include "utf8_sanitize.h"
#include "web_security.h"

static void test_utf8_valid_and_malformed_sequences(void) {
  char out[64];

  /* Valid ASCII + 2-byte ("ä" C3 A4) + 3-byte ("€" E2 82 AC) + 4-byte (F0 9F 8E B5) */
  const char *valid = "LRAI_\xC3\xA4_\xE2\x82\xAC_\xF0\x9F\x8E\xB5";
  utf8_sanitize_cstr(valid, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, valid);

  /* Reject overlong 2-byte (C0 AF), UTF-16 surrogate (ED A0 80), >U+10FFFF (F4 90 80 80),
   * and control char (0x07) -> each invalid byte replaced with '?' */
  const uint8_t bad[] = {'A',  0xC0, 0xAF, 'B',  0xED, 0xA0, 0x80, 'C',
                         0xF4, 0x90, 0x80, 0x80, 0x07, 'Z',  0x00};
  utf8_sanitize_bytes(bad, sizeof(bad), out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "A??B???C?????Z");

  /* Clean codepoint-boundary truncation: dst_size = 4 (3 chars max) with "AB" + "€" (3B)
   * must stop cleanly at "AB" without splitting E2 82 AC or appending '?' */
  char tiny[4];
  utf8_sanitize_cstr("AB\xE2\x82\xAC", tiny, sizeof(tiny));
  TEST_ASSERT_STR_EQ(tiny, "AB");

  /* Genuinely truncated source buffer ("AB" + incomplete E2 82, len=4) emits '?' */
  const uint8_t trunc_src[] = {'A', 'B', 0xE2, 0x82};
  utf8_sanitize_bytes(trunc_src, sizeof(trunc_src), out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "AB??");

  /* Exact-size heap allocations for ASan verification: utf8_sanitize_cstr must
   * never read past the NUL byte when a 3- or 4-byte lead sequence is truncated
   * at the end of a C-string. */
  char *exact_4b = (char *)malloc(2U);
  TEST_ASSERT(exact_4b != NULL);
  exact_4b[0] = (char)0xF0;
  exact_4b[1] = '\0';
  utf8_sanitize_cstr(exact_4b, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "?");
  free(exact_4b);

  char *exact_3b = (char *)malloc(3U);
  TEST_ASSERT(exact_3b != NULL);
  exact_3b[0] = (char)0xE2;
  exact_3b[1] = (char)0x82;
  exact_3b[2] = '\0';
  utf8_sanitize_cstr(exact_3b, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "??");
  free(exact_3b);

  /* Exact-size heap allocations for truncated 2-byte and 4-byte sequences */
  char *exact_2b = (char *)malloc(2U);
  TEST_ASSERT(exact_2b != NULL);
  exact_2b[0] = (char)0xC3;
  exact_2b[1] = '\0';
  utf8_sanitize_cstr(exact_2b, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "?");
  free(exact_2b);

  char *exact_4b_2 = (char *)malloc(3U);
  TEST_ASSERT(exact_4b_2 != NULL);
  exact_4b_2[0] = (char)0xF0;
  exact_4b_2[1] = (char)0x9F;
  exact_4b_2[2] = '\0';
  utf8_sanitize_cstr(exact_4b_2, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "??");
  free(exact_4b_2);

  char *exact_4b_3 = (char *)malloc(4U);
  TEST_ASSERT(exact_4b_3 != NULL);
  exact_4b_3[0] = (char)0xF0;
  exact_4b_3[1] = (char)0x9F;
  exact_4b_3[2] = (char)0x8E;
  exact_4b_3[3] = '\0';
  utf8_sanitize_cstr(exact_4b_3, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "???");
  free(exact_4b_3);

  /* Truncated 2-byte and 4-byte buffers via utf8_sanitize_bytes */
  const uint8_t trunc_2b[] = {'X', 0xC3};
  utf8_sanitize_bytes(trunc_2b, sizeof(trunc_2b), out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "X?");

  const uint8_t trunc_4b[] = {'X', 0xF0, 0x9F, 0x8E};
  utf8_sanitize_bytes(trunc_4b, sizeof(trunc_4b), out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "X???");

  /* NULL inputs and small/zero dst_size handling */
  out[0] = 'K';
  out[1] = '\0';
  utf8_sanitize_cstr(NULL, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "");

  out[0] = 'K';
  utf8_sanitize_bytes(NULL, 4U, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "");

  utf8_sanitize_cstr("abc", NULL, 16U);

  char sentinel[2] = {'S', 'T'};
  utf8_sanitize_cstr("abc", sentinel, 0U);
  TEST_ASSERT(sentinel[0] == 'S' && sentinel[1] == 'T');

  char dst1[1] = {'X'};
  utf8_sanitize_cstr("abc", dst1, sizeof(dst1));
  TEST_ASSERT_STR_EQ(dst1, "");

  char dst2[2];
  utf8_sanitize_cstr("\xC3\xA4", dst2, sizeof(dst2));
  TEST_ASSERT_STR_EQ(dst2, "");

  char dst4[4];
  utf8_sanitize_cstr("\xF0\x9F\x8E\xB5", dst4, sizeof(dst4));
  TEST_ASSERT_STR_EQ(dst4, "");

  /* Boundary codepoints:
   * 0x1F (ctrl), 0x20 (' '), 0x7E ('~'), 0x7F (DEL), 0x80 (lone cont),
   * U+0080 (C2 80), U+07FF (DF BF), U+0800 (E0 A0 80),
   * U+D7FF (ED 9F BF), U+D800 (ED A0 80, surrogate), U+DFFF (ED BF BF, surrogate),
   * U+E000 (EE 80 80), U+FFFF (EF BF BF),
   * U+10000 (F0 90 80 80), U+10FFFF (F4 8F BF BF) */
  const uint8_t ascii_edges[] = {0x1F, 0x20, 0x7E, 0x7F, 0x80};
  utf8_sanitize_bytes(ascii_edges, sizeof(ascii_edges), out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "? ~??");

  const char *valid_bounds =
      "\xC2\x80"          /* U+0080 */
      "\xDF\xBF"          /* U+07FF */
      "\xE0\xA0\x80"      /* U+0800 */
      "\xED\x9F\xBF"      /* U+D7FF */
      "\xEE\x80\x80"      /* U+E000 */
      "\xEF\xBF\xBF"      /* U+FFFF */
      "\xF0\x90\x80\x80"  /* U+10000 */
      "\xF4\x8F\xBF\xBF"; /* U+10FFFF */
  utf8_sanitize_cstr(valid_bounds, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, valid_bounds);

  /* Overlong encodings (2B C1 BF, 3B E0 9F BF, 4B F0 8F BF BF) and high surrogate
   * end (U+DFFF = ED BF BF) */
  const uint8_t overlongs[] = {
      0xC1, 0xBF,             /* 2-byte overlong */
      0xE0, 0x9F, 0xBF,       /* 3-byte overlong (< U+0800) */
      0xED, 0xBF, 0xBF,       /* U+DFFF surrogate */
      0xF0, 0x8F, 0xBF, 0xBF, /* 4-byte overlong (< U+10000) */
      0xF5, 0x80, 0x80, 0x80, /* > U+10FFFF lead byte */
  };
  utf8_sanitize_bytes(overlongs, sizeof(overlongs), out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "????????????????");
}

static void test_host_and_origin_validation(void) {
  /* RFC 5737 TEST-NET-1 documentation IP for STA IP tests */
  const char *sta_ip = "192.0.2.42";
  const char *ap_ip = "192.168.4.1";

  /* Legitimate mDNS and STA IP hosts */
  TEST_ASSERT(web_is_allowed_host_authority("amp.local", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("AMP.LOCAL:80", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("amp.local.", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("amp", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("192.0.2.42:80", "amp", ap_ip, false, sta_ip));

  /* Port boundary checks: :65535 valid, :65536 and trailing ':' rejected */
  TEST_ASSERT(web_is_allowed_host_authority("amp.local:65535", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local:65536", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local:", "amp", ap_ip, false, sta_ip));

  /* Bracketed and unbracketed IPv6 literals -> rejected */
  TEST_ASSERT(!web_is_allowed_host_authority("[fe80::1]", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("[fe80::1]:80", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("[2001:db8::1]", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("fe80::1", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("::1", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("2001:db8::1", "amp", ap_ip, true, sta_ip));

  /* Overlong authority (>= 64 chars) and Origin (>= 96 chars) -> rejected */
  char long_auth[70];
  memset(long_auth, 'a', 64U);
  long_auth[64] = '\0';
  TEST_ASSERT(!web_is_allowed_host_authority(long_auth, "amp", ap_ip, true, sta_ip));

  char long_origin[120];
  memcpy(long_origin, "http://", 7U);
  memset(&long_origin[7], 'a', 96U);
  long_origin[7 + 96] = '\0';
  TEST_ASSERT(!web_is_allowed_origin_header(long_origin, "amp", ap_ip, true, sta_ip));

  /* SoftAP IP allowed ONLY while onboarding SoftAP is active */
  TEST_ASSERT(!web_is_allowed_host_authority("192.168.4.1", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("192.168.4.1", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_origin_header("http://192.168.4.1", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_origin_header("http://192.168.4.1", "amp", ap_ip, true, sta_ip));

  /* Reject DNS-rebinding hosts & malformed port suffixes */
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local.evil.example", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("evil-amp.local", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local:0", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local:70000", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local:abc", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("[]:80", "amp", ap_ip, false, sta_ip));

  /* Origin validation (including mangled mDNS in Origin) */
  TEST_ASSERT(web_is_allowed_origin_header("http://amp.local", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_origin_header("http://amp-2.local", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_origin_header("http://amp-999.local:80", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_origin_header("http://amp-1000.local", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_origin_header("http://192.0.2.42", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_origin_header("http://evil.example", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_origin_header("http://amp.local@evil.example", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_origin_header("http://amp.local/evil", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_origin_header("ws://amp.local", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(web_is_allowed_origin_header("http://amp.local:80/", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_origin_header("HTTP://AMP.LOCAL", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_origin_header("null", "amp", ap_ip, true, sta_ip));
  /* Cross-origin attack from a page hosted on an arbitrary IPv6 literal */
  TEST_ASSERT(!web_is_allowed_origin_header("http://[2001:db8::bad]", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_origin_header("http://[fe80::1]:8080", "amp", ap_ip, true, sta_ip));

  /* LAN-only policy (/ws, /api/ota/...): allow STA IP / amp.local ONLY when
   * SoftAP is inactive and STA is connected; reject whenever SoftAP is active
   * (including 8 s post-connect grace window), STA is disconnected, or Host/
   * Origin references SoftAP IP. */
  TEST_ASSERT(web_is_allowed_lan_only_request("amp.local", "http://amp.local",
                                              "amp", ap_ip, false, true,
                                              sta_ip));
  TEST_ASSERT(web_is_allowed_lan_only_request("amp-2.local", "http://amp-2.local",
                                              "amp", ap_ip, false, true,
                                              sta_ip));
  TEST_ASSERT(web_is_allowed_lan_only_request("192.0.2.42", "http://192.0.2.42",
                                              "amp", ap_ip, false, true,
                                              sta_ip));
  TEST_ASSERT(web_is_allowed_lan_only_request("amp.local", NULL, "amp", ap_ip,
                                              false, true, sta_ip));
  /* SoftAP active -> MUST reject even if STA is connected and Host is amp.local */
  TEST_ASSERT(!web_is_allowed_lan_only_request("amp.local", "http://amp.local",
                                               "amp", ap_ip, true, true,
                                               sta_ip));
  TEST_ASSERT(!web_is_allowed_lan_only_request("192.168.4.1", "http://192.168.4.1",
                                               "amp", ap_ip, true, true,
                                               sta_ip));
  /* STA disconnected -> MUST reject */
  TEST_ASSERT(!web_is_allowed_lan_only_request("amp.local", "http://amp.local",
                                               "amp", ap_ip, false, false,
                                               sta_ip));
  /* SoftAP IP as Host or Origin -> MUST reject even if AP is off */
  TEST_ASSERT(!web_is_allowed_lan_only_request("192.168.4.1", NULL, "amp", ap_ip,
                                               false, true, "192.168.4.1"));
  TEST_ASSERT(!web_is_allowed_lan_only_request("amp.local", "http://192.168.4.1",
                                               "amp", ap_ip, false, true,
                                               "192.168.4.1"));
  /* Empty/untrusted Origin -> MUST reject */
  TEST_ASSERT(!web_is_allowed_lan_only_request("amp.local", "", "amp", ap_ip,
                                               false, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_lan_only_request("amp.local", "http://evil.example",
                                               "amp", ap_ip, false, true,
                                               sta_ip));
}

static void test_bounded_double_int_parser(void) {
  int out = 0;
  TEST_ASSERT(web_parse_bounded_double_int(-9600.0, -9600, 1800, &out) &&
              out == -9600);
  TEST_ASSERT(web_parse_bounded_double_int(1800.0, -9600, 1800, &out) &&
              out == 1800);
  TEST_ASSERT(!web_parse_bounded_double_int(-9601.0, -9600, 1800, &out));
  TEST_ASSERT(!web_parse_bounded_double_int(12.5, -9600, 1800, &out));
  TEST_ASSERT(!web_parse_bounded_double_int((double)NAN, -9600, 1800, &out));
  TEST_ASSERT(!web_parse_bounded_double_int((double)INFINITY, -9600, 1800, &out));
}

static void test_ota_image_header_validation(void) {
  uint8_t hdr[WEB_OTA_MIN_HEADER_LEN];
  memset(hdr, 0, sizeof(hdr));
  hdr[0] = 0xE9U; /* ESP_IMAGE_HEADER_MAGIC */
  hdr[12] = 0x09U; /* ESP_CHIP_ID_ESP32S3 (LE) */
  hdr[13] = 0x00U;
  /* ESP_APP_DESC_MAGIC_WORD = 0xABCD5432 (LE) at offset 32 */
  hdr[32] = 0x32U;
  hdr[33] = 0x54U;
  hdr[34] = 0xCDU;
  hdr[35] = 0xABU;
  memcpy(&hdr[48], "1.2.3-rev22", 11U);
  memcpy(&hdr[80], "usb_amp_control", 15U);

  char ver[32] = {0};
  TEST_ASSERT(web_validate_ota_image_header(hdr, sizeof(hdr), 9U,
                                            "usb_amp_control", ver,
                                            sizeof(ver)));
  TEST_ASSERT_STR_EQ(ver, "1.2.3-rev22");

  /* Non-NUL-terminated 32-byte version field must be safely copied & NUL-terminated */
  memset(&hdr[48], 'v', 32U);
  char ver33[33] = {0};
  TEST_ASSERT(web_validate_ota_image_header(hdr, sizeof(hdr), 9U,
                                            "usb_amp_control", ver33,
                                            sizeof(ver33)));
  TEST_ASSERT(strlen(ver33) == 32U);
  TEST_ASSERT(ver33[0] == 'v' && ver33[31] == 'v' && ver33[32] == '\0');

  char ver8[8] = {0};
  TEST_ASSERT(web_validate_ota_image_header(hdr, sizeof(hdr), 9U,
                                            "usb_amp_control", ver8,
                                            sizeof(ver8)));
  TEST_ASSERT_STR_EQ(ver8, "vvvvvvv");
  memset(&hdr[48], 0, 32U);
  memcpy(&hdr[48], "1.2.3-rev22", 11U);

  /* Non-NUL-terminated 32-byte project_name field must be rejected */
  memset(&hdr[80], 'p', 32U);
  char expected32[33];
  memset(expected32, 'p', 32U);
  expected32[32] = '\0';
  TEST_ASSERT(!web_validate_ota_image_header(hdr, sizeof(hdr), 9U,
                                             expected32, ver, sizeof(ver)));
  TEST_ASSERT_STR_EQ(ver, "");
  memset(&hdr[80], 0, 32U);
  memcpy(&hdr[80], "usb_amp_control", 15U);

  /* Reject short buffer */
  TEST_ASSERT(!web_validate_ota_image_header(hdr, WEB_OTA_MIN_HEADER_LEN - 1U,
                                             9U, "usb_amp_control", ver,
                                             sizeof(ver)));
  TEST_ASSERT_STR_EQ(ver, "");

  /* Reject wrong chip ID (e.g. ESP32 = 0) */
  hdr[12] = 0x00U;
  TEST_ASSERT(!web_validate_ota_image_header(hdr, sizeof(hdr), 9U,
                                             "usb_amp_control", NULL, 0U));
  hdr[12] = 0x09U;

  /* Reject wrong project name */
  TEST_ASSERT(!web_validate_ota_image_header(hdr, sizeof(hdr), 9U,
                                             "other_firmware", NULL, 0U));

  /* Reject bad app_desc magic */
  hdr[32] = 0x00U;
  TEST_ASSERT(!web_validate_ota_image_header(hdr, sizeof(hdr), 9U,
                                             "usb_amp_control", NULL, 0U));
  hdr[32] = 0x32U;

  /* Reject bad image magic */
  hdr[0] = 0x00U;
  TEST_ASSERT(!web_validate_ota_image_header(hdr, sizeof(hdr), 9U,
                                             "usb_amp_control", NULL, 0U));
}

static void test_json_nesting_depth_limit(void) {
  /* NULL must always be rejected */
  TEST_ASSERT(!web_json_depth_within_limit(NULL, 4U));
  TEST_ASSERT(!web_json_depth_within_limit(NULL, 0U));

  /* Depth 0..4 valid under max_depth = 4 */
  TEST_ASSERT(web_json_depth_within_limit("", 0U));
  TEST_ASSERT(web_json_depth_within_limit("123", 0U));
  TEST_ASSERT(web_json_depth_within_limit("\"plain\"", 0U));
  TEST_ASSERT(!web_json_depth_within_limit("{}", 0U));
  TEST_ASSERT(!web_json_depth_within_limit("[]", 0U));

  TEST_ASSERT(web_json_depth_within_limit("{}", 4U));
  TEST_ASSERT(web_json_depth_within_limit("{\"a\":{\"b\":1}}", 4U));
  TEST_ASSERT(web_json_depth_within_limit("{\"a\":{\"b\":{\"c\":1}}}", 4U));
  TEST_ASSERT(web_json_depth_within_limit("{\"a\":{\"b\":{\"c\":[1,2]}}}", 4U));
  TEST_ASSERT(web_json_depth_within_limit("[[[[1]]]]", 4U));
  /* Sibling branches each reaching depth 4 stay within limit */
  TEST_ASSERT(web_json_depth_within_limit(
      "{\"a\":{\"b\":{\"c\":[1]}},\"d\":{\"e\":{\"f\":[2]}}}", 4U));

  /* Depth 5 rejected under max_depth = 4 */
  TEST_ASSERT(!web_json_depth_within_limit("[[[[[]]]]]", 4U));
  TEST_ASSERT(!web_json_depth_within_limit("{{{{{}}}}}", 4U));
  TEST_ASSERT(!web_json_depth_within_limit(
      "{\"a\":{\"b\":{\"c\":{\"d\":{\"e\":1}}}}}", 4U));
  TEST_ASSERT(!web_json_depth_within_limit("{\"a\":[1,[{\"b\":[2]}]]}", 4U));

  /* Brackets inside quoted strings with escaped quotes and escaped backslashes */
  TEST_ASSERT(web_json_depth_within_limit(
      "{\"s\":\"[[[[[[[[{{{{{{{[\"}", 1U));
  TEST_ASSERT(web_json_depth_within_limit(
      "{\"s\":\"\\\"[[[[[[[\\\"\"}", 1U));
  /* Escaped backslash right before closing quote: string DOES close */
  TEST_ASSERT(web_json_depth_within_limit("{\"s\":\"\\\\\"}", 1U));
  TEST_ASSERT(!web_json_depth_within_limit("{\"s\":\"\\\\\"[[[[[", 4U));
  /* Escaped backslash followed by escaped quote: stays INSIDE string */
  TEST_ASSERT(web_json_depth_within_limit("{\"s\":\"\\\\\\\"[[[[[[\"}", 1U));

  /* Unmatched closing brackets never underflow depth */
  TEST_ASSERT(web_json_depth_within_limit("]]]{{{{", 4U));
  TEST_ASSERT(!web_json_depth_within_limit("]]]{{{{{", 4U));

  /* Truncated strings on exact-size heap allocations (ASan verification) */
  char *trunc_esc = (char *)malloc(3U);
  TEST_ASSERT(trunc_esc != NULL);
  trunc_esc[0] = '"';
  trunc_esc[1] = '\\';
  trunc_esc[2] = '\0';
  TEST_ASSERT(web_json_depth_within_limit(trunc_esc, 4U));
  free(trunc_esc);

  const char *trunc_braces_src = "{\"a\":\"[[[[[[";
  size_t trunc_len = strlen(trunc_braces_src);
  char *trunc_braces = (char *)malloc(trunc_len + 1U);
  TEST_ASSERT(trunc_braces != NULL);
  memcpy(trunc_braces, trunc_braces_src, trunc_len + 1U);
  TEST_ASSERT(web_json_depth_within_limit(trunc_braces, 4U));
  free(trunc_braces);

  TEST_ASSERT(!web_json_depth_within_limit("[[[[[", 4U));
}

static void test_hostname_validation_and_mangled_allowlist(void) {
  char out[WEB_HOSTNAME_MAX_LEN + 1U];

  /* Valid inputs (including uppercase normalization and 32-char boundary) */
  TEST_ASSERT(web_normalize_hostname("amp", out, sizeof(out)));
  TEST_ASSERT_STR_EQ(out, "amp");
  TEST_ASSERT(web_normalize_hostname("Sub-Left-1", out, sizeof(out)));
  TEST_ASSERT_STR_EQ(out, "sub-left-1");
  TEST_ASSERT(web_normalize_hostname("a", out, sizeof(out)));
  TEST_ASSERT_STR_EQ(out, "a");
  TEST_ASSERT(web_normalize_hostname("a2345678901234567890123456789012", out,
                                     sizeof(out)));
  TEST_ASSERT_STR_EQ(out, "a2345678901234567890123456789012");

  /* Rejected inputs: empty, 33 chars, leading/trailing '-', '_', '.', space */
  TEST_ASSERT(!web_normalize_hostname("", out, sizeof(out)));
  TEST_ASSERT(!web_normalize_hostname("a23456789012345678901234567890123", out,
                                      sizeof(out)));
  TEST_ASSERT(!web_normalize_hostname("-amp", out, sizeof(out)));
  TEST_ASSERT(!web_normalize_hostname("amp-", out, sizeof(out)));
  TEST_ASSERT(!web_normalize_hostname("-", out, sizeof(out)));
  TEST_ASSERT(!web_normalize_hostname("amp_1", out, sizeof(out)));
  TEST_ASSERT(!web_normalize_hostname("amp.local", out, sizeof(out)));
  TEST_ASSERT(!web_normalize_hostname("amp 1", out, sizeof(out)));
  TEST_ASSERT(!web_normalize_hostname(NULL, out, sizeof(out)));
  /* Reserved RFC 6761 hostname must be rejected case-insensitively */
  TEST_ASSERT(!web_normalize_hostname("localhost", out, sizeof(out)));
  TEST_ASSERT_STR_EQ(out, "");
  TEST_ASSERT(!web_normalize_hostname("LOCALHOST", out, sizeof(out)));
  TEST_ASSERT_STR_EQ(out, "");
  TEST_ASSERT(!web_normalize_hostname("LocalHost", out, sizeof(out)));
  TEST_ASSERT_STR_EQ(out, "");

  /* Allowlist with H = "amp": mangled B-<1..3 digits>[.local] accepted */
  const char *sta_ip = "192.0.2.42";
  const char *ap_ip = "192.168.4.1";
  TEST_ASSERT(web_is_allowed_host_authority("amp-2.local", "amp", ap_ip, false,
                                            sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("AMP-12.LOCAL", "amp", ap_ip, false,
                                            sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("amp-999", "amp", ap_ip, false,
                                            sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp-1000.local", "amp", ap_ip,
                                             false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp-.local", "amp", ap_ip, false,
                                             sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp-2x.local", "amp", ap_ip,
                                             false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("ampx.local", "amp", ap_ip, false,
                                             sta_ip));

  /* Allowlist with H = "amp-2": base B = "amp", so amp-3.local accepted */
  TEST_ASSERT(web_is_allowed_host_authority("amp-2.local", "amp-2", ap_ip,
                                            false, sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("amp-3.local", "amp-2", ap_ip,
                                            false, sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("amp-3", "amp-2", ap_ip, false,
                                            sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local", "amp-2", ap_ip, false,
                                             sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp-3x.local", "amp-2", ap_ip,
                                             false, sta_ip));
}

int main(void) {
  RUN_TEST(test_utf8_valid_and_malformed_sequences);
  RUN_TEST(test_host_and_origin_validation);
  RUN_TEST(test_bounded_double_int_parser);
  RUN_TEST(test_ota_image_header_validation);
  RUN_TEST(test_json_nesting_depth_limit);
  RUN_TEST(test_hostname_validation_and_mangled_allowlist);
  TEST_MAIN_END("test_utf8_and_security");
}
