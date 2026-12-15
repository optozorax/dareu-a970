// The firmware compiled for the PC behind the functions of play.h. The USB driver sees
// memory-backed registers.
#include "fixture.h"
#include "play.h"

static void tick_once(void) {
    if (ticks >= 6)
        longjmp(done, 1);
    configured = 1;
    CSR(1) = NAK_TX;
    ++ticks;
    for (unsigned i = 0; i < 25; ++i)
        wheel_irq(); // enough samples for the contact filter
}

void sim_start(void) {
    static bool started;
    if (started)
        return;
    started = true;
    if (!setjmp(done))
        run(); // six synthetic samples, including motion, a button and a wheel step
    USB(8) = ISR(1) = ISR(4) = ISR(6) = 0;
}

void sim_feature(const uint8_t data[8]) {
    SRAM(0) = 0x03000921;
    SRAM(4) = 0x00080002;
    ISR(0) = SETUP;
    usb_poll();
    COUNT(0) = 8u << 16;
    memcpy(&SRAM(72), data, 8);
    ISR(0) = OUT;
    usb_poll();
}

void sim_get(uint8_t *out, int length) {
    assert(length == 64 || length == 8);
    SRAM(0) = length == 64 ? 0x010001a1 : 0x030001a1;
    SRAM(4) = (length << 16) | 2;
    ISR(0) = SETUP;
    usb_poll();
    assert(COUNT(0) == (unsigned)length);
    memcpy(out, &SRAM(8), length);
}

bool sim_exchange(const uint8_t out[64], uint8_t in[64]) {
    memcpy(&SRAM(0x190), out, 64);
    ISR(0) = 0;
    ISR(6) = OUT;
    COUNT(6) = 64;
    COUNT(5) = 0;
    CSR(5) = NAK_TX;
    usb_poll();
    ISR(6) = 0;
    memcpy(in, &SRAM(0x150), 64);
    return COUNT(5) == 64;
}

bool sim_ask(uint8_t opcode, const void *data, unsigned size, uint8_t reply[64]) {
    uint8_t request[64] = {'P', 'L', 'Y', opcode};
    assert(size <= 60);
    if (size)
        memcpy(request + 4, data, size);
    if (!sim_exchange(request, reply))
        return false;
    for (unsigned k = 0; k < 64; ++k) {
        if (!memcmp(reply, request, 4))
            return true;
        if (!sim_poll_in(reply))
            return false;
    }
    return false;
}

uint16_t sim_u16(const uint8_t *p) {
    return p[0] | p[1] << 8;
}

uint32_t sim_u32(const uint8_t *p) {
    return sim_u16(p) | (uint32_t)sim_u16(p + 2) << 16;
}

void sim_sample(uint8_t raw, int x, int y, int wheel, int out[5]) {
    Sample s = {.x = x, .y = y, .wheel = wheel};
    process_input(&s, raw, ++ticks);
    out[0] = s.x, out[1] = s.y, out[2] = s.wheel, out[3] = s.pan, out[4] = s.buttons;
}

// Read the colors that made it through the actual six-plane matrix encoder.
void sim_frame(uint8_t out[39]) {
    ticks += 10;
    lights_render(ticks, false);
    const unsigned pins[9] = {17, 18, 19, 6, 7, 8, 10, 11, 12};
    for (unsigned i = 0; i < 36; ++i) {
        out[i] = 0;
        for (unsigned k = 0; k < 6; ++k)
            if (planes[i / 9][k] & BIT(pins[i % 9]))
                out[i] |= 4 << k;
    }
    for (unsigned i = 0; i < 3; ++i)
        out[36 + i] = GPTM(0x90 + i * 4) >> 8;
}

// One main-loop tick with this motion from the sensor. Returns what is left of x for the PC.
int sim_motion(int x, int y) {
    Sample sample = {.x = x, .y = y};
    ++ticks;
    on_sample(&sample, ticks);
    return sample.x;
}

int sim_tick(void) {
    return sim_motion(0, 0);
}

// Let the MI_02 IN endpoint take one packet.
bool sim_poll_in(uint8_t in[64]) {
    ISR(0) = ISR(6) = 0;
    COUNT(5) = 0;
    CSR(5) = NAK_TX;
    usb_poll();
    memcpy(in, &SRAM(0x150), 64);
    return COUNT(5) == 64;
}

unsigned sim_sensor_inits(void) {
    return sensor_inits;
}

unsigned sim_last_write(void) {
    return last_write;
}

bool sim_spi_fast(void) {
    return spi_fast;
}

// Pins for the next samples.
void sim_wheel_pins(uint8_t pins) {
    fake_pins = pins;
}

// One timer sample of the encoder, us after the current tick.
void sim_wheel_sample(uint32_t us) {
    fake_us = us;
    wheel_irq();
    fake_us = 0;
}

// One main-loop tick of the wheel: units for the high-resolution report, steps in *steps.
// The ten samples of a millisecond come first.
int sim_wheel_tick(int *steps) {
    ++ticks;
    if (fake_pins < 0)
        fake_pins = raw_pins;
    for (unsigned i = 0; i < 10; ++i)
        sim_wheel_sample(100 * i);
    *steps = wheel_poll();
    return wheel_smooth(*steps, ticks);
}

