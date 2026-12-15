// The default layout on the core, offline: lights, profiles in flash, actions and the original's
// settings commands. The layout is compiled into this file so that the tests see its state;
// `make test` makes sure that none of its variables meet the core's.
#include "fixture.h"
#include <math.h>
#include "../layouts/default/buttons.c"
#include "../layouts/default/lights.c"
#include "../layouts/default/original.c"
#include "../layouts/default/profiles.c"

static void tick_once(void) {
    if (ticks >= 6)
        longjmp(done, 1);
    configured = 1;
    CSR(1) = NAK_TX;
    ++ticks;
    for (unsigned i = 0; i < 25; ++i)
        wheel_irq(); // enough samples for the contact filter
}

static void test_leds(void) {
    uint8_t reply_bytes[8];
    control_packet((uint8_t[]){6, 0, 0, 50, 5, 1, 0, 0xbd}, reply_bytes);
    control_packet((uint8_t[]){0x86, 0, 0, 0, 0, 0, 0, 0x79}, reply_bytes);
    assert(!memcmp(reply_bytes, (uint8_t[]){0x86, 0, 0, 50, 5, 1, 0, 0}, 8));
    lights_render(100, false);
    assert(diag.rgb == 0xff0000);
    assert(GPTM(0x90) == 0xff00 && GPTM(0x94) == 0 && GPTM(0x98) == 0);
    for (unsigned i = 0; i < 24; i++) {
        lights_irq();
        assert(PB(SET) == (BIT(6) | BIT(10)));
        assert(PC(SET) == BIT(1));
        assert(BFTM(12) == 48 * (20u << (i % 6)) - 1);
    }
    assert(led_scans == 4);
    lights_render(101, true);
    assert(!running && GPTM(0x90) == 0);
    current.light.effect = DIRECT;
    current.pixels[0] = (RGB){0, 255, 0};
    lights_render(105, false);
    lights_irq();
    assert(PC(SET) == BIT(2) && PB(SET) == 0);
    for (unsigned i = 0; i <= DIRECT; i++) {
        current.light.effect = i;
        lights_render(200 + i * 100, false);
        for (unsigned k = 0; k < 24; k++)
            lights_irq();
    }
    puts("LED matrix, PWM indicator, control readback and suspend passed");
}

static void test_store(void) {
    for (unsigned i = 0; i < PROFILES; i++) {
        profiles[i].light.brightness = 20 + i;
        assert(save_profile(i));
    }
    profiles_init();
    assert(active == 5 && sequence == 6);
    for (unsigned i = 0; i < PROFILES; i++)
        assert(profiles[i].light.brightness == 20 + i);
    // Every possible interruption before the final commit must leave the old page readable.
    for (int n = 0; n <= (int)sizeof(ProfileRecord) / 4; n++) {
        stop_after = n;
        profiles[5].light.brightness = 43;
        assert(!save_profile(5));
        profiles_init();
        assert(active == 5 && current.light.brightness == 25);
    }
    stop_after = -1;
    for (unsigned i = 0; i < 24; i++) {
        current.light.brightness = i;
        assert(save_profile(active));
        profiles_init();
        assert(current.light.brightness == i);
    }
    for (unsigned i = 0; i < 5; i++)
        assert(profiles[i].light.brightness == 20 + i);
    pages[latest[active]][6] ^= 1;
    profiles_init();
    assert(current.light.brightness == 22);
    assert(!save_profile(6));
    puts(
        "All six profile slots, interrupted writes, wraparound and corrupt record fallback passed");
}

static Sample simulate(unsigned raw, int dx) {
    Sample s = {.x = dx};
    CSR(2) = NAK_TX;
    process_input(&s, raw, ++ticks);
    return s;
}

// Macros of DAREU's program from here on as bytes: the repeat count, then pairs.
static void send_macro(uint8_t slot, const uint8_t *data, unsigned size) {
    uint8_t reply[8];
    unsigned parts = (size + 63) / 64;
    control_packet((uint8_t[]){5, 0, slot, parts, 0, 0, 0, 0}, reply);
    for (unsigned p = 0; p < parts; ++p) {
        uint8_t part[64] = {0};
        memcpy(part, data + 64 * p, size - 64 * p < 64 ? size - 64 * p : 64);
        assert(packet_out(part));
    }
}

