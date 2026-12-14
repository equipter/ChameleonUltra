#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocols.h"

#define GALLAGHER_DATA_SIZE (12) // raw on-air frame, MSB first, preamble included

extern const protocol gallagher;

// Reader entry (defined in lf_gallagher_data.c)
bool gallagher_read(uint8_t *data, uint32_t timeout_ms);
