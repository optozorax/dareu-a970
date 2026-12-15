//! What the `a970` program does, step by step, with progress through `log`.

use crate::image::{check_pair, cksum, validate, Original, BASE};
use crate::loader::Session;
use crate::mouse;
use crate::usb::{self, Bus, Device, Kind};
use crate::Error;
use std::time::Duration;

pub type Log<'a> = &'a mut dyn FnMut(&str);
/// Keeps the original's settings area somewhere safe, as `a970` keeps it in a file.
pub type Keep<'a> = &'a mut dyn FnMut(&[u8]) -> Result<(), Error>;

/// How install keeps the original's settings. Nothing that could be the last one to see them goes on
/// before `keep` has stored them, or with `force`, which still tries first.
pub struct Backup<'a> {
    pub keep: Keep<'a>,
    pub force: bool,
}

/// V108 keeps its settings here. Our firmware leaves the area alone unless an image reaches it.
pub const ORIGINAL_SETTINGS: u32 = 0xb800;
pub const ORIGINAL_SETTINGS_SIZE: usize = 0x2600;
/// Among them V108 writes its name here.
const MARK: u32 = 0xdc00;
/// Names on the version page: our firmware, its timed check build, and the original.
pub const OURS: &str = "PlayDev";
pub const CHECK: &str = "PlayTest";
pub const ORIGINAL: &str = "V108";

/// True if an image this long writes over V108's settings.
pub fn reaches_original_settings(raw: &[u8]) -> bool {
    BASE as usize + raw.len() > ORIGINAL_SETTINGS as usize
}

/// Our firmware. A check build left in flash is not: it may have replaced the original moments ago,
/// as an install that did not finish may have.
fn is_ours(version: &Option<String>) -> bool {
    version.as_deref() == Some(OURS)
}

/// A saved copy of the original's settings area: this tag, the area's cksum and length (u32 LE),
/// then the area.
const SETTINGS_TAG: &[u8; 8] = b"A970SET1";

/// The original's settings area as a file to keep.
pub fn settings_file(area: &[u8]) -> Vec<u8> {
    let mut file = SETTINGS_TAG.to_vec();
    file.extend(cksum(area).to_le_bytes());
    file.extend((area.len() as u32).to_le_bytes());
    file.extend(area);
    file
}

/// The area from a file that settings_file wrote, refused if anything about it is off.
pub fn settings_from_file(file: &[u8]) -> Result<Vec<u8>, Error> {
    if !file.starts_with(SETTINGS_TAG) {
        return Err(Error::Image(if file.len() == ORIGINAL_SETTINGS_SIZE {
            "a bare copy of the settings area, as a970 saved them before it added a checksum: nothing proves it whole".into()
        } else {
            "not a settings file that a970 saved".into()
        }));
    }
    let word = |at: usize| file.get(at..at + 4).map(|w| u32::from_le_bytes(w.try_into().unwrap()));
    let area = file.get(16..).unwrap_or(&[]);
    if word(12) != Some(ORIGINAL_SETTINGS_SIZE as u32) || area.len() != ORIGINAL_SETTINGS_SIZE {
        return Err(Error::Image(format!("the saved settings must be {ORIGINAL_SETTINGS_SIZE} bytes: the file is cut off or too long")));
    }
    if word(8) != Some(cksum(area)) {
        return Err(Error::Image("the saved settings do not match their checksum: the file is damaged".into()));
    }
    Ok(area.to_vec())
}

/// The firmware's name, or what an empty version page means.
fn named(version: &Option<String>) -> &str {
    version.as_deref().unwrap_or("an install that did not finish")
}

/// The loader on the given port, which must already wait, or the one the running firmware starts.
fn loader_port(bus: &dyn Bus, port: Option<&str>) -> Result<String, Error> {
    match port {
        None => mouse::enter_loader(bus),
        Some(port) if mouse::waiting_loaders(bus)?.iter().any(|p| p == port) => Ok(port.to_owned()),
        Some(port) => Err(Error::Usb(format!("no loader waits on USB port {port}"))),
    }
}

fn settings_interface<'a>(bus: &'a dyn Bus, port: Option<&str>, timeout: Duration) -> Result<Box<dyn Device + 'a>, Error> {
    usb::wait(bus, Kind::Settings, port, timeout)
}