// The storage filled to its last step, an empty macro after it, one that does not fit, and three
// buttons that share one run of steps.
static void test_macro_storage(void) {
    profile_reset(1), profile_reset(2);
    select_profile(1);
    current.map[3] = current.map[4] = (Action){MACRO, STEPS, 1, 1};
    uint8_t full[2 + 2 * (STEPS - 1)] = {0, 1}, longer[2 + 2 * (STEPS + 8)] = {0, 1};
    for (unsigned i = 0; i < STEPS - 1; ++i)
        full[2 + 2 * i] = 1 | (i & 1 ? 0x80 : 0), full[3 + 2 * i] = 4;
    for (unsigned i = 0; i < STEPS + 8; ++i)
        longer[2 + 2 * i] = 1 | (i & 1 ? 0x80 : 0), longer[3 + 2 * i] = 5;
    send_macro(3, full, sizeof full);
    assert(current.map[3].a == 0 && current.steps[STEPS - 2].ms && !current.steps[STEPS - 1].ms);
    Profile before = profiles[1], neighbour = profiles[2];
    send_macro(4, (uint8_t[]){0, 1, 0, 0}, 4);
    assert(!memcmp(&profiles[2], &neighbour, sizeof neighbour));
    assert(!memcmp(&profiles[1], &before, sizeof before)); // nothing to play, nothing changed
    send_macro(3, longer, sizeof longer);
    assert(!memcmp(&profiles[1], &before, sizeof before)); // the old macro still plays
    profile_reset(1);
    for (unsigned i = 0; i < 5; ++i)
        current.steps[4 + i] = (Step){KEY, 4 + i, 0, 10};
    current.map[3] = (Action){MACRO, 4, 1, 0};
    current.map[4] = (Action){MACRO, 5, 1, 0};
    current.map[6] = (Action){MACRO, 7, 1, 0};
    assert(compact_steps() == 6);
    assert(current.map[3].a == 0 && current.map[4].a == 1 && current.map[6].a == 3 && current.steps[3].a == 7);
    profile_reset(1);
    puts("Macro storage: full, empty, too long and shared runs passed");
}

// What DAREU's program changes is in flash a few seconds later, while the mouse rests.
static void test_saves_by_itself(void) {
    uint8_t reply[8];
    memset(pages, 0xff, sizeof pages);
    profiles_init();
    select_profile(0);
    for (unsigned i = 0; i < 6000; ++i)
        simulate(0, 0);
    assert(!sequence); // nothing changed, nothing written
    control_packet((uint8_t[]){0x0b, 70, 85, 0, 0, 0, 0, 0}, reply); // X and Y of profile 0
    control_packet((uint8_t[]){0x09, 4, 0, 0, 0, 0, 0, 0}, reply);   // then profile 4
    control_packet((uint8_t[]){0x06, NEON, 0, 33, 5, 1, 0, 0}, reply);
    for (unsigned i = 0; i < 2999; ++i)
        simulate(0, 0);
    assert(!sequence);
    for (unsigned i = 0; i < 2000; ++i)
        simulate(0, 1); // the mouse moves: not now
    assert(!sequence);
    for (unsigned i = 0; i < 300; ++i)
        simulate(0, 0);
    assert(sequence == 2);
    current.stage = 1; // a button changes this, which alone is never saved
    for (unsigned i = 0; i < 6000; ++i)
        simulate(0, 0);
    assert(sequence == 2);
    profiles_init(); // the next start
    assert(active == 4 && current.light.effect == NEON && current.light.brightness == 33 && !current.stage);
    assert(profiles[0].x == 70 && profiles[0].y == 85);
    // The same values again write nothing. Selecting another saved profile does, to start with it.
    control_packet((uint8_t[]){0x06, NEON, 0, 33, 5, 1, 0, 0}, reply);
    for (unsigned i = 0; i < 4000; ++i)
        simulate(0, 0);
    assert(sequence == 2);
    control_packet((uint8_t[]){0x09, 0, 0, 0, 0, 0, 0, 0}, reply);
    for (unsigned i = 0; i < 4000; ++i)
        simulate(0, 0);
    profiles_init();
    assert(sequence == 3 && active == 0 && current.x == 70);
    // Reads, refused requests and changes that are then taken back write nothing either.
    for (unsigned k = 0; k < 2; ++k) {
        control_packet((uint8_t[]){0x8b, 0, 0, 0, 0, 0, 0, 0}, reply);
        control_packet((uint8_t[]){0x0b, 201, 0, 0, 0, 0, 0, 0}, reply);
        control_packet((uint8_t[]){0x0b, 10, 10, 0, 0, 0, 0, 0}, reply);
        assert(current.x == 10);
        if (k)
            profile_reset(0); // API 2's reset is for RAM only
        else
            assert(reload_profile(0));
        for (unsigned i = 0; i < 4000; ++i)
            simulate(0, 0);
        assert(sequence == 3);
    }
    assert(reload_profile(0) && current.x == 70);
    // The lighting command alone. A button then selects another profile: the mouse starts with that.
    control_packet((uint8_t[]){0x06, CYCLE, 0, 20, 5, 1, 0, 0}, reply);
    select_profile(2);
    for (unsigned i = 0; i < 4000; ++i)
        simulate(0, 0);
    profiles_init();
    assert(active == 2 && profiles[0].light.effect == CYCLE);
    puts("Settings from DAREU's program are saved by themselves, once, while the mouse rests");
}

