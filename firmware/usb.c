// Polling full-speed device driver for the HT32F52341.
#include "app.h"

#define CSR(n) USB(0x14 + (n) * 20)
#define IER(n) USB(0x18 + (n) * 20)
#define ISR(n) USB(0x1c + (n) * 20)
#define COUNT(n) USB(0x20 + (n) * 20)
#define CFG(n) USB(0x24 + (n) * 20)
#define SRAM(off) REG(0x400aa000u + (off))
enum { SETUP = BIT(9), OUT = BIT(1), IN = BIT(4), NAK_TX = 2, NAK_RX = 16, STALL = 36 };
#include "descriptors.h"
static const uint8_t *const reports[] = {report0, report1, report2, report3};
static const uint8_t device[] = {18,   1,    0x10, 1,    0,    0, 0, 64, 0x0d,
                                 0x26, 0x59, 0x10, 0x10, 0x02, MANUFACTURER_INDEX, 1, 0, 1};
static const uint8_t lang[] = {4, 3, 9, 4};

#define HID(i, endpoints, subclass, protocol, len)                                                 \
    9, 4, i, 0, endpoints, 3, subclass, protocol, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, len, 0
#define EP(addr, max) 7, 5, addr, 3, max, 0, 1
// clang-format off
static const uint8_t config[] = {
    9, 2, 123, 0, 4, 1, 0, 0x80, 250,
    HID(0, 1, 1, 2, sizeof report0), EP(0x81, 8),
    HID(1, 1, 0, 0, sizeof report1), EP(0x82, 64),
    HID(2, 2, 0, 0, sizeof report2), EP(0x85, 64), EP(6, 64),
    HID(3, 2, 0, 0, sizeof report3), EP(0x83, 64), EP(4, 64)
};
// clang-format on
_Static_assert(sizeof config == 123, "configuration length");
static const uint8_t hid_offset[] = {18, 43, 68, 100};
static const uint32_t endpoints[] = {0x80010008, 0x91002088, 0x92010090, 0x930100d0,
                                     0x84010110, 0x95010150, 0x86010190};
static uint8_t configured, protocol, idle[4], feature_out, multiplier;
static uint8_t answer[64], feature[8];
static bool suspended;
static const uint8_t *next;
static unsigned remaining;
static bool zlp;
Diagnostics diag;

static void send(unsigned ep, const uint8_t *p, unsigned len) {
    unsigned base = CFG(ep) & 1023;
    for (unsigned i = 0; i < len; i += 4) {
        uint32_t word = 0;
        for (unsigned j = 0; j < 4 && i + j < len; ++j)
            word |= (uint32_t)p[i + j] << (j * 8);
        SRAM(base + i) = word;
    }
    COUNT(ep) = len;
    // Status and toggle bits are write-one-to-toggle.
    CSR(ep) = CSR(ep) & NAK_TX;
}

static void more(void) {
    unsigned n = remaining > 64 ? 64 : remaining;
    send(0, next, n);
    if (n)
        next += n;
    else
        zlp = false;
    remaining -= n;
}

static void reply(const uint8_t *p, unsigned size, unsigned requested) {
    next = p;
    remaining = size > requested ? requested : size;
    zlp = size < requested && !(size & 63);
    more();
}

static void setup(void) {
    uint32_t first = SRAM(0), second = SRAM(4);
    uint16_t value = first >> 16, index = second, length = second >> 16;
    uint8_t type = value >> 8;
    static uint8_t status[2];
    feature_out = remaining = zlp = 0;
    ISR(0) = 0xfff;
    CSR(0) = CSR(0) & (NAK_RX | STALL);
    switch ((uint16_t)first) { // bRequest : bmRequestType
    case 0x0680:
        if (type == 1)
            return reply(device, sizeof device, length);
        if (type == 2)
            return reply(config, sizeof config, length);
        if (value == 0x300)
            return reply(lang, sizeof lang, length);
        if (value == 0x301)
            return reply((const uint8_t *)&product, product.length, length);
#ifdef MANUFACTURER
        if (value == 0x302)
            return reply((const uint8_t *)&manufacturer, manufacturer.length, length);
#endif
        break;
    case 0x0681:
        if (index >= 4)
            break;
        if (type == 0x21)
            return reply(config + hid_offset[index], 9, length);
        if (type == 0x22)
            return reply(reports[index], config[hid_offset[index] + 7], length);
        break;
    case 0x0500:
        if (value > 127)
            break;
        USB(0) |= BIT(8); // apply address after status IN
        USB(16) = value;
        return send(0, 0, 0);
    case 0x0900:
        if (value > 1)
            break;
        configured = value;
        return send(0, 0, 0);
    case 0x0880:
        return reply(&configured, 1, length);
    case 0x0080:
    case 0x0081:
    case 0x0082:
        return reply(status, 2, length);
    case 0x0a81:
        return reply(status, 1, length);
    case 0x0b01:
        return send(0, 0, 0);
    case 0x0a21:
        if (index >= 4)
            break;
        idle[index] = value >> 8;
        return send(0, 0, 0);
    case 0x02a1:
        if (index < 4)
            return reply(&idle[index], 1, length);
        break;
    case 0x0b21:
        if (index || value > 1)
            break;
        protocol = value;
        return send(0, 0, 0);
    case 0x03a1:
        return reply(&protocol, 1, length);
    case 0x01a1:
        if (index == 0 && value == 0x300)
            return reply(&multiplier, 1, length);
        if (index == 2 && value == 0x300)
            return reply(feature[0] ? feature : (const uint8_t *)&diag, 8, length);
        if (index == 2 && value == 0x100)
            return reply((const uint8_t *)&diag, 64, length);
        if (index == 3 && value == 0x100)
            return reply(answer, 64, length);
        break;
    case 0x0921: // SET_REPORT on MI_02
        if (index == 0 && value == 0x300 && length == 1) {
            feature_out = 2;
            return;
        }
        if (index == 2 && value == 0x300 && length == 8) {
            feature_out = 1;
            return;
        }
        break;
    }
    CSR(0) = (~CSR(0)) & STALL;
}

