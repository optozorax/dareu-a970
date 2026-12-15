// The core with a plain mouse, offline: the sample loop and its USB reports, the boot protocol,
// the loader reset frame, the wheel decoder and the flash pages.
#include "fixture.h"

static void packet(const uint8_t *expected, unsigned len) {
    assert(COUNT(1) == len);
    for (unsigned i = 0; i < len; i++)
        assert((uint8_t)(SRAM(0x88 + (i & ~3u)) >> (8 * (i % 4))) == expected[i]);
}

// GET_DESCRIPTOR as a PC sends it, asking for up to 255 bytes and taking each part of up to 64
// bytes from EP0's buffer. Request 0x0680 asks the device, 0x0681 an interface.
static unsigned get_descriptor(uint16_t request, uint16_t value, uint16_t index, uint8_t *out) {
    SRAM(0) = request | (uint32_t)value << 16;
    SRAM(4) = index | 255u << 16;
    ISR(0) = SETUP;
    usb_poll();
    for (unsigned total = 0;;) {
        unsigned n = COUNT(0);
        assert(n <= 64 && total + n <= 255);
        for (unsigned i = 0; i < n; ++i)
            out[total + i] = SRAM(8 + (i & ~3u)) >> (8 * (i % 4));
        total += n;
        if (n < 64)
            return total;
        ISR(0) = IN;
        usb_poll();
    }
}

// What the PC reads at enumeration is what descriptors.h holds, with the lengths in the
// configuration matching the reports.
static void test_descriptors(void) {
    uint8_t got[255];
    assert(get_descriptor(0x0680, 0x0100, 0, got) == 18 && got[14] == 2 && got[15] == 1);
    assert(get_descriptor(0x0680, 0x0302, 0, got) == 12 && !memcmp(got, "\x0c\x03M\0a\0k\0e\0r\0", 12));
    unsigned n = get_descriptor(0x0680, 0x0301, 0, got);
    assert(n == 2 + 2 * strlen(LAYOUT_NAME) && got[0] == n && got[1] == 3);
    for (unsigned i = 0; i < strlen(LAYOUT_NAME); ++i)
        assert(got[2 + 2 * i] == LAYOUT_NAME[i] && got[3 + 2 * i] == 0);
    uint8_t configuration[255];
    assert(get_descriptor(0x0680, 0x0200, 0, configuration) == 123);
    const uint8_t *reports_now[] = {report0, report1, report2, report3};
    const unsigned sizes[] = {sizeof report0, sizeof report1, sizeof report2, sizeof report3};
    for (unsigned i = 0; i < 4; ++i) {
        assert(configuration[hid_offset[i] + 7] == sizes[i] && configuration[hid_offset[i] + 8] == 0);
        assert(get_descriptor(0x0681, 0x2100, i, got) == 9 && !memcmp(got, configuration + hid_offset[i], 9));
        assert(get_descriptor(0x0681, 0x2200, i, got) == sizes[i] && !memcmp(got, reports_now[i], sizes[i]));
    }
}

static void tick_once(void) {
    // EP1 is busy on tick 1. Both samples must arrive in the next transfer.
    if (ticks == 1 || ticks == 3)
        assert(COUNT(1) == 0);
    if (ticks == 2)
        packet((uint8_t[]){0, 0x92, 1, 0xd2, 0xfe, 0, 0}, 7);
    if (ticks == 4)
        packet((uint8_t[]){1, 0, 0, 0, 0, 0, 0}, 7);
    if (ticks == 5)
        packet((uint8_t[]){1, 0, 0, 0, 0, 1, 0}, 7);
    if (ticks == 6) {
        packet((uint8_t[]){0, 0, 0, 0, 0, 0, 0}, 7);
        assert(diag.changes == 0x01 && diag.wheel == 1 && diag.bursts == 2);
        assert(diag.x == 402 && diag.y == -302 && diag.samples == 6);
        longjmp(done, 1);
    }
    configured = 1;
    COUNT(1) = 0;
    CSR(1) = ticks ? NAK_TX : 0;
    CSR(2) = NAK_TX; // the keyboard interface takes the release reports that follow a reset
    ++ticks;
    for (unsigned i = 0; i < 25; ++i)
        wheel_irq(); // enough samples for the contact filter
}

