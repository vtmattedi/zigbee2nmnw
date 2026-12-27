#pragma once
// Keeps the H2's radio firmware at the version packed into this firmware
// (partition rcp_fw), flashing it over the board's own UART when it differs.
#include "esp_err.h"

// Before esp_zigbee_init().
esp_err_t rcp_update_begin(void);
// After esp_zigbee_init(). Restarts the board if the H2 had to be updated.
esp_err_t rcp_update_check(void);
