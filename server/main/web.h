#pragma once

#include "esp_err.h"
#include "tls_identity.h"

// The always-on web server on port 80. Milestone 0 serves only what the
// measurement needs: GET /api/heap (JSON) and a one-line page at /.
esp_err_t web_start(const tls_identity_t *id);
