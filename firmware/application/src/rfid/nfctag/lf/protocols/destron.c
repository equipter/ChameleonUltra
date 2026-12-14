#include "destron.h"

#include <stdlib.h>
#include <string.h>

#include "nrf_pwm.h"
#include "tag_base_type.h"

// FSK2a, RF/50. Stored bit 1 = fc/8, 0 = fc/10: the OPPOSITE polarity to
// Pyramid/AWID, matching Proxmark "lf destron sim" (fcHigh 8, fcLow 10; bit 1
// is sent as fc/8) and its preamble 0xAAE2. Bit boundaries are kept on exact
// RF/50 multiples with a tick accumulator (see pyramid.c for the rationale).
#define DESTRON_FC_HI_TOP (8)    // fc/8  @ 125kHz base (bit value 1)
#define DESTRON_FC_LO_TOP (10)   // fc/10 @ 125kHz base (bit value 0)
#define DESTRON_BIT_TICKS (50)   // RF/50: carrier ticks per data bit

// Worst case is all-fc/8: ceil(96*50/8) = 600 cycles; 96*7 gives headroom.
static nrf_pwm_values_wave_form_t m_destron_pwm_seq_vals[DESTRON_RAW_BITS * 7] = {};

static nrf_pwm_sequence_t m_destron_pwm_seq = {
    .values.p_wave_form = m_destron_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_destron_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

static void *destron_codec_alloc(void) {
    destron_codec_t *d = (destron_codec_t *)malloc(sizeof(destron_codec_t));
    if (!d) return NULL;
    memset(d, 0, sizeof(*d));
    d->modem = fsk_alloc(FSK_BITRATE_HID);
    if (d->modem) {
        d->modem->dc_block = true;
    }
    return d;
}

static void destron_codec_free(void *codec) {
    destron_codec_t *d = (destron_codec_t *)codec;
    if (!d) return;
    if (d->modem) {
        fsk_free(d->modem);
        d->modem = NULL;
    }
    free(d);
}

static uint8_t *destron_get_data(void *codec) {
    return ((destron_codec_t *)codec)->data;
}

// FSK2a modulator: replay the raw 96-bit frame MSB-first.
const nrf_pwm_sequence_t *destron_modulator(destron_codec_t *d, uint8_t *buf) {
    (void)d;

    int k = 0;
    uint32_t emitted = 0;

    for (int bi = 0; bi < DESTRON_RAW_BITS; bi++) {
        bool bit = (buf[bi >> 3] >> (7 - (bi & 7))) & 1u;
        uint16_t top = bit ? DESTRON_FC_HI_TOP : DESTRON_FC_LO_TOP;
        uint32_t boundary = (uint32_t)(bi + 1) * DESTRON_BIT_TICKS;

        while (emitted < boundary) {
            m_destron_pwm_seq_vals[k].channel_0   = top / 2;  // 50% duty
            m_destron_pwm_seq_vals[k].counter_top = top;
            k++;
            emitted += top;
        }
    }

    m_destron_pwm_seq.length = (uint16_t)(k * 4);
    return &m_destron_pwm_seq;
}

// ---------------------------------------------------------------------------
// Reader / decoder
//
// Frame (Proxmark cmdlfdestron.c): 16-bit preamble {1,0,1,0,1,0,1,0,1,1,1,0,
// 0,0,1,0}, then 80 bits = 40 Manchester-coded bits = 5 bytes (7 data bits +
// odd parity in bit 7). Manchester pair 10 -> 0, 01 -> 1 (Proxmark manrawdecode
// invert=0); 00/11 is an error. Each decoded byte must have odd popcount.
// All 96 bits are stored raw.
// ---------------------------------------------------------------------------

static const uint8_t DESTRON_PREAMBLE[16] = {1, 0, 1, 0, 1, 0, 1, 0, 1, 1, 1, 0, 0, 0, 1, 0};

static void destron_reset_bits(destron_codec_t *d) {
    d->bit_len = 0;
}

static inline void destron_push_bit(destron_codec_t *d, uint8_t bit) {
    if (d->bit_len < DESTRON_MAX_BITS) {
        d->bits[d->bit_len++] = bit;
        return;
    }
    memmove(d->bits, d->bits + 1, DESTRON_MAX_BITS - 1);
    d->bits[DESTRON_MAX_BITS - 1] = bit;
}

static bool destron_try_decode(destron_codec_t *d, uint16_t idx) {
    const uint8_t *b = d->bits + idx;

    // Manchester-decode bits 16..95 (aligned to the preamble end) and check
    // odd parity on each of the 5 resulting bytes.
    for (uint8_t n = 0; n < 5; n++) {
        uint8_t val = 0;
        for (uint8_t i = 0; i < 8; i++) {
            uint16_t p = (uint16_t)(16 + (n * 8 + i) * 2);
            uint8_t a = b[p] & 1u, c = b[p + 1] & 1u;
            if (a == c) {
                return false;  // 00 / 11 is not valid Manchester
            }
            val = (uint8_t)((val << 1) | c);  // 01 -> 1, 10 -> 0
        }
        if ((__builtin_popcount(val) & 1u) == 0u) {
            return false;
        }
    }

    // Pack the raw 96-bit frame MSB-first
    memset(d->data, 0, sizeof(d->data));
    for (uint16_t i = 0; i < DESTRON_RAW_BITS; i++) {
        if (b[i] & 1u) {
            d->data[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
        }
    }
    return true;
}

static bool destron_scan(destron_codec_t *d) {
    if (d->bit_len < DESTRON_RAW_BITS) return false;

    for (uint16_t i = 0; (uint16_t)(i + DESTRON_RAW_BITS) <= d->bit_len; i++) {
        bool pre_ok = true;
        for (uint8_t k = 0; k < sizeof(DESTRON_PREAMBLE); k++) {
            if ((d->bits[i + k] & 1u) != DESTRON_PREAMBLE[k]) {
                pre_ok = false;
                break;
            }
        }
        if (!pre_ok) continue;
        if (destron_try_decode(d, i)) {
            return true;
        }
    }
    return false;
}

static void destron_decoder_start(void *codec, uint8_t format_hint) {
    (void)format_hint;
    destron_codec_t *d = (destron_codec_t *)codec;
    d->bit_len = 0;
    memset(d->bits, 0, sizeof(d->bits));
    memset(d->data, 0, sizeof(d->data));
}

static bool destron_decoder_feed(void *codec, uint16_t val) {
    destron_codec_t *d = (destron_codec_t *)codec;
    if (!d || !d->modem) return false;

    bool bit = false;
    if (!fsk_feed(d->modem, val, &bit)) {
        return false;
    }

    // fsk_feed: bit=true means fc/10 dominant, which is stored bit 0 for
    // Destron (fc/8 = 1), so invert.
    destron_push_bit(d, (uint8_t)(bit ? 0u : 1u));

    if (d->bit_len >= DESTRON_RAW_BITS) {
        if (destron_scan(d)) {
            destron_reset_bits(d);
            return true;
        }
    }
    return false;
}

const protocol destron = {
    .tag_type = TAG_TYPE_DESTRON,
    .data_size = DESTRON_DATA_SIZE,
    .alloc = (codec_alloc)destron_codec_alloc,
    .free = (codec_free)destron_codec_free,
    .get_data = (codec_get_data)destron_get_data,
    .modulator = (modulator)destron_modulator,
    .decoder = {
        .start = (decoder_start)destron_decoder_start,
        .feed  = (decoder_feed)destron_decoder_feed,
    },
};