/// Our firmware on this interface, or an error that says what runs instead.
fn ours(hid: &dyn Device) -> Result<mouse::Identity, Error> {
    mouse::identity(hid).map_err(|_| {
        Error::Device("the mouse does not run our firmware (or runs one from before December 2026)".into())
    })
}

fn loader_session<T>(bus: &dyn Bus, port: &str, wait: u64, work: impl FnOnce(&mut Session) -> Result<T, Error>) -> Result<T, Error> {
    let loader = usb::wait(bus, Kind::Loader, Some(port), Duration::from_secs(wait))?;
    let mut session = Session::new(loader.as_ref());
    session.connect()?;
    let result = work(&mut session);
    session.reset()?;
    result
}

/// Which firmware the loader names, then back to it. A loader that already waits is only listed.
pub fn info(bus: &dyn Bus, log: Log) -> Result<String, Error> {
    let waiting = mouse::waiting_loaders(bus)?;
    if !waiting.is_empty() {
        for port in &waiting {
            log(&format!("A loader waits on USB port {port}; install or restore with --port {port}"));
        }
        return Ok(String::new());
    }
    let port = mouse::enter_loader(bus)?;
    let version = loader_session(bus, &port, 6, |s| s.identify())?;
    let version = named(&version).to_owned();
    log(&format!("HT32F52341 on USB port {port}, version page: {version}"));
    let hid = settings_interface(bus, Some(&port), Duration::from_secs(10))?;
    if let Ok(who) = mouse::identity(hid.as_ref()) {
        let mut parts: Vec<String> = who.parts.iter().map(|part| part.to_string()).collect();
        if who.own != 0 {
            parts.push(format!("the layout's own parts {:#04x}", who.own));
        }
        log(&format!("Layout {}, with {}", who.layout, if parts.is_empty() { "no extras".into() } else { parts.join(", ") }));
    }
    Ok(version)
}

/// One "PLY" request to our running firmware, for trying things out. The answer has all 64 bytes.
pub fn ask(bus: &dyn Bus, opcode: u8, data: &[u8]) -> Result<[u8; 64], Error> {
    if data.len() > 60 {
        return Err(Error::Image("a request takes up to 60 bytes after its opcode".into()));
    }
    let hid = settings_interface(bus, None, Duration::from_secs(2))?;
    ours(hid.as_ref())?;
    mouse::ask(hid.as_ref(), opcode, data)
}

/// All 64 KiB of flash and the 48 option bytes. Our firmware must run.
pub fn dump(bus: &dyn Bus, log: Log) -> Result<(Vec<u8>, Vec<u8>), Error> {
    let hid = settings_interface(bus, None, Duration::from_secs(2))?;
    ours(hid.as_ref())?;
    let mut shown = 0;
    let flash = mouse::read_memory(hid.as_ref(), 0, 0x10000, &mut |n| {
        if n * 10 / 0x10000 > shown {
            shown = n * 10 / 0x10000;
            log(&format!("{} %", shown * 10));
        }
    })?;
    let options = mouse::read_memory(hid.as_ref(), 0x1ff0_0000, 48, &mut |_| {})?;
    Ok((flash, options))
}

/// V108's settings area, if it still holds them. Our firmware must run.
pub fn backup(bus: &dyn Bus, log: Log) -> Result<Vec<u8>, Error> {
    let hid = settings_interface(bus, None, Duration::from_secs(2))?;
    ours(hid.as_ref())?;
    read_original_settings(hid.as_ref(), log)?.ok_or_else(|| Error::Device("the original's settings area is empty".into()))
}

/// The original's settings area, or None when it is empty. An error only when it cannot be read.
fn read_original_settings(hid: &dyn Device, log: Log) -> Result<Option<Vec<u8>>, Error> {
    log("Reading the original firmware's settings area");
    let area = mouse::read_memory(hid, ORIGINAL_SETTINGS, ORIGINAL_SETTINGS_SIZE, &mut |_| {})?;
    if area.iter().all(|&b| b == 0xff) || area.iter().all(|&b| b == 0) {
        return Ok(None);
    }
    if !holds_v108_settings(&area) {
        log("The area does not look like V108's; it is kept as it is");
    }
    Ok(Some(area))
}