static void test_wheel(void) {
    profile_reset(0);
    select_profile(0);
    for (int notches = -2; notches <= 2; ++notches) { // 2: the filter takes a wrong notch back
        Sample s = {.wheel = notches};
        process_input(&s, 0, ++ticks);
        assert(s.wheel == notches);
    }
    current.map[9] = (Action){PAN, 3, 0, 0};
    Sample s = {.wheel = -2};
    process_input(&s, 0, ++ticks);
    assert(s.pan == 6 && !s.wheel);
    current.map[9] = (Action){DPI_NEXT, 0, 0, 0};
    s = (Sample){.wheel = -2};
    process_input(&s, 0, ++ticks);
    assert(current.stage == 2);
    profile_reset(0);
    select_profile(0);
    puts("Wheel bindings take every notch");
}

// The brightness table is max(b + 8, round(255 * (b / 50)^2.2)), and 0 for off.
static void test_brightness(void) {
    assert(levels[0] == 0);
    for (int b = 1; b <= 50; ++b) {
        int curve = (int)lround(255 * pow(b / 50., 2.2));
        assert(levels[b] == (curve > b + 8 ? curve : b + 8));
    }
}

static void test_actions(void) {
    profile_reset(0);
    select_profile(0);
    current.debounce = 1;
    controls_update(); // the core debounces, with the profile's setting
    current.map[3] = (Action){KEY, 4, 2, 0};
    simulate(8, 0);
    assert(COUNT(2) == 16 && SRAM(0x90) == 0x00040201);
    simulate(0, 0);
    assert(SRAM(0x90) == 1);
    current.map[3] = (Action){MEDIA, 0xe9, 0, 0};
    simulate(8, 0);
    assert(COUNT(2) == 3 && SRAM(0x90) == 0xe903);
    simulate(0, 0);
    assert(SRAM(0x90) == 3);
    current.map[3] = (Action){SYSTEM, 4, 0, 0};
    simulate(8, 0);
    assert(COUNT(2) == 2 && SRAM(0x90) == 0x402);
    simulate(0, 0);
    assert(SRAM(0x90) == 2);
    current.map[3] = (Action){DPI_HOLD, 4, 0, 0};
    Sample s = simulate(8, 300);
    assert(cpi == 179 && s.x == 600 && diag.dpi == 18000);
    assert(simulate(0, -300).x == -300 && cpi == 15);
    current.x = 50;
    assert(simulate(0, -1).x == 0 && simulate(0, -1).x == -1);
    current.map[3] = (Action){MACRO, 0, 2, 0};
    current.steps[0] = (Step){MOUSE, 2, 0, 2};
    current.steps[1] = (Step){DISABLED, 0, 0, 2};
    for (unsigned k = 0; k < 10; k++)
        assert(simulate(k == 0 ? 8 : 0, 0).buttons == ((k < 8 && k % 4 < 2) ? 2 : 0));
    assert(!macro_running);
    current.map[3] = (Action){PROFILE_NEXT, 0, 0, 0};
    simulate(8, 0);
    assert(active == 1);
    simulate(0, 0);
    assert(profile_valid(&current));
    uint8_t result[8];
    for (unsigned op = 0; op < 256; op++) {
        control_packet((uint8_t[]){0xa9, op, 255, 255, 255, 255, 255, 255}, result);
        assert(profile_valid(&current));
    }
    puts("Keyboard, consumer, system, macro playback, high CPI, scaling and profile switch passed");
}

