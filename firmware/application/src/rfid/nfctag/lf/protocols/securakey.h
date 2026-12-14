#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocols.h"

#define SECURAKEY_DATA_SIZE (12) // raw on-air frame, MSB first, preamble included

extern const protocol securakey;

// Reader entry (defined in lf_securakey_data.c)
bool securakey_read(uint8_t *data, uint32_t timeout_ms);
