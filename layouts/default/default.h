// The default layout: what the original DAREU firmware does, with six profiles of eight DPI stages,
// light effects, bindings for every input and macros. docs/default.md describes it.
#pragma once
#include "mouse.h"

enum { PROFILES = 6, STAGES = 8, INPUTS = 16, STEPS = 72 };
enum { STATIC, BREATH, NEON, CYCLE, RAINBOW, CHASE, STAGE, OFF, DIRECT };
enum {
    DISABLED,
    MOUSE,
    KEY,
    MEDIA,
    SYSTEM,
    DPI_NEXT,
    DPI_UP,
    DPI_DOWN,
    DPI_SET,
    DPI_HOLD,
    LIGHT_NEXT,
    LIGHT_TOGGLE,
    PROFILE_NEXT,
    PROFILE_SET,
    RATE_NEXT,
    MACRO,
    SCROLL,
    PAN,
    BRIGHTER,
    DIMMER,
    REPEAT_CLICK,
    SHIFT
};
typedef struct {
    uint8_t effect, palette, brightness, speed, reverse;
} Light;
// For MACRO: a is the first step (STEPS: none yet), b the repeats (0 while held), c the mode of a
// macro from DAREU's program: 0 none (our own), 1 run b times, 2 loop until any press, 3 while held.
typedef struct {
    uint8_t kind, a, b, c;
} Action;
// Absolute output states for timed playback. The duration is in milliseconds.
// Zero ends the sequence. Only a physical switch or wheel event can start playback.
typedef struct {
    uint8_t kind, a, b, ms;
} Step;
typedef struct {
    uint8_t rate, x, y, debounce, stage, mask, options, wheel;
    Light light;
    RGB colors[8], pixels[PIXELS], indicator[STAGES];
    uint16_t dpi[STAGES];
    Action map[INPUTS];
    Step steps[STEPS];
} Profile;
_Static_assert(sizeof(Profile) <= 496, "profile page overflow");

extern Profile profiles[PROFILES];
extern uint8_t active;
#define current (profiles[active])

void profiles_init(void);
void profile_reset(unsigned slot);
bool action_valid(Action a);
bool profile_valid(const Profile *p);
bool save_profile(unsigned slot);
bool reload_profile(unsigned slot);
// DAREU's program changed the active profile or selected it: it goes to flash by itself, in a tick
// that finds the mouse at rest a few seconds later.
void profile_changed(void);
void profiles_tick(bool resting);
void select_profile(unsigned id);
void controls_update(void);

// original.c: the original firmware's settings commands
bool original_feature(const uint8_t request[8], uint8_t reply[8]);
bool original_packet(const uint8_t data[64]);
// kind 1 feature, 2 packet: its first 8 bytes; 3 binding entry: slot and 4 bytes; 4 macro: 5, slot, parts
void refused(uint8_t kind, const uint8_t *request);
void original_tick(void);
void original_reset(void);

// lights.c
extern bool lights_muted; // the lighting button was held for three seconds
