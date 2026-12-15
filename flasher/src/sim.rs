//! A simulated A970 for the tests: the Holtek loader, the original firmware and ours, over 64 KiB
//! of flash. Its loader decodes the key stream from the handshake as the real one must, checks
//! every frame's CRC, refuses to write flash that is not erased, and XORs written data by address,
//! the stricter of the two readings in loader.rs. Our firmware answers the "PLY" requests that the
//! flows use. Nothing here waits: pauses return at once.

use crate::flows::{self, Settings, ORIGINAL_SETTINGS, ORIGINAL_SETTINGS_SIZE};
use crate::image::{digest, validate, Original, BASE, BLOCK, MASK, VERSION_PAGE};
use crate::loader::Stream;
use crate::usb::{Bus, Device, Kind};
use crate::{crc_hqx, Error};
use std::cell::RefCell;
use std::collections::VecDeque;
use std::time::Duration;

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Running {
    Loader,
    Original,
    Ours,
    Check,
}

const OPTIONS: u32 = 0x1ff0_0000;

pub struct State {
    pub flash: Vec<u8>,
    /// The 48 readable option bytes, also at 0xfe00 in flash.
    pub options: [u8; 48],
    pub running: Running,
    pub port: String,
    /// Another product's loader, with the same IDs, on another port.
    pub other_loader: Option<String>,
    /// Whether a check build passes the checks, and whether it answers at all.
    pub check_healthy: bool,
    pub check_answers: bool,
    /// Whether reads of the original's settings area fail, as when the cable is bad.
    pub settings_unreadable: bool,
    pub erased: Vec<(u32, u32)>,
    /// Frames the loader refused, with the reason.
    pub refused: Vec<String>,
    /// Frames sent to the loader so far, and the one at which the power goes, as when the cable
    /// is pulled: the mouse then starts as at power-up.
    pub frames: u32,
    pub cut_after: Option<u32>,
    /// Ends with each power cut: handles opened before it are dead, as on USB.
    generation: u32,
    /// The simulated clock, which only pauses move on.
    clock: Duration,
    stream: Option<Stream>,
    status: [u8; 64],
    replies: VecDeque<[u8; 64]>,
    image_end: u32,
    ms: u32,
}

pub struct Sim(pub RefCell<State>);

const CHIP_INFO: [u8; 24] = [
    0x00, 0x00, 0x00, 0x11, 0x00, 0x2a, 0x00, 0x02, 0x6a, 0x00, 0x6a, 0x00, 0x00, 0x28, 0x00, 0x00, 0x41, 0x23,
    0x05, 0x00, 0x03, 0x00, 0x00, 0x00,
];

/// A valid image of this length: a stack in RAM, a reset vector inside, a pattern from the seed.
pub fn image(length: usize, seed: u8) -> Vec<u8> {
    let mut raw: Vec<u8> = (0..length).map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed)).collect();
    raw[..4].copy_from_slice(&0x2000_1ff8u32.to_le_bytes());
    raw[4..8].copy_from_slice(&(BASE + 0xc1).to_le_bytes());
    validate(&raw).unwrap();
    raw
}

/// A check build made with this firmware, as the Makefile makes them: it names the firmware and ends
/// with its own cksum.
pub fn check_for(firmware: &[u8], length: usize, seed: u8) -> Vec<u8> {
    let mut raw = image(length, seed);
    let mut record = crate::image::PAIR_TAG.to_vec();
    record.extend(crate::image::cksum(firmware).to_le_bytes());
    record.extend((firmware.len() as u32).to_le_bytes());
    raw[0x100..0x100 + record.len()].copy_from_slice(&record);
    let sum = crate::image::cksum(&raw[..length - 4]).to_le_bytes();
    raw[length - 4..].copy_from_slice(&sum);
    raw
}

/// What V108's settings area holds: something, and its name at 0xdc00.
pub fn original_settings() -> Vec<u8> {
    let mut area: Vec<u8> = (0..ORIGINAL_SETTINGS_SIZE).map(|i| (i % 251) as u8).collect();
    let name = (0xdc00 - ORIGINAL_SETTINGS) as usize;
    area[name..name + 4].copy_from_slice(b"V108");
    area
}

pub fn original() -> Original {
    Original { raw: image(26276, 7), version: "V108".into() }
}