static void bus_reset(void) {
    multiplier = configured = feature_out = remaining = zlp = 0;
    feature[0] = 0;
    packet_reset();
    suspended = false;
    protocol = 1;
    USB(0) = BIT(10);
    USB(16) = 0;
    for (unsigned i = 0; i < 7; ++i) {
        CFG(i) = endpoints[i];
        IER(i) = i == 0 ? SETUP | OUT | IN : i == 4 || i == 6 ? OUT : IN;
        ISR(i) = 0xfff;
        CSR(i) = CSR(i) & (NAK_RX | 9 | STALL);
    }
    USB(4) = 0x7f1d;
}

void usb_start(void) {
    USB(0) = 2;
    delay_us(20);
    USB(0) = 0;
    delay_us(2000);
    USB(8) = 0xffffffff;
    bus_reset();
}

static bool reset_command(unsigned addr) {
    uint32_t first = SRAM(addr);
    if ((first & 0xffff) != 0x0104)
        return false;
    uint16_t crc = 0;
    for (unsigned i = 0; i < 64; ++i) {
        uint32_t byte = SRAM(addr + (i & ~3u)) >> (8 * (i & 3));
        if (i != 2 && i != 3)
            crc ^= byte << 8;
        for (unsigned j = 0; j < 8; ++j)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    return crc == (first >> 16);
}

void usb_poll(void) {
    uint32_t bus = USB(8);
    if (bus & (BIT(3) | BIT(4))) {
        suspended = !(bus & BIT(3));
        USB(8) = bus & (BIT(3) | BIT(4));
    }
    if (bus & BIT(2)) {
        USB(8) = BIT(2);
        bus_reset();
    }
    uint32_t flags = ISR(0);
    if (flags & SETUP)
        setup();
    else {
        if (flags & IN) {
            ISR(0) = IN;
            if (remaining || zlp)
                more();
        }
        if (flags & OUT) {
            ISR(0) = OUT;
            if (feature_out == 2) {
                multiplier = SRAM(72) & 1;
                feature_out = 0;
                send(0, 0, 0);
            } else if (feature_out) {
                feature_out = 0;
                if ((COUNT(0) >> 16) == 8) {
                    const uint32_t words[] = {SRAM(72), SRAM(76)};
                    control_packet((const uint8_t *)words, feature);
                }
                send(0, 0, 0);
            }
            CSR(0) = CSR(0) & NAK_RX;
        }
    }
    if (ISR(1) & IN) {
        ISR(1) = IN;
        ++diag.tx_done;
    }
    if (ISR(6) & OUT) {
        ISR(6) = OUT;
        if (COUNT(6) == 64) {
            uint32_t words[16];
            for (unsigned i = 0; i < 16; i++)
                words[i] = SRAM(0x190 + i * 4);
            if (!packet_out((uint8_t *)words))
                feature[0] = 0xff;
        }
        CSR(6) = CSR(6) & NAK_RX;
    }
    if (configured && (CSR(5) & NAK_TX)) {
        uint8_t data[64];
        if (packet_in(data)) {
            ISR(5) = IN;
            send(5, data, 64);
        }
    }
    if (ISR(4) & OUT) {
        ISR(4) = OUT;
        if (COUNT(4) == 64 && reset_command(0x110))
            return_to_loader();
        answer[0] = 'F'; // synchronization report
        CSR(4) = CSR(4) & NAK_RX;
    }
}

static int8_t boot_delta(int value) {
    return value < -127 ? -127 : value > 127 ? 127 : value;
}

bool usb_report(const Sample *s) {
    if (!configured || !(CSR(1) & NAK_TX))
        return false;
    uint8_t packet[7] = {s->buttons & 31, s->x,  (uint16_t)s->x >> 8, s->y, (uint16_t)s->y >> 8,
                         s->wheel,        s->pan};
    if (!protocol) {
        packet[0] &= 7;
        packet[1] = boot_delta(s->x);
        packet[2] = boot_delta(s->y);
    }
    ISR(1) = IN;
    send(1, packet, protocol ? 7 : 3);
    return true;
}

bool usb_awake(void) {
    return configured && !suspended;
}

bool usb_aux(const uint8_t *report, unsigned count) {
    if (!usb_awake() || !(CSR(2) & NAK_TX) || count > 16)
        return false;
    ISR(2) = IN;
    send(2, report, count);
    ++diag.aux;
    return true;
}
bool usb_suspended(void) {
    return suspended;
}

bool usb_fine_wheel(void) {
    return multiplier && protocol;
}
