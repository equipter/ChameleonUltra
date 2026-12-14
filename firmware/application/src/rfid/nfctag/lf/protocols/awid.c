#include "awid.h"

#include <stdlib.h>
#include <string.h>

#include "nrf_pwm.h"
#include "tag_base_type.h"

// FSK2a, RF/50. Stored bit 0 = fc/8, 1 = fc/10 (identical polarity to Pyramid
// and to Proxmark's AWID demod: fskdemod(clk 50, invert 1, fcHigh 10, fcLow 8)).
// Bit boundaries are kept on exact RF/50 multiples with a tick accumulator
// (see pyramid.c for the rationale).
#define AWID_FC_HI_TOP (8)    // fc/8  @ 125kHz base (bit value 0)
#define AWID_FC_LO_TOP (10)   // fc/10 @ 125kHz base (bit value 1)
#define AWID_BIT_TICKS (50)   // RF/50: carrier ticks per data bit

// Worst case is all-fc/8: ceil(96*50/8) = 600 cycles; 96*7 gives headroom.
static nrf_pwm_values_wave_form_t m_awid_pwm_seq_vals[AWID_RAW_BITS * 7] = {};

static nrf_pwm_sequence_t m_awid_pwm_seq = {
    .values.p_wave_form = m_awid_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_awid_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

static void *awid_codec_alloc(void) {
    awid_codec_t *d = (awid_codec_t *)malloc(sizeof(awid_codec_t));
    if (!d) return NULL;
    memset(d, 0, sizeof(*d));
    d->modem = fsk_alloc(FSK_BITRATE_HID);
    if (d->modem) {
        d->modem->dc_block = true;
    }
    return d;
}

static void awid_codec_free(void *codec) {
    awid_codec_t *d = (awid_codec_t *)codec;
    if (!d) return;
    if (d->modem) {
        fsk_free(d->modem);
        d->modem = NULL;
    }
    free(d);
}

static uint8_t *awid_get_data(void *codec) {
    return ((awid_codec_t *)codec)->data;
}

// FSK2a modulator: replay the raw 96-bit frame MSB-first.
const nrf_pwm_sequence_t *awid_modulator(awid_codec_t *d, uint8_t *buf) {
    (void)d;

    int k = 0;
    uint32_t emitted = 0;

    for (int bi = 0; bi < AWID_RAW_BITS; bi++) {
        bool bit = (buf[bi >> 3] >> (7 - (bi & 7))) & 1u;
        uint16_t top = bit ? AWID_FC_LO_TOP : AWID_FC_HI_TOP;
        uint32_t boundary = (uint32_t)(bi + 1) * AWID_BIT_TICKS;

        while (emitted < boundary) {
            m_awid_pwm_seq_vals[k].channel_0   = top / 2;  // 50% duty
            m_awid_pwm_seq_vals[k].counter_top = top;
            k++;
            emitted += top;
        }
    }

    m_awid_pwm_seq.length = (uint16_t)(k * 4);
    return &m_awid_pwm_seq;
}

// ---------------------------------------------------------------------------
// Reader / decoder
//
// Frame (Proxmark cmdlfawid.c): 8-bit preamble 00000001, then 22 groups of
// 4 bits (3 data bits + odd parity bit, i.e. each group has an odd number of
// ones) = 96 bits total. All of it is stored raw.
// ---------------------------------------------------------------------------

static const uint8_t AWID_PREAMBLE[8] = {0, 0, 0, 0, 0, 0, 0, 1};

static void awid_reset_bits(awid_codec_t *d) {
    d->bit_len = 0;
}

static inline void awid_push_bit(awid_codec_t *d, uint8_t bit) {
    if (d->bit_len < AWID_MAX_BITS) {
        d->bits[d->bit_len++] = bit;
        return;
    }
    memmove(d->bits, d->bits + 1, AWID_MAX_BITS - 1);
    d->bits[AWID_MAX_BITS - 1] = bit;
}

static bool awid_try_decode(awid_codec_t *d, uint16_t idx) {
    const uint8_t *b = d->bits + idx;

    // Odd parity over each 4-bit group of bits 8..95
    for (uint16_t g = 8; g < AWID_RAW_BITS; g += 4) {
        uint8_t ones = (b[g] & 1u) + (b[g + 1] & 1u) + (b[g + 2] & 1u) + (b[g + 3] & 1u);
        if ((ones & 1u) == 0u) {
            return false;
        }
    }

    // Pack the raw 96-bit frame MSB-first
    memset(d->data, 0, sizeof(d->data));
    for (uint16_t i = 0; i < AWID_RAW_BITS; i++) {
        if (b[i] & 1u) {
            d->data[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
        }
    }
    return true;
}

static bool awid_scan(awid_codec_t *d) {
    if (d->bit_len < AWID_RAW_BITS) return false;

    for (uint16_t i = 0; (uint16_t)(i + AWID_RAW_BITS) <= d->bit_len; i++) {
        bool pre_ok = true;
        for (uint8_t k = 0; k < sizeof(AWID_PREAMBLE); k++) {
            if ((d->bits[i + k] & 1u) != AWID_PREAMBLE[k]) {
                pre_ok = false;
                break;
            }
        }
        if (!pre_ok) continue;
        if (awid_try_decode(d, i)) {
            return true;
        }
    }
    return false;
}

static void awid_decoder_start(void *codec, uint8_t format_hint) {
    (void)format_hint;
    awid_codec_t *d = (awid_codec_t *)codec;
    d->bit_len = 0;
    memset(d->bits, 0, sizeof(d->bits));
    memset(d->data, 0, sizeof(d->data));
}

static bool awid_decoder_feed(void *codec, uint16_t val) {
    awid_codec_t *d = (awid_codec_t *)codec;
    if (!d || !d->modem) return false;

    bool bit = false;
    if (!fsk_feed(d->modem, val, &bit)) {
        return false;
    }

    // fsk_feed: bit=true means fc/10 dominant, which is stored bit 1.
    awid_push_bit(d, (uint8_t)(bit ? 1u : 0u));

    if (d->bit_len >= AWID_RAW_BITS) {
        if (awid_scan(d)) {
            awid_reset_bits(d);
            return true;
        }
    }
    return false;
}

const protocol awid = {
    .tag_type = TAG_TYPE_AWID,
    .data_size = AWID_DATA_SIZE,
    .alloc = (codec_alloc)awid_codec_alloc,
    .free = (codec_free)awid_codec_free,
    .get_data = (codec_get_data)awid_get_data,
    .modulator = (modulator)awid_modulator,
    .decoder = {
        .start = (decoder_start)awid_decoder_start,
        .feed  = (decoder_feed)awid_decoder_feed,
    },
};