impl Sim {
    /// A mouse as it comes from DAREU: V108 with its settings.
    pub fn with_original() -> Sim {
        let mut flash = vec![0xffu8; 0x10000];
        let v108 = original();
        flash[BASE as usize..BASE as usize + v108.raw.len()].copy_from_slice(&v108.raw);
        flash[ORIGINAL_SETTINGS as usize..ORIGINAL_SETTINGS as usize + ORIGINAL_SETTINGS_SIZE]
            .copy_from_slice(&original_settings());
        let options = std::array::from_fn(|i| flash[0xfe00 + i]);
        let mut sim = State {
            options,
            flash,
            running: Running::Original,
            port: "1-2".into(),
            other_loader: None,
            check_healthy: true,
            check_answers: true,
            settings_unreadable: false,
            erased: Vec::new(),
            refused: Vec::new(),
            frames: 0,
            cut_after: None,
            generation: 0,
            clock: Duration::ZERO,
            stream: None,
            status: [0; 64],
            replies: VecDeque::new(),
            image_end: BASE + v108.raw.len() as u32,
            ms: 0,
        };
        sim.set_version("V108");
        Sim(RefCell::new(sim))
    }

    pub fn state(&self) -> std::cell::RefMut<'_, State> {
        self.0.borrow_mut()
    }
}

impl State {
    fn set_version(&mut self, name: &str) {
        let page = VERSION_PAGE as usize;
        self.flash[page..page + 64].fill(0xff);
        self.flash[page..page + 4].copy_from_slice(&(name.len() as u32).to_le_bytes());
        self.flash[page + 4..page + 4 + name.len()].copy_from_slice(name.as_bytes());
    }

    pub fn version(&self) -> String {
        let page = VERSION_PAGE as usize;
        let size = u32::from_le_bytes(self.flash[page..page + 4].try_into().unwrap()) as usize;
        if !(1..=60).contains(&size) {
            return String::new();
        }
        String::from_utf8_lossy(&self.flash[page + 4..page + 4 + size]).into_owned()
    }

    pub fn image(&self, length: usize) -> &[u8] {
        &self.flash[BASE as usize..BASE as usize + length]
    }

    pub fn settings_area(&self) -> &[u8] {
        &self.flash[ORIGINAL_SETTINGS as usize..ORIGINAL_SETTINGS as usize + ORIGINAL_SETTINGS_SIZE]
    }

    /// The loader starts what its version page names, or keeps waiting.
    fn start_firmware(&mut self) {
        self.stream = None;
        self.replies.clear();
        self.running = match self.version().as_str() {
            "V108" => Running::Original,
            "PlayDev" => Running::Ours,
            "PlayTest" => Running::Check,
            _ => Running::Loader,
        };
    }

    fn ok(&mut self) {
        self.status = [0; 64];
        self.status[0] = b'O';
    }

    fn refuse(&mut self, why: String) {
        self.refused.push(why);
        self.status = [0; 64];
        self.status[0] = b'E';
    }

    /// One 64-byte report to the loader.
    fn loader(&mut self, data: &[u8; 64]) {
        let msg = match &mut self.stream {
            None if *data == [0xff; 64] => {
                self.status = [0; 64];
                self.status[0] = b'F';
                return;
            }
            None => {
                // The handshake: word 7 picks the seed word, the seed picks the nonce's slot.
                let word = |i: usize| u32::from_le_bytes(data[4 * i..4 * i + 4].try_into().unwrap());
                let a = (word(7) >> 19 & 15) as usize;
                let seed: [u8; 4] = data[4 * a..4 * a + 4].try_into().unwrap();
                let b = (u32::from_le_bytes(seed) >> 21 & 15) as usize;
                let mask = [0x9c, 0x4c, 0xae, 0x00];
                let nonce: [u8; 4] = std::array::from_fn(|j| data[4 * b + j] ^ mask[j]);
                self.stream = Some(Stream::new(nonce, seed));
                self.status = [0; 64];
                self.status[0] = b'F';
                return;
            }
            Some(stream) => stream.encode(data), // XOR with the same key stream decodes
        };
        if msg == [0xff; 64] {
            self.status = [0; 64];
            self.status[0] = b'F';
            return;
        }
        let mut blank = msg;
        blank[2] = 0;
        blank[3] = 0;
        let key: [u8; 64] = std::array::from_fn(|i| i as u8);
        let crc = crc_hqx(&key, crc_hqx(&blank, 0));
        if crc != u16::from_le_bytes([msg[2], msg[3]]) {
            return self.refuse("bad CRC: the key stream is out of step".into());
        }
        let (cmd, sub) = (msg[0], msg[1]);
        let start = u32::from_le_bytes(msg[4..8].try_into().unwrap());
        let end = u32::from_le_bytes(msg[8..12].try_into().unwrap());
        match (cmd, sub) {
            (3, _) => {
                let mut reply = [0u8; 64];
                reply[..24].copy_from_slice(&CHIP_INFO);
                self.replies.push_back(reply);
                self.ok();
            }
            (1, 2) => {
                let mut reply = [0u8; 64];
                reply.copy_from_slice(&self.flash[start as usize..start as usize + 64]);
                self.replies.push_back(reply);
                self.ok();
            }
            (0, 8) => {
                if start < VERSION_PAGE || end > 0xfdff || end < start {
                    return self.refuse(format!("erase {start:#x}..{end:#x} outside the allowed pages"));
                }
                let (first, last) = (start & !511, end | 511);
                self.flash[first as usize..=last as usize].fill(0xff);
                self.erased.push((first, last));
                self.ok();
            }
            (1, action @ (0 | 1)) => {
                if end < start || end - start >= BLOCK as u32 || end > 0xfdff {
                    return self.refuse(format!("bad range {start:#x}..{end:#x}"));
                }
                for (k, address) in (start..=end).enumerate() {
                    let mask = if address >= BASE { MASK[((address - BASE) as usize) % BLOCK] } else { 0 };
                    let byte = msg[12 + k] ^ mask;
                    let cell = &mut self.flash[address as usize];
                    if action == 1 {
                        if *cell != 0xff && byte != 0xff {
                            return self.refuse(format!("write to {address:#x}, which is not erased"));
                        }
                        *cell &= byte;
                    } else if *cell != byte {
                        return self.refuse(format!("compare failed at {address:#x}"));
                    }
                }
                self.ok();
            }
            (2, _) => {
                // The second number is a length here.
                let raw = &self.flash[start as usize..(start + end) as usize];
                if digest(raw) != u16::from_le_bytes([msg[12], msg[13]]) {
                    return self.refuse("digest does not match".into());
                }
                let crc = crc_hqx(raw, 0).to_le_bytes();
                self.status = [0; 64];
                self.status[..3].copy_from_slice(&[crc[0], crc[1], b'O']);
                self.image_end = start + end;
            }
            (4, _) => self.start_firmware(),
            _ => self.refuse(format!("unknown command {cmd} {sub}")),
        }
    }

