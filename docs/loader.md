# A970 programming protocol

This is the sequence used by [a970](../flasher/src/loader.rs) on the **260D:1059** wired A970 with Holtek HT32F52341 and IAP V100. A working application (AP) requests the transition to the in-application programming loader (IAP). [AN0602](https://www.holtek.com/webapi/116745/an0602en.pdf) describes the general Holtek design. The command values, transforms and layout below are specific to the supplied packages and the tested mouse.

For **runtime control of the new firmware** see the [MI_02 status and commands](board.md#status). Runtime configuration and programming use different HID interfaces.

## Transport

| Mode | Windows interface | HID usage page, usage | IN / OUT / feature payload bytes |
| --- | --- | --- | --- |
| Application configuration | 260D:1059 MI_02 | FF01, 1 (the original and `default`) or FF4D, 1 | 64 / 64 / 8 |
| Application loader entry | 260D:1059 MI_03 | FF00, 1 | 64 / 64 / 0 |
| Loader | 04D9:A246 | FF00, 1 | 64 / 64 / 0 |

All packet offsets below exclude the extra zero report ID byte that Windows requires. On Windows, WriteFile sends **65 bytes**. HidD_GetInputReport obtains status via EP0 in a 65-byte buffer. For chip info and version data, open an additional interrupt IN handle before issuing the request, read 65 bytes with ReadFile, then collect the separate EP0 status. Windows feature calls on MI_02 use 9 bytes. Use present-device enumeration, enforce uniqueness and compare the physical USB parent instance suffix across resets.

All multibyte fields are little-endian. CRC means CRC-16/XMODEM, polynomial 0x1021, initial value 0 unless specified, no reflection or final XOR. `crc_hqx()` in [lib.rs](../flasher/src/lib.rs) implements it.

## Frame and mode switch

| Payload offset | Size | Value |
| --- | --- | --- |
| 0 | 1 | Command |
| 1 | 1 | Subcommand |
| 2 | 2 | CRC |
| 4 | 4 | First argument, generally a start address |
| 8 | 4 | Second argument, generally an inclusive end |
| 12 | 52 | Command data, padded with zeroes |

Compute CRC over all 64 plaintext bytes with the CRC field zeroed. In the loader only, continue that CRC through the 64 bytes `00 01 02 … 3f`. Store the result at offset 2 before the session transform.

1. From the running application send 64 bytes of `ff` to MI_03. Read status. Sync accepts `F` or `O` in byte zero.
2. Send `04 01 d7 5a` followed by 60 zero bytes. Wait for 04D9:A246 on the same port. No status read is needed on a reset.
3. In IAP send another plain sync and read status. Send the 64-byte session initializer in the clear. Read status again (`F` or `O`). Start the outgoing stream now.
4. Precede **each command group** with one sync and status read. Sync uses the active stream too. Program and verify groups each contain many packets. Collect a separate status after every packet in each group.
5. To return to the AP, sync and send keyed, stream-encoded `04 00` with zero arguments. Watch for 260D:1059. Subcommand `01` requests IAP again.

## Session initializer and outgoing stream

[handshake() and Stream::encode()](../flasher/src/loader.rs) implement the following algorithm.

- Generate 64 random bytes and view them as 16 little-endian 32-bit words `w`. Set `a = (w[7] >> 19) & 15`, then `b = (w[a] >> 21) & 15`. Regenerate until 7, a and b are distinct. Pick another unused slot c.
- Pick four nonzero random bytes as the initial key K. Place `K XOR 9c 4c ae 00` in slot b and `K XOR 00 00 76 03` in slot c. These constants are in byte order. The seed is the unchanged four bytes in slot a.
- For each outgoing four-byte word after the initializer, XOR it with K. Then replace each half of K independently with the little-endian CRC of the **old two key bytes**, initialized to that half of the seed interpreted as a little-endian u16.
- Carry state across all 16 words and into the next outgoing report, including sync. Incoming reports stay in the clear and do not advance the stream. After losing sync, establish a fresh session.

A test vector with key `01 23 45 67` and seed `89 ab cd ef` transforms the first 12 sync bytes into `fe dc ba 98 ea 19 ea 19 b4 5f fc 96`. A following chip query begins `9d 0d 17 7d 6c 2b 67 ba`. The tests in [loader.rs](../flasher/src/loader.rs) check these frames.

## Identify and bound the write

| Command | Arguments | Response |
| --- | --- | --- |
| `03 00` | 0, 0 | Device info via interrupt IN, status `O` |
| `01 02` | 0x2800, 0x283f | Version record via interrupt IN, status `O` |
| `00 08` | first byte, last byte | Erase covering pages, status `O` |
| `01 01` | first byte, last byte | Program up to 52 data bytes, status `O` |
| `01 00` | first byte, last byte | Verify up to 52 data bytes, status `O` |
| `02 00` | AP base, **byte count** | Status payload starts with raw CRC u16 followed by `O` |
| `04 00` | 0, 0 | Reset to application |

The plaintext info query starts `03 00 6b 8c`. The first 24 response bytes on this unit were

```
00 00 00 11  00 2a 00 02  6a 00 6a 00  00 28 00 00  41 23 05 00  03 00 00 00
```

`a970` checks the full prefix. It means IAP V100, AP base 0x2a00, page size 0x200, two counts of 106 pages, version address 0x2800 and ID 0x52341. The first 64 version bytes start with a u32 length followed by ASCII, e.g. `04 00 00 00 56 31 30 38` for V108.

| Flash addresses, inclusive | Policy |
| --- | --- |
| 0000–27ff | Reserved for loader. Never erase or program. The loader itself ends at 1c27. |
| 2800–29ff | Version page. Commit after successful verify and digest. |
| 2a00–91ff | The original V108 footprint rounded up to a 512-byte boundary. |
| 9200–e9ff | Free for larger programs; ours may use it. V108 keeps its settings at b800–ddff. |
| ea00–f9ff | The layout's eight flash pages, such as the default layout's profiles |
| fa00–fdff | The core's settings. The loader accepts application pages up to fdff. |
| fe00–ffff | Option bytes, also readable at 1ff00000. Never erase or program. |


### What the flash holds

Read by our firmware, which can read all of it, with opcode `0x18`. The loader can only check a CRC. `a970 dump FILE` saves a copy.

| Address | Size | Contents |
| --- | --- | --- |
| `0000`–`1c27` | 7.2 KiB | Holtek's USB loader. Stack `0x20000860`, reset vector `0xb9`. |
| `2800`–`29ff` | 512 B | Version page, such as `V108` or `PlayDev` |
| `2a00`– | | The application. V108 ends below `9200`. |
| `b800`–`ddff` | 9.5 KiB | V108's settings: bindings, lights, profiles, and the text `V108` at `dc00`. Custom firmware may overwrite them. |
| `ea00`–`f9ff` | 4 KiB | The layout's own pages, such as the default layout's profiles |
| `fa00`–`fdff` | 1 KiB | The core's settings, two copies |
| `fe00`–`ffff` | 512 B | Option bytes, also at `1ff00000`. All 48 bytes are `ff` except `fe` at offset 16, the read protection that keeps the loader and debuggers out, and a checksum. Reading past the 48 bytes stops the chip. |

The loader accepts application pages up to `fdff`. It erases only the pages that the new image covers, so whatever lies above an image survives an upgrade.

## Program and verify

1. Validate the linked image, stack, Thumb reset vector, word alignment and length. Read chip info and the existing version. Our linker script ends code before 0xea00, where the layout's flash pages begin.
2. Erase the version page, then pages covering the new image. The ranges passed to erase are `[0x2800, 0x2800 + record_size - 1]` and `[0x2a00, 0x2a00 + image_size - 1]`.
3. XOR application bytes with the repeating 52-byte mask below, starting at image offset zero. Program the result in 52-byte chunks. The final end address covers only the valid bytes. Pad the remainder of the frame with zeroes. Require `4f` followed by zeroes for each write.
4. Repeat with verify, same addresses and transformed bytes.
5. Compute the digest from **raw linked bytes**. Put its little-endian u16 at data offset zero of `02 00`. Require both the raw CRC and success byte. For V108 they are `c5 3b 4f`.
6. Program and verify the version record without the 52-byte image mask. It contains a u32 byte count, ASCII and enough zeroes for word alignment. Command CRC and stream still apply. Reset to the AP.

```text
75 06 47 6a 23 9f df 9d ac 7b 7d 75 d1 36 8c 2f
8c 60 d9 f1 c1 29 b5 4f 8c d9 84 fe 5d 12 e9 da
af a0 ce c8 49 09 d8 c3 79 3e 25 6c 1f 8c 6a 4b
9d 81 85 f1
```

```text
raw_crc = crc_hqx(raw, 0)
digest = crc_hqx(32 zero bytes, raw_crc) ^ 0xa1ab
```

The digest formula is an empirical CRC continuation that matches both supplied packages and passed the loader on custom firmware. The constant captures the fixed contribution of the suffix. No particular secret suffix bytes are assumed.

## Offline updater layout

[dareu.rs](../flasher/src/dareu.rs) verifies the installer's SHA-256, decompresses the necessary prefix of the solid LZMA stream at 0x1ec09 and reverses Inno's call filter; [image.rs](../flasher/src/image.rs) checks the updater's hash and decodes the image.

| File | AP PID | Version | Raw bytes | Digest |
| --- | --- | --- | ---: | --- |
| 3337.exe | 1059 | V108 | 26,276 | d950 |
| 3336.exe | 1041 | V107 | 22,068 | 3cca |

The first 0x56600 bytes are the shared Windows programmer. From that point to EOF minus 0x2a8 is the wrapped, masked image. The last 0x2a8 bytes contain two 16-byte records and a 0x288-byte footer.

- Recover the little-endian four-byte key as `u32(footer + 0x284) XOR 0x48545054`. The u32 at 0x274 should equal the key XOR 0x47597253.
- To unwrap any region, XOR byte i with `key[i % 4] XOR (i & 255)`. Start i at zero separately for the image, each record and the first 0x274 bytes of the footer. Keep the remaining footer bytes verbatim.
- The decoded records are four u32s each, `(0x01000000, 0, 0, 0)` and `(0, image_size, 0, 0)`. XOR the unwrapped image with the repeating 52-byte mask to get the linked application.
- In the decoded footer the AP VID and PID are ASCII at 0 and 8. Loader VID and PID are at 0x14 and 0x1c. UTF-16LE version fields occupy 128 bytes each at 0x28 and 0x1a8. The digest is at 0x228 and the 64-byte command CRC suffix at 0x22a.
