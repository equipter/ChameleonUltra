#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocols.h"

#define VISA2000_DATA_SIZE (12) // raw on-air frame, MSB first, preamble included

extern const protocol visa2000;

// Reader entry (defined in lf_visa2000_data.c)
bool visa2000_read(uint8_t *data, uint32_t timeout_ms);