    /// One report on the firmware's entry interface: a sync, or the request to start the loader.
    fn entry(&mut self, data: &[u8; 64]) {
        self.status = [0; 64];
        self.status[0] = b'F';
        if data[0] == 4 && data[1] == 1 {
            let mut blank = *data;
            blank[2] = 0;
            blank[3] = 0;
            if crc_hqx(&blank, 0) == u16::from_le_bytes([data[2], data[3]]) {
                self.running = Running::Loader;
                self.stream = None;
            }
        }
    }

    /// Our firmware's "PLY" requests. The original answers none.
    fn settings(&mut self, data: &[u8; 64]) {
        let mute = self.running == Running::Original || (self.running == Running::Check && !self.check_answers);
        if mute || data[..3] != *b"PLY" {
            return;
        }
        let mut r = [0u8; 64];
        r[..4].copy_from_slice(&data[..4]);
        match data[3] {
            26 => {
                r[8] = 16; // the wheel filter
                r[9..16].copy_from_slice(b"default");
                r[40..44].copy_from_slice(&self.image_end.to_le_bytes());
            }
            24 => {
                // As core.c: flash below 0x10000, and the 48 option bytes at 0x1ff00000.
                let at = u32::from_le_bytes(data[4..8].try_into().unwrap());
                let length = data[8] as u32;
                let end = at.wrapping_add(length);
                let inside = end <= 0x10000 || (at >= OPTIONS && end <= OPTIONS + 48);
                r[4..9].copy_from_slice(&data[4..9]);
                let settings = ORIGINAL_SETTINGS..ORIGINAL_SETTINGS + ORIGINAL_SETTINGS_SIZE as u32;
                if length > 48 || end < at || !inside || (self.settings_unreadable && settings.contains(&at)) {
                    r[9] = 1;
                } else if at >= OPTIONS {
                    let from = (at - OPTIONS) as usize;
                    r[16..16 + length as usize].copy_from_slice(&self.options[from..from + length as usize]);
                } else {
                    r[16..16 + length as usize].copy_from_slice(&self.flash[at as usize..end as usize]);
                }
            }
            3 => {
                let program = if self.running == Running::Check && !self.check_healthy { 0x00 } else { 0x0a };
                r[4..7].copy_from_slice(&data[4..7]);
                r[7] = 0x40;
                r[8] = program;
            }
            0x7f if self.running == Running::Check => {
                self.running = Running::Loader;
                return;
            }
            _ => return,
        }
        self.replies.push_back(r);
    }
}

pub struct SimDevice<'a> {
    sim: &'a Sim,
    kind: Kind,
    port: String,
    generation: u32,
}

