// What the mouse tells the PC about itself: the product name and the reports of its four
// interfaces. Included by usb.c, and by tests/descriptors.c, which checks the bytes.
//
// MI_02 carries the requests of this firmware on a usage page of its own, so programs made for the
// original firmware find nothing to talk to. With ORIGINAL_REPORTS, which the default layout sets,
// MI_01 and MI_02 are byte for byte the original's: DAREU's program looks for its pages FF01 and
// FF02, finds them and sends its settings. MI_03 is the original's in every build: DAREU's updater
// and a970 restart the mouse in its loader through it.
#include <stdint.h>

// HID report items, after the USB "Device Class Definition for HID 1.11", 6.2.2.
#define USAGE_PAGE(page) 0x05, (page)
#define VENDOR_PAGE(page) 0x06, (page) & 0xff, (page) >> 8
#define USAGE(usage) 0x09, (usage)
#define USAGE_MINIMUM(usage) 0x19, (usage)
#define USAGE_MAXIMUM(usage) 0x29, (usage)
#define USAGE_MAXIMUM16(usage) 0x2a, (usage) & 0xff, (usage) >> 8
#define LOGICAL_MINIMUM(value) 0x15, (value)
#define LOGICAL_MAXIMUM(value) 0x25, (value)
#define LOGICAL_MAXIMUM16(value) 0x26, (value) & 0xff, (value) >> 8
#define REPORT_SIZE(bits) 0x75, (bits)
#define REPORT_COUNT(count) 0x95, (count)
#define REPORT_ID(id) 0x85, (id)
#define INPUT(flags) 0x81, (flags)
#define OUTPUT(flags) 0x91, (flags)
#define FEATURE(flags) 0xb1, (flags)
#define APPLICATION 0xa1, 0x01
#define END_COLLECTION 0xc0
#define ARRAY 0x00    // each field holds a usage number, such as a key code
#define VARIABLE 0x02 // each field is a value of its own usage
#define CONSTANT 0x01 // padding

#ifdef ORIGINAL_REPORTS
#define REQUESTS_PAGE 0xff01
#else
#define REQUESTS_PAGE 0xff4d
#endif

// clang-format off
// MI_00. The original's mouse report with one addition: the wheel sits in its own collection with a
// Resolution Multiplier, after Microsoft's "Enhanced Wheel Support in Windows". A PC that knows it
// writes 1 to the feature report, and the same wheel byte then counts 1/120 of a detent.
static const uint8_t report0[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00, // mouse, pointer
    0x05, 0x09, 0x15, 0x00, 0x25, 0x01, 0x19, 0x01, 0x29, 0x05, // five buttons
    0x75, 0x01, 0x95, 0x05, 0x81, 0x02, 0x95, 0x03, 0x81, 0x01, // and padding
    0x05, 0x01, 0x16, 0x01, 0x80, 0x26, 0xff, 0x7f, 0x09, 0x30, // X, Y, 16 bits
    0x09, 0x31, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06,
    0xa1, 0x02,                                     // logical collection for the wheel
    0x09, 0x48, 0x15, 0x00, 0x25, 0x01,             //   resolution multiplier, 0 or 1
    0x35, 0x01, 0x45, 120, 0x75, 0x02, 0x95, 0x01,  //   standing for 1 and 120
    0xb1, 0x02, 0x35, 0x00, 0x45, 0x00,
    0x75, 0x06, 0xb1, 0x03,                         //   padding
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x81, 0x06, // wheel
    0xc0,
    0x05, 0x0c, 0x0a, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06, // pan, one unit per step
    0xc0, 0xc0};

