//! Our firmware's side: "PLY" packets on the settings interface, described in docs/board.md.
//! The original firmware does not answer them.

use crate::loader::Session;
use crate::usb::{self, Bus, Device, Kind};
use crate::Error;
use std::time::{Duration, Instant};

/// One request and its reply, which keeps the four header bytes. Packets streamed meanwhile are
/// skipped.
pub fn ask(hid: &dyn Device, opcode: u8, data: &[u8]) -> Result<[u8; 64], Error> {
    let mut msg = [0u8; 64];
    msg[..4].copy_from_slice(&[b'P', b'L', b'Y', opcode]);
    msg[4..4 + data.len()].copy_from_slice(data);
    // The firmware drops a request while another program's reply still waits; one more try.
    for _ in 0..2 {
        hid.drain()?;
        hid.send(&msg)?;
        let end = Instant::now() + Duration::from_millis(600);
        while Instant::now() < end {
            if let Some(reply) = hid.read(Duration::from_millis(50))? {
                if reply[..4] == msg[..4] {
                    return Ok(reply);
                }
            }
        }
    }
    Err(Error::Device(format!("no answer to opcode {opcode}: is our firmware running?")))
}

pub struct Identity {
    pub layout: String,
    pub parts: Vec<&'static str>,
    /// Bits of byte 8 that the layout sets, with its own meanings.
    pub own: u8,
    /// Where the running image ends in flash.
    pub end: u32,
}

/// Bits of byte 8 that the core sets. The layout's layout_parts() sets the others.
const PARTS: [(u8, &str); 3] = [(4, "wheel log"), (16, "wheel filter"), (32, "smooth scrolling")];

/// Opcode 26: the layout and the features of the firmware that runs.
pub fn identity(hid: &dyn Device) -> Result<Identity, Error> {
    let r = ask(hid, 26, &[])?;
    let end = r[9..33].iter().position(|&b| b == 0).unwrap_or(24);
    let layout = String::from_utf8_lossy(&r[9..9 + end]).into_owned();
    let parts = PARTS.iter().filter(|(bit, _)| r[8] & bit != 0).map(|(_, name)| *name).collect();
    let own = PARTS.iter().fold(r[8], |bits, (bit, _)| bits & !bit);
    let end = u32::from_le_bytes(r[40..44].try_into().unwrap());
    Ok(Identity { layout, parts, own, end })
}

/// Opcode 24: flash from 0 to 0xffff, or the 48 option bytes at 0x1ff00000. Writes nothing.
pub fn read_memory(hid: &dyn Device, at: u32, length: usize, progress: &mut dyn FnMut(usize)) -> Result<Vec<u8>, Error> {
    let mut data = Vec::with_capacity(length);
    while data.len() < length {
        let part = (length - data.len()).min(48);
        let mut request = (at + data.len() as u32).to_le_bytes().to_vec();
        request.push(part as u8);
        let r = ask(hid, 24, &request)?;
        if r[9] != 0 {
            return Err(Error::Device(format!("the mouse would not read {:#x}", at as usize + data.len())));
        }
        data.extend_from_slice(&r[16..16 + part]);
        progress(data.len());
    }
    Ok(data)
}

/// Opcode 3: the sensor's product and program IDs, 0x40 and 0x0a when it tracks.
pub fn sensor(hid: &dyn Device) -> Result<(u8, u8), Error> {
    let r = ask(hid, 3, &[2, 0x00, 0x2a])?;
    Ok((r[7], r[8]))
}

/// The firmware's status report: counters that show whether it runs and sends.
pub struct Status {
    pub ms: u32,
    pub sent: u32,
    pub x: i32,
    pub y: i32,
    pub wheel: i32,
    pub buttons: u8,
}

pub fn status(hid: &dyn Device) -> Result<Status, Error> {
    let r = hid.input_report()?;
    let word = |at: usize| u32::from_le_bytes(r[at..at + 4].try_into().unwrap());
    Ok(Status { ms: word(8), sent: word(12), x: word(24) as i32, y: word(28) as i32, wheel: word(32) as i32, buttons: r[4] })
}

/// USB ports where a loader waits now.
pub fn waiting_loaders(bus: &dyn Bus) -> Result<Vec<String>, Error> {
    bus.present(Kind::Loader)
}

/// Restarts the running firmware, ours or the original, in its loader. Returns the USB port.
pub fn enter_loader(bus: &dyn Bus) -> Result<String, Error> {
    if !bus.present(Kind::Loader)?.is_empty() {
        return Err(Error::Usb("a loader is already waiting: give its port with --port (a970 info lists it), or unplug other Holtek devices".into()));
    }
    let entry = usb::wait(bus, Kind::Entry, None, Duration::from_secs(3))?;
    let port = entry.port().to_owned();
    Session::new(entry.as_ref()).reset()?;
    drop(entry);
    usb::wait(bus, Kind::Loader, Some(&port), Duration::from_secs(6))?;
    bus.pause(Duration::from_millis(250));
    Ok(port)
}
