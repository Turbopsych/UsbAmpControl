#ifndef DIAG_H
#define DIAG_H

#include <stdbool.h>

#include "cJSON.h"

/**
 * @brief Record the current boot's reset reason in NVS ("diag" namespace).
 *
 * Performs a single NVS write per boot. NVS failures are logged and never
 * abort boot.
 */
void diag_init(void);

/**
 * @brief Build the JSON payload served by GET /api/diag.
 *
 * Caller owns the returned cJSON object (free with cJSON_Delete()).
 * Does not trigger Eco Trigger Sleep activity notifications.
 */
cJSON *diag_build_json(bool include_pm);

#endif  // DIAG_H
