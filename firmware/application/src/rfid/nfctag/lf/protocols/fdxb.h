#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "protocols.h"

// Raw 128-bit on-air frame, MSB first (preamble 00000000001 included)
#define FDXB_DATA_SIZE (16)

extern const protocol fdxb;

// Defined in reader/lf/lf_fdxb_data.c
bool fdxb_read(uint8_t *data, uint32_t timeout_ms);
