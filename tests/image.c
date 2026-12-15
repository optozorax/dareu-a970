// The two finished images: where they sit in flash, their vectors and the sensor's program.
//   test-image CHECK-BUILD FIRMWARE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { BASE = 0x2a00, LIMIT = 0xea00, VECTORS = 48, ORIGINAL_SETTINGS = 0xb800 }; // firmware/a970.ld
static uint8_t raw[0x10000], program[4096];

static size_t load(const char *path, uint8_t *out, size_t room) {
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t n = fread(out, 1, room, f);
    fclose(f);
    return n;
}

int main(int count, char **names) {
    assert(count == 3 && load("vendor/sensor-program.bin", program, sizeof program) == 4094);
    for (int k = 1; k < 3; ++k) {
        size_t size = load(names[k], raw, sizeof raw), programs = 0;
        uint32_t word[VECTORS];
        assert(size % 4 == 0 && size > sizeof word && BASE + size <= LIMIT);
        assert(BASE + size <= ORIGINAL_SETTINGS); // unpadded, it leaves the original's settings alone
        memcpy(word, raw, sizeof word);
        assert(word[0] == 0x20001ff8); // the stack
        for (unsigned i = 1; i < VECTORS; ++i)
            assert(word[i] & 1 && word[i] >= BASE + sizeof word && word[i] < BASE + size);
        for (size_t at = 0; at + 4094 <= size; ++at)
            programs += !memcmp(raw + at, program, 4094);
        assert(programs == 1);
    }
    puts("Both images: size, stack, vectors and one sensor program passed");
}