/// Reads the original's settings area and keeps it. None if it is empty.
fn save_original_settings(hid: &dyn Device, backup: &mut Backup, log: Log) -> Result<Option<Vec<u8>>, Error> {
    let saved = match read_original_settings(hid, log) {
        Ok(Some(area)) => (backup.keep)(&area).map(|()| Some(area)).map_err(|e| format!("could not be saved: {e}")),
        Ok(None) => {
            log("The original's settings area is empty: nothing to save");
            Ok(None)
        }
        Err(e) => Err(format!("could not be read: {e}")),
    };
    match saved {
        Err(e) if backup.force => {
            log(&format!("The original's settings {e}; going on without them, as --force asks"));
            Ok(None)
        }
        saved => saved.map_err(|e| Error::Device(format!("the original's settings {e}"))),
    }
}

/// V108's name among the settings shows that they were there, not that no byte has changed since.
fn holds_v108_settings(area: &[u8]) -> bool {
    let name = (MARK - ORIGINAL_SETTINGS) as usize;
    &area[name..name + 4] == b"V108"
}

/// What every layout must pass after a new firmware starts: it answers, its sensor works, and it
/// sends nothing while the mouse rests.
fn check(bus: &dyn Bus, hid: &dyn Device, log: Log) -> Result<mouse::Identity, Error> {
    let who = ours(hid)?;
    log(&format!("Layout {} answers", who.layout));
    let sensor = mouse::sensor(hid)?;
    if sensor != (0x40, 0x0a) {
        return Err(Error::Device(format!("the sensor answered {:02x} {:02x}", sensor.0, sensor.1)));
    }
    log("The sensor works");
    for _ in 0..5 {
        let before = mouse::status(hid)?;
        bus.pause(Duration::from_millis(350));
        let after = mouse::status(hid)?;
        if after.ms == before.ms {
            return Err(Error::Device("the firmware does not run".into()));
        }
        let still = (before.x, before.y, before.wheel, before.buttons) == (after.x, after.y, after.wheel, after.buttons);
        if still {
            if after.sent != before.sent {
                return Err(Error::Device("the mouse sends reports while it rests".into()));
            }
            log("Silent at rest");
            return Ok(who);
        }
    }
    log("The mouse kept moving; silence at rest was not checked");
    Ok(who)
}

/// What install found and kept.
pub struct Installed {
    pub previous: String,
    /// V108's settings, read before our firmware replaced V108 for the first time.
    pub original_settings: Option<Vec<u8>>,
}

