// Scroll wheel: contact filter, decoder, smoothing, the HID multiplier and the contact log.
#include "play.h"
#include <math.h>
#include <stdlib.h>

// The contacts after each state, rolling away from the hand and toward it.
static const uint8_t AWAY[4] = {1, 3, 0, 2}, TOWARD[4] = {2, 0, 3, 1};
static uint8_t pins;

typedef struct {
    int steps, units;
} Sum;

static Sum ticks(unsigned count) {
    Sum sum = {0, 0};
    while (count--) {
        int steps;
        sum.units += sim_wheel_tick(&steps);
        sum.steps += steps;
    }
    return sum;
}

static Sum plus(Sum a, Sum b) {
    return (Sum){a.steps + b.steps, a.units + b.units};
}

static bool is(Sum sum, int steps, int units) {
    if (sum.steps != steps || sum.units != units)
        printf("expected %d steps and %d units, got %d and %d\n", steps, units, sum.steps, sum.units), fflush(stdout);
    return sum.steps == steps && sum.units == units;
}

static Sum turn(const uint8_t table[4], unsigned hold) {
    pins = table[pins];
    sim_wheel_pins(pins);
    return ticks(hold);
}

static Sum notch(const uint8_t table[4], unsigned hold) {
    Sum first = turn(table, hold);
    return plus(first, turn(table, hold));
}

static bool configure(uint8_t tau, uint8_t boost, uint8_t start, uint8_t full, uint8_t inertia, uint8_t period) {
    uint8_t r[64];
    return SIM_ASK(r, 18, 2, tau, boost, start, full, inertia, period);
}

static bool plain(void) {
    return configure(0, 0, 45, 90, 0, 1);
}

// Both contacts open, nothing on its way, no settings left from the test before.
static void fresh(void) {
    uint8_t r[64];
    assert(plain() && SIM_ASK(r, 18, 1, 0));
    pins = r[19] & 3;
    while (pins != 3)
        turn(AWAY, 4);
    ticks(300);
    while (sim_poll_in(r))
        ;
}

static void test_notches(void) {
    const uint8_t *tables[] = {AWAY, TOWARD};
    for (int k = 0; k < 2; ++k) { // one notch is 120 units in one tick
        fresh();
        int sign = k ? -1 : 1, moved = 0;
        for (int half = 0; half < 2; ++half) {
            pins = tables[k][pins];
            sim_wheel_pins(pins);
            for (int t = 0; t < 4; ++t) {
                Sum one = ticks(1);
                if (one.steps || one.units)
                    assert(is(one, sign, 120 * sign)), ++moved;
            }
        }
        assert(moved == 1);
    }
    fresh(); // rocking over one contact
    Sum sum = {0, 0};
    for (int k = 0; k < 5; ++k)
        sum = plus(sum, plus(turn(AWAY, 20), turn(TOWARD, 20)));
    assert(is(sum, 0, 0));
}

static void test_noise(void) {
    fresh();
    for (uint8_t noise = 0; noise < 3; ++noise)
        for (unsigned length = 1; length <= 15; length += 7) { // samples of 100 us, up to 1.5 ms
            for (unsigned k = 0; k < 40; ++k) {
                sim_wheel_pins(k % 2 ? noise : 3);
                for (unsigned i = 0; i < (k % 2 ? length : 20); ++i)
                    sim_wheel_sample(0);
            }
            sim_wheel_pins(3);
            assert(is(ticks(5), 0, 0));
        }
    for (int k = 0; k < 2; ++k) { // a change that flickers for 6 ms counts once
        fresh();
        const uint8_t *table = k ? TOWARD : AWAY;
        int sign = k ? -1 : 1;
        Sum sum = {0, 0};
        for (int n = 0; n < 4; ++n) {
            uint8_t before = pins;
            pins = table[pins];
            for (unsigned i = 0; i < 60; ++i) {
                sim_wheel_pins(i % 3 ? pins : before);
                sim_wheel_sample(0);
            }
            sim_wheel_pins(pins);
            sum = plus(sum, ticks(4));
        }
        assert(is(sum, 2 * sign, 240 * sign));
    }
}

static void test_direction(void) {
    fresh(); // both contacts at once keep the direction, and after a rest it is unknown
    assert(is(notch(TOWARD, 4), -1, -120));
    sim_wheel_pins(pins ^= 3);
    assert(is(ticks(5), -1, -120));
    ticks(200);
    sim_wheel_pins(pins ^= 3);
    assert(is(ticks(5), 0, 0));

    fresh(); // an instant reversal is noise, a real one is not
    notch(AWAY, 4);
    assert(is(notch(TOWARD, 4), 0, 0));
    ticks(60);
    assert(is(notch(AWAY, 4), 1, 120));
    ticks(40);
    assert(is(notch(TOWARD, 4), -1, -120));

    fresh(); // as recorded: a step away from the hand, then the real roll toward it
    assert(is(notch(AWAY, 4), 1, 120));
    assert(is(notch(TOWARD, 4), 0, 0));
    assert(is(notch(TOWARD, 4), -2, -240)); // takes the wrong one back
    assert(is(notch(TOWARD, 4), -1, -120) && is(notch(TOWARD, 4), -1, -120));
}

