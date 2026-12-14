#include "noralsy.h"

#include <stdlib.h>
#include <string.h>

#include "nordic_common.h"
#include "nrf_pwm.h"
#include "protocols.h"
#include "tag_base_type.h"
#include "utils/manchester.h"

// ASK/Manchester RF/32, 96 bits, STT. Frame: 0xBB0 preamble, two 4-bit nibble-XOR checksums at bits 72 and 76.

#define NORALSY_RAW_BITS (96) // full on-air frame, preamble included
#define NORALSY_PREAMBLE_LEN (12)
#define NORALSY_PREAMBLE (0xBB0)
#define NORALSY_PAIR (0) // 1: also require a second preamble exactly RAW_BITS later
#define NORALSY_NEED (NORALSY_RAW_BITS + (NORALSY_PAIR ? NORALSY_PREAMBLE_LEN : 0))
#define NORALSY_HIST_SIZE (256)

// Duration between edges (RF/32)
#define NORALSY_READ_TIME1_BASE (0x20)
#define NORALSY_READ_TIME2_BASE (0x30)
#define NORALSY_READ_TIME3_BASE (0x40)
#define NORALSY_READ_JITTER_TIME_BASE (0x7)

#define NRF_LOG_MODULE_NAME noralsy_protocol
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"
NRF_LOG_MODULE_REGISTER();

static nrf_pwm_values_wave_form_t m_noralsy_pwm_seq_vals[NORALSY_RAW_BITS] = {};

