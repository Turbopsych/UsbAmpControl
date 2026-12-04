#ifndef ESP_PLATFORM
#define _POSIX_C_SOURCE 200809L
#endif

#include "webhook_client.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "webhook_http.h"

static bool monotonic_now_us(int64_t *out_us) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return false;
  }
  *out_us = ((int64_t)ts.tv_sec * 1000000LL) + ((int64_t)ts.tv_nsec / 1000LL);
  return true;
}

static bool wait_socket(int sock, bool for_write, int64_t deadline_us) {
  if (sock < 0 || sock >= FD_SETSIZE) {
    return false;
  }

  for (;;) {
    int64_t now_us = 0;
    if (!monotonic_now_us(&now_us)) {
      return false;
    }
    int64_t rem_us = deadline_us - now_us;
    if (rem_us <= 0) {
      return false;
    }

    struct timeval tv;
    tv.tv_sec = (time_t)(rem_us / 1000000LL);
    tv.tv_usec = (long)(rem_us % 1000000LL);

    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(sock, &fds);

    int rc = select(sock + 1, for_write ? NULL : &fds, for_write ? &fds : NULL,
                    NULL, &tv);
    if (rc > 0) {
      return true;
    }
    if (rc == 0) {
      return false;
    }
    if (errno == EINTR) {
      continue;
    }
    return false;
  }
}

int webhook_client_send(const char *url, uint32_t timeout_ms) {
  char host[WEBHOOK_HOST_MAX_LEN + 1U];
  uint16_t port = 0U;
  char req[1024];

  if (!webhook_http_parse_url(url, host, sizeof(host), &port)) {
    return WEBHOOK_CLIENT_ERR_TRANSPORT;
  }
  int req_len = webhook_http_build_request(req, sizeof(req), url);
  if (req_len <= 0) {
    return WEBHOOK_CLIENT_ERR_TRANSPORT;
  }

  char port_str[8];
  (void)snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;

  struct addrinfo *res = NULL;
  if (getaddrinfo(host, port_str, &hints, &res) != 0 || res == NULL) {
    if (res != NULL) {
      freeaddrinfo(res);
    }
    return WEBHOOK_CLIENT_ERR_RESOLVE;
  }

  int result = WEBHOOK_CLIENT_ERR_TRANSPORT;
  int sock = -1;

  int64_t start_us = 0;
  if (!monotonic_now_us(&start_us)) {
    goto cleanup;
  }
  int64_t deadline_us = start_us + ((int64_t)timeout_ms * 1000LL);

  sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (sock < 0 || sock >= FD_SETSIZE) {
    goto cleanup;
  }

  int flags = fcntl(sock, F_GETFL, 0);
  if (flags < 0 || fcntl(sock, F_SETFL, flags | O_NONBLOCK) < 0) {
    goto cleanup;
  }

  if (connect(sock, res->ai_addr, res->ai_addrlen) != 0) {
    if (errno != EINPROGRESS) {
      goto cleanup;
    }
    if (!wait_socket(sock, true, deadline_us)) {
      goto cleanup;
    }
    int sockerr = 0;
    socklen_t errlen = (socklen_t)sizeof(sockerr);
    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &sockerr, &errlen) < 0 ||
        sockerr != 0) {
      goto cleanup;
    }
  }

  size_t sent = 0U;
  while (sent < (size_t)req_len) {
    ssize_t n = send(sock, req + sent, (size_t)req_len - sent, MSG_NOSIGNAL);
    if (n > 0) {
      sent += (size_t)n;
      continue;
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      if (!wait_socket(sock, true, deadline_us)) {
        goto cleanup;
      }
      continue;
    }
    goto cleanup;
  }

  char status_buf[12];
  size_t recvd = 0U;
  while (recvd < sizeof(status_buf)) {
    ssize_t n = recv(sock, status_buf + recvd, sizeof(status_buf) - recvd, 0);
    if (n > 0) {
      recvd += (size_t)n;
      continue;
    }
    if (n == 0) {
      break;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      if (!wait_socket(sock, false, deadline_us)) {
        break;
      }
      continue;
    }
    break;
  }

  if (recvd == sizeof(status_buf)) {
    int status = webhook_http_parse_status(status_buf, recvd);
    if (status != 0) {
      result = status;
    }
  }

cleanup:
  if (sock >= 0) {
    close(sock);
  }
  freeaddrinfo(res);
  return result;
}
