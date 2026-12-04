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
}

int main(void) {
  RUN_TEST(test_url_table);
  RUN_TEST(test_request_builder);
  RUN_TEST(test_status_parser);
  TEST_MAIN_END("webhook_http");
}
