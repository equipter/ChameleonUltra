#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocols.h"

#define NORALSY_DATA_SIZE (12) // raw on-air frame, MSB first, preamble included

extern const protocol noralsy;

// Reader entry (defined in lf_noralsy_data.c)
bool noralsy_read(uint8_t *data, uint32_t timeout_ms);