impl Device for SimDevice<'_> {
    fn port(&self) -> &str {
        &self.port
    }

    fn send(&self, data: &[u8; 64]) -> Result<(), Error> {
        let mut state = self.sim.state();
        if state.generation != self.generation {
            return Err(Error::Usb("the device is gone".into()));
        }
        if state.other_loader.as_deref() == Some(self.port.as_str()) {
            panic!("the flasher talked to another product's loader");
        }
        let alive = match self.kind {
            Kind::Loader => state.running == Running::Loader,
            _ => state.running != Running::Loader,
        };
        if !alive {
            return Err(Error::Usb("the device is gone".into()));
        }
        if self.kind == Kind::Loader {
            state.frames += 1;
            if state.cut_after == Some(state.frames) {
                state.cut_after = None;
                state.generation += 1;
                state.start_firmware(); // what the loader starts at power-up, or itself
                return Err(Error::Usb("the device is gone".into()));
            }
        }
        match self.kind {
            Kind::Loader => state.loader(data),
            Kind::Entry => state.entry(data),
            Kind::Settings => state.settings(data),
        }
        Ok(())
    }

    fn read(&self, _timeout: Duration) -> Result<Option<[u8; 64]>, Error> {
        let mut state = self.sim.state();
        let alive = match self.kind {
            Kind::Loader => state.running == Running::Loader,
            _ => state.running != Running::Loader,
        };
        if state.generation != self.generation || !alive {
            return Err(Error::Usb("the device is gone".into()));
        }
        Ok(state.replies.pop_front())
    }

    fn input_report(&self) -> Result<[u8; 64], Error> {
        let mut state = self.sim.state();
        if state.generation != self.generation {
            return Err(Error::Usb("the device is gone".into()));
        }
        if self.kind != Kind::Settings {
            return Ok(state.status);
        }
        // Our firmware's status: time goes on, nothing is sent while the mouse rests.
        state.ms += 400;
        let mut r = [0u8; 64];
        r[0] = 0x50;
        r[8..12].copy_from_slice(&state.ms.to_le_bytes());
        Ok(r)
    }
}

impl Bus for Sim {
    fn present(&self, kind: Kind) -> Result<Vec<String>, Error> {
        let mut state = self.state();
        if kind == Kind::Loader && state.running == Running::Check {
            state.running = Running::Loader; // a check build returns to the loader after 25 s
            state.stream = None;
        }
        let mut ports = Vec::new();
        let here = match kind {
            Kind::Loader => state.running == Running::Loader,
            _ => state.running != Running::Loader,
        };
        if here {
            ports.push(state.port.clone());
        }
        if kind == Kind::Loader {
            ports.extend(state.other_loader.clone());
        }
        Ok(ports)
    }

