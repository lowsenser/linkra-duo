// Host test of the patched Nexus decoder (humidity just above 100 %).
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "decoder.h"

extern r_device const nexus;

static int humidity = -1, outputs = 0;
static double temperature;

static void on_data(r_device* dev, data_t* data) {
    (void)dev;
    outputs++;
    humidity = -1;
    for (data_t* d = data; d; d = d->next) {
        if (!strcmp(d->key, "humidity")) humidity = d->value.v_int;
        if (!strcmp(d->key, "temperature_C")) temperature = d->value.v_dbl;
    }
    data_free(data);
}

// 36 bits, sent `rows` times: id, flags (battery ok, channel 1), 12 bit temperature, 0xF, humidity
static int decode(int id, int temp10, int hum, int rows) {
    static bitbuffer_t bits;
    memset(&bits, 0, sizeof bits);
    const uint8_t b[5] = {(uint8_t)id, (uint8_t)(0x80 | ((temp10 >> 8) & 0xf)), (uint8_t)temp10,
                          (uint8_t)(0xf0 | hum >> 4), (uint8_t)(hum << 4)};
    for (int r = 0; r < rows; r++) {
        if (r) bitbuffer_add_row(&bits);
        for (int i = 0; i < 36; i++) bitbuffer_add_bit(&bits, b[i / 8] >> (7 - i % 8) & 1);
    }
    r_device dev = nexus;
    dev.output_fn = on_data;
    outputs = 0;
    return dev.decode_fn(&dev, &bits);
}

int main(void) {
    assert(decode(0x21, 104, 86, 4) == 1 && outputs == 1 && humidity == 86);
    assert(temperature > 10.39 && temperature < 10.41);
    assert(decode(0x21, -35, 100, 4) == 1 && humidity == 100 && temperature < -3.49);
    for (int h = 101; h <= 105; h++) assert(decode(0x21, 104, h, 4) == 1 && humidity == 100);
    for (int h = 106; h <= 255; h++) assert(decode(0x21, 104, h, 4) <= 0 && outputs == 0);
    assert(decode(0x21, 104, 102, 2) <= 0);                        // not repeated often enough
    assert(decode(0x21, 104, 0, 4) == 1 && humidity == -1);        // sensor without humidity
    puts("nexus_test: ok");
    return 0;
}
