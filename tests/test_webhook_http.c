#include <stdint.h>
#include <string.h>

#include "test_harness.h"
#include "webhook_http.h"

static void assert_valid_url(const char *url, const char *expected_host,
                             uint16_t expected_port,
                             const char *expected_target) {
  char host[WEBHOOK_HOST_MAX_LEN + 1U];
  uint16_t port = 0U;

  TEST_ASSERT(webhook_http_url_is_valid(url));
  TEST_ASSERT(webhook_http_parse_url(url, host, sizeof(host), &port));
  TEST_ASSERT_STR_EQ(host, expected_host);
  TEST_ASSERT_EQ_INT(port, expected_port);

  char req[1024];
  int req_len = webhook_http_build_request(req, sizeof(req), url);
  TEST_ASSERT(req_len > 0);

  char expected_line[512];
  int line_len = snprintf(expected_line, sizeof(expected_line),
                          "GET %s HTTP/1.1\r\n", expected_target);
  TEST_ASSERT(line_len > 0);
  TEST_ASSERT((size_t)req_len >= (size_t)line_len);
  TEST_ASSERT(memcmp(req, expected_line, (size_t)line_len) == 0);
}

static void assert_invalid_url(const char *url) {
  char host[WEBHOOK_HOST_MAX_LEN + 1U];
  uint16_t port = 12345U;
  char req[512];

  TEST_ASSERT(!webhook_http_url_is_valid(url));
  TEST_ASSERT(!webhook_http_parse_url(url, host, sizeof(host), &port));
  TEST_ASSERT_EQ_INT(port, 12345U);
  TEST_ASSERT_EQ_INT(webhook_http_build_request(req, sizeof(req), url), -1);
}

static void test_url_table(void) {
  assert_valid_url("http://192.168.1.50/rpc/Switch.Set?id=0&on=true",
                   "192.168.1.50", 80U, "/rpc/Switch.Set?id=0&on=true");
  assert_valid_url(
      "http://shellyplus2pm-a8032abe54dc.local/rpc/Switch.Set?id=1&on=false",
      "shellyplus2pm-a8032abe54dc.local", 80U, "/rpc/Switch.Set?id=1&on=false");
  assert_valid_url("http://node-red.local:1880/amp/trigger1?state=on",
                   "node-red.local", 1880U, "/amp/trigger1?state=on");
  assert_valid_url("http://host", "host", 80U, "/");
  assert_valid_url("http://host:8080", "host", 8080U, "/");
  assert_valid_url("http://host?x=1", "host", 80U, "/?x=1");

  /* Exactly 256 characters: valid. */
  char url_256[WEBHOOK_URL_MAX_LEN + 1U];
  memcpy(url_256, "http://host/", 12U);
  memset(url_256 + 12U, 'a', WEBHOOK_URL_MAX_LEN - 12U);
  url_256[WEBHOOK_URL_MAX_LEN] = '\0';
  TEST_ASSERT_EQ_INT(strlen(url_256), WEBHOOK_URL_MAX_LEN);
  TEST_ASSERT(webhook_http_url_is_valid(url_256));

  /* 257 characters: invalid. */
  char url_257[WEBHOOK_URL_MAX_LEN + 2U];
  memcpy(url_257, url_256, WEBHOOK_URL_MAX_LEN);
  url_257[WEBHOOK_URL_MAX_LEN] = 'b';
  url_257[WEBHOOK_URL_MAX_LEN + 1U] = '\0';
  TEST_ASSERT_EQ_INT(strlen(url_257), WEBHOOK_URL_MAX_LEN + 1U);
  assert_invalid_url(url_257);

  /* Invalid cases from spec table. */
  assert_invalid_url(NULL);
  assert_invalid_url("");
  assert_invalid_url("https://host/");
  assert_invalid_url("ftp://host/");
  assert_invalid_url("HTTP://host/");
  assert_invalid_url("http://");
  assert_invalid_url("http:///path");
  assert_invalid_url("http://:80/");
  assert_invalid_url("http://Host/");
  assert_invalid_url("http://my_host/");
  assert_invalid_url("http://user:pw@host/");
  assert_invalid_url("http://[::1]/");
  assert_invalid_url("http://host:0/");
  assert_invalid_url("http://host:70000/");
  assert_invalid_url("http://host:/");
  assert_invalid_url("http://host:80:81/");
  assert_invalid_url("http://host:80x/");
  assert_invalid_url("http://ho st/");
  assert_invalid_url("http://host/a#b");
  assert_invalid_url("http://host#b");

  /* Host buffer boundary checks and NULL output pointers. */
  char exact_host[5];
  TEST_ASSERT(webhook_http_parse_url("http://host/x", exact_host,
                                     sizeof(exact_host), NULL));
  TEST_ASSERT_STR_EQ(exact_host, "host");
  TEST_ASSERT(!webhook_http_parse_url("http://host/x", exact_host, 4U, NULL));
  TEST_ASSERT(!webhook_http_parse_url("http://host/x", exact_host, 0U, NULL));
  uint16_t only_port = 0U;
  TEST_ASSERT(
      webhook_http_parse_url("http://host:65535/x", NULL, 0U, &only_port));
  TEST_ASSERT_EQ_INT(only_port, 65535U);
}