// Play a recording of raw contact changes (time in us, pins) through the interrupt and the
// decoder. Fills ms and direction of every step. Returns their number.
int sim_wheel_replay(const uint32_t *us, const uint8_t *pins, int count, uint32_t *when,
                     int8_t *step, int room) {
    int k = 0, steps = 0;
    uint32_t end = us[count - 1] + 20000;
    for (uint32_t t = 0; t < end;) {
        ++ticks;
        for (unsigned i = 0; i < 10; ++i, t += 100) {
            while (k < count && us[k] <= t)
                fake_pins = pins[k++];
            wheel_irq();
        }
        int s = wheel_poll();
        if (s && steps < room) {
            when[steps] = t / 1000;
            step[steps++] = s;
        }
    }
    return steps;
}

// SET_REPORT(feature) on the mouse interface, as Windows sends it. Returns GET_REPORT.
int sim_multiplier(int value) {
    if (value >= 0) {
        SRAM(0) = 0x03000921;
        SRAM(4) = 0x00010000;
        ISR(0) = SETUP;
        usb_poll();
        COUNT(0) = 1u << 16;
        SRAM(72) = value;
        ISR(0) = OUT;
        usb_poll();
    }
    SRAM(0) = 0x030001a1;
    SRAM(4) = 0x00010000;
    ISR(0) = SETUP;
    usb_poll();
    ISR(0) = 0;
    return SRAM(8) & 0xff;
}

bool sim_fine_wheel(void) {
    return usb_fine_wheel();
}

void sim_bus_reset(void) {
    bus_reset();
    for (unsigned i = 0; i < 7; ++i)
        ISR(i) = 0; // writing ones clears them on the mouse; here they would bring the last packet back
    configured = 1;
}

// Power-up as far as the settings go. Returns the CPI code that the layout asks for.
int sim_restart_settings(void) {
    wheel_tune = (WheelTune){1, 1, 1, 2, 1, 1};
    wanted = 15;
    controls_init(true);
    return wanted;
}

void sim_break_settings(void) {
    ((uint32_t *)(void *)settings_find())[2] ^= 1;
}

void sim_erase_settings(void) {
    memset(pages, 0xff, sizeof pages);
}

Sent sent_by_mouse;

void sim_clear(void) {
    sent_by_mouse.seen = 0;
    sent_by_mouse.wheel = 0;
    sent_by_mouse.count = 0;
}

void sim_tick_with(uint8_t raw, int8_t notches, bool busy) {
    Sample s = {.wheel = notches};
    ++ticks;
    configured = 1;
    suspended = false;
    COUNT(2) = 0;
    CSR(2) = busy ? 0 : NAK_TX;
    on_sample(&s, ticks);
    process_input(&s, raw, ticks);
    keys_tick();
    Sent *sent = &sent_by_mouse;
    sent->last = s.buttons;
    sent->seen |= 1u << s.buttons;
    sent->wheel += s.wheel;
    if (COUNT(2)) {
        assert(sent->count < sizeof sent->keys / sizeof *sent->keys && COUNT(2) <= 16);
        sent->keys[sent->count].length = COUNT(2);
        memcpy(sent->keys[sent->count++].data, &SRAM(0x90), 16);
    }
}

void sim_hold(uint8_t held, unsigned count) {
    while (count--)
        sim_tick_with(held, 0, false);
}

void sim_press(uint8_t held, uint8_t button) {
    sim_hold(held, 20), sim_hold(held | button, 20), sim_hold(held, 20);
}

void sim_roll(uint8_t held, int notches) {
    sim_hold(held, 20);
    for (int n = abs(notches); n; --n) {
        sim_tick_with(held, notches > 0 ? 1 : -1, false);
        sim_hold(held, 9);
    }
}

unsigned sim_taps(uint32_t *out, unsigned room) {
    unsigned n = 0, media = 0, mods = 0, key = 0;
    for (unsigned i = 0; i < sent_by_mouse.count; ++i) {
        const uint8_t *r = sent_by_mouse.keys[i].data;
        assert(n < room);
        if (r[0] == 3) {
            media = sim_u16(r + 1);
            if (media)
                out[n++] = MEDIA_TAP(media);
            continue;
        }
        assert(r[0] == 1 && sent_by_mouse.keys[i].length == 16);
        for (unsigned k = 3; k < 16; ++k)
            assert(!r[k]);
        if (r[2] && r[2] != key)
            out[n++] = KEY_TAP(r[1], r[2]);
        mods = r[1], key = r[2];
    }
    assert(!media && !mods && !key); // nothing is still held down
    return n;
}

void sim_check_taps(int line, const uint32_t *expected, unsigned count) {
    uint32_t got[512];
    unsigned n = sim_taps(got, 512);
    if (n == count && !memcmp(got, expected, 4 * n))
        return;
    printf("line %d: expected", line);
    for (unsigned i = 0; i < count; ++i)
        printf(" %05x", expected[i]);
    printf(", got");
    for (unsigned i = 0; i < n; ++i)
        printf(" %05x", got[i]);
    puts("");
    fflush(stdout);
    abort();
}

void sim_layers_reset(void) {
    inputs_reset();
}

bool sim_keys_busy(void) {
    return keys_busy();
}

int sim_smooth(int notches) {
    ++ticks;
    return wheel_smooth(notches, ticks);
}

void sim_set_cpi(uint8_t code) {
    cpi = code;
}