    fn open(&self, kind: Kind, port: &str) -> Result<Box<dyn Device + '_>, Error> {
        let generation = self.state().generation;
        Ok(Box::new(SimDevice { sim: self, kind, port: port.to_owned(), generation }))
    }

    fn pause(&self, time: Duration) {
        let mut state = self.state();
        state.clock += time;
    }

    fn now(&self) -> Duration {
        self.state().clock
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn quiet() -> impl FnMut(&str) {
        |_line: &str| {}
    }

    fn install(sim: &Sim, firmware: &[u8], check: Option<&[u8]>, fallback: Option<&[u8]>, port: Option<&str>) -> (Result<flows::Installed, Error>, Vec<Vec<u8>>) {
        let mut kept = Vec::new();
        let mut keep = |area: &[u8]| -> Result<(), Error> {
            kept.push(area.to_vec());
            Ok(())
        };
        let result = flows::install(sim, firmware, check, fallback, port, flows::Backup { keep: &mut keep, force: false }, &mut quiet());
        (result, kept)
    }

    /// As install, with --force.
    fn install_forced(sim: &Sim, firmware: &[u8], check: Option<&[u8]>, port: Option<&str>) -> (Result<flows::Installed, Error>, Vec<Vec<u8>>) {
        let mut kept = Vec::new();
        let mut keep = |area: &[u8]| -> Result<(), Error> {
            kept.push(area.to_vec());
            Ok(())
        };
        let result = flows::install(sim, firmware, check, None, port, flows::Backup { keep: &mut keep, force: true }, &mut quiet());
        (result, kept)
    }

    #[test]
    fn install_over_the_original_keeps_its_settings() {
        let sim = Sim::with_original();
        let firmware = image(21540, 1);
        let check = check_for(&firmware, 21548, 2);
        let (result, kept) = install(&sim, &firmware, Some(&check), None, None);
        let done = result.unwrap();
        let state = sim.state();
        assert_eq!((done.previous.as_str(), state.running, state.version().as_str()), ("V108", Running::Ours, "PlayDev"));
        assert_eq!(state.image(firmware.len()), &firmware[..]);
        assert_eq!(kept, vec![original_settings()], "saved as soon as they were read");
        assert_eq!(state.settings_area(), &original_settings()[..]);
        assert!(state.refused.is_empty(), "{:?}", state.refused);
    }

    #[test]
    fn a_fallback_goes_on_only_after_the_settings_are_saved() {
        let (firmware, fallback) = (image(20000, 1), image(16000, 3));
        let check = check_for(&firmware, 20008, 2);
        // It answers, but its sensor does not work: the settings are saved before that is checked.
        let sim = Sim::with_original();
        sim.state().check_healthy = false;
        let (result, kept) = install(&sim, &firmware, Some(&check), Some(&fallback), None);
        assert!(result.err().unwrap().to_string().contains("fallback is installed"));
        assert_eq!(kept, vec![original_settings()]);
        // It does not answer: nothing can be saved, and the fallback would hide that.
        let sim = Sim::with_original();
        sim.state().check_answers = false;
        let (result, kept) = install(&sim, &firmware, Some(&check), Some(&fallback), None);
        let error = result.err().unwrap().to_string();
        assert!(error.contains("not saved") && error.contains("--port 1-2") && kept.is_empty(), "{error}");
        assert_eq!(sim.state().version(), "PlayTest");
        assert_eq!(sim.state().settings_area(), &original_settings()[..]);
        // Over our own firmware there is nothing to save, and it goes on.
        let sim = ours();
        sim.state().check_answers = false;
        let (result, _) = install(&sim, &firmware, Some(&check), Some(&fallback), None);
        assert!(result.err().unwrap().to_string().contains("fallback is installed"));
        assert_eq!(sim.state().image(fallback.len()), &fallback[..]);
    }

    /// A firmware over ours that reaches the original's settings, which nobody has saved yet.
    #[test]
    fn a_larger_firmware_saves_the_settings_before_it_reaches_them() {
        let big = image(40000, 5);
        let check = check_for(&big, 40008, 6);
        let sim = Sim::with_original();
        install_forced(&sim, &image(20000, 1), None, None).0.unwrap(); // nothing saved
        let (result, kept) = install(&sim, &big, Some(&check), None, None);
        assert_eq!(result.unwrap().original_settings, Some(original_settings()));
        assert_eq!(kept, vec![original_settings()]);
        assert_ne!(sim.state().settings_area(), &original_settings()[..]);
        // V108's mark at 0xdc00 is still there, but not all of the rest.
        let error = flows::restore(&sim, &original(), Settings::Keep, None, &mut quiet()).err().unwrap();
        assert!(error.to_string().contains("--settings"), "{error}");
        // The next one finds nothing worth saving.
        assert!(install(&sim, &big, Some(&check), None, None).1.is_empty());

        // If they cannot be read, nothing is erased.
        let sim = ours();
        sim.state().settings_unreadable = true;
        let erased = sim.state().erased.len();
        let (result, _) = install(&sim, &big, Some(&check), None, None);
        assert!(result.err().unwrap().to_string().contains("could not be read"));
        let state = sim.state();
        assert_eq!((state.erased.len(), state.running), (erased, Running::Ours));
    }

    /// The check build padded to 0xe800, as FILL makes it, with a fallback: over our firmware it
    /// works every time. Over a check build that was left behind only --force goes on.
    #[test]
    fn a_padded_check_build_over_ours() {
        let (firmware, fallback) = (image(24000, 1), image(24400, 3));
        let padded = check_for(&firmware, 48664, 2);
        let sim = ours();
        for healthy in [true, false, true] {
            sim.state().check_healthy = healthy;
            let first = sim.state().settings_area() == &original_settings()[..];
            let (result, kept) = install(&sim, &firmware, Some(&padded), Some(&fallback), None);
            assert_eq!(result.is_ok(), healthy);
            assert_eq!(kept.len(), first as usize, "only the original's settings are kept, once");
            let installed = if healthy { &firmware } else { &fallback };
            let state = sim.state();
            assert_eq!((state.version().as_str(), state.image(installed.len())), ("PlayDev", &installed[..]));
        }
        sim.state().check_healthy = false;
        assert!(install(&sim, &firmware, Some(&padded), None, None).0.is_err());
        sim.state().check_healthy = true;
        let (result, _) = install(&sim, &firmware, Some(&padded), None, Some("1-2"));
        assert!(result.err().unwrap().to_string().contains("--force"));
        let (result, kept) = install_forced(&sim, &firmware, Some(&padded), Some("1-2"));
        result.unwrap();
        assert!(kept.is_empty(), "what the padding left is not the original's settings");
        assert!(sim.state().refused.is_empty());
    }

    #[test]
    fn a_failed_check_installs_the_fallback() {
        let sim = Sim::with_original();
        sim.state().check_healthy = false;
        let (firmware, fallback) = (image(20000, 1), image(16000, 3));
        let check = check_for(&firmware, 20008, 2);
        let (result, _) = install(&sim, &firmware, Some(&check), Some(&fallback), None);
        assert!(result.err().unwrap().to_string().contains("fallback is installed"));
        let state = sim.state();
        assert_eq!((state.running, state.image(fallback.len())), (Running::Ours, &fallback[..]));
    }

    #[test]
    fn after_a_failed_check_the_waiting_loader_can_be_used() {
        let sim = Sim::with_original();
        sim.state().check_healthy = false;
        let firmware = image(20000, 1);
        let check = check_for(&firmware, 20008, 2);
        let error = install(&sim, &firmware, Some(&check), None, None).0.err().unwrap().to_string();
        assert!(error.contains("--port 1-2"), "{error}");
        let mut lines = Vec::new();
        flows::info(&sim, &mut |line: &str| lines.push(line.to_owned())).unwrap();
        assert!(lines[0].contains("--port 1-2"));
        sim.state().check_healthy = true;
        install(&sim, &firmware, Some(&check), None, Some("1-2")).0.unwrap();
        assert_eq!(sim.state().running, Running::Ours);
        // Without the port it refuses to touch a waiting loader.
        sim.state().running = Running::Loader;
        assert!(install(&sim, &firmware, None, None, None).0.is_err());
    }

    #[test]
    fn an_image_that_would_overwrite_the_original_settings_is_refused_first() {
        let sim = Sim::with_original();
        let large = image((ORIGINAL_SETTINGS - BASE) as usize + 4, 1);
        let small = check_for(&large, 20000, 2);
        let error = install(&sim, &large, Some(&small), None, None).0.err().unwrap();
        assert!(matches!(error, Error::Image(_)), "{error}");
        let state = sim.state();
        assert!(state.erased.is_empty(), "nothing may be erased");
        assert_eq!(state.version(), "V108");
    }

    #[test]
    fn a_fallback_that_would_overwrite_the_original_settings_is_refused_first() {
        let sim = Sim::with_original();
        let large = image((ORIGINAL_SETTINGS - BASE) as usize + 4, 3);
        let firmware = image(20000, 1);
        let error = install(&sim, &firmware, Some(&check_for(&firmware, 20008, 2)), Some(&large), None).0.err().unwrap();
        assert!(matches!(error, Error::Image(_)), "{error}");
        assert!(sim.state().erased.is_empty(), "nothing may be erased");
    }

    #[test]
    fn a_check_build_made_with_another_firmware_is_refused_first() {
        let sim = Sim::with_original();
        let (firmware, other) = (image(20000, 1), image(20000, 4));
        for check in [check_for(&other, 20008, 2), image(20008, 2)] {
            let error = install(&sim, &firmware, Some(&check), None, None).0.err().unwrap();
            assert!(matches!(error, Error::Image(_)), "{error}");
        }
        let state = sim.state();
        assert!(state.erased.is_empty(), "nothing may be erased");
        assert_eq!(state.version(), "V108");
    }

    /// When the original's settings cannot be read, nothing goes on after the check build, and a
    /// second install tries again instead of taking the check build left in flash for ours.
    #[test]
    fn a_settings_area_that_cannot_be_read_stops_the_install() {
        let sim = Sim::with_original();
        sim.state().settings_unreadable = true;
        let firmware = image(20000, 1);
        let check = check_for(&firmware, 20008, 2);
        let error = install(&sim, &firmware, Some(&check), None, None).0.err().unwrap().to_string();
        assert!(error.contains("could not be read") && error.contains("--port 1-2"), "{error}");
        assert_eq!(sim.state().version(), "PlayTest");
        let (again, kept) = install(&sim, &firmware, Some(&check), None, Some("1-2"));
        assert!(again.is_err() && kept.is_empty(), "still unreadable, still stopped");
        sim.state().settings_unreadable = false;
        let (done, kept) = install(&sim, &firmware, Some(&check), None, Some("1-2"));
        done.unwrap();
        assert_eq!(kept, vec![original_settings()], "saved before the firmware went on");
        let state = sim.state();
        assert_eq!((state.running, state.settings_area()), (Running::Ours, &original_settings()[..]));
    }

    #[test]
    fn settings_that_cannot_be_kept_stop_the_install_and_force_goes_on_without() {
        let sim = Sim::with_original();
        let firmware = image(20000, 1);
        let check = check_for(&firmware, 20008, 2);
        let mut refuse = |_: &[u8]| -> Result<(), Error> { Err(Error::Image("the disk is full".into())) };
        let backup = flows::Backup { keep: &mut refuse, force: false };
        let error = flows::install(&sim, &firmware, Some(&check), None, None, backup, &mut quiet()).err().unwrap().to_string();
        assert!(error.contains("could not be saved: the disk is full"), "{error}");
        let backup = flows::Backup { keep: &mut refuse, force: true };
        flows::install(&sim, &firmware, Some(&check), None, Some("1-2"), backup, &mut quiet()).unwrap();
        let state = sim.state();
        assert_eq!((state.running, state.settings_area()), (Running::Ours, &original_settings()[..]));
    }

    #[test]
    fn a_fallback_does_not_go_on_over_unsaved_settings() {
        let sim = Sim::with_original();
        sim.state().settings_unreadable = true;
        let (firmware, fallback) = (image(20000, 1), image(16000, 3));
        let check = check_for(&firmware, 20008, 2);
        let error = install(&sim, &firmware, Some(&check), Some(&fallback), None).0.err().unwrap().to_string();
        assert!(error.contains("could not be read") && !error.contains("fallback is installed"), "{error}");
        let state = sim.state();
        assert_eq!((state.version().as_str(), state.settings_area()), ("PlayTest", &original_settings()[..]));
    }

    #[test]
    fn without_a_check_build_only_force_goes_over_the_original() {
        let sim = Sim::with_original();
        let firmware = image(20000, 1);
        let error = install(&sim, &firmware, None, None, None).0.err().unwrap();
        assert!(matches!(error, Error::Image(_)) && error.to_string().contains("--force"), "{error}");
        assert!(sim.state().erased.is_empty(), "nothing may be erased");
        let (done, kept) = install_forced(&sim, &firmware, None, None);
        done.unwrap();
        assert!(kept.is_empty(), "nothing could be read");
        let state = sim.state();
        assert_eq!((state.running, state.settings_area()), (Running::Ours, &original_settings()[..]));
    }

    #[test]
    fn force_still_saves_settings_it_can_read() {
        let sim = Sim::with_original();
        let firmware = image(20000, 1);
        let (done, kept) = install_forced(&sim, &firmware, Some(&check_for(&firmware, 20008, 2)), None);
        done.unwrap();
        assert_eq!(kept, vec![original_settings()]);
    }

    #[test]
    fn an_empty_settings_area_is_nothing_to_save() {
        let sim = Sim::with_original();
        let at = ORIGINAL_SETTINGS as usize;
        sim.state().flash[at..at + ORIGINAL_SETTINGS_SIZE].fill(0xff);
        let firmware = image(20000, 1);
        let (done, kept) = install(&sim, &firmware, Some(&check_for(&firmware, 20008, 2)), None, None);
        done.unwrap();
        assert!(kept.is_empty());
    }

    /// Every frame in an optimized build (cargo test --release), every 17th in a quick one.
    const CUT_STRIDE: usize = if cfg!(debug_assertions) { 17 } else { 1 };

    /// Wherever the power goes during an install, a second install finishes it: through the
    /// waiting loader when the version page was left empty, and the original's settings survive.
    #[test]
    fn an_install_cut_at_any_frame_can_be_finished() {
        let firmware = image(21540, 1);
        let check = check_for(&firmware, 21548, 2);
        let total = {
            let sim = Sim::with_original();
            install(&sim, &firmware, Some(&check), None, None).0.unwrap();
            let frames = sim.state().frames;
            frames
        };
        for cut in (1..=total).step_by(CUT_STRIDE) {
            let sim = Sim::with_original();
            sim.state().cut_after = Some(cut);
            let first = install(&sim, &firmware, Some(&check), None, None).0;
            if first.is_ok() {
                continue; // the cut hit no frame that mattered
            }
            // As a user would see it: a check build that started returns to its loader by itself.
            let waiting = !crate::mouse::waiting_loaders(&sim).unwrap().is_empty();
            let port = waiting.then_some("1-2");
            let second = install(&sim, &firmware, Some(&check), None, port).0;
            assert!(second.is_ok(), "cut at frame {cut} of {total}: {:?}", second.err());
            let state = sim.state();
            assert_eq!((state.running, state.version().as_str()), (Running::Ours, "PlayDev"), "cut at {cut}");
            assert_eq!(state.image(firmware.len()), &firmware[..], "cut at {cut}");
            assert_eq!(state.settings_area(), &original_settings()[..], "cut at {cut}");
        }
    }

    #[test]
    fn a_restore_cut_at_any_frame_can_be_finished() {
        let total = {
            let sim = ours();
            let before = sim.state().frames;
            flows::restore(&sim, &original(), Settings::Keep, None, &mut quiet()).unwrap();
            let frames = sim.state().frames - before;
            frames
        };
        for cut in (1..=total).step_by(CUT_STRIDE) {
            let sim = ours();
            let before = sim.state().frames;
            sim.state().cut_after = Some(before + cut);
            if flows::restore(&sim, &original(), Settings::Keep, None, &mut quiet()).is_ok() {
                continue;
            }
            let port = (sim.state().running == Running::Loader).then_some("1-2");
            let again = flows::restore(&sim, &original(), Settings::Keep, port, &mut quiet());
            assert!(again.is_ok(), "cut at frame {cut} of {total}: {:?}", again.err());
            let state = sim.state();
            assert_eq!((state.running, state.image(26276)), (Running::Original, &original().raw[..]), "cut at {cut}");
            assert_eq!(state.settings_area(), &original_settings()[..]);
        }
    }

    #[test]
    fn recover_programs_a_loader_whose_version_page_is_empty() {
        let sim = Sim::with_original();
        {
            let mut state = sim.state();
            state.flash[VERSION_PAGE as usize..VERSION_PAGE as usize + 512].fill(0xff);
            state.running = Running::Loader;
        }
        let mut lines = Vec::new();
        assert!(flows::info(&sim, &mut |l: &str| lines.push(l.to_owned())).is_ok());
        flows::recover(&sim, &image(20000, 4), "PlayDev", "1-2", &mut quiet()).unwrap();
        assert_eq!(sim.state().running, Running::Ours);
    }

    #[test]
    fn another_loader_is_never_touched() {
        let sim = Sim::with_original();
        sim.state().other_loader = Some("3-4".into());
        let firmware = image(20000, 1);
        assert!(install(&sim, &firmware, Some(&check_for(&firmware, 20008, 2)), None, None).0.is_err());
        assert!(sim.state().erased.is_empty());
    }

    fn ours() -> Sim {
        let sim = Sim::with_original();
        let firmware = image(21540, 1);
        install(&sim, &firmware, Some(&check_for(&firmware, 21548, 2)), None, None).0.unwrap();
        sim
    }

    #[test]
    fn restore_keeps_settings_that_are_still_there() {
        let sim = ours();
        flows::restore(&sim, &original(), Settings::Keep, None, &mut quiet()).unwrap();
        let state = sim.state();
        assert_eq!((state.running, state.version().as_str()), (Running::Original, "V108"));
        assert_eq!(state.image(26276), &original().raw[..]);
        assert_eq!(state.settings_area(), &original_settings()[..]);
    }

    fn wipe(sim: &Sim) {
        let mut state = sim.state();
        let at = ORIGINAL_SETTINGS as usize;
        state.flash[at..at + ORIGINAL_SETTINGS_SIZE].fill(0);
    }

    #[test]
    fn restore_refuses_to_leave_wiped_settings_silently() {
        let sim = ours();
        wipe(&sim);
        let erased = sim.state().erased.len();
        let error = flows::restore(&sim, &original(), Settings::Keep, None, &mut quiet()).err().unwrap();
        assert!(error.to_string().contains("--settings"), "{error}");
        let state = sim.state();
        assert_eq!((state.erased.len(), state.running), (erased, Running::Ours));
    }

    #[test]
    fn restore_writes_saved_settings_back_and_reads_them_again() {
        let sim = ours();
        wipe(&sim);
        let saved = original_settings();
        flows::restore(&sim, &original(), Settings::Write(&saved), None, &mut quiet()).unwrap();
        let state = sim.state();
        assert_eq!(state.settings_area(), &saved[..]);
        assert_eq!((state.running, state.image(26276)), (Running::Original, &original().raw[..]));
        assert!(state.refused.is_empty(), "{:?}", state.refused);
    }

    #[test]
    fn restore_can_clear_the_settings() {
        let sim = ours();
        wipe(&sim);
        flows::restore(&sim, &original(), Settings::Clear, None, &mut quiet()).unwrap();
        let state = sim.state();
        assert!(state.settings_area().iter().all(|&b| b == 0xff));
        assert_eq!(state.running, Running::Original);
    }

    #[test]
    fn saved_settings_need_our_firmware() {
        let sim = Sim::with_original();
        let saved = original_settings();
        assert!(flows::restore(&sim, &original(), Settings::Write(&saved), None, &mut quiet()).is_err());
        assert!(sim.state().erased.is_empty());
    }

    #[test]
    fn dump_and_backup_read_the_whole_flash() {
        let sim = ours();
        sim.state().options[0] = 0x5a;
        let (flash, options) = flows::dump(&sim, &mut quiet()).unwrap();
        let expected = {
            let state = sim.state();
            (state.flash.clone(), state.options.to_vec())
        };
        assert_eq!((flash, options), expected);
        assert_eq!(flows::backup(&sim, &mut quiet()).unwrap(), original_settings());
        // The original firmware does not answer.
        let original = Sim::with_original();
        assert!(flows::dump(&original, &mut quiet()).is_err());
    }
}
