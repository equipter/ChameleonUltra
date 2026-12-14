#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "protocols.h"

// Raw 128-bit on-air frame, MSB first (preamble 11111111100 included)
#define NEDAP_DATA_SIZE (16)

extern const protocol nedap;

// Defined in reader/lf/lf_nedap_data.c
bool nedap_read(uint8_t *data, uint32_t timeout_ms);
