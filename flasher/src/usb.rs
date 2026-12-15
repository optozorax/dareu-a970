//! The mouse's interfaces and the loader, through hidapi, and the USB port each sits on. Several
//! products share the loader's IDs, so a loader counts only on the port where the mouse was.

use crate::Error;
use hidapi::{HidApi, HidDevice};
use std::time::{Duration, Instant};

const MOUSE: (u16, u16) = (0x260d, 0x1059);
const LOADER: (u16, u16) = (0x04d9, 0xa246);
/// MI_02's usage page: the original firmware's and our default layout's, and that of our other builds.
const SETTINGS_PAGES: [u16; 2] = [0xff01, 0xff4d];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// MI_02, our firmware's vendor interface, also the original's settings interface.
    Settings,
    /// MI_03, where the firmware takes the request to restart in the loader.
    Entry,
    /// The Holtek loader, 04D9:A246.
    Loader,
}

impl Kind {
    fn matches(self, info: &hidapi::DeviceInfo) -> bool {
        self.fits((info.vendor_id(), info.product_id()), info.interface_number(), info.usage_page())
    }

    fn fits(self, ids: (u16, u16), interface: i32, page: u16) -> bool {
        match self {
            Kind::Settings => ids == MOUSE && interface == 2 && SETTINGS_PAGES.contains(&page),
            Kind::Entry => ids == MOUSE && interface == 3 && page == 0xff00,
            Kind::Loader => ids == LOADER && page == 0xff00,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Kind::Settings => "the mouse (260D:1059)",
            Kind::Entry => "the mouse's loader entry (260D:1059)",
            Kind::Loader => "the loader (04D9:A246)",
        }
    }
}

fn usb_error(e: hidapi::HidError) -> Error {
    Error::Usb(e.to_string())
}

/// A device that moves 64-byte reports: the real one, or the simulator in the tests.
pub trait Device {
    fn port(&self) -> &str;
    /// One 64-byte output report.
    fn send(&self, data: &[u8; 64]) -> Result<(), Error>;
    /// The next 64-byte input report, or None after the timeout.
    fn read(&self, timeout: Duration) -> Result<Option<[u8; 64]>, Error>;
    /// The 64-byte input report read through the control endpoint (GET_REPORT).
    fn input_report(&self) -> Result<[u8; 64], Error>;
    /// Throws away input reports that are already waiting.
    fn drain(&self) -> Result<(), Error> {
        while self.read(Duration::ZERO)?.is_some() {}
        Ok(())
    }
}

/// Where devices come from: USB, or the simulator in the tests.
pub trait Bus {
    /// USB ports of the devices of this kind present now.
    fn present(&self, kind: Kind) -> Result<Vec<String>, Error>;
    fn open(&self, kind: Kind, port: &str) -> Result<Box<dyn Device + '_>, Error>;
    fn pause(&self, time: Duration) {
        std::thread::sleep(time);
    }
    /// The clock for timeouts: the real one, or the simulator's, which its pauses move on.
    fn now(&self) -> Duration {
        static START: std::sync::OnceLock<Instant> = std::sync::OnceLock::new();
        START.get_or_init(Instant::now).elapsed()
    }
}

/// The real USB, through hidapi.
pub struct System;

fn paths(kind: Kind) -> Result<Vec<(std::ffi::CString, String)>, Error> {
    let api = HidApi::new().map_err(usb_error)?;
    let mut found = Vec::new();
    for info in api.device_list().filter(|info| kind.matches(info)) {
        let port = port_of(info.path().to_str().unwrap_or_default())?;
        found.push((info.path().to_owned(), port));
    }
    Ok(found)
}

impl Bus for System {
    fn present(&self, kind: Kind) -> Result<Vec<String>, Error> {
        Ok(paths(kind)?.into_iter().map(|(_, port)| port).collect())
    }

    fn open(&self, kind: Kind, port: &str) -> Result<Box<dyn Device + '_>, Error> {
        let (path, port) = paths(kind)?
            .into_iter()
            .find(|(_, p)| p == port)
            .ok_or_else(|| Error::Usb(format!("{} is gone", kind.name())))?;
        let api = HidApi::new().map_err(usb_error)?;
        let device = api.open_path(&path).map_err(usb_error)?;
        Ok(Box::new(Hid {
            device,
            #[cfg(windows)]
            control: windows_input::Control::open(&path)?,
            port,
        }))
    }
}

