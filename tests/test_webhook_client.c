#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "test_harness.h"
#include "webhook_client.h"
#include "webhook_http.h"

typedef enum {
  SERVER_MODE_200_WITH_BODY,
  SERVER_MODE_404,
  SERVER_MODE_STALL_NO_REPLY,
  SERVER_MODE_PARTIAL_THEN_STALL,
  SERVER_MODE_CLOSE_IMMEDIATELY,
  SERVER_MODE_GARBAGE_AND_CLOSE,
} server_mode_t;

typedef struct {
  int listen_fd;
  server_mode_t mode;
  char received[1024];
  size_t received_len;
} mock_server_ctx_t;

static int64_t now_ms(void) {
  struct timespec ts;
  TEST_ASSERT(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
  return ((int64_t)ts.tv_sec * 1000LL) + ((int64_t)ts.tv_nsec / 1000000LL);
}

static int create_loopback_socket(bool do_listen, uint16_t *out_port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  TEST_ASSERT(fd >= 0);

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0U;

  TEST_ASSERT(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
  if (do_listen) {
    TEST_ASSERT(listen(fd, 4) == 0);
  }

  socklen_t len = (socklen_t)sizeof(addr);
  TEST_ASSERT(getsockname(fd, (struct sockaddr *)&addr, &len) == 0);
  *out_port = ntohs(addr.sin_port);
  return fd;
}

static void read_http_request(int client_fd, char *buf, size_t cap,
                              size_t *out_len) {
  size_t total = 0U;
  while (total + 1U < cap) {
    ssize_t n = recv(client_fd, buf + total, cap - 1U - total, 0);
    if (n <= 0) {
      break;
    }
    total += (size_t)n;
    buf[total] = '\0';
    if (strstr(buf, "\r\n\r\n") != NULL) {
      break;
    }
  }
  *out_len = total;
}

static void wait_until_peer_closes(int client_fd) {
  char sink[64];
  while (recv(client_fd, sink, sizeof(sink), 0) > 0) {
  }
}

static void *mock_server_thread(void *arg) {
  mock_server_ctx_t *ctx = (mock_server_ctx_t *)arg;
  int client_fd = accept(ctx->listen_fd, NULL, NULL);
  if (client_fd < 0) {
    return NULL;
  }

  switch (ctx->mode) {
    case SERVER_MODE_200_WITH_BODY: {
      read_http_request(client_fd, ctx->received, sizeof(ctx->received),
                        &ctx->received_len);
      const char *resp =
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: application/json\r\n"
          "Content-Length: 11\r\n"
          "\r\n"
          "{\"ok\":true}";
      (void)send(client_fd, resp, strlen(resp), 0);
      break;
    }
    case SERVER_MODE_404: {
      read_http_request(client_fd, ctx->received, sizeof(ctx->received),
                        &ctx->received_len);
      const char *resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
      (void)send(client_fd, resp, strlen(resp), 0);
      break;
    }
    case SERVER_MODE_STALL_NO_REPLY: {
      wait_until_peer_closes(client_fd);
      break;
    }
    case SERVER_MODE_PARTIAL_THEN_STALL: {
      read_http_request(client_fd, ctx->received, sizeof(ctx->received),
                        &ctx->received_len);
      const char *partial = "HTTP/1.1 2";
      (void)send(client_fd, partial, strlen(partial), 0);
      wait_until_peer_closes(client_fd);
      break;
    }
    case SERVER_MODE_CLOSE_IMMEDIATELY: {
      break;
    }
    case SERVER_MODE_GARBAGE_AND_CLOSE: {
      read_http_request(client_fd, ctx->received, sizeof(ctx->received),
                        &ctx->received_len);
      const char *garbage = "HELLO WORLD!\r\n";
      (void)send(client_fd, garbage, strlen(garbage), 0);
      break;
    }
  }

  close(client_fd);
  return NULL;
}

static int run_server_case(server_mode_t mode, const char *path,
                           uint32_t timeout_ms, char *url_out, size_t url_size,
                           char *received_out, size_t received_size,
                           int64_t *elapsed_ms_out) {
  uint16_t port = 0U;
  int listen_fd = create_loopback_socket(true, &port);

  mock_server_ctx_t ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.listen_fd = listen_fd;
  ctx.mode = mode;

  pthread_t th;
  TEST_ASSERT(pthread_create(&th, NULL, mock_server_thread, &ctx) == 0);

  char url[256];
  int url_len = snprintf(url, sizeof(url), "http://127.0.0.1:%u%s",
                         (unsigned)port, path);
  TEST_ASSERT(url_len > 0 && (size_t)url_len < sizeof(url));
  if (url_out != NULL && url_size > 0U) {
    (void)snprintf(url_out, url_size, "%s", url);
  }

  int64_t t0 = now_ms();
  int rc = webhook_client_send(url, timeout_ms);
  int64_t elapsed = now_ms() - t0;
  if (elapsed_ms_out != NULL) {
    *elapsed_ms_out = elapsed;
  }

  TEST_ASSERT(pthread_join(th, NULL) == 0);
  close(listen_fd);

  if (received_out != NULL && received_size > 0U) {
    size_t copy_len = ctx.received_len < received_size - 1U
                          ? ctx.received_len
                          : received_size - 1U;
    memcpy(received_out, ctx.received, copy_len);
    received_out[copy_len] = '\0';
  }
  return rc;
}

static void test_200_and_exact_request_bytes(void) {
  char url[256];
  char received[1024];
  int rc = run_server_case(SERVER_MODE_200_WITH_BODY,
                           "/rpc/Switch.Set?id=0&on=true", 2000U, url,
                           sizeof(url), received, sizeof(received), NULL);
  TEST_ASSERT_EQ_INT(rc, 200);

  char expected_req[1024];
  int expected_len =
      webhook_http_build_request(expected_req, sizeof(expected_req), url);
  TEST_ASSERT(expected_len > 0);
  TEST_ASSERT_STR_EQ(received, expected_req);
}

static void test_404_status(void) {
  int rc = run_server_case(SERVER_MODE_404, "/missing", 2000U, NULL, 0U, NULL,
                           0U, NULL);
  TEST_ASSERT_EQ_INT(rc, 404);
}

static void test_stall_no_reply_times_out(void) {
  int64_t elapsed_ms = 0;
  int rc = run_server_case(SERVER_MODE_STALL_NO_REPLY, "/stall", 300U, NULL, 0U,
                           NULL, 0U, &elapsed_ms);
  TEST_ASSERT_EQ_INT(rc, WEBHOOK_CLIENT_ERR_TRANSPORT);
  TEST_ASSERT(elapsed_ms < 2000LL);
}

static void test_partial_status_then_stall_times_out(void) {
  int64_t elapsed_ms = 0;
  int rc = run_server_case(SERVER_MODE_PARTIAL_THEN_STALL, "/partial", 300U,
                           NULL, 0U, NULL, 0U, &elapsed_ms);
  TEST_ASSERT_EQ_INT(rc, WEBHOOK_CLIENT_ERR_TRANSPORT);
  TEST_ASSERT(elapsed_ms < 2000LL);
}

static void test_close_without_sending(void) {
  int rc = run_server_case(SERVER_MODE_CLOSE_IMMEDIATELY, "/eof", 2000U, NULL,
                           0U, NULL, 0U, NULL);
  TEST_ASSERT_EQ_INT(rc, WEBHOOK_CLIENT_ERR_TRANSPORT);
}

static void test_garbage_status_and_close(void) {
  int rc = run_server_case(SERVER_MODE_GARBAGE_AND_CLOSE, "/garbage", 2000U,
                           NULL, 0U, NULL, 0U, NULL);
  TEST_ASSERT_EQ_INT(rc, WEBHOOK_CLIENT_ERR_TRANSPORT);
}

static void test_bound_not_listening(void) {
  uint16_t port = 0U;
  int fd = create_loopback_socket(false, &port);

  char url[128];
  (void)snprintf(url, sizeof(url), "http://127.0.0.1:%u/closed",
                 (unsigned)port);
  int rc = webhook_client_send(url, 2000U);
  close(fd);
  TEST_ASSERT_EQ_INT(rc, WEBHOOK_CLIENT_ERR_TRANSPORT);
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);

  RUN_TEST(test_200_and_exact_request_bytes);
  RUN_TEST(test_404_status);
  RUN_TEST(test_stall_no_reply_times_out);
  RUN_TEST(test_partial_status_then_stall_times_out);
  RUN_TEST(test_close_without_sending);
  RUN_TEST(test_garbage_status_and_close);
  RUN_TEST(test_bound_not_listening);
  TEST_MAIN_END("webhook_client");
}