// Nine minutes of the author's scrolling: (u16 time since the last change in 10 us, u8 contacts).
// Trusting every change gave 225 wrong-way steps.
static void test_worn_wheel(void) {
    fresh();
    FILE *f = popen("gzip -dc tests/data/worn-wheel.gz", "r");
    assert(f);
    enum { ROOM = 200000, STEPS = 10000 };
    uint32_t *us = malloc(ROOM * sizeof *us), *when = malloc(STEPS * sizeof *when), now = 0;
    uint8_t *state = malloc(ROOM), row[3];
    int8_t *step = malloc(STEPS);
    int count = 0;
    assert(us && when && state && step);
    for (; fread(row, 1, 3, f) == 3; ++count) {
        assert(count < ROOM);
        us[count] = now += 10 * sim_u16(row);
        state[count] = row[2];
    }
    assert(!pclose(f) && count == 157672);
    int n = sim_wheel_replay(us, state, count, when, step, STEPS);
    assert(n >= 2200 && n <= 2260);
    // A single step against both its neighbours is what a worn encoder does and a hand does not.
    for (int i = 1; i + 1 < n; ++i)
        assert(!(step[i - 1] * step[i] < 0 && step[i + 1] * step[i] < 0 && when[i] - when[i - 1] < 250 &&
                 when[i + 1] - when[i] < 250));
    pins = state[count - 1];
    free(us), free(when), free(state), free(step);
}

static void test_smoothing(void) {
    static const uint8_t taus[] = {5, 12, 30, 80};
    for (unsigned k = 0; k < 8; ++k) {
        fresh();
        unsigned tau = taus[k / 2];
        assert(configure(tau, 0, 45, 90, 0, 1));
        const uint8_t *table = k % 2 ? TOWARD : AWAY;
        int sign = k % 2 ? -1 : 1, sum = 0, after = 0;
        for (unsigned t = 0; t < 8 + tau * 14; ++t) {
            if (t == 0 || t == 4)
                sim_wheel_pins(pins = table[pins]);
            int units = sign * ticks(1).units;
            assert(units >= 0 && units < 120);
            sum += units;
            if (t >= 8 + tau * 13)
                after += units;
        }
        assert(sum == 120 && !after); // exact, gradual and over
    }
    fresh(); // the period groups the units
    assert(configure(12, 0, 45, 90, 0, 4));
    int sum = 0, last = -4;
    for (int t = 0; t < 208; ++t) {
        if (t == 0 || t == 4)
            sim_wheel_pins(pins = AWAY[pins]);
        int units = ticks(1).units;
        if (units)
            assert(t - last >= 4), last = t;
        sum += units;
    }
    assert(sum == 120);
    fresh(); // turning back stops a long coast
    assert(configure(200, 0, 45, 90, 0, 1));
    for (int k = 0; k < 10; ++k)
        notch(AWAY, 4);
    ticks(50);
    notch(TOWARD, 4);
    assert(ticks(3000).units >= -120);
}

// The curve in docs/wheel.md: distance per notch at a speed in notches per second.
static double multiplier(double speed, double boost, double start, double full) {
    double s = fmin(1, fmax(0, (speed - start) / (full - start)));
    return 1 + boost / 10 * s * s * (3 - 2 * s);
}

static void test_boost(void) {
    static const unsigned gaps[] = {100, 40, 24, 20, 18, 14, 12, 10, 8};
    fresh();
    assert(configure(0, 35, 45, 90, 0, 1));
    for (unsigned g = 0; g < sizeof gaps / sizeof *gaps; ++g) {
        double speed = 1000. / gaps[g], expected = 120 * multiplier(speed, 35, 45, 90);
        ticks(300);
        for (unsigned n = 0; n < 8; ++n) {
            int units = notch(AWAY, gaps[g] / 2).units;
            if (n < 2)
                continue; // the speed is not known yet
            assert(fabs(units - expected) <= 6);
            assert(speed > 45 || units == 120);
            assert(speed < 90 || units == 540);
        }
    }
    ticks(300);
    assert(is(notch(AWAY, 4), 1, 120)); // no speed is known on the first notch
    // The two contacts of a worn wheel close unevenly: the speed is that of two gaps together.
    ticks(300);
    for (unsigned n = 0; n < 8; ++n) {
        // Gaps of 8 and 20 ms in turn.
        Sum first = turn(AWAY, n % 2 ? 4 : 10);
        int units = plus(first, turn(AWAY, n % 2 ? 10 : 4)).units;
        if (n > 2)
            assert(fabs(units - 120 * multiplier(1000. / 14, 35, 45, 90)) <= 6);
    }
}

