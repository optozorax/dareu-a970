// What a layout leaves out: a plain mouse. Each function here gives way to one of the same name
// in the layout.
#include "mouse.h"

#define DEFAULT __attribute__((weak))

DEFAULT void layout_init(void) {
}

DEFAULT bool on_button(uint8_t button, bool pressed) {
    (void)button, (void)pressed;
    return false;
}

DEFAULT void on_motion(Sample *s) {
    (void)s;
}

DEFAULT void on_tick(uint32_t ms) {
    (void)ms;
}

DEFAULT void draw_lights(RGB pixels[PIXELS], RGB *indicator, uint32_t ms) {
    for (unsigned i = 0; i < PIXELS; ++i)
        pixels[i] = (RGB){0, 0, 0};
    (void)indicator, (void)ms;
}

DEFAULT bool on_packet(uint8_t data[64]) {
    (void)data;
    return false;
}

DEFAULT bool on_feature(const uint8_t request[8], uint8_t reply[8]) {
    (void)request, (void)reply;
    return false;
}

DEFAULT void on_suspend(bool sleeping) {
    (void)sleeping;
}

DEFAULT void on_sample(const Sample *raw, uint32_t ms) {
    (void)raw, (void)ms;
}

DEFAULT bool on_press(uint8_t switches) {
    (void)switches;
    return false;
}

DEFAULT bool on_stream(uint8_t data[64]) {
    (void)data;
    return false;
}

DEFAULT uint8_t layout_parts(void) {
    return 0;
}
