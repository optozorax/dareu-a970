//! The Holtek loader's protocol, as DAREU's updater speaks it. docs/loader.md describes it.

use crate::image::{digest, image_xor, validate, version_record, BASE, BLOCK, VERSION_PAGE};
use crate::usb::Device;
use crate::{crc_hqx, Error};
use std::time::{Duration, Instant};

const COMMAND_KEY: [u8; 64] = {
    let mut key = [0u8; 64];
    let mut i = 0;
    while i < 64 {
        key[i] = i as u8;
        i += 1;
    }
    key
};

/// What this mouse's loader reports about its chip: HT32F52341, application at 0x2a00, 512-byte
/// pages, 106 of them for the application, version at 0x2800.
const CHIP_INFO: [u8; 24] = [
    0x00, 0x00, 0x00, 0x11, 0x00, 0x2a, 0x00, 0x02, 0x6a, 0x00, 0x6a, 0x00, 0x00, 0x28, 0x00, 0x00, 0x41, 0x23,
    0x05, 0x00, 0x03, 0x00, 0x00, 0x00,
];

/// One command: opcode, sub-command, CRC, start, end and up to 52 bytes of data.
pub fn frame(cmd: u8, sub: u8, start: u32, end: u32, data: &[u8], keyed: bool) -> [u8; 64] {
    assert!(data.len() <= BLOCK, "oversized loader data");
    let mut msg = [0u8; 64];
    msg[0] = cmd;
    msg[1] = sub;
    msg[4..8].copy_from_slice(&start.to_le_bytes());
    msg[8..12].copy_from_slice(&end.to_le_bytes());
    msg[12..12 + data.len()].copy_from_slice(data);
    let mut crc = crc_hqx(&msg, 0);
    if keyed {
        crc = crc_hqx(&COMMAND_KEY, crc);
    }
    msg[2..4].copy_from_slice(&crc.to_le_bytes());
    msg
}

/// The session's rolling key. It advances with every outgoing word, synchronization reports
/// included.
pub struct Stream {
    key: [u8; 4],
    seeds: [u16; 2],
}

impl Stream {
    pub fn new(key: [u8; 4], seeds: [u8; 4]) -> Self {
        Stream { key, seeds: [u16::from_le_bytes([seeds[0], seeds[1]]), u16::from_le_bytes([seeds[2], seeds[3]])] }
    }

    pub fn encode(&mut self, msg: &[u8; 64]) -> [u8; 64] {
        let mut out = [0u8; 64];
        for i in (0..64).step_by(4) {
            for j in 0..4 {
                out[i + j] = msg[i + j] ^ self.key[j];
            }
            let low = crc_hqx(&self.key[..2], self.seeds[0]).to_le_bytes();
            let high = crc_hqx(&self.key[2..], self.seeds[1]).to_le_bytes();
            self.key = [low[0], low[1], high[0], high[1]];
        }
        out
    }
}

fn random(buf: &mut [u8]) -> Result<(), Error> {
    getrandom::getrandom(buf).map_err(|e| Error::Usb(format!("no random numbers: {e}")))
}

/// The opening report. Word 7 selects the seed word, which selects the nonce's slot.
fn handshake() -> Result<([u8; 64], Stream), Error> {
    let mut buf = [0u8; 64];
    let word = |buf: &[u8; 64], i: usize| u32::from_le_bytes(buf[4 * i..4 * i + 4].try_into().unwrap());
    let (a, b) = loop {
        random(&mut buf)?;
        let a = (word(&buf, 7) >> 19 & 15) as usize;
        let b = (word(&buf, a) >> 21 & 15) as usize;
        if a != 7 && b != 7 && b != a {
            break (a, b);
        }
    };
    let seed: [u8; 4] = buf[4 * a..4 * a + 4].try_into().unwrap();
    let mut pick = [0u8; 1];
    let others: Vec<usize> = (0..16).filter(|&x| x != 7 && x != a && x != b).collect();
    random(&mut pick)?;
    let other = others[pick[0] as usize % others.len()];
    let mut nonce = [0u8; 4];
    loop {
        random(&mut nonce)?;
        if nonce.iter().all(|&x| x != 0) {
            break;
        }
    }
    for (slot, mask) in [(b, [0x9c, 0x4c, 0xae, 0x00]), (other, [0x00, 0x00, 0x76, 0x03])] {
        for j in 0..4 {
            buf[4 * slot + j] = nonce[j] ^ mask[j];
        }
    }
    Ok((buf, Stream::new(nonce, seed)))
}

pub struct Session<'a> {
    hid: &'a dyn Device,
    stream: Option<Stream>,
}

impl<'a> Session<'a> {
    pub fn new(hid: &'a dyn Device) -> Self {
        Session { hid, stream: None }
    }

    fn encode(&mut self, msg: &[u8; 64]) -> [u8; 64] {
        match &mut self.stream {
            Some(stream) => stream.encode(msg),
            None => *msg,
        }
    }

