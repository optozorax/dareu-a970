//! Firmware images, and DAREU's updater: what the loader accepts and how the original packs V108.

use crate::{crc_hqx, Error};
use sha2::{Digest, Sha256};

/// Where an application starts in flash.
pub const BASE: u32 = 0x2a00;
/// Where the layout's flash pages begin; programs end before.
pub const LIMIT: u32 = 0xea00; // the layout's pages start here, see firmware/storage.h
/// The loader's version page.
pub const VERSION_PAGE: u32 = 0x2800;
/// Bytes of data in one loader frame.
pub const BLOCK: usize = 52;
/// Every application byte goes to the loader XORed with this, in 52-byte frames.
pub const MASK: [u8; BLOCK] = [
    0x75, 0x06, 0x47, 0x6a, 0x23, 0x9f, 0xdf, 0x9d, 0xac, 0x7b, 0x7d, 0x75, 0xd1, 0x36, 0x8c, 0x2f, 0x8c, 0x60,
    0xd9, 0xf1, 0xc1, 0x29, 0xb5, 0x4f, 0x8c, 0xd9, 0x84, 0xfe, 0x5d, 0x12, 0xe9, 0xda, 0xaf, 0xa0, 0xce, 0xc8,
    0x49, 0x09, 0xd8, 0xc3, 0x79, 0x3e, 0x25, 0x6c, 0x1f, 0x8c, 0x6a, 0x4b, 0x9d, 0x81, 0x85, 0xf1,
];

pub fn sha256(data: &[u8]) -> [u8; 32] {
    Sha256::digest(data).into()
}

pub fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

pub fn image_xor(data: &[u8]) -> Vec<u8> {
    data.iter().enumerate().map(|(i, x)| x ^ MASK[i % BLOCK]).collect()
}

/// The image CRC continued through 32 zero bytes, as both loaders expect.
pub fn digest(raw: &[u8]) -> u16 {
    crc_hqx(&[0; 32], crc_hqx(raw, 0)) ^ 0xa1ab
}

/// The POSIX `cksum` of the data: CRC-32 over the data and then its length. The Makefile records
/// it in each check build for the firmware built with it.
pub fn cksum(data: &[u8]) -> u32 {
    let mut crc = 0u32;
    let mut feed = |byte: u8| {
        crc ^= (byte as u32) << 24;
        for _ in 0..8 {
            crc = if crc & 0x8000_0000 != 0 { crc << 1 ^ 0x04c1_1db7 } else { crc << 1 };
        }
    };
    data.iter().for_each(|&byte| feed(byte));
    let mut length = data.len();
    while length > 0 {
        feed(length as u8);
        length >>= 8;
    }
    !crc
}

/// In a check build: this tag, then the cksum and length of its firmware (u32 LE each), see
/// check_pair in firmware/core.c.
pub const PAIR_TAG: &[u8; 12] = b"A970 PAIR 1\0";

/// The firmware a check build was made with, as its cksum and length, if it names one.
pub fn paired_with(check: &[u8]) -> Option<(u32, u32)> {
    let at = check.windows(PAIR_TAG.len()).position(|w| w == PAIR_TAG)? + PAIR_TAG.len();
    let word = |i: usize| Some(u32::from_le_bytes(check.get(at + i..at + i + 4)?.try_into().ok()?));
    Some((word(0)?, word(4)?))
}

/// The Makefile ends each check build with the cksum of everything before it (u32 LE), so that a
/// file that was cut off or damaged never starts.
fn whole(check: &[u8]) -> bool {
    check.split_last_chunk::<4>().is_some_and(|(body, sum)| cksum(body) == u32::from_le_bytes(*sum))
}

/// A check build must be whole, and vouches only for the firmware it was built with.
pub fn check_pair(check: &[u8], firmware: &[u8]) -> Result<(), Error> {
    if !whole(check) {
        return Err(Error::Image(
            "the check build is damaged or cut off, or no check build: its checksum does not match. Build it with make, or copy it again".into(),
        ));
    }
    match paired_with(check) {
        Some(pair) if pair == (cksum(firmware), firmware.len() as u32) => Ok(()),
        Some(_) => Err(Error::Image(
            "the check build was made with another firmware: build both together with make, or give the right one with --check".into(),
        )),
        None => Err(Error::Image("the check build names no firmware: build it together with its firmware with make".into())),
    }
}

