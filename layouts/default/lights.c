// The original's light effects, and its separate stage color.
#include "default.h"

// Brightness 0 to 50 as a scale for the colors: 255 * (b / 50) ^ 2.2, but at least b + 8 at the dim
// end, and 0 for off. tests/default.c recomputes it.
static const uint8_t levels[51] = {
      0,   9,  10,  11,  12,  13,  14,  15,  16,  17,  18,  19,  20,
     21,  22,  23,  24,  25,  27,  30,  34,  38,  42,  46,  51,  55,
     60,  66,  71,  77,  83,  89,  96, 102, 109, 116, 124, 131, 139,
    148, 156, 165, 174, 183, 192, 202, 212, 223, 233, 244, 255};

static RGB pixel(const Profile *p, unsigned i, unsigned phase) {
    Light l = p->light;
    if (lights_muted)
        return (RGB){0};
    RGB c = p->colors[l.palette];
    unsigned scale = levels[l.brightness];
    unsigned index = l.reverse ? 11 - i : i;
    switch (l.effect) {
    case STATIC:
        break;
    case BREATH: {
        unsigned v = (phase / 3) & 511;
        scale = scale * (v > 255 ? 511 - v : v) / 255;
        if (l.palette == 7)
            c = p->colors[(phase / 1536) % 7];
        break;
    }
    case NEON:
        c = rainbow(phase);
        break;
    case CYCLE:
        c = p->colors[(phase / 256) % 7];
        break;
    case RAINBOW:
        c = rainbow(phase + index * 128);
        break;
    case CHASE: {
        unsigned pos = (phase / 64 + 12 - index) % 12;
        scale = pos < 4 ? scale * (4 - pos) / 4 : 0;
        if (l.palette == 7)
            c = rainbow(phase);
        break;
    }
    case STAGE:
        c = p->indicator[diag.stage];
        break;
    case DIRECT:
        c = p->pixels[i];
        break;
    default:
        return (RGB){0};
    }
    return (RGB){c.r * scale / 255, c.g * scale / 255, c.b * scale / 255};
}

void draw_lights(RGB pixels[PIXELS], RGB *indicator, uint32_t ms) {
    const Profile *p = &current;
    unsigned phase = ms * p->light.speed / 12;
    for (unsigned i = 0; i < PIXELS; ++i)
        pixels[i] = pixel(p, i, phase);
    *indicator = diag.effect == OFF ? (RGB){0} : p->indicator[diag.stage];
}