static void test_inertia(void) {
    fresh(); // it carries only the boost
    assert(configure(0, 35, 45, 90, 0, 1));
    int without = 0, with = 0, early = 0, middle = 0, late = 0;
    for (int k = 0; k < 10; ++k)
        without += notch(AWAY, 5).units;
    without += ticks(50).units;
    ticks(300);
    assert(configure(0, 35, 45, 90, 30, 1));
    for (int k = 0; k < 10; ++k)
        with += notch(AWAY, 5).units;
    for (int t = 0; t < 3000; ++t) {
        int units = ticks(1).units;
        with += units;
        early += t < 200 ? units : 0;
        middle += t >= 200 && t < 400 ? units : 0;
        late += t >= 2000 ? units : 0;
        assert(t != 299 || with > 1000);
    }
    assert(abs(with - without) <= 1 && early > middle && !late);
    ticks(300);
    for (int k = 0; k < 8; ++k)
        assert(is(notch(AWAY, 20), 1, 120)); // calm scrolling has none
    assert(is(ticks(500), 0, 0));
    for (int calm = 0; calm < 2; ++calm) { // it stops on turning back, and on calm scrolling
        ticks(4000);
        assert(configure(0, 35, 45, 90, 100, 1));
        for (int k = 0; k < 10; ++k)
            notch(AWAY, 5);
        assert(ticks(150).units > 300);
        for (int k = 0; k < (calm ? 5 : 1); ++k)
            notch(calm ? AWAY : TOWARD, calm ? 25 : 30);
        assert(is(ticks(1000), 0, 0));
    }
}

static void test_requests(void) {
    fresh();
    uint8_t r[64];
    assert(!configure(30, 35, 0, 90, 0, 4) && !configure(30, 35, 90, 90, 0, 4));
    assert(!configure(30, 35, 45, 90, 0, 0) && !configure(30, 101, 45, 90, 0, 4));
    assert(sim_multiplier(1) == 1 && sim_fine_wheel()); // Windows turns the fine wheel on
    assert(SIM_ASK(r, 18, 0) && r[12] == 1);
    sim_bus_reset();
    assert(sim_multiplier(-1) == 0 && !sim_fine_wheel());
    assert(SIM_ASK(r, 18, 3, -3 & 255, 5)); // test notches
    assert(is(ticks(40), -3, -360));
    assert(SIM_ASK(r, 18, 5, 3, 3, 0)); // the electrical self-test
    assert(is(ticks(100), 6, 720));
    assert(SIM_ASK(r, 18, 5, -2 & 255, 6, 1));
    assert(is(ticks(80), -4, -480));
    turn(AWAY, 4); // a closed contact: refuse to start
    assert(!SIM_ASK(r, 18, 5, 1, 3, 0));
}

static void test_contact_log(void) {
    fresh();
    uint8_t r[64];
    assert(SIM_ASK(r, 18, 1, 2));
    for (int k = 0; k < 8; ++k)
        notch(AWAY, 4);
    sim_wheel_pins(1); // one sample of noise
    sim_wheel_sample(0);
    sim_wheel_pins(3);
    ticks(10);
    static uint32_t us[256], when[64];
    static uint8_t filtered[256], raw[256];
    int8_t step[64];
    int n = 0, sum = 0;
    while (sim_poll_in(r)) {
        if (memcmp(r, "PLY\x93", 4))
            continue;
        assert(!r[5]); // no entry was lost
        for (unsigned k = 0; k < r[4]; ++k, ++n) {
            uint32_t word = sim_u32(r + 8 + 4 * k);
            assert(n < 256);
            us[n] = word >> 4, filtered[n] = word >> 2 & 3, raw[n] = word & 3;
        }
    }
    assert(n > 2 && raw[n - 2] == 1 && raw[n - 1] == 3 && filtered[n - 1] == 3);
    assert(us[1] - us[0] == 1900); // filtered 2 ms after the contact
    for (int i = n - 1; i >= 0; --i)
        us[i] -= us[0] - 1000;
    plain();
    ticks(300);
    for (int i = sim_wheel_replay(us, filtered, n, when, step, 64); i; --i)
        sum += step[i - 1];
    assert(sum == 8); // the log holds the whole roll
}

int main(void) {
    sim_start();
    test_notches();
    test_noise();
    test_direction();
    test_worn_wheel();
    test_smoothing();
    test_boost();
    test_inertia();
    test_requests();
    test_contact_log();
    puts("Wheel: filter, the recording of a worn wheel, smoothing, boost, inertia, requests and log passed");
}