    fn send(&mut self, msg: &[u8; 64]) -> Result<(), Error> {
        let data = self.encode(msg);
        self.hid.send(&data)
    }

    /// The loader's status: 'O' done, 'F' ready. It may refuse to answer while it works.
    fn status(&self, timeout: Duration) -> Result<[u8; 64], Error> {
        let end = Instant::now() + timeout;
        loop {
            match self.hid.input_report() {
                Ok(report) => return Ok(report),
                Err(e) if Instant::now() >= end => return Err(e),
                Err(_) => std::thread::sleep(Duration::from_millis(2)),
            }
        }
    }

    fn sync(&mut self) -> Result<(), Error> {
        self.send(&[0xff; 64])?;
        let reply = self.status(Duration::from_millis(1500))?;
        if reply[0] != b'F' && reply[0] != b'O' {
            return Err(Error::Device(format!("unexpected sync status {:02x}", reply[0])));
        }
        Ok(())
    }

    pub fn connect(&mut self) -> Result<(), Error> {
        self.sync()?;
        let (msg, stream) = handshake()?;
        self.hid.send(&msg)?;
        let reply = self.status(Duration::from_millis(1500))?;
        if reply[0] != b'F' && reply[0] != b'O' {
            return Err(Error::Device(format!("unexpected session status {:02x}", reply[0])));
        }
        self.stream = Some(stream);
        Ok(())
    }

    fn query(&mut self, msg: &[u8; 64]) -> Result<[u8; 64], Error> {
        self.sync()?;
        self.hid.drain()?;
        self.send(msg)?;
        let data = self.hid.read(Duration::from_secs(1))?.ok_or_else(|| Error::Usb("the loader did not answer".into()))?;
        let reply = self.status(Duration::from_millis(1500))?;
        if reply[0] != b'O' {
            return Err(Error::Device(format!("query failed with status {:02x}", reply[0])));
        }
        Ok(data)
    }

    /// Restarts: from the firmware's entry interface into the loader, from the loader into the firmware.
    pub fn reset(&mut self) -> Result<(), Error> {
        self.sync()?;
        let keyed = self.stream.is_some();
        let msg = frame(4, !keyed as u8, 0, 0, &[], keyed);
        self.send(&msg)
    }

    /// Checks the chip and returns the version name on the version page.
    /// The chip must be the A970's. Then the firmware's name from the version page, or None when the
    /// page is empty: programming erases it first and writes it last, so an install that did not
    /// finish leaves it empty, and the loader waits.
    pub fn identify(&mut self) -> Result<Option<String>, Error> {
        let info = self.query(&frame(3, 0, 0, 0, &[], true))?;
        if info[..24] != CHIP_INFO {
            return Err(Error::Device("not the A970's chip or flash layout".into()));
        }
        let page = self.query(&frame(1, 2, VERSION_PAGE, VERSION_PAGE + 63, &[], true))?;
        let size = u32::from_le_bytes(page[..4].try_into().unwrap()) as usize;
        Ok((1..=60).contains(&size).then(|| String::from_utf8_lossy(&page[4..4 + size]).into_owned()))
    }

    /// Commands that each answer 'O' and nothing else.
    fn transact(&mut self, frames: impl IntoIterator<Item = [u8; 64]>) -> Result<(), Error> {
        self.sync()?;
        for msg in frames {
            self.send(&msg)?;
            let reply = self.status(Duration::from_secs(4))?;
            if reply[0] != b'O' || reply[1..].iter().any(|&b| b != 0) {
                return Err(Error::Device(format!("the loader refused a command at {:#06x}", u32::from_le_bytes(msg[4..8].try_into().unwrap()))));
            }
        }
        Ok(())
    }

    /// Erases whole pages outside the application, such as V108's settings.
    pub fn erase_area(&mut self, at: u32, length: usize) -> Result<(), Error> {
        if at < BASE + 512 || at as usize + length > 0xfe00 || !at.is_multiple_of(512) || !length.is_multiple_of(512) || length == 0 {
            return Err(Error::Image("an area must be whole pages between 0x2c00 and 0xfdff".into()));
        }
        self.erase(at, at + length as u32 - 1)
    }

    /// Erases the pages that cover these addresses, inclusive.
    fn erase(&mut self, start: u32, end: u32) -> Result<(), Error> {
        self.transact([frame(0, 8, start, end, &[], true)])
    }

    /// Writes (action 1) or compares (action 0) data from this address, 52 bytes a frame.
    fn chunks(&mut self, at: u32, data: &[u8], action: u8) -> Result<(), Error> {
        let frames: Vec<[u8; 64]> = data
            .chunks(BLOCK)
            .enumerate()
            .map(|(k, chunk)| {
                let start = at + (k * BLOCK) as u32;
                frame(1, action, start, start + chunk.len() as u32 - 1, chunk, true)
            })
            .collect();
        self.transact(frames)
    }