static void test_compatibility(void) {
    profile_reset(2);
    select_profile(2);
    uint8_t reply_bytes[8], data[64];
    control_packet((uint8_t[]){0x83, 0, 0, 0, 0, 0, 0, 0}, reply_bytes);
    assert(reply_bytes[3] == 1 && packet_in(data));
    assert(!memcmp(data, (uint8_t[]){0, 0xf0, 0, 2,    0, 0xf1, 0, 2,    0, 0xf2,
                                     0, 2,    0, 0xf4, 0, 2,    0, 0xf3, 0, 2},
                   20));
    assert(!packet_in(data));
    control_packet((uint8_t[]){3, 0, 0, 1, 0, 0, 0, 0}, reply_bytes);
    assert(packet_out(data) && profile_valid(&current));
    data[63] = 255; // an entry without an equivalent: that button keeps its binding
    Action wheel_down = current.map[9];
    control_packet((uint8_t[]){3, 0, 0, 1, 0, 0, 0, 0}, reply_bytes);
    assert(packet_out(data) && !memcmp(&current.map[9], &wheel_down, sizeof wheel_down));
    control_packet((uint8_t[]){0x0a, 0, 0, 1, 0, 0, 0, 0}, reply_bytes);
    ticks += 501;
    assert(!packet_out(data));
    control_packet((uint8_t[]){0x09, 4, 0, 0, 0, 0, 0, 0}, reply_bytes);
    assert(active == 4);
    control_packet((uint8_t[]){0x0b, 70, 85, 0, 0, 0, 0, 0}, reply_bytes);
    assert(current.x == 70 && current.y == 85);
    control_packet((uint8_t[]){0x07, 2, 31, 15, 23, 47, 79, 0}, reply_bytes);
    assert(current.stage == 2 && current.dpi[2] == 2400);
    control_packet((uint8_t[]){0x08, 179, 79, 5, 5, 16, 0, 0}, reply_bytes);
    assert(current.dpi[4] == 18000);
    USB(8) = BIT(4);
    ISR(0) = 0;
    ISR(6) = 0;
    usb_poll();
    assert(!usb_awake());
    USB(8) = BIT(3);
    usb_poll();
    assert(usb_awake());
    // Unknown requests are kept for reading afterwards.
    control_packet((uint8_t[]){0x55, 1, 2, 3, 4, 5, 6, 7}, reply_bytes);
    assert(reply_bytes[0] == 0xff);
    memset(data, 0x77, sizeof data);
    assert(!packet_out(data));
    uint8_t ask[64] = {'P', 'L', 'Y', 0x40};
    assert(packet_out(ask) && packet_in(data));
    unsigned n = data[5];
    assert(n >= 2 && data[8 + 9 * (n - 2)] == 1 && data[9 + 9 * (n - 2)] == 0x55);
    assert(data[8 + 9 * (n - 1)] == 2 && data[9 + 9 * (n - 1)] == 0x77);
    puts("Stock feature commands, binding packets, transfer timeout and USB resume passed");
}

// What DAREU's program sends, from its own interface code and a recording of its requests: a
// table with a macro on a button, the macro itself after command 5, and DPI stages 4-7.
static bool key_down(uint8_t key) {
    return (SRAM(0x90) & 0xff) == 1 && ((SRAM(0x90) >> 16) & 0xff) == key;
}

static unsigned presses(uint8_t key, unsigned raw, unsigned ticks_held, unsigned ticks_total) {
    unsigned count = 0;
    bool was = false;
    for (unsigned k = 0; k < ticks_total; k++) {
        simulate(k < ticks_held ? raw : 0, 0);
        bool now = key_down(key);
        count += now && !was;
        was = now;
    }
    return count;
}