pub struct Hid {
    device: HidDevice,
    #[cfg(windows)]
    control: windows_input::Control,
    port: String,
}

/// Waits for exactly one device of this kind, on this port if one is given.
pub fn wait<'a>(bus: &'a dyn Bus, kind: Kind, port: Option<&str>, timeout: Duration) -> Result<Box<dyn Device + 'a>, Error> {
    let end = bus.now() + timeout;
    loop {
        let found = bus.present(kind)?;
        let mine: Vec<&String> = found.iter().filter(|p| port.is_none_or(|want| want == p.as_str())).collect();
        if mine.len() > 1 {
            return Err(Error::Usb(format!("more than one {} is connected", kind.name())));
        }
        if let Some(port) = mine.first() {
            return bus.open(kind, port);
        }
        if bus.now() >= end {
            let elsewhere = if found.is_empty() { "" } else { " on the same USB port" };
            return Err(Error::Usb(format!("{} did not appear{elsewhere}", kind.name())));
        }
        bus.pause(Duration::from_millis(50));
    }
}

impl Device for Hid {
    fn port(&self) -> &str {
        &self.port
    }

    fn send(&self, data: &[u8; 64]) -> Result<(), Error> {
        let mut report = [0u8; 65];
        report[1..].copy_from_slice(data);
        match self.device.write(&report).map_err(usb_error)? {
            65 | 64 => Ok(()),
            n => Err(Error::Usb(format!("short write of {n} bytes"))),
        }
    }

    fn read(&self, timeout: Duration) -> Result<Option<[u8; 64]>, Error> {
        let mut report = [0u8; 65];
        let n = self.device.read_timeout(&mut report, timeout.as_millis() as i32).map_err(usb_error)?;
        // Without report IDs hidapi leaves out the leading zero.
        match n {
            0 => Ok(None),
            64 => Ok(Some(report[..64].try_into().unwrap())),
            65 if report[0] == 0 => Ok(Some(report[1..].try_into().unwrap())),
            _ => Err(Error::Usb(format!("unexpected input report of {n} bytes"))),
        }
    }

    fn input_report(&self) -> Result<[u8; 64], Error> {
        let mut report = [0u8; 65];
        #[cfg(windows)]
        let n = self.control.input_report(&mut report)?;
        #[cfg(not(windows))]
        let n = self.device.get_input_report(&mut report).map_err(usb_error)?;
        match n {
            65 => Ok(report[1..].try_into().unwrap()),
            64 => Ok(report[..64].try_into().unwrap()),
            _ => Err(Error::Usb(format!("unexpected input report of {n} bytes"))),
        }
    }
}

impl Hid {
    pub fn set_feature(&self, data: &[u8; 8]) -> Result<(), Error> {
        let mut report = [0u8; 9];
        report[1..].copy_from_slice(data);
        self.device.send_feature_report(&report).map_err(usb_error)
    }

    pub fn feature(&self) -> Result<[u8; 8], Error> {
        let mut report = [0u8; 9];
        let n = self.device.get_feature_report(&mut report).map_err(usb_error)?;
        match n {
            9 => Ok(report[1..].try_into().unwrap()),
            8 => Ok(report[..8].try_into().unwrap()),
            _ => Err(Error::Usb(format!("unexpected feature report of {n} bytes"))),
        }
    }
}

/// hidapi's Windows backend cannot read an input report through the control endpoint, which is
/// how the loader reports its status. A second handle to the same device does it.
#[cfg(windows)]
mod windows_input {
    use crate::Error;
    use windows_sys::Win32::Devices::HumanInterfaceDevice::HidD_GetInputReport;
    use windows_sys::Win32::Foundation::{CloseHandle, GENERIC_READ, GENERIC_WRITE, HANDLE, INVALID_HANDLE_VALUE};
    use windows_sys::Win32::Storage::FileSystem::{CreateFileW, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING};

    pub struct Control(HANDLE);

    impl Control {
        pub fn open(path: &std::ffi::CStr) -> Result<Self, Error> {
            let wide: Vec<u16> = path.to_string_lossy().encode_utf16().chain([0]).collect();
            // SAFETY: the name lives through the call; the handle is closed in Drop.
            let handle = unsafe {
                CreateFileW(wide.as_ptr(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            std::ptr::null(), OPEN_EXISTING, 0, std::ptr::null_mut())
            };
            if handle == INVALID_HANDLE_VALUE {
                return Err(Error::Usb(format!("cannot open the device: {}", std::io::Error::last_os_error())));
            }
            Ok(Control(handle))
        }

        pub fn input_report(&self, report: &mut [u8; 65]) -> Result<usize, Error> {
            report[0] = 0;
            // SAFETY: the buffer's length is passed along.
            let ok = unsafe { HidD_GetInputReport(self.0, report.as_mut_ptr().cast(), report.len() as u32) };
            if !ok {
                return Err(Error::Usb(format!("no input report: {}", std::io::Error::last_os_error())));
            }
            Ok(report.len())
        }
    }