/// Installs a firmware. With a check build first: that one runs for 25 seconds, is checked, and
/// returns to the loader by itself, so a build that fails its checks never goes on. With a fallback,
/// a failed check installs the fallback instead. The check build must name this firmware, see
/// image::check_pair.
///
/// The original's settings survive in flash until an image is long enough to reach them, so they are
/// read and handed to `backup` in two cases. When the old firmware is not ours, the check build reads
/// them as the first thing it does; if that fails, nothing else goes on, the fallback neither. When an
/// image reaches them, our running firmware reads them before anything is erased; if it cannot, or
/// something else runs, nothing starts. `backup.force` goes on in all of these cases. Without a check
/// build nothing can be read, so that needs `backup.force` too over anything not ours.
pub fn install(
    bus: &dyn Bus,
    firmware: &[u8],
    check_build: Option<&[u8]>,
    fallback: Option<&[u8]>,
    port: Option<&str>,
    mut backup: Backup,
    log: Log,
) -> Result<Installed, Error> {
    validate(firmware)?;
    for raw in check_build.iter().chain(fallback.iter()) {
        validate(raw)?;
    }
    if let Some(check) = check_build {
        check_pair(check, firmware)?;
    }
    let reaches = [Some(firmware), check_build, fallback].into_iter().flatten().any(reaches_original_settings);
    let mut original_settings = None;
    let mut safe_to_reach = backup.force;
    if reaches && port.is_none() {
        // Nothing is left of them if the running firmware reaches them itself, or if their mark is
        // gone: what an earlier, larger image left there is not worth keeping as the original's.
        let running = settings_interface(bus, None, Duration::from_secs(2)).ok();
        if let Some((hid, who)) = running.and_then(|hid| ours(hid.as_ref()).ok().map(|who| (hid, who))) {
            // A mark that cannot be read counts as there: saving then says why it fails.
            let marked = mouse::read_memory(hid.as_ref(), MARK, 4, &mut |_| {}).map_or(true, |mark| mark == b"V108");
            if who.end <= ORIGINAL_SETTINGS && marked {
                original_settings = save_original_settings(hid.as_ref(), &mut backup, log)?;
            }
            safe_to_reach = true;
        }
    }
    let port = loader_port(bus, port)?;
    log(&format!("The loader waits on USB port {port}"));
    // Before anything is erased.
    let guard = |previous: &Option<String>| -> Result<(), Error> {
        if reaches && !safe_to_reach {
            return Err(Error::Image(format!(
                "the flash holds {}, and this firmware would write over the original's settings at 0xb800, which nothing can read and save now. Install a smaller firmware first, or add --force",
                named(previous)
            )));
        }
        Ok(())
    };
    let previous = match check_build {
        None => loader_session(bus, &port, 6, |s| {
            let previous = s.identify()?;
            guard(&previous)?;
            if !is_ours(&previous) && !backup.force {
                return Err(Error::Image(format!(
                    "the flash holds {}: without a check build the original's settings cannot be saved first. Install with the check build, or add --force",
                    named(&previous)
                )));
            }
            s.program(firmware, OURS, log)?;
            Ok(previous)
        })?,
        Some(trial) => {
            let previous = loader_session(bus, &port, 6, |s| {
                let previous = s.identify()?;
                guard(&previous)?;
                log(&format!("Now: {}. First the check build", named(&previous)));
                s.program(trial, CHECK, log)?;
                Ok(previous)
            })?;
            // A check build that reaches them has just written over them.
            let mut unsaved = !is_ours(&previous) && !reaches;
            let checked = (|| -> Result<(), Error> {
                let hid = settings_interface(bus, Some(&port), Duration::from_secs(10))?;
                // Before the checks: a build that fails them can often still read flash.
                if unsaved {
                    original_settings = save_original_settings(hid.as_ref(), &mut backup, log)?;
                    unsaved = false;
                }
                check(bus, hid.as_ref(), log)?;
                // Check builds restart in the loader on this request, or by themselves after 25 s.
                let _ = mouse::ask(hid.as_ref(), 0x7f, &[]);
                Ok(())
            })();
            if let (Err(e), true, false) = (&checked, unsaved, backup.force) {
                return Err(Error::Device(format!(
                    "{e}. The original's settings are not saved, so nothing else goes on and they stay in flash. The mouse returns to its loader within 25 seconds and waits there on USB port {port}: restore the original, or install again, with --port {port}; --force installs without saving them"
                )));
            }
            log("Waiting for the loader");
            let final_image = match (&checked, fallback) {
                (Ok(()), _) => firmware,
                (Err(_), Some(fallback)) => fallback,
                (Err(e), None) => {
                    return Err(Error::Device(format!(
                        "{e}. The mouse returns to its loader within 25 seconds and waits there on USB port {port}: install another firmware, or restore the original, with --port {port}"
                    )))
                }
            };
            loader_session(bus, &port, 32, |s| {
                let now = s.identify()?;
                if now.as_deref() != Some(CHECK) {
                    return Err(Error::Device(format!("expected the check build, found {}", named(&now))));
                }
                s.program(final_image, OURS, log)
            })?;
            if let Err(e) = checked {
                return Err(Error::Device(format!("{e}. The fallback is installed instead")));
            }
            previous
        }
    };
    let hid = settings_interface(bus, Some(&port), Duration::from_secs(10))?;
    let who = ours(hid.as_ref())?;
    log(&format!("Installed: layout {}", who.layout));
    Ok(Installed { previous: named(&previous).to_owned(), original_settings })
}

/// What restore does with the original's settings area.
pub enum Settings<'a> {
    /// Leave it. Refused if our firmware runs and either reaches the area or finds no V108 settings.
    Keep,
    /// Write these back, saved by install or backup, and read them again before V108 goes on.
    Write(&'a [u8]),
    /// Erase it, so that V108 starts without settings. Not yet tried on a mouse.
    Clear,
}