// MI_01: keys, sent by send_keyboard() and the core's shortcuts.
static const uint8_t report1[] = {
    USAGE_PAGE(0x01), USAGE(0x06), APPLICATION, REPORT_ID(1),     // keyboard
        USAGE_PAGE(0x07), USAGE_MINIMUM(0xe0), USAGE_MAXIMUM(0xe7), // eight modifiers
        LOGICAL_MINIMUM(0), LOGICAL_MAXIMUM(1), REPORT_SIZE(1), REPORT_COUNT(8), INPUT(VARIABLE),
        USAGE_MINIMUM(0), USAGE_MAXIMUM16(0xff),                     // fourteen keys
        LOGICAL_MINIMUM(0), LOGICAL_MAXIMUM16(0xff), REPORT_SIZE(8), REPORT_COUNT(14), INPUT(ARRAY),
    END_COLLECTION,
    USAGE_PAGE(0x01), USAGE(0x80), APPLICATION, REPORT_ID(2),     // system: power, sleep, wake
        USAGE_MINIMUM(0x81), USAGE_MAXIMUM(0x83),
        LOGICAL_MINIMUM(0), LOGICAL_MAXIMUM(1), REPORT_SIZE(1), REPORT_COUNT(3), INPUT(VARIABLE),
        REPORT_COUNT(5), INPUT(CONSTANT),
    END_COLLECTION,
    USAGE_PAGE(0x0c), USAGE(0x01), APPLICATION, REPORT_ID(3),     // consumer: one 16-bit usage
        USAGE_MINIMUM(0), USAGE_MAXIMUM16(0x2ff),
        LOGICAL_MINIMUM(0), LOGICAL_MAXIMUM16(0x2ff), REPORT_SIZE(16), REPORT_COUNT(1), INPUT(ARRAY),
    END_COLLECTION,
#ifdef ORIGINAL_REPORTS
    VENDOR_PAGE(0xff02), USAGE(0x01), APPLICATION, REPORT_ID(4),  // the original's; never sent
        LOGICAL_MINIMUM(0), LOGICAL_MAXIMUM16(0xff), USAGE(0x2f),
        REPORT_SIZE(8), REPORT_COUNT(3), INPUT(ARRAY),
    END_COLLECTION,
#endif
};

// MI_02: the core's and the layout's requests, see docs/board.md.
static const uint8_t report2[] = {
    VENDOR_PAGE(REQUESTS_PAGE), USAGE(0x01), APPLICATION,
        LOGICAL_MINIMUM(0), LOGICAL_MAXIMUM16(0xff), REPORT_SIZE(8), REPORT_COUNT(64),
        USAGE(0x20), INPUT(VARIABLE),                  // 64 bytes to the PC
        USAGE(0x21), OUTPUT(VARIABLE),                 // 64 bytes from it
        USAGE(0x22), REPORT_COUNT(8), FEATURE(VARIABLE), // and an 8-byte feature report
    END_COLLECTION};

// MI_03: the request to restart in the loader, see docs/loader.md.
static const uint8_t report3[] = {
    VENDOR_PAGE(0xff00), USAGE(0x01), APPLICATION,
        USAGE(0x02), LOGICAL_MINIMUM(0), LOGICAL_MAXIMUM16(0xff), REPORT_SIZE(8), REPORT_COUNT(64),
        INPUT(VARIABLE),
        USAGE(0x03), LOGICAL_MINIMUM(0), LOGICAL_MAXIMUM16(0xff), REPORT_SIZE(8), REPORT_COUNT(64),
        OUTPUT(VARIABLE),
    END_COLLECTION};
// clang-format on

// A string descriptor from a string literal: UTF-16, with room for the zero at the end, which is
// not sent.
#define STRING_DESCRIPTOR(name, text)                                                              \
    _Static_assert(sizeof text <= 32, "a short name");                                             \
    static const struct {                                                                          \
        uint8_t length, type;                                                                      \
        uint16_t units[sizeof text];                                                               \
    } name = {2 + 2 * (sizeof text - 1), 3, u"" text}

// The product name, PRODUCT in the layout's rules.mk, or else the layout's name; string 1.
#ifndef PRODUCT
#define PRODUCT LAYOUT_NAME
#endif
STRING_DESCRIPTOR(product, PRODUCT);

// The manufacturer, MANUFACTURER in the layout's rules.mk; string 2. Without it the mouse names none.
#ifdef MANUFACTURER
#define MANUFACTURER_INDEX 2
STRING_DESCRIPTOR(manufacturer, MANUFACTURER);
#else
#define MANUFACTURER_INDEX 0
#endif
