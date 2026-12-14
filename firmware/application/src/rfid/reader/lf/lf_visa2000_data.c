#include "lf_reader_data.h"

#include <string.h>

#include "bsp_delay.h"
#include "bsp_time.h"
#include "circular_buffer.h"
#include "lf_125khz_radio.h"
#include "lf_reader_data.h"
#include "protocols/visa2000.h"
#include "protocols/protocols.h"

#define NRF_LOG_MODULE_NAME visa2000_reader
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"
NRF_LOG_MODULE_REGISTER();

#define VISA2000_BUFFER_SIZE (128)

static circular_buffer cb;

// GPIO interrupt recovery function is used to detect the descending edge
static void visa2000_gpio_int0_cb(void) {
    uint32_t cntr = get_lf_counter_value();
    uint16_t val = 0;
    if (cntr > 0xff) {
        val = 0xff;
    } else {
        val = cntr & 0xff;
    }
    cb_push_back(&cb, &val);
    clear_lf_counter_value();
}

static void init_visa2000_hw(void) {
    register_rio_callback(visa2000_gpio_int0_cb);
    lf_125khz_radio_gpiote_enable();
}

static void uninit_visa2000_hw(void) {
    lf_125khz_radio_gpiote_disable();
    unregister_rio_callback();
}

bool visa2000_read(uint8_t *data, uint32_t timeout_ms) {
    void *codec = visa2000.alloc();
    visa2000.decoder.start(codec, 0);

    cb_init(&cb, VISA2000_BUFFER_SIZE, sizeof(uint16_t));
    init_visa2000_hw();
    start_lf_125khz_radio();

    bool ok = false;
    autotimer *p_at = bsp_obtain_timer(0);
    while (!ok && NO_TIMEOUT_1MS(p_at, timeout_ms)) {
        uint16_t val = 0;
        while (!ok && NO_TIMEOUT_1MS(p_at, timeout_ms) && cb_pop_front(&cb, &val)) {
            if (visa2000.decoder.feed(codec, val)) {
                memcpy(data, visa2000.get_data(codec), visa2000.data_size);
                ok = true;
                break;
            }
        }
    }

    bsp_return_timer(p_at);
    stop_lf_125khz_radio();
    uninit_visa2000_hw();
    cb_free(&cb);

    visa2000.free(codec);
    return ok;
}