/// A linked application: word aligned, a stack in RAM, a Thumb reset vector inside it.
pub fn validate(raw: &[u8]) -> Result<(), Error> {
    if raw.len() < 0xb8 || raw.len() > (LIMIT - BASE) as usize || !raw.len().is_multiple_of(4) {
        return Err(Error::Image(format!("{} bytes: must be word aligned and fit in 0x2a00..{:#x}", raw.len(), LIMIT - 1)));
    }
    let word = |at: usize| u32::from_le_bytes(raw[at..at + 4].try_into().unwrap());
    let (sp, pc) = (word(0), word(4));
    if sp & 7 != 0 || !(0x2000_0100..=0x2000_2000).contains(&sp) {
        return Err(Error::Image(format!("invalid initial stack {sp:#x}")));
    }
    if pc & 1 == 0 || pc < BASE + 0xb8 || pc >= BASE + raw.len() as u32 {
        return Err(Error::Image(format!("invalid reset vector {pc:#x}")));
    }
    Ok(())
}

/// The version page: a length, then up to 32 plain characters.
pub fn version_record(version: &str) -> Result<Vec<u8>, Error> {
    let fine = |c: char| c.is_ascii_alphanumeric() || "_.-".contains(c);
    if version.is_empty() || version.len() > 32 || !version.chars().all(fine) {
        return Err(Error::Image(format!("version {version:?}: 1 to 32 of A-Z a-z 0-9 _ . -")));
    }
    let mut record = (version.len() as u32).to_le_bytes().to_vec();
    record.extend_from_slice(version.as_bytes());
    record.resize((record.len() + 3) & !3, 0);
    Ok(record)
}

fn wrap(data: &[u8], key: [u8; 4]) -> Vec<u8> {
    data.iter().enumerate().map(|(i, x)| x ^ key[i % 4] ^ (i as u8)).collect()
}

/// DAREU's A970 updater, 3337.exe, which carries V108.
pub const UPDATER_SHA: &str = "2cb187c0aed852615c4fa4bce091a3a1098d110357f1548f8a3aec4cf8fac645";
const STUB_SIZE: usize = 0x56600;
const STUB_SHA: &str = "6723cb8c62f00a94b58b9445b9ca49dc48ac8195441121ee4f3e97d9c33d9ed6";

/// The firmware inside DAREU's updater.
pub struct Original {
    pub raw: Vec<u8>,
    pub version: String,
}