    impl Drop for Control {
        fn drop(&mut self) {
            // SAFETY: the handle came from CreateFileW and is closed once.
            unsafe { CloseHandle(self.0) };
        }
    }
}

/// The mouse and its loader have different IDs but sit on the same USB port. On Windows that is
/// the instance part of the USB parent's device ID.
#[cfg(windows)]
pub fn port_of(path: &str) -> Result<String, Error> {
    use windows_sys::Win32::Devices::DeviceAndDriverInstallation::{
        CM_Get_Device_IDW, CM_Get_Parent, CM_Locate_DevNodeW, CR_SUCCESS,
    };
    // \\?\HID#VID_260D&PID_1059&MI_02#7&...&0000#{guid} -> HID\VID_260D&PID_1059&MI_02\7&...&0000
    let inner = path.get(4..).unwrap_or_default();
    let instance = inner.rsplit_once('#').map_or(inner, |(head, _)| head).replace('#', "\\");
    let wide: Vec<u16> = instance.encode_utf16().chain([0]).collect();
    let mut node = 0u32;
    // SAFETY: both buffers live through the calls, and their lengths are passed.
    unsafe {
        if CM_Locate_DevNodeW(&mut node, wide.as_ptr(), 0) != CR_SUCCESS {
            return Err(Error::Usb(format!("no device node for {instance}")));
        }
        let mut buffer = [0u16; 512];
        for _ in 0..4 {
            let mut up = 0u32;
            if CM_Get_Parent(&mut up, node, 0) != CR_SUCCESS
                || CM_Get_Device_IDW(up, buffer.as_mut_ptr(), buffer.len() as u32, 0) != CR_SUCCESS
            {
                return Err(Error::Usb("could not find the USB parent".into()));
            }
            node = up;
            let end = buffer.iter().position(|&c| c == 0).unwrap_or(buffer.len());
            let id = String::from_utf16_lossy(&buffer[..end]).to_lowercase();
            let mut parts = id.splitn(3, '\\');
            let (bus, hardware, port) = (parts.next(), parts.next(), parts.next());
            if bus == Some("usb") && matches!(hardware, Some("vid_260d&pid_1059" | "vid_04d9&pid_a246")) {
                return Ok(port.unwrap_or_default().to_owned());
            }
        }
    }
    Err(Error::Usb("the device has no A970 USB parent".into()))
}

/// On Linux the hidraw node's sysfs path holds the port: .../usb1/1-2/1-2:1.2/0003:260D:1059.0004
#[cfg(target_os = "linux")]
pub fn port_of(path: &str) -> Result<String, Error> {
    let node = path.rsplit('/').next().unwrap_or_default();
    let device = std::fs::canonicalize(format!("/sys/class/hidraw/{node}/device"))
        .map_err(|e| Error::Usb(format!("{node}: {e}")))?;
    let interface = device
        .iter()
        .filter_map(|part| part.to_str())
        .find(|part| part.contains(':') && part.split(':').next().is_some_and(|p| p.contains('-')))
        .ok_or_else(|| Error::Usb(format!("{node} is not on USB")))?;
    Ok(interface.split(':').next().unwrap().to_owned())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn settings_on_either_page_and_nothing_else() {
        assert!(Kind::Settings.fits(MOUSE, 2, 0xff01));
        assert!(Kind::Settings.fits(MOUSE, 2, 0xff4d));
        assert!(!Kind::Settings.fits(MOUSE, 2, 0xff02));
        assert!(!Kind::Settings.fits(MOUSE, 1, 0xff4d));
        assert!(!Kind::Settings.fits(LOADER, 2, 0xff01));
        assert!(Kind::Entry.fits(MOUSE, 3, 0xff00) && !Kind::Entry.fits(MOUSE, 3, 0xff4d));
        assert!(Kind::Loader.fits(LOADER, 0, 0xff00) && !Kind::Loader.fits(MOUSE, 3, 0xff00));
    }
}
