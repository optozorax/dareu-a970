// The smallest layout: everything not defined here comes from firmware/defaults.c, which makes a
// plain mouse. The DPI button switches between 800 and 1600, and its light shows which.
#include "mouse.h"

static bool fast = true;

void layout_init(void) {
    cpi_set(31); // (31 + 1) * 50 = 1600
}

bool on_button(uint8_t button, bool pressed) {
    if (button == SW_DPI && pressed) {
        fast = !fast;
        cpi_set(fast ? 31 : 15);
    }
    return false; // mouse buttons go to the PC, the others never do
}

void draw_lights(RGB pixels[PIXELS], RGB *indicator, uint32_t ms) {
    for (unsigned i = 0; i < PIXELS; ++i)
        pixels[i] = (RGB){0, 0, 0};
    pixels[DPI_PIXEL] = fast ? (RGB){255, 120, 0} : (RGB){0, 80, 255};
    (void)indicator, (void)ms;
}