static void test_request_builder(void) {
  char buf[512];

  const char *expected_no_port =
      "GET /rpc/Switch.Set?id=0&on=true HTTP/1.1\r\n"
      "Host: 192.168.1.50\r\n"
      "User-Agent: UsbAmpControl\r\n"
      "Connection: close\r\n"
      "\r\n";
  int n = webhook_http_build_request(
      buf, sizeof(buf), "http://192.168.1.50/rpc/Switch.Set?id=0&on=true");
  TEST_ASSERT_EQ_INT(n, strlen(expected_no_port));
  TEST_ASSERT_STR_EQ(buf, expected_no_port);

  const char *expected_with_port =
      "GET /amp/trigger1?state=on HTTP/1.1\r\n"
      "Host: node-red.local:1880\r\n"
      "User-Agent: UsbAmpControl\r\n"
      "Connection: close\r\n"
      "\r\n";
  n = webhook_http_build_request(
      buf, sizeof(buf), "http://node-red.local:1880/amp/trigger1?state=on");
  TEST_ASSERT_EQ_INT(n, strlen(expected_with_port));
  TEST_ASSERT_STR_EQ(buf, expected_with_port);

  /* Explicit :80 port must appear in Host header. */
  const char *expected_explicit_80 =
      "GET / HTTP/1.1\r\n"
      "Host: host:80\r\n"
      "User-Agent: UsbAmpControl\r\n"
      "Connection: close\r\n"
      "\r\n";
  n = webhook_http_build_request(buf, sizeof(buf), "http://host:80");
  TEST_ASSERT_EQ_INT(n, strlen(expected_explicit_80));
  TEST_ASSERT_STR_EQ(buf, expected_explicit_80);

  /* Buffer of exactly request length fails; +1 succeeds. */
  size_t exact_len = strlen(expected_no_port);
  TEST_ASSERT_EQ_INT(
      webhook_http_build_request(
          buf, exact_len, "http://192.168.1.50/rpc/Switch.Set?id=0&on=true"),
      -1);
  TEST_ASSERT_EQ_INT(
      webhook_http_build_request(
          buf, exact_len + 1U,
          "http://192.168.1.50/rpc/Switch.Set?id=0&on=true"),
      (int)exact_len);
  TEST_ASSERT_STR_EQ(buf, expected_no_port);
}

static void test_status_parser(void) {
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 200 OK", 15U), 200);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.0 404 Not Found", 22U),
                     404);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 100", 12U), 100);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.9 599", 12U), 599);

  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 20", 11U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/2 200 OK", 13U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HELLO WORLD!", 12U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 099 X", 14U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 600 X", 14U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status(NULL, 12U), 0);

  /* Malformed status lines and length boundaries. */
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("", 0U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("http/1.1 200 OK", 15U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.x 200 OK", 15U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1\t200 OK", 15U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1  200 OK", 16U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 20a OK", 15U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 -20 OK", 15U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 000 OK", 15U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 999 OK", 15U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 200", 11U), 0);
  TEST_ASSERT_EQ_INT(webhook_http_parse_status("HTTP/1.1 204", 12U), 204);
}