static void test_storage(void) {
    uint32_t words[] = {0x12345678, 0xffffffff, 0xaabbccdd};
    assert(!storage_page(PAGES));
    assert(!storage_replace(PAGES, words, 3));
    assert(!storage_replace(0, words, 0));
    assert(!storage_replace(0, NULL, 1));
    assert(!storage_replace(0, words, 129));
    assert(storage_replace(PAGES - 1, words, 3));
    assert(!memcmp(storage_page(PAGES - 1), words, sizeof words));
    assert(storage_page(PAGES - 1)[127] == UINT32_MAX);
    stop_after = 2;
    assert(!storage_replace(PAGES - 1, words, 3));
    assert(storage_page(PAGES - 1)[0] == UINT32_MAX);
    stop_after = -1;

    assert(!layout_page(LAYOUT_PAGES) && !layout_page_write(LAYOUT_PAGES, words, 3));
    assert(layout_page_write(LAYOUT_PAGES - 1, words, 3) && layout_page(LAYOUT_PAGES - 1)[0] == words[0]);
    assert(layout_page(0) == storage_page(0) && storage_page(8) != layout_page(7));
}

int main(void) {
    if (!setjmp(done))
        run();

    // The fixture left the encoder at 11. Each half-cycle gives one step.
    uint32_t t = 1000;
#define STEP(pins) wheel_step(pins, t += 200)
    assert(!STEP(2) && STEP(0) == 1);
    assert(!STEP(1) && STEP(3) == 1);
    assert(!STEP(1) && STEP(0) == -1);
    assert(!STEP(2) && STEP(3) == -1);
    assert(!STEP(1) && !STEP(3));               // back to the same rest state
    assert(!STEP(0) && !STEP(1) && STEP(3) == 1); // both at once after a pause: start over
    assert(!STEP(1) && !STEP(2) && !STEP(0));   // the same between two rest states
    assert(!STEP(1) && STEP(3) == 1);
    assert(wheel_step(0, t + 20) == 1);         // both at once while rolling keeps the direction
    assert(!wheel_step(2, t + 30) && !wheel_step(3, t + 35)); // reversed within 15 ms: noise
    assert(!wheel_step(1, t + 40) && wheel_step(0, t + 45) == -2); // twice: the first was wrong
#undef STEP
    assert(accumulate(32780) == 32767 && accumulate(-32780) == -32767);
    protocol = 0;
    CSR(1) = NAK_TX;
    assert(usb_report(&(Sample){1000, -1000, 9, 0, 31}));
    packet((uint8_t[]){7, 127, 129}, 3);

    // Only accept the loader reset frame with a matching CRC.
    SRAM(0x110) = 0x5ad70104;
    assert(reset_command(0x110));
    SRAM(0x110 + 60) = 1;
    assert(!reset_command(0x110));

    // Exercise the control endpoint setup and data stages.
    USB(8) = 0;
    ISR(1) = ISR(4) = 0;
    SRAM(0) = 0x03000921;
    SRAM(4) = 0x00080002;
    ISR(0) = SETUP;
    usb_poll();
    COUNT(0) = 8u << 16;
    SRAM(72) = 0x49504350; // PCPI
    SRAM(76) = 23;
    ISR(0) = OUT;
    usb_poll();
    assert(cpi == 23);
    SRAM(0) = 0x010001a1;
    SRAM(4) = 0x00400002;
    ISR(0) = SETUP;
    usb_poll();
    assert(COUNT(0) == 64 && SRAM(8) == 0x170a4050 && SRAM(40) == 1);
    test_descriptors();
    test_storage();
    puts("Firmware sample loop, HID packets, status and reset checks passed");
}
