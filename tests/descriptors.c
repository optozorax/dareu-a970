// firmware/descriptors.h, built twice. With ORIGINAL_REPORTS, as the default layout has them, MI_01
// to MI_03 must be byte for byte the reports captured from the original firmware in descriptors/.
// Without, MI_03 must still be, and the rest the same except for the usage page of MI_02 and the
// original's vendor report on MI_01. Every report must parse as HID items, collections closed.
#define LAYOUT_NAME "minimal"
#include "../firmware/descriptors.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static void check(int ok, const char *what) {
    if (!ok) {
        printf("FAILED: %s\n", what);
        ++failures;
    }
}

static size_t captured(const char *name, uint8_t *out, size_t room) {
    char path[64];
    snprintf(path, sizeof path, "descriptors/%s", name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("FAILED: cannot open %s\n", path);
        exit(1);
    }
    size_t n = fread(out, 1, room, f);
    fclose(f);
    return n;
}

// Walks the items of a report descriptor. False if an item runs past the end or a collection
// stays open.
static int parses(const uint8_t *r, size_t size) {
    int depth = 0;
    for (size_t i = 0; i < size;) {
        uint8_t item = r[i];
        size_t data = (size_t[]){0, 1, 2, 4}[item & 3];
        if ((item & 0xfc) == 0xa0)
            ++depth;
        if (item == 0xc0 && --depth < 0)
            return 0;
        i += 1 + data;
        if (i > size)
            return 0;
    }
    return depth == 0;
}

// Finds the field with this usage (page << 16 | usage), input or feature, and the limits in force.
typedef struct {
    int found, logical[2], physical[2], collection;
    unsigned input_bits, feature_bits; // of all fields of the report
} Field;

static Field field(const uint8_t *r, size_t size, uint32_t usage) {
    Field f = {0};
    uint32_t page = 0, first = 0;
    int logical[2] = {0}, physical[2] = {0}, stack[8] = {0}, depth = 0, collections = 0;
    unsigned bits = 0, count = 0;
    for (size_t i = 0; i < size;) {
        unsigned item = r[i], data = (unsigned[]){0, 1, 2, 4}[item & 3];
        uint32_t value = 0;
        for (unsigned k = 0; k < data; ++k)
            value |= (uint32_t)r[i + 1 + k] << 8 * k;
        int number = data == 1 ? (int8_t)value : data == 2 ? (int16_t)value : (int)value;
        i += 1 + data;
        switch (item & 0xfc) {
        case 0x04: page = value; break;
        case 0x08: first = first ? first : page << 16 | value; break;
        case 0x14: logical[0] = number; break;
        case 0x24: logical[1] = number; break;
        case 0x34: physical[0] = number; break;
        case 0x44: physical[1] = number; break;
        case 0x74: bits = value; break;
        case 0x94: count = value; break;
        case 0xa0: stack[++depth] = ++collections, first = 0; break;
        case 0xc0: --depth, first = 0; break;
        case 0x80:
        case 0xb0:
            *((item & 0xfc) == 0x80 ? &f.input_bits : &f.feature_bits) += bits * count;
            if (first == usage) {
                f.found = 1, f.collection = stack[depth];
                memcpy(f.logical, logical, sizeof logical), memcpy(f.physical, physical, sizeof physical);
            }
            first = 0;
        }
    }
    return f;
}

// The mouse's report: the original's seven bytes, and a multiplier in the wheel's own collection,
// which is how Windows knows that it belongs to the wheel and not to the pan.
static void check_fine_wheel(void) {
    Field wheel = field(report0, sizeof report0, 0x10038), pan = field(report0, sizeof report0, 0xc0238);
    Field multiplier = field(report0, sizeof report0, 0x10048);
    check(wheel.found && pan.found && multiplier.found, "wheel, pan and multiplier");
    check(wheel.input_bits == 56 && wheel.feature_bits == 8, "seven bytes of input, one of feature");
    check(multiplier.logical[0] == 0 && multiplier.logical[1] == 1 && multiplier.physical[0] == 1 &&
              multiplier.physical[1] == 120, "1 or 120 steps per notch");
    check(wheel.logical[0] == -127 && wheel.logical[1] == 127 && !wheel.physical[0] && !wheel.physical[1],
          "the wheel's own limits");
    check(multiplier.collection == wheel.collection && pan.collection != wheel.collection, "collections");
}

int main(void) {
    check_fine_wheel();
    uint8_t file[256];
    size_t n;
    check(parses(report0, sizeof report0) && parses(report1, sizeof report1) &&
              parses(report2, sizeof report2) && parses(report3, sizeof report3),
          "every report parses");

    n = captured("report_hidraw3.bin", file, sizeof file);
    check(n == sizeof report3 && !memcmp(file, report3, n), "MI_03 is the original's");

    n = captured("report_hidraw2.bin", file, sizeof file);
#ifdef ORIGINAL_REPORTS
    check(n == sizeof report2 && !memcmp(file, report2, n), "MI_02 is the original's");
#else
    check(n == sizeof report2 && file[0] == 0x06 && report2[1] == 0x4d && report2[2] == 0xff &&
              !memcmp(file + 3, report2 + 3, n - 3),
          "MI_02 is the original's on usage page FF4D");
#endif

    n = captured("report_hidraw1.bin", file, sizeof file);
#ifdef ORIGINAL_REPORTS
    check(n == sizeof report1 && !memcmp(file, report1, n), "MI_01 is the original's");
#else
    // The original ends with its vendor collection, 23 bytes on page FF02.
    check(n == sizeof report1 + 23 && !memcmp(file, report1, sizeof report1) &&
              file[sizeof report1 + 1] == 0x02 && file[sizeof report1 + 2] == 0xff,
          "MI_01 is the original's without its FF02 collection");
    for (size_t i = 0; i + 2 < sizeof report1; ++i)
        check(!(report1[i] == 0x06 && report1[i + 2] == 0xff), "no vendor page on MI_01");
#endif

#ifdef ORIGINAL_REPORTS
    // The original firmware's strings, as V108 holds them.
    static const uint8_t v108_product[] = {0x22, 3, 'U', 0, 'S', 0, 'B', 0, ' ', 0, 'G', 0, 'a', 0,
                                           'm',  0, 'i', 0, 'n', 0, 'g', 0, ' ', 0, 'M', 0, 'o', 0,
                                           'u',  0, 's', 0, 'e', 0};
    static const uint8_t v108_manufacturer[] = {0x0e, 3, 'H', 0, 'O', 0, 'L', 0, 'T', 0, 'E', 0, 'K', 0};
    check(product.length == sizeof v108_product && !memcmp(&product, v108_product, sizeof v108_product),
          "the original's product name");
    check(MANUFACTURER_INDEX == 2 && manufacturer.length == sizeof v108_manufacturer &&
              !memcmp(&manufacturer, v108_manufacturer, sizeof v108_manufacturer),
          "the original's manufacturer");
#else
    check(product.type == 3 && product.length == 2 + 2 * strlen(PRODUCT) && product.units[0] == 'm' &&
              product.units[strlen(PRODUCT) - 1] == 'l',
          "the product name in UTF-16");
    check(MANUFACTURER_INDEX == 0, "no manufacturer unless asked");
#endif

    if (failures)
        return 1;
#ifdef ORIGINAL_REPORTS
    puts("Descriptors with ORIGINAL_REPORTS are the original's bytes");
#else
    puts("Descriptors of our own differ from the original's only where they should");
#endif
    return 0;
}
