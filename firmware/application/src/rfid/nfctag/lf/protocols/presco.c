#include "presco.h"

#include <stdlib.h>
#include <string.h>

#include "nordic_common.h"
#include "nrf_pwm.h"
#include "protocols.h"
#include "tag_base_type.h"
#include "utils/manchester.h"

// ASK/Manchester RF/32, 128 bits. Frame: 23-bit preamble (top bits of 0x10D00000); no checksum, so two preambles exactly 128 bits apart are required.

#define PRESCO_RAW_BITS (128) // full on-air frame, preamble included
#define PRESCO_PREAMBLE_LEN (23)
#define PRESCO_PREAMBLE ((0x10D00000u >> 9))
#define PRESCO_PAIR (1) // 1: also require a second preamble exactly RAW_BITS later
#define PRESCO_NEED (PRESCO_RAW_BITS + (PRESCO_PAIR ? PRESCO_PREAMBLE_LEN : 0))
#define PRESCO_HIST_SIZE (256)

// Duration between edges (RF/32)
#define PRESCO_READ_TIME1_BASE (0x20)
#define PRESCO_READ_TIME2_BASE (0x30)
#define PRESCO_READ_TIME3_BASE (0x40)
#define PRESCO_READ_JITTER_TIME_BASE (0x7)

#define NRF_LOG_MODULE_NAME presco_protocol
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"
NRF_LOG_MODULE_REGISTER();

static nrf_pwm_values_wave_form_t m_presco_pwm_seq_vals[PRESCO_RAW_BITS] = {};

nrf_pwm_sequence_t const m_presco_pwm_seq = {
    .values.p_wave_form = m_presco_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_presco_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

typedef struct {
    uint8_t data[PRESCO_DATA_SIZE];
    uint8_t hist[PRESCO_HIST_SIZE]; // ring of recent manchester bits (one per byte)
    uint8_t head;
    uint16_t filled;
    manchester *modem;
} presco_codec;

static bool presco_get_time(uint8_t interval, uint8_t base) {
    return interval >= (base - PRESCO_READ_JITTER_TIME_BASE) &&
           interval <= (base + PRESCO_READ_JITTER_TIME_BASE);
}

static uint8_t presco_period(uint8_t interval) {
    if (presco_get_time(interval, PRESCO_READ_TIME1_BASE)) { // short/short
        return 0;
    }
    if (presco_get_time(interval, PRESCO_READ_TIME2_BASE)) { // short/long or long/short
        return 1;
    }
    if (presco_get_time(interval, PRESCO_READ_TIME3_BASE)) { // long/long
        return 2;
    }
    return 3; // Not manchester (or bad signal).
}

// Validate the frame body (preamble already matched). fb holds one bit per byte.
static bool presco_validate(const uint8_t *fb) {
    (void)fb;
    return true; // no checksum defined; framing is validated by the repeated preamble
}

static presco_codec *presco_alloc(void) {
    presco_codec *codec = malloc(sizeof(presco_codec));
    codec->modem = malloc(sizeof(manchester));
    codec->modem->rp = presco_period;
    return codec;
};

static void presco_free(presco_codec *d) {
    if (d->modem) {
        free(d->modem);
        d->modem = NULL;
    }
    free(d);
};

static uint8_t *presco_get_data(presco_codec *d) {
    return d->data;
};

static void presco_decoder_start(presco_codec *d, uint8_t format) {
    memset(d->data, 0, PRESCO_DATA_SIZE);
    memset(d->hist, 0, sizeof(d->hist));
    d->head = 0;
    d->filled = 0;
    manchester_reset(d->modem);
};

// back = 0 is the newest bit
static inline uint8_t presco_bit_at(const presco_codec *d, uint16_t back) {
    return d->hist[(uint8_t)(d->head - 1 - back)];
}

// Try to find a complete frame ending at the newest bit. inv != 0 tries the
// complemented bitstream (manchester phase may be locked on the wrong polarity).
static bool presco_try(presco_codec *d, uint8_t inv) {
    uint8_t fb[PRESCO_RAW_BITS];
    const uint16_t off = PRESCO_PAIR ? PRESCO_PREAMBLE_LEN : 0;
    for (uint16_t j = 0; j < PRESCO_RAW_BITS; j++) {
        fb[j] = (presco_bit_at(d, (uint16_t)(PRESCO_RAW_BITS - 1 - j + off)) ^ inv) & 1;
    }
    for (uint16_t j = 0; j < PRESCO_PREAMBLE_LEN; j++) {
        uint8_t want = (uint8_t)((PRESCO_PREAMBLE >> (PRESCO_PREAMBLE_LEN - 1 - j)) & 1);
        if (fb[j] != want) {
            return false;
        }
#if PRESCO_PAIR
        if (((presco_bit_at(d, (uint16_t)(PRESCO_PREAMBLE_LEN - 1 - j)) ^ inv) & 1) != want) {
            return false;
        }
#endif
    }
    if (!presco_validate(fb)) {
        return false;
    }
    memset(d->data, 0, PRESCO_DATA_SIZE);
    for (uint16_t j = 0; j < PRESCO_RAW_BITS; j++) {
        if (fb[j]) {
            d->data[j >> 3] |= (uint8_t)(0x80 >> (j & 7));
        }
    }
    return true;
}

static bool presco_decode_feed(presco_codec *d, bool bit) {
    d->hist[d->head] = bit ? 1 : 0;
    d->head++;
    if (d->filled < PRESCO_HIST_SIZE) {
        d->filled++;
    }
    if (d->filled < PRESCO_NEED) {
        return false;
    }
    return presco_try(d, 0) || presco_try(d, 1);
}

static bool presco_decoder_feed(presco_codec *d, uint16_t interval) {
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
        if (presco_decode_feed(d, bits[i])) {
            return true;
        }
    }
    return false;
};

// Replay the stored raw frame (MSB first) bit for bit.
static const nrf_pwm_sequence_t *presco_modulator(presco_codec *d, uint8_t *buf) {
    for (int i = 0; i < PRESCO_RAW_BITS; i++) {
        uint16_t msb = 0x00;
        if (buf[i >> 3] & (0x80 >> (i & 7))) {
            msb = (1 << 15);
        }
        m_presco_pwm_seq_vals[i].channel_0 = msb | 16;
        m_presco_pwm_seq_vals[i].counter_top = 32;
    }
    return &m_presco_pwm_seq;
};

const protocol presco = {
    .tag_type = TAG_TYPE_PRESCO,
    .data_size = PRESCO_DATA_SIZE,
    .alloc = (codec_alloc)presco_alloc,
    .free = (codec_free)presco_free,
    .get_data = (codec_get_data)presco_get_data,
    .modulator = (modulator)presco_modulator,
    .decoder =
    {
        .start = (decoder_start)presco_decoder_start,
        .feed = (decoder_feed)presco_decoder_feed,
    },
};
