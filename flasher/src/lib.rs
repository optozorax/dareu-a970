//! Install firmware on the wired DAREU A970 (USB 260D:1059) through the Holtek loader that it
//! already has, read its flash while our firmware runs, and put the original firmware back.
//! The `a970` program uses all of it; other programs can too.
//!
//! The loader's protocol is in docs/loader.md. Every step checks what it talks to: the mouse by
//! its IDs and interfaces, the loader by its chip information and by sitting on the same USB port,
//! images by their layout, DAREU's files by their SHA-256.

pub mod dareu;
pub mod flows;
pub mod image;
pub mod loader;
pub mod mouse;
#[cfg(test)]
pub mod sim;
pub mod usb;

use std::fmt;

#[derive(Debug)]
pub enum Error {
    /// A file is not what it should be. Nothing was sent.
    Image(String),
    /// USB access failed or something did not answer.
    Usb(String),
    /// The mouse or the loader answered, but not as expected.
    Device(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        match self {
            Error::Image(why) | Error::Usb(why) | Error::Device(why) => f.write_str(why),
        }
    }
}

impl std::error::Error for Error {}

/// CRC-16/XMODEM, continued from `crc`: polynomial 0x1021, no reflection.
pub fn crc_hqx(data: &[u8], mut crc: u16) -> u16 {
    for &byte in data {
        crc ^= (byte as u16) << 8;
        for _ in 0..8 {
            crc = if crc & 0x8000 != 0 { (crc << 1) ^ 0x1021 } else { crc << 1 };
        }
    }
    crc
}

#[cfg(test)]
mod tests {
    #[test]
    fn crc_of_known_data() {
        assert_eq!(super::crc_hqx(b"123456789", 0), 0x31c3);
        assert_eq!(super::crc_hqx(b"123456789", 0xffff), 0x29b1);
    }
}