static void test_dareu_program(void) {
    profile_reset(1);
    select_profile(1);
    current.debounce = 1;
    controls_update();
    simulate(0, 0), simulate(0, 0); // release what the tests before left down
    uint8_t reply[8], data[64];
    control_packet((uint8_t[]){0x83, 0, 0, 0, 0, 0, 0, 0}, reply);
    assert(packet_in(data));
    memcpy(data + 12, (uint8_t[]){3, 1, 0, 0x0a}, 4);    // slot 3 (forward): macro, run once
    memcpy(data + 16, (uint8_t[]){0, 0x2e, 0, 0x0f}, 4); // slot 4: DAREU's auto run, unknown here
    Action back = current.map[4];
    control_packet((uint8_t[]){3, 0, 0, 1, 0, 0, 0, 0}, reply);
    assert(packet_out(data) && profile_valid(&current));
    assert(current.map[3].kind == MACRO && current.map[3].a == STEPS && current.map[3].c == 1);
    assert(!memcmp(&current.map[4], &back, sizeof back));
    control_packet((uint8_t[]){0x83, 0, 0, 0, 0, 0, 0, 0}, reply);
    assert(packet_in(data) && !memcmp(data + 12, (uint8_t[]){3, 1, 0, 0x0a}, 4));
    // The macro for slot 3: twice, press A, 50 ms later release A.
    control_packet((uint8_t[]){5, 0, 3, 3, 0, 0, 0, 0xf7}, reply);
    assert(reply[0] == 5 && reply[2] == 3 && reply[3] == 3);
    uint8_t part[64] = {0, 2, 0x01, 0x04, 0x80 | 50, 0x04, 0, 0};
    assert(packet_out(part));
    memset(part, 0, sizeof part);
    assert(packet_out(part) && packet_out(part));
    assert(current.map[3].a == 0 && current.map[3].b == 2 && profile_valid(&current));
    assert(current.steps[0].kind == KEY && current.steps[0].a == 4 && current.steps[0].ms == 50);
    assert(current.steps[1].kind == DISABLED && !current.steps[2].ms);
    assert(presses(4, 8, 1, 200) == 2); // a tap of the button plays it twice
    assert(!macro_running);
    // The same button looping until any press: the press that ends it does nothing else.
    control_packet((uint8_t[]){0x83, 0, 0, 0, 0, 0, 0, 0}, reply);
    assert(packet_in(data));
    memcpy(data + 12, (uint8_t[]){3, 2, 0, 0x0a}, 4);
    control_packet((uint8_t[]){3, 0, 0, 1, 0, 0, 0, 0}, reply);
    assert(packet_out(data) && current.map[3].a == 0 && current.map[3].c == 2);
    assert(presses(4, 8, 1, 400) >= 5 && macro_running);
    Sample s = simulate(1, 0); // the left button
    assert(!macro_running && !s.buttons);
    simulate(0, 0);
    // A second macro takes the free steps; replacing the first compacts them.
    control_packet((uint8_t[]){0x83, 0, 0, 0, 0, 0, 0, 0}, reply);
    assert(packet_in(data));
    memcpy(data + 24, (uint8_t[]){6, 3, 0, 0x0a}, 4); // slot 6: while held
    control_packet((uint8_t[]){3, 0, 0, 1, 0, 0, 0, 0}, reply);
    assert(packet_out(data));
    control_packet((uint8_t[]){5, 0, 6, 1, 0, 0, 0, 0}, reply);
    uint8_t shift_b[64] = {0, 1, 0x01, 0xe1, 0x01, 0x05, 0x81, 0x05, 0x81, 0xe1, 0, 0};
    assert(packet_out(shift_b) && current.map[6].a == 3); // after the first run and its zero step
    assert(current.steps[4].kind == KEY && current.steps[4].a == 5 && current.steps[4].b == 2);
    control_packet((uint8_t[]){5, 0, 3, 1, 0, 0, 0, 0}, reply);
    uint8_t longer[64] = {0, 1, 0x01, 0x06, 0x7f | 0x80, 0x06, 0x01, 0x2c, 0, 0}; // C, 300 ms
    assert(packet_out(longer) && profile_valid(&current));
    assert(current.map[6].a == 0 && current.map[3].a == 5); // compacted, then appended
    assert(current.steps[5].ms == 255 && current.steps[6].ms == 45 && current.steps[6].a == 6);
    // A macro for a button that the table did not make a macro is refused.
    control_packet((uint8_t[]){5, 0, 0, 1, 0, 0, 0, 0}, reply);
    assert(packet_out(part) && current.map[0].kind == MOUSE);
    // DPI stages 4-7 read back in the units they were written in.
    control_packet((uint8_t[]){0x08, 179, 79, 5, 5, 16, 0, 0}, reply);
    assert(current.dpi[4] == 18000 && reply[1] == 179 && reply[2] == 79 && (reply[5] & 16));
    control_packet((uint8_t[]){0x88, 0, 0, 0, 0, 0, 0, 0}, reply);
    assert(reply[1] == 179 && (reply[5] & 16));
    puts("DAREU's macros, macro bindings, unknown entries and DPI read-back passed");
}

// One API 2 request, docs/default.md: a write reads back what it wrote, except the profile switch
// (1) and the store commands (9), which answer with the slot.
static void api2(uint8_t op, uint8_t index, const uint8_t *data, uint8_t reply[8]) {
    uint8_t request[8] = {0xa9, op, index};
    if (data)
        memcpy(request + 3, data, 5);
    control_packet(request, reply);
    assert(reply[0] == 0xa9 && reply[1] == op && reply[2] == index);
    if (!(op & 0x80) && op != 1 && op != 9)
        assert(!memcmp(reply + 3, request + 3, 5));
}

