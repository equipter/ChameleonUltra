#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "protocols.h"
#include "fskdemod.h"

// AWID (FSK2a, RF/50, 96-bit frame).
//
// Emulation: the full 96-bit on-air frame (8-bit preamble 00000001 + 22 groups
// of 3 data bits + odd parity bit) is stored verbatim, MSB-first, as 12 bytes
// and replayed by the modulator. Stored bit 0 = fc/8, 1 = fc/10 (same polarity
// as Proxmark's "invert 1, fcHigh 10, fcLow 8" AWID demod).
//
// Reading: ADC samples are FSK-demodulated to a raw bitstream, the preamble is
// located and the odd parity of each 4-bit group of bits 8..95 is validated.
// Format length / FC / CN are decoded host-side.

#define AWID_DATA_SIZE 12   // 96-bit frame, MSB-first
#define AWID_RAW_BITS 96
#define AWID_MAX_BITS 256   // bit ring buffer for the reader (~2 frames)

typedef struct {
    fsk_t *modem;                 // FSK demodulator (reader path only)
    uint8_t bits[AWID_MAX_BITS];  // recovered raw bitstream
    uint16_t bit_len;
    uint8_t data[AWID_DATA_SIZE];
} awid_codec_t;

extern const protocol awid;

bool awid_read(uint8_t *data, uint32_t timeout_ms);
