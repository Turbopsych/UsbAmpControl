#ifndef WEBHOOK_CLIENT_H
#define WEBHOOK_CLIENT_H

#include <stdint.h>

#define WEBHOOK_CLIENT_ERR_TRANSPORT (-1)
#define WEBHOOK_CLIENT_ERR_RESOLVE (-2)

/**
 * @brief Send an HTTP/1.1 GET webhook request over IPv4 within a total I/O time limit.
 *
 * Name resolution runs before the deadline starts. Connect, request send, and
 * reading the 12-byte HTTP status prefix share @p timeout_ms.
 *
 * @param url        Validated webhook URL.
 * @param timeout_ms Total time limit in milliseconds for connect + send + status recv.
 * @return HTTP status code in [100, 599], WEBHOOK_CLIENT_ERR_RESOLVE (-2) on
 *         host resolution failure, or WEBHOOK_CLIENT_ERR_TRANSPORT (-1) on any
 *         other error.
 */
int webhook_client_send(const char *url, uint32_t timeout_ms);

#endif  // WEBHOOK_CLIENT_H
