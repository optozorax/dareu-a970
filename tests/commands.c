// The core's answers to the PC, the mouse's buttons and the lights, with the minimal layout.
#include "play.h"

// Fields of the 64-byte status, see docs/board.md.
static struct {
    uint8_t tag, sensor, srom, code, flags, api;
    uint32_t changed, bursts, samples, rgb, indicator;
    int32_t x, y, wheel;
    uint16_t cpi;
} status(void) {
    uint8_t b[64];
    sim_get(b, 64);
    return (__typeof__(status())){b[0], b[1], b[2], b[3], b[59], b[52], sim_u32(b + 16), sim_u32(b + 20),
                                  sim_u32(b + 36), sim_u32(b + 44), sim_u32(b + 48), sim_u32(b + 24),
                                  sim_u32(b + 28), sim_u32(b + 32), sim_u16(b + 60)};
}

static void set_cpi(unsigned cpi) {
    uint8_t code = cpi / 50 - 1, reply[8];
    sim_feature((uint8_t[8]){'P', 'C', 'P', 'I', code});
    sim_get(reply, 8);
    assert(!memcmp(reply, (uint8_t[]){0x50, 0x40, 0x0a, code}, 4));
}

static void test_status(void) {
    __typeof__(status()) s = status();
    assert(s.tag == 0x50 && s.api == 1 && s.sensor == 0x40 && s.srom == 10 && s.samples == 6);
    assert(s.x == 402 && s.y == -302 && s.wheel == 1 && s.changed == 1 && s.bursts == 2 && s.flags == 1);
}

static void test_packets(void) {
    uint8_t packet[64] = {'P', 'L', 'Y', 0}, reply[64];
    for (unsigned i = 4; i < 64; ++i)
        packet[i] = i;
    assert(sim_exchange(packet, reply) && !memcmp(packet, reply, 64)); // echo
    packet[3] = 0xff;
    assert(!sim_exchange(packet, reply)); // an opcode that nobody knows
    sim_get(reply, 8);
    assert(reply[0] == 0xff);
    memset(packet, 0, 64);
    assert(!sim_exchange(packet, reply)); // not for us at all
    sim_get(reply, 8);
    assert(reply[0] == 0xff);
}

static void test_sensor(void) {
    uint8_t r[64];
    set_cpi(1200);
    assert(status().cpi == 1200);
    static const uint8_t batch[] = {8, 0x00, 0x01, 0x07, 0x08, 0x09, 0x0a, 0x0c, 0x0b};
    assert(sim_ask(3, batch, sizeof batch, r) && !memcmp(r + 4, batch, sizeof batch));
    assert(r[13] == 0x40 && r[15] == 7);
    assert(SIM_ASK(r, 3, 3, 0x0f, 0x2a, 0x3f) && r[8] == 23 && r[9] == 10);
    assert(!SIM_ASK(r, 3, 2, 0x00, 0x3a)); // 3a resets the sensor: not for reading
    assert(SIM_ASK(r, 5, 0x63, 3) && r[6] == 3);
    assert(SIM_ASK(r, 5, 0x42, 0x80) && r[6] == 0x80);
    assert(SIM_ASK(r, 3, 2, 0x63, 0x42) && r[7] == 3 && r[8] == 0x80);
    assert(!SIM_ASK(r, 5, 0x12, 0x83)); // only the two settings can be written
    assert(SIM_ASK(r, 5, 0x63, 2) && SIM_ASK(r, 5, 0x42, 0));
    static const uint8_t bad[][8] = {{'P', 'C', 'P', 'I', 0xf0}, {'P', 'C', 'P', 'I', 0, 0, 0, 1}, {0}};
    for (unsigned i = 0; i < 3; ++i) {
        sim_feature(bad[i]);
        sim_get(r, 8);
        assert(r[0] == 0xff && status().code == 23);
    }
    set_cpi(800);
}

// Opcode 24: flash, or the 48 option bytes. The fixture's memory tells its own address.
static bool read_memory(uint32_t address, uint8_t length, uint8_t r[64]) {
    assert(SIM_ASK(r, 24, address, address >> 8, address >> 16, address >> 24, length));
    return !r[9];
}

static void test_memory(void) {
    uint8_t r[64];
    static const uint32_t good[][2] = {{0, 48}, {0xffc0, 48}, {0xfff0, 16}, {0x1ff00000, 48}};
    for (unsigned k = 0; k < 4; ++k) {
        assert(read_memory(good[k][0], good[k][1], r));
        for (uint32_t i = 0; i < good[k][1]; ++i) {
            uint32_t a = good[k][0] + i;
            assert(r[16 + i] == (uint8_t)(a ^ a >> 8 ^ a >> 24));
        }
    }
    static const uint32_t bad[][2] = {{0xfff0, 17}, {0x20000000, 4}, {0x1ff00020, 17}, {0x1fefffff, 2}, {0xfffffff0, 32}, {0, 49}};
    for (unsigned k = 0; k < sizeof bad / sizeof *bad; ++k)
        assert(!read_memory(bad[k][0], bad[k][1], r));
}

static void test_identity(void) {
    uint8_t r[64];
    assert(sim_ask(26, NULL, 0, r));
    assert(!strcmp((char *)r + 9, "test") && r[8] == (4 | 16 | 32)); // the tests have every feature
}

static void test_lights(void) {
    uint8_t frame[39], shown[39], layout[39], r[64];
    sim_frame(layout);
    for (unsigned i = 0; i < 12; ++i)
        frame[3 * i] = i * 21, frame[3 * i + 1] = 254 - i, frame[3 * i + 2] = i + 1;
    frame[36] = 1, frame[37] = 2, frame[38] = 3;
    assert(sim_ask(1, frame, sizeof frame, r)); // the PC takes the lights
    sim_frame(shown);
    for (unsigned i = 0; i < 39; ++i)
        assert(shown[i] == (i < 36 ? frame[i] & 0xfc : frame[i])); // six bits per channel on the matrix
    assert(status().rgb == 0x00fe01 && status().indicator == 0x010203);
    assert(sim_ask(2, NULL, 0, r)); // and gives them back
    sim_frame(shown);
    assert(!memcmp(shown, layout, 39));
}

static void test_inputs(void) {
    static const uint8_t mask[] = {1, 2, 4, 16, 8, 0, 0}; // forward is USB button 5
    for (unsigned bit = 0; bit < 7; ++bit) {
        int s[5];
        sim_sample(1 << bit, 0, 0, 0, s);
        assert(!s[4]); // one sample is not a press yet
        sim_sample(1 << bit, 3, -4, -1, s);
        assert(s[0] == 3 && s[1] == -4 && s[2] == -1 && !s[3] && s[4] == mask[bit]);
        sim_sample(1 << bit, 0, 0, 0, s);
        assert(s[4] == mask[bit]);
        sim_sample(0, 0, 0, 0, s), sim_sample(0, 0, 0, 0, s);
        assert(!s[4]);
    }
}

int main(void) {
    sim_start();
    test_status();
    test_packets();
    test_sensor();
    test_memory();
    test_identity();
    test_lights();
    test_inputs();
    puts("Status, requests, sensor registers, memory, lights and buttons passed");
}
