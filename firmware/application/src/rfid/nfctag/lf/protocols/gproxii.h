#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "protocols.h"

// Raw 96-bit on-air frame, MSB first, in Proxmark bit convention (preamble 111110 included)
#define GPROXII_DATA_SIZE (12)

extern const protocol gproxii;

// Defined in reader/lf/lf_gproxii_data.c
bool gproxii_read(uint8_t *data, uint32_t timeout_ms);