/// Takes the firmware out of DAREU's updater, checking every part of its format.
pub fn original(updater: &[u8]) -> Result<Original, Error> {
    let bad = |why: &str| Error::Image(format!("not DAREU's A970 updater: {why}"));
    if hex(&sha256(updater)) != UPDATER_SHA {
        return Err(bad("unknown file"));
    }
    if updater.len() < STUB_SIZE + 0x2a8 || hex(&sha256(&updater[..STUB_SIZE])) != STUB_SHA {
        return Err(bad("unknown programmer"));
    }
    let footer = &updater[updater.len() - 0x288..];
    let word = |data: &[u8], at: usize| u32::from_le_bytes(data[at..at + 4].try_into().unwrap());
    let key = (word(footer, 0x284) ^ 0x4854_5054).to_le_bytes();
    if (u32::from_le_bytes(key) ^ 0x4759_7253).to_le_bytes() != footer[footer.len() - 20..footer.len() - 16] {
        return Err(bad("footer check"));
    }
    let mut meta = wrap(&footer[..0x274], key);
    meta.extend_from_slice(&footer[0x274..]);
    let end = updater.len();
    let body = &updater[STUB_SIZE..end - 0x2a8];
    let mut head = Vec::new();
    for value in [0, body.len() as u32, 0, 0] {
        head.extend_from_slice(&value.to_le_bytes());
    }
    let mut first = Vec::new();
    for value in [0x100_0000u32, 0, 0, 0] {
        first.extend_from_slice(&value.to_le_bytes());
    }
    if wrap(&updater[end - 0x298..end - 0x288], key) != head || wrap(&updater[end - 0x2a8..end - 0x298], key) != first {
        return Err(bad("image layout"));
    }
    if &meta[..8] != b"260D\0\0\0\0" || &meta[0x14..0x18] != b"04D9" || &meta[0x1c..0x20] != b"A246" {
        return Err(bad("device"));
    }
    let units: Vec<u16> = meta[0x28..0xa8].chunks(2).map(|c| u16::from_le_bytes([c[0], c[1]])).collect();
    let version = String::from_utf16_lossy(&units).trim_end_matches('\0').to_owned();
    let raw = image_xor(&wrap(body, key));
    validate(&raw)?;
    if digest(&raw) != u16::from_le_bytes([meta[0x228], meta[0x229]]) {
        return Err(bad("digest"));
    }
    Ok(Original { raw, version })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn unhex(text: &str) -> Vec<u8> {
        (0..text.len()).step_by(2).map(|i| u8::from_str_radix(&text[i..i + 2], 16).unwrap()).collect()
    }

    #[test]
    fn known_values() {
        let raw: Vec<u8> = (0..200u32).map(|i| (i * 13 + 1) as u8).collect();
        assert_eq!(digest(&raw), 0xa5d3);
        assert_eq!(hex(&image_xor(&raw[..60])), "74085c4216dd90c1c50dfee54c9c3beb5dbe3209c43baa63b59fd79e30686e4e0e0e75009ceb373f7028065c22c63d2fecff0e69d0b4f8a6fa792c9d");
        assert_eq!(version_record("PlayDev").unwrap(), unhex("07000000506c617944657600"));
        assert_eq!(version_record("V108").unwrap(), unhex("0400000056313038"));
        assert_eq!(wrap(&(0..10).collect::<Vec<u8>>(), [0xaa, 0xbb, 0xcc, 0xdd]), unhex("aabbccddaabbccddaabb"));
        assert!(version_record("").is_err() && version_record("a b").is_err());
    }

    #[test]
    fn images_must_look_like_ours() {
        let mut raw = vec![0u8; 0x200];
        raw[..4].copy_from_slice(&0x2000_1ff8u32.to_le_bytes());
        raw[4..8].copy_from_slice(&(BASE + 0xc1).to_le_bytes());
        assert!(validate(&raw).is_ok());
        raw[4] &= !1;
        assert!(validate(&raw).is_err());
        assert!(validate(&raw[..0x1fe]).is_err());
        assert!(validate(&vec![0u8; (LIMIT - BASE) as usize + 4]).is_err());
    }

    #[test]
    fn cksum_as_the_posix_tool_computes_it() {
        assert_eq!(cksum(b"123456789"), 930766865);
        assert_eq!(cksum(b""), 4294967295);
        assert_eq!(cksum(&[0xff; 300]), 1718880618);
    }

    #[test]
    fn a_check_build_vouches_only_for_its_own_firmware() {
        let seal = |mut body: Vec<u8>| {
            body.extend(cksum(&body).to_le_bytes());
            body
        };
        let firmware = vec![7u8; 1000];
        let mut check = vec![0u8; 2000];
        let mut record = PAIR_TAG.to_vec();
        record.extend(cksum(&firmware).to_le_bytes());
        record.extend((firmware.len() as u32).to_le_bytes());
        check[600..600 + record.len()].copy_from_slice(&record);
        let check = seal(check);
        assert!(check_pair(&check, &firmware).is_ok());
        for damaged in [&check[..1900], &check[..check.len() - 4], &[&check[..], &[0; 4]].concat()] {
            assert!(check_pair(damaged, &firmware).unwrap_err().to_string().contains("damaged or cut off"));
        }
        let mut flipped = check.clone();
        flipped[1500] ^= 1;
        assert!(check_pair(&flipped, &firmware).unwrap_err().to_string().contains("damaged or cut off"));
        assert!(check_pair(&check, &firmware[4..]).unwrap_err().to_string().contains("another firmware"));
        let mut other = firmware.clone();
        other[500] ^= 1;
        assert!(check_pair(&check, &other).is_err());
        assert!(check_pair(&seal(vec![0u8; 2000]), &firmware).unwrap_err().to_string().contains("names no firmware"));
    }

    /// With DAREU's updater, when A970_DAREU names a folder that has it in extracted/files/update/.
    #[test]
    fn the_original_from_the_local_updater() {
        let Some(folder) = std::env::var_os("A970_DAREU") else { return };
        let path = std::path::Path::new(&folder).join("extracted/files/update/3337.exe");
        let Ok(updater) = std::fs::read(path) else { return };
        let v108 = original(&updater).unwrap();
        assert_eq!((v108.raw.len(), v108.version.as_str(), digest(&v108.raw)), (26276, "V108", 0xd950));
        assert_eq!(hex(&sha256(&v108.raw)), "baa36177690ac4ac6b7dcbc0b5f9e4a303ce8b8439a0c238809c066c2ee876c4");
        assert!(original(&updater[1..]).is_err());
        let sensor_program = include_bytes!("../../vendor/sensor-program.bin");
        assert_eq!(&v108.raw[0x7d44 - BASE as usize..][..sensor_program.len()], sensor_program);
    }
}
