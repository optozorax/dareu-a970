// Inside the core. Layouts use mouse.h.
#pragma once
#include "mouse.h"

// Called from the main loop, never in an interrupt. core.c supplies them.
void controls_init(bool ready);
void controls_resume(bool ready);
void process_input(Sample *s, uint8_t raw, uint32_t ms);
void draw(RGB pixels[PIXELS], RGB *indicator, uint32_t ms);

// MI_02. A zero first byte in a feature reply selects the live diagnostic prefix.
void control_packet(const uint8_t packet[8], uint8_t response[8]);
void packet_reset(void);
bool packet_out(const uint8_t data[64]);
bool packet_in(uint8_t data[64]);

// The layout's rules.mk turns features on, as -DWITH_... flags. The offline tests compile all.
#ifdef HOST_TEST
#define WITH_WHEEL_FILTER
#define WITH_WHEEL_SMOOTH
#define WITH_WHEEL_LOG
#endif

// core.c
void inputs_reset(void); // suspend or USB reset: release everything
void keys_tick(void);    // sends at most one key report

// wheel.c: smoothing and the contact log, driven by opcode 18. docs/wheel.md describes it.
typedef struct {
    uint8_t tau;         // ms, each of the two smoothing stages, 0 sends a notch at once
    uint8_t boost;       // extra distance at full boost, in tenths of the normal one
    uint8_t start, full; // notches per second where the boost begins and where it is complete
    uint8_t inertia;     // 10 ms, how slowly the extra distance runs out, 0 adds it at once
    uint8_t period;      // ms between wheel reports
} WheelTune;
extern WheelTune wheel_tune;
bool wheel_set(const WheelTune *t);              // false if the values make no sense
int16_t wheel_smooth(int8_t steps, uint32_t ms); // scroll units for this tick
void wheel_brake(void);                          // the same, only for a long coast
bool wheel_packet(uint8_t report[64]);
bool wheel_stream(uint8_t data[64]);
extern volatile uint32_t wheel_flips; // changes of the raw contacts
extern uint32_t wheel_changes;        // those that passed the filter
bool wheel_testing(void);             // virtual presses or notches of a test are under way
uint8_t test_switches(uint32_t ms);   // switch bits the PC holds down for a test
