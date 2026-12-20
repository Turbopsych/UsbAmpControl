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

  /* Bracketed IPv6 literals are never the device's own address -> rejected */
  TEST_ASSERT(!web_is_allowed_host_authority("[fe80::1]", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("[fe80::1]:80", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("[2001:db8::1]", "amp", ap_ip, true, sta_ip));

  /* SoftAP IP allowed ONLY while onboarding SoftAP is active */
  TEST_ASSERT(!web_is_allowed_host_authority("192.168.4.1", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(web_is_allowed_host_authority("192.168.4.1", "amp", ap_ip, true, sta_ip));

  /* Reject DNS-rebinding hosts & malformed port suffixes */
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local.evil.example", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("evil-amp.local", "amp", ap_ip, true, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local:0", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local:70000", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("amp.local:abc", "amp", ap_ip, false, sta_ip));
  TEST_ASSERT(!web_is_allowed_host_authority("[]:80", "amp", ap_ip, false, sta_ip));

  /* Origin validation */
  TEST_ASSERT(web_is_allowed_origin_header("http://amp.local", "amp", ap_ip, false, sta_ip));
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
  RUN_TEST(test_hostname_validation_and_mangled_allowlist);
  TEST_MAIN_END("test_utf8_and_security");
}
