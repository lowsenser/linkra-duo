// Host test: one transmission with a Nexus part (12 rows PPM) followed by a Bresser part
// (15 rows PWM), as measured on a real sensor. Both decoders read it, so the priority
// decides the name: Nexus has to run first. A pure Bresser transmission stays Bresser.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "decoder.h"
#include "pulse_slicer.h"

void print_logf(int level, char const* src, char const* fmt, ...) {}   // only used for debug output

extern r_device const nexus, bresser_3ch;

static char model[32];
static void on_data(r_device* dev, data_t* data) {
    (void)dev;
    for (data_t* d = data; d; d = d->next)
        if (!strcmp(d->key, "model")) snprintf(model, sizeof model, "%s", (char*)d->value.v_ptr);
    data_free(data);
}

static pulse_data_t* p;
static void add(int pulse, int gap) { p->pulse[p->num_pulses] = pulse; p->gap[p->num_pulses++] = gap; }

static void build(int withNexus) {
    memset(p, 0, sizeof *p);
    p->sample_rate = 1000000;
    const int id = 33, t = 109, h = 85;
    const uint8_t n[5] = {id, 0x80, t, 0xf0 | h >> 4, (uint8_t)(h << 4)};
    for (int r = 0; withNexus && r < 12; r++) {
        for (int i = 0; i < 36; i++) add(400, n[i / 8] >> (7 - i % 8) & 1 ? 2040 : 1060);
        add(400, r < 11 ? 4080 : 3450);
    }
    const int f = 900 + 516;   // 51.6 F = 10.9 C
    uint8_t b[5] = {id, (uint8_t)(0x10 | f >> 8), (uint8_t)f, h, 0};
    b[4] = (uint8_t)(b[0] + b[1] + b[2] + b[3]);
    for (int r = 0; r < 15; r++) {
        for (int i = 0; i < 4; i++) add(690, 810);
        for (int i = 0; i < 40; i++) {
            if (b[i / 8] >> (7 - i % 8) & 1) add(385, 350);
            else add(160, 590);
        }
    }
    p->gap[p->num_pulses - 1] = 10000;
}

static int run(r_device const* d, int (*slicer)(pulse_data_t const*, r_device*)) {
    r_device dev = *d;
    dev.output_fn = on_data;
    model[0] = 0;
    return slicer(p, &dev);
}

int main(void) {
    p = calloc(1, sizeof *p);
    assert(nexus.priority < bresser_3ch.priority);
    build(1);
    assert(run(&nexus, pulse_slicer_ppm) > 0 && !strcmp(model, "Nexus-TH"));
    assert(run(&bresser_3ch, pulse_slicer_pwm) > 0 && !strcmp(model, "Bresser-3CH"));
    build(0);
    assert(run(&nexus, pulse_slicer_ppm) <= 0 && !model[0]);
    assert(run(&bresser_3ch, pulse_slicer_pwm) > 0 && !strcmp(model, "Bresser-3CH"));
    free(p);
    puts("twin_sensor_test: ok");
    return 0;
}
