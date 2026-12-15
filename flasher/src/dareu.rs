//! V108 from what DAREU publishes: the zip, the installer inside it, or the updater the installer
//! carries. Only the known files are accepted, by their SHA-256. Nothing is run.

use crate::image::{hex, original, sha256, Original, UPDATER_SHA};
use crate::Error;

const INSTALLER: &str = "A970 Mouse_20221031.exe";
const INSTALLER_SHA: &str = "0c995a435c7281574736492933994a9bb885c89e6da807ab3d7b28833e38f39b";
/// The installer is Inno Setup 5.5.7 with one solid LZMA block. 3337.exe is this range of it.
const BLOCK_AT: usize = 0x1ec09;
const UPDATER_AT: (usize, usize) = (3_174_398, 380_748);

/// V108 from any of the three files.
pub fn v108(file: &[u8]) -> Result<Original, Error> {
    if file.starts_with(b"PK\x03\x04") {
        return v108(&unzip(file, INSTALLER)?);
    }
    match hex(&sha256(file)).as_str() {
        INSTALLER_SHA => original(&updater_from_installer(file)?),
        UPDATER_SHA => original(file),
        _ => Err(Error::Image(format!(
            "not a file from DAREU's A970 package. Expected DAREU_A970_Mouse_20221031.zip, {INSTALLER} or 3337.exe"
        ))),
    }
}

fn updater_from_installer(installer: &[u8]) -> Result<Vec<u8>, Error> {
    let (start, size) = UPDATER_AT;
    // A raw LZMA1 stream: lc 3, lp 0, pb 2, an 8 MiB dictionary. lzma-rs wants these five bytes first.
    let mut stream = vec![93, 0x00, 0x00, 0x80, 0x00];
    stream.extend_from_slice(&installer[BLOCK_AT..]);
    let options = lzma_rs::decompress::Options {
        unpacked_size: lzma_rs::decompress::UnpackedSize::UseProvided(Some((start + size) as u64)),
        ..Default::default()
    };
    let mut blob = Vec::new();
    lzma_rs::lzma_decompress_with_options(&mut &stream[..], &mut blob, &options)
        .map_err(|e| Error::Image(format!("the installer did not unpack: {e}")))?;
    if blob.len() < start + size {
        return Err(Error::Image("the installer is shorter than expected".into()));
    }
    let updater = unfilter(&blob[start..start + size]);
    if hex(&sha256(&updater)) != UPDATER_SHA {
        return Err(Error::Image("the updater inside the installer is not the expected one".into()));
    }
    Ok(updater)
}

/// Undoes Inno Setup's x86 call and jump filter, as innoextract's inno_exe_decoder_5200 does.
fn unfilter(data: &[u8]) -> Vec<u8> {
    const BLOCK: usize = 0x10000;
    let mut out = Vec::with_capacity(data.len());
    let (mut i, mut offset) = (0, 0usize);
    while i < data.len() {
        let b = data[i];
        i += 1;
        offset += 1;
        out.push(b);
        if b != 0xe8 && b != 0xe9 {
            continue;
        }
        if BLOCK - ((offset - 1) % BLOCK) < 5 {
            continue; // the instruction spans a block boundary
        }
        if i + 4 > data.len() {
            out.extend_from_slice(&data[i..]);
            break;
        }
        let mut word = [data[i], data[i + 1], data[i + 2], data[i + 3]];
        i += 4;
        offset += 4;
        if word[3] == 0 || word[3] == 0xff {
            let address = (offset & 0xff_ffff) as u32;
            let relative = (u32::from_le_bytes([word[0], word[1], word[2], 0])).wrapping_sub(address);
            word[0] = relative as u8;
            word[1] = (relative >> 8) as u8;
            word[2] = (relative >> 16) as u8;
            if relative & 0x80_0000 != 0 {
                word[3] = !word[3];
            }
        }
        out.extend_from_slice(&word);
    }
    out
}

/// One file from a zip archive, through its central directory.
fn unzip(archive: &[u8], name: &str) -> Result<Vec<u8>, Error> {
    let bad = || Error::Image(format!("the zip holds no {name}"));
    let u16_at = |at: usize| archive.get(at..at + 2).map(|b| u16::from_le_bytes([b[0], b[1]]) as usize);
    let u32_at = |at: usize| archive.get(at..at + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap()) as usize);
    let end = (0..archive.len().saturating_sub(21)).rev().find(|&at| archive[at..].starts_with(b"PK\x05\x06")).ok_or_else(bad)?;
    let (count, mut at) = (u16_at(end + 10).ok_or_else(bad)?, u32_at(end + 16).ok_or_else(bad)?);
    for _ in 0..count {
        if !archive.get(at..).is_some_and(|rest| rest.starts_with(b"PK\x01\x02")) {
            return Err(bad());
        }
        let method = u16_at(at + 10).ok_or_else(bad)?;
        let (packed, size) = (u32_at(at + 20).ok_or_else(bad)?, u32_at(at + 24).ok_or_else(bad)?);
        let lengths = (u16_at(at + 28).ok_or_else(bad)?, u16_at(at + 30).ok_or_else(bad)?, u16_at(at + 32).ok_or_else(bad)?);
        let local = u32_at(at + 42).ok_or_else(bad)?;
        let entry = archive.get(at + 46..at + 46 + lengths.0).ok_or_else(bad)?;
        at += 46 + lengths.0 + lengths.1 + lengths.2;
        if entry != name.as_bytes() {
            continue;
        }
        let data_at = local + 30 + u16_at(local + 26).ok_or_else(bad)? + u16_at(local + 28).ok_or_else(bad)?;
        let data = archive.get(data_at..data_at + packed).ok_or_else(bad)?;
        let file = match method {
            0 => data.to_vec(),
            8 => miniz_oxide::inflate::decompress_to_vec_with_limit(data, size)
                .map_err(|_| Error::Image(format!("{name} in the zip did not unpack")))?,
            _ => return Err(Error::Image(format!("{name} in the zip uses compression {method}"))),
        };
        return if file.len() == size { Ok(file) } else { Err(bad()) };
    }
    Err(bad())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A file of DAREU's package, when A970_DAREU names a folder that has it in official/.
    fn local(name: &str) -> Option<Vec<u8>> {
        std::fs::read(std::path::Path::new(&std::env::var_os("A970_DAREU")?).join("official").join(name)).ok()
    }

    /// With DAREU's package, as downloaded.
    #[test]
    fn v108_from_the_zip_and_the_installer() {
        let Some(zip) = local("DAREU_A970_Mouse_20221031.zip") else { return };
        let from_zip = v108(&zip).unwrap();
        assert_eq!((from_zip.raw.len(), from_zip.version.as_str()), (26276, "V108"));
        let installer = local(INSTALLER).unwrap();
        assert_eq!(v108(&installer).unwrap().raw, from_zip.raw);
        assert!(v108(&installer[..1000]).is_err());
    }

    #[test]
    fn filtered_calls_come_back() {
        // e8 followed by an absolute target becomes the original relative one.
        let filtered = [0x90, 0xe8, 0x10, 0x00, 0x00, 0x00, 0x90];
        assert_eq!(unfilter(&filtered), [0x90, 0xe8, 0x0a, 0x00, 0x00, 0x00, 0x90]); // 0x10 - 6
    }
}