static void test_injection_boundaries_and_buffer_guards(void) {
  /* CRLF and control/high-byte header-injection attempts must be rejected. */
  assert_invalid_url("http://host/path\r\nX-Injected: 1");
  assert_invalid_url("http://ho\r\nst/path");
  assert_invalid_url("http://host/?a=1\r\nHost: evil");
  assert_invalid_url("http://host/a\rb");
  assert_invalid_url("http://host/a\nb");
  assert_invalid_url("http://host/a\tb");
  assert_invalid_url("http://host/a b");
  assert_invalid_url("http://host/a\x01"
                     "b");
  assert_invalid_url("http://host/a\x1F"
                     "b");
  assert_invalid_url("http://host/a\x7F"
                     "b");
  assert_invalid_url("http://host/a\x80"
                     "b");

  /* 249-char host (WEBHOOK_HOST_MAX_LEN, 256 total bytes) succeeds;
   * 250-char host (257 total bytes) fails. */
  char host_249[WEBHOOK_HOST_MAX_LEN + 1U];
  memset(host_249, 'h', WEBHOOK_HOST_MAX_LEN);
  host_249[WEBHOOK_HOST_MAX_LEN] = '\0';

  char url_host_249[WEBHOOK_URL_MAX_LEN + 1U];
  memcpy(url_host_249, "http://", 7U);
  memcpy(url_host_249 + 7U, host_249, WEBHOOK_HOST_MAX_LEN);
  url_host_249[WEBHOOK_URL_MAX_LEN] = '\0';
  assert_valid_url(url_host_249, host_249, 80U, "/");

  char parsed_host[WEBHOOK_HOST_MAX_LEN + 1U];
  TEST_ASSERT(!webhook_http_parse_url(url_host_249, parsed_host,
                                      WEBHOOK_HOST_MAX_LEN, NULL));
  TEST_ASSERT(webhook_http_parse_url(url_host_249, parsed_host,
                                     sizeof(parsed_host), NULL));
  TEST_ASSERT_STR_EQ(parsed_host, host_249);

  char url_host_250[WEBHOOK_URL_MAX_LEN + 2U];
  memcpy(url_host_250, url_host_249, WEBHOOK_URL_MAX_LEN);
  url_host_250[WEBHOOK_URL_MAX_LEN] = 'h';
  url_host_250[WEBHOOK_URL_MAX_LEN + 1U] = '\0';
  assert_invalid_url(url_host_250);

  /* Port boundary values: :1 and :65535 valid; :65536 and :000001 invalid. */
  assert_valid_url("http://host:1/ok", "host", 1U, "/ok");
  assert_valid_url("http://host:65535/ok", "host", 65535U, "/ok");
  assert_invalid_url("http://host:65536/bad");
  assert_invalid_url("http://host:000001/bad");

  /* Explicit port directly followed by query string. */
  assert_valid_url("http://host:80?x=1", "host", 80U, "/?x=1");
  char buf[256];
  const char *expected_port_query =
      "GET /?x=1 HTTP/1.1\r\n"
      "Host: host:80\r\n"
      "User-Agent: UsbAmpControl\r\n"
      "Connection: close\r\n"
      "\r\n";
  int n = webhook_http_build_request(buf, sizeof(buf), "http://host:80?x=1");
  TEST_ASSERT_EQ_INT(n, strlen(expected_port_query));
  TEST_ASSERT_STR_EQ(buf, expected_port_query);

  /* NULL and 0-size request buffers fail safely. */
  TEST_ASSERT_EQ_INT(webhook_http_build_request(NULL, sizeof(buf), "http://host/"),
                     -1);
  TEST_ASSERT_EQ_INT(webhook_http_build_request(NULL, 0U, "http://host/"), -1);
  TEST_ASSERT_EQ_INT(webhook_http_build_request(buf, 0U, "http://host/"), -1);
}

int main(void) {
  RUN_TEST(test_url_table);
  RUN_TEST(test_request_builder);
  RUN_TEST(test_status_parser);
  RUN_TEST(test_injection_boundaries_and_buffer_guards);
  TEST_MAIN_END("webhook_http");
}