    /// Writes an application: erase, program, verify, digest, and the version name last, so that
    /// an interrupted write leaves no version and the loader keeps waiting.
    pub fn program(&mut self, raw: &[u8], version: &str, log: &mut dyn FnMut(&str)) -> Result<(), Error> {
        validate(raw)?;
        let record = version_record(version)?;
        let encoded = image_xor(raw);
        log("Erasing");
        self.erase(VERSION_PAGE, VERSION_PAGE + record.len() as u32 - 1)?;
        self.erase(BASE, BASE + raw.len() as u32 - 1)?;
        log(&format!("Writing {} bytes", raw.len()));
        self.chunks(BASE, &encoded, 1)?;
        log("Comparing");
        self.chunks(BASE, &encoded, 0)?;
        self.sync()?;
        // Unlike writing and comparing, the second number here is a length.
        self.send(&frame(2, 0, BASE, raw.len() as u32, &digest(raw).to_le_bytes(), true))?;
        let result = self.status(Duration::from_millis(1500))?;
        let crc = u16::from_le_bytes([result[0], result[1]]);
        if result[2] != b'O' || crc != crc_hqx(raw, 0) {
            return Err(Error::Device(format!("the loader's CRC {crc:04x} does not match {:04x}", crc_hqx(raw, 0))));
        }
        log(&format!("Naming it {version}"));
        self.chunks(VERSION_PAGE, &record, 1)?;
        self.chunks(VERSION_PAGE, &record, 0)
    }

    /// Writes data outside the application, such as V108's settings. The loader XORs data with the
    /// mask in 52-byte frames; it is not known whether the mask follows the frame or the address.
    /// So frames start at BASE plus a multiple of 52, where both agree, and the data is extended
    /// back to such a start with 0xff. Those few bytes fall on the page before the area, which is
    /// erased too: use this only where that page holds nothing of value, as before a restore.
    pub fn program_area(&mut self, at: u32, data: &[u8], log: &mut dyn FnMut(&str)) -> Result<(), Error> {
        if at < BASE + 512 || at as usize + data.len() > 0xfe00 || !at.is_multiple_of(512) || !data.len().is_multiple_of(512) {
            return Err(Error::Image("an area must be whole pages between 0x2c00 and 0xfdff".into()));
        }
        let lead = ((at - BASE) as usize) % BLOCK;
        let start = at - lead as u32;
        let mut padded = vec![0xff; lead];
        padded.extend_from_slice(data);
        let encoded = image_xor(&padded);
        let first_page = start & !511;
        log(&format!("Erasing {first_page:#06x} to {:#06x}", at as usize + data.len() - 1));
        self.erase(first_page, at + data.len() as u32 - 1)?;
        log(&format!("Writing {} bytes at {at:#06x}", data.len()));
        self.chunks(start, &encoded, 1)?;
        self.chunks(start, &encoded, 0)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::image::hex;

    #[test]
    fn the_vector_in_docs_loader_md() {
        let mut stream = Stream::new([0x01, 0x23, 0x45, 0x67], [0x89, 0xab, 0xcd, 0xef]);
        assert_eq!(hex(&stream.encode(&[0xff; 64])[..12]), "fedcba98ea19ea19b45ffc96");
        assert_eq!(hex(&stream.encode(&frame(3, 0, 0, 0, &[], true))[..8]), "9d0d177d6c2b67ba");
    }

    #[test]
    fn frames_and_the_key_have_known_values() {
        let data: Vec<u8> = (0..52u32).map(|i| (i * 7 + 3) as u8).collect();
        assert_eq!(hex(&frame(1, 1, 0x2a00, 0x2a33, &data, true)), "0101176c002a0000332a0000030a11181f262d343b424950575e656c737a81888f969da4abb2b9c0c7ced5dce3eaf1f8ff060d141b222930373e454c535a6168");
        assert_eq!(hex(&frame(4, 1, 0, 0, &[], false)[..16]), "0401d75a000000000000000000000000");
        let mut stream = Stream::new([1, 2, 3, 4], [5, 6, 7, 8]);
        let msg: [u8; 64] = std::array::from_fn(|i| i as u8);
        assert_eq!(hex(&stream.encode(&msg)), "0103010774ec9feb5597956c9bedd4e24197333cd723020e89f6fbae04c0ad32294bfd6453a852e3c002318f3ddb87fca874849614469c9f298b2304e47027b8");
        assert_eq!(hex(&stream.encode(&[0; 64])), "e4ffcaa185381aa535a9b9f0a024c4b29b8347a4f99f7b980c215c2f2d8b11675aaa4dd5d70f06195c87f0d0be50f221f49daeb81277ece162919e41d3044f9a");
    }

    #[test]
    fn handshakes_follow_the_rules() {
        for _ in 0..200 {
            let (msg, _) = handshake().unwrap();
            let word = |i: usize| u32::from_le_bytes(msg[4 * i..4 * i + 4].try_into().unwrap());
            let a = (word(7) >> 19 & 15) as usize;
            assert_ne!(a, 7);
            let b = (word(a) >> 21 & 15) as usize;
            assert!(b != 7 && b != a);
        }
    }
}
