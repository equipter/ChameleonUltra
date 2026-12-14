#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "protocols.h"
#include "fskdemod.h"

// Destron / FDX-A FECAVA (FSK2a, RF/50, 96-bit frame).
//
// Emulation: the full 96-bit on-air frame (16-bit preamble 0xAAE2 + 80 bits of
// Manchester-coded 5x(7 data + odd parity) bytes) is stored verbatim,
// MSB-first, as 12 bytes and replayed by the modulator. Stored bit 1 = fc/8,
// 0 = fc/10 (Proxmark "lf destron" convention: fcHigh 8, fcLow 10).
//
// Reading: ADC samples are FSK-demodulated to a raw bitstream (polarity
// flipped to match the convention above), the preamble is located, and the
// Manchester coding and per-byte odd parity are validated.

#define DESTRON_DATA_SIZE 12   // 96-bit frame, MSB-first
#define DESTRON_RAW_BITS 96
#define DESTRON_MAX_BITS 256   // bit ring buffer for the reader (~2 frames)

typedef struct {
    fsk_t *modem;                    // FSK demodulator (reader path only)
    uint8_t bits[DESTRON_MAX_BITS];  // recovered raw bitstream
    uint16_t bit_len;
    uint8_t data[DESTRON_DATA_SIZE];
} destron_codec_t;

extern const protocol destron;

bool destron_read(uint8_t *data, uint32_t timeout_ms);