// The whole active profile as API 2 reads it: lighting, stages, pointer, bindings, steps, palette,
// pixels, selection.
static unsigned snapshot(uint8_t *out) {
    static const uint8_t fields[][3] = {{2, 1, 5}, {3, 8, 5},  {4, 1, 5}, {5, 16, 4},
                                        {6, 72, 4}, {7, 8, 3}, {8, 12, 3}, {10, 1, 3}};
    unsigned n = 0;
    uint8_t reply[8];
    for (unsigned f = 0; f < sizeof fields / sizeof *fields; ++f)
        for (unsigned row = 0; row < fields[f][1]; ++row) {
            api2(fields[f][0] | 0x80, row, NULL, reply);
            memcpy(out + n, reply + 3, fields[f][2]);
            n += fields[f][2];
        }
    return n;
}

// A program edits a profile through API 2, saves it, resets it to the defaults, reloads it and
// writes the defaults back.
static void test_api2(void) {
    uint8_t reply[8], before[600], edited[600], now[600];
    controls_init(1);
    api2(1, 4, (uint8_t[5]){0}, reply);
    assert(reply[3] == 4);
    api2(9, 3, (uint8_t[5]){'A', '9', '7', '0', 4}, reply); // the compiled defaults
    unsigned size = snapshot(before);
    assert(size == 5 + 40 + 5 + 64 + 288 + 24 + 36 + 3 && size <= sizeof before);
    assert(!memcmp(before, (uint8_t[]){RAINBOW, 0, 50, 5, 1}, 5));
    api2(5, 3, (uint8_t[5]){PAN, 0xff}, reply);
    api2(5, 4, (uint8_t[5]){MEDIA, 0xa0, 0x02}, reply);
    api2(6, 0, (uint8_t[5]){KEY, 4, 2, 60}, reply);
    api2(8, 11, (uint8_t[5]){0xaa, 0xbb, 0xcc}, reply);
    api2(3, 4, (uint8_t[5]){0x50, 0x46, 0x11, 0x22, 0x33}, reply); // 18,000 CPI
    api2(10, 0, (uint8_t[5]){4, 31, 1}, reply);
    controls_update();
    assert(diag.dpi == 18000);
    snapshot(edited);
    unsigned pixel11 = 5 + 40 + 5 + 64 + 288 + 24 + 11 * 3, binding4 = 5 + 40 + 5 + 4 * 4, step0 = 5 + 40 + 5 + 64;
    assert(!memcmp(edited + pixel11, (uint8_t[]){0xaa, 0xbb, 0xcc}, 3));
    assert(!memcmp(edited + binding4, (uint8_t[]){MEDIA, 0xa0, 0x02, 0}, 4));
    assert(!memcmp(edited + step0, (uint8_t[]){KEY, 4, 2, 60}, 4));
    for (uint8_t command = 1; command <= 3; ++command) { // save, then reset to the defaults, then reload
        api2(0x81, 0, NULL, reply);
        assert(reply[3] == 4);
        api2(9, command == 1 ? 1 : command == 2 ? 3 : 2, (uint8_t[5]){'A', '9', '7', '0', 4}, reply);
        snapshot(now);
        assert(!memcmp(now, command == 2 ? before : edited, size));
    }
    static const uint8_t fields[][3] = {{2, 1, 5}, {3, 8, 5},  {4, 1, 5}, {5, 16, 4},
                                        {6, 72, 4}, {7, 8, 3}, {8, 12, 3}, {10, 1, 3}};
    unsigned n = 0;
    for (unsigned f = 0; f < sizeof fields / sizeof *fields; ++f)
        for (unsigned row = 0; row < fields[f][1]; ++row) {
            uint8_t data[5] = {0};
            memcpy(data, before + n, fields[f][2]);
            api2(fields[f][0], row, data, reply);
            n += fields[f][2];
        }
    snapshot(now);
    assert(!memcmp(now, before, size));
    controls_init(1);
    puts("API 2: edits read back, save, reset, reload and writing a profile back passed");
}

int main(void) {
    if (!setjmp(done))
        run();
    test_leds();
    test_store();
    test_actions();
    test_compatibility();
    test_dareu_program();
    test_api2();
    test_macro_storage();
    test_wheel();
    test_brightness();
    test_saves_by_itself();
    puts("Default layout passed");
}