nrf_pwm_sequence_t const m_noralsy_pwm_seq = {
    .values.p_wave_form = m_noralsy_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_noralsy_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

typedef struct {
    uint8_t data[NORALSY_DATA_SIZE];
    uint8_t hist[NORALSY_HIST_SIZE]; // ring of recent manchester bits (one per byte)
    uint8_t head;
    uint16_t filled;
    manchester *modem;
} noralsy_codec;

static uint32_t noralsy_bits(const uint8_t *fb, int start, int len) {
    uint32_t v = 0;
    for (int i = 0; i < len; i++) {
        v = (v << 1) | (fb[start + i] & 1);
    }
    return v;
}

static bool noralsy_get_time(uint8_t interval, uint8_t base) {
    return interval >= (base - NORALSY_READ_JITTER_TIME_BASE) &&
           interval <= (base + NORALSY_READ_JITTER_TIME_BASE);
}

static uint8_t noralsy_period(uint8_t interval) {
    if (noralsy_get_time(interval, NORALSY_READ_TIME1_BASE)) { // short/short
        return 0;
    }
    if (noralsy_get_time(interval, NORALSY_READ_TIME2_BASE)) { // short/long or long/short
        return 1;
    }
    if (noralsy_get_time(interval, NORALSY_READ_TIME3_BASE)) { // long/long
        return 2;
    }
    return 3; // Not manchester (or bad signal).
}

// Validate the frame body (preamble already matched). fb holds one bit per byte.
static bool noralsy_validate(const uint8_t *fb) {
    uint8_t calc1 = 0;
    for (int i = 32; i < 72; i += 4) {
        calc1 ^= (uint8_t)noralsy_bits(fb, i, 4);
    }
    uint8_t calc2 = 0;
    for (int i = 0; i < 76; i += 4) {
        calc2 ^= (uint8_t)noralsy_bits(fb, i, 4);
    }
    return noralsy_bits(fb, 72, 4) == (uint32_t)(calc1 & 0xF) &&
           noralsy_bits(fb, 76, 4) == (uint32_t)(calc2 & 0xF);
}

static noralsy_codec *noralsy_alloc(void) {
    noralsy_codec *codec = malloc(sizeof(noralsy_codec));
    codec->modem = malloc(sizeof(manchester));
    codec->modem->rp = noralsy_period;
    return codec;
};

static void noralsy_free(noralsy_codec *d) {
    if (d->modem) {
        free(d->modem);
        d->modem = NULL;
    }
    free(d);
};

static uint8_t *noralsy_get_data(noralsy_codec *d) {
    return d->data;
};

static void noralsy_decoder_start(noralsy_codec *d, uint8_t format) {
    memset(d->data, 0, NORALSY_DATA_SIZE);
    memset(d->hist, 0, sizeof(d->hist));
    d->head = 0;
    d->filled = 0;
    manchester_reset(d->modem);
};

// back = 0 is the newest bit
static inline uint8_t noralsy_bit_at(const noralsy_codec *d, uint16_t back) {
    return d->hist[(uint8_t)(d->head - 1 - back)];
}

// Try to find a complete frame ending at the newest bit. inv != 0 tries the
// complemented bitstream (manchester phase may be locked on the wrong polarity).
static bool noralsy_try(noralsy_codec *d, uint8_t inv) {
    uint8_t fb[NORALSY_RAW_BITS];
    const uint16_t off = NORALSY_PAIR ? NORALSY_PREAMBLE_LEN : 0;
    for (uint16_t j = 0; j < NORALSY_RAW_BITS; j++) {
        fb[j] = (noralsy_bit_at(d, (uint16_t)(NORALSY_RAW_BITS - 1 - j + off)) ^ inv) & 1;
    }
    for (uint16_t j = 0; j < NORALSY_PREAMBLE_LEN; j++) {
        uint8_t want = (uint8_t)((NORALSY_PREAMBLE >> (NORALSY_PREAMBLE_LEN - 1 - j)) & 1);
        if (fb[j] != want) {
            return false;
        }
#if NORALSY_PAIR
        if (((noralsy_bit_at(d, (uint16_t)(NORALSY_PREAMBLE_LEN - 1 - j)) ^ inv) & 1) != want) {
            return false;
        }
#endif
    }
    if (!noralsy_validate(fb)) {
        return false;
    }
    memset(d->data, 0, NORALSY_DATA_SIZE);
    for (uint16_t j = 0; j < NORALSY_RAW_BITS; j++) {
        if (fb[j]) {
            d->data[j >> 3] |= (uint8_t)(0x80 >> (j & 7));
        }
    }
    return true;
}

static bool noralsy_decode_feed(noralsy_codec *d, bool bit) {
    d->hist[d->head] = bit ? 1 : 0;
    d->head++;
    if (d->filled < NORALSY_HIST_SIZE) {
        d->filled++;
    }
    if (d->filled < NORALSY_NEED) {
        return false;
    }
    return noralsy_try(d, 0) || noralsy_try(d, 1);
}

static bool noralsy_decoder_feed(noralsy_codec *d, uint16_t interval) {
    bool bits[2] = {0};
    int8_t bitlen = 0;

    if (interval > 0xff) {
        interval = 0xff;
    }
    manchester_feed(d->modem, (uint8_t)interval, bits, &bitlen);
    if (bitlen == -1) {
        // not manchester (noise, or the sequence terminator): drop collected bits
        d->filled = 0;
        return false;
    }
    for (int i = 0; i < bitlen; i++) {
        if (noralsy_decode_feed(d, bits[i])) {
            return true;
        }
    }
    return false;
};

// Replay the stored raw frame (MSB first) bit for bit.
static const nrf_pwm_sequence_t *noralsy_modulator(noralsy_codec *d, uint8_t *buf) {
    for (int i = 0; i < NORALSY_RAW_BITS; i++) {
        uint16_t msb = 0x00;
        if (buf[i >> 3] & (0x80 >> (i & 7))) {
            msb = (1 << 15);
        }
        m_noralsy_pwm_seq_vals[i].channel_0 = msb | 16;
        m_noralsy_pwm_seq_vals[i].counter_top = 32;
    }
    return &m_noralsy_pwm_seq;
};

const protocol noralsy = {
    .tag_type = TAG_TYPE_NORALSY,
    .data_size = NORALSY_DATA_SIZE,
    .alloc = (codec_alloc)noralsy_alloc,
    .free = (codec_free)noralsy_free,
    .get_data = (codec_get_data)noralsy_get_data,
    .modulator = (modulator)noralsy_modulator,
    .decoder =
    {
        .start = (decoder_start)noralsy_decoder_start,
        .feed = (decoder_feed)noralsy_decoder_feed,
    },
};