/// Puts the original firmware back.
pub fn restore(bus: &dyn Bus, original: &Original, settings: Settings, port: Option<&str>, log: Log) -> Result<(), Error> {
    // What runs now, if it is ours: only then can the area be read and checked.
    let mut running = match port {
        Some(_) => None,
        None => settings_interface(bus, None, Duration::from_secs(2)).ok().and_then(|hid| ours(hid.as_ref()).ok().map(|who| (hid, who))),
    };
    let end = running.as_ref().map(|(_, who)| who.end);
    match (&settings, end) {
        (Settings::Write(area), Some(end)) => {
            if area.len() != ORIGINAL_SETTINGS_SIZE {
                return Err(Error::Image(format!("saved settings must be {ORIGINAL_SETTINGS_SIZE} bytes")));
            }
            // The write erases the page before the area too; the running firmware must not be there.
            let lead_page = ORIGINAL_SETTINGS - 512;
            if end == 0 || end > lead_page {
                return Err(Error::Device("the running firmware reaches 0xb600, which writing the settings would erase".into()));
            }
            running.take();
            let port = loader_port(bus, None)?;
            loader_session(bus, &port, 6, |s| {
                s.identify()?;
                s.program_area(ORIGINAL_SETTINGS, area, log)
            })?;
            let hid = settings_interface(bus, Some(&port), Duration::from_secs(10))?;
            if read_original_settings(hid.as_ref(), log).ok().flatten().as_deref() != Some(*area) {
                return Err(Error::Device("the settings did not read back the same; the original was not installed".into()));
            }
            log("Settings written back and read again");
        }
        (Settings::Write(_), None) => {
            return Err(Error::Device("settings can only be written back while our firmware runs".into()));
        }
        (Settings::Keep, Some(_)) => {
            let (hid, _) = running.as_ref().unwrap();
            let area = mouse::read_memory(hid.as_ref(), ORIGINAL_SETTINGS, ORIGINAL_SETTINGS_SIZE, &mut |_| {})?;
            if end > Some(ORIGINAL_SETTINGS) || !holds_v108_settings(&area) {
                return Err(Error::Device(
                    "the original's settings area no longer holds V108's settings. Give saved ones with --settings, or erase the area with --clear-settings".into(),
                ));
            }
            log("The settings area still has V108's mark and stays as it is. If a firmware over 35 KB was ever installed, saved ones with --settings are safer");
        }
        (Settings::Keep, None) => log("The settings area stays as it is"),
        (Settings::Clear, _) => {}
    }
    running.take();
    let port = loader_port(bus, port)?;
    loader_session(bus, &port, 6, |s| {
        log(&format!("Now: {}", named(&s.identify()?)));
        if matches!(settings, Settings::Clear) {
            log("Erasing the original's settings area");
            s.erase_area(ORIGINAL_SETTINGS, ORIGINAL_SETTINGS_SIZE)?;
        }
        s.program(&original.raw, &original.version, log)
    })?;
    settings_interface(bus, Some(&port), Duration::from_secs(10))?;
    log(&format!("{} runs again", original.version));
    Ok(())
}

/// Programs a loader that already waits on this USB port, as after a failed check.
pub fn recover(bus: &dyn Bus, firmware: &[u8], version: &str, port: &str, log: Log) -> Result<(), Error> {
    validate(firmware)?;
    loader_session(bus, port, 6, |s| {
        log(&format!("Now: {}", named(&s.identify()?)));
        s.program(firmware, version, log)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_settings_file_comes_back_whole_or_not_at_all() {
        let area: Vec<u8> = (0..ORIGINAL_SETTINGS_SIZE).map(|i| (i * 7) as u8).collect();
        let file = settings_file(&area);
        assert_eq!(settings_from_file(&file).unwrap(), area);
        let mut flipped = file.clone();
        flipped[3000] ^= 1;
        assert!(settings_from_file(&flipped).unwrap_err().to_string().contains("damaged"));
        assert!(settings_from_file(&file[..file.len() - 1]).unwrap_err().to_string().contains("cut off"));
        assert!(settings_from_file(&area).unwrap_err().to_string().contains("bare copy"));
        assert!(settings_from_file(b"hello").unwrap_err().to_string().contains("not a settings file"));
    }
}

