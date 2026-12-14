#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "protocols.h"

#define PRESCO_DATA_SIZE (16) // raw on-air frame, MSB first, preamble included

extern const protocol presco;

// Reader entry (defined in lf_presco_data.c)
bool presco_read(uint8_t *data, uint32_t timeout_ms);
