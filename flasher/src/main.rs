//! a970: install firmware on the wired DAREU A970, read its flash, and restore the original.

use a970_flash::{dareu, flows, image, usb, Error};
use std::path::{Path, PathBuf};
use std::process::ExitCode;

const HELP: &str = "\
a970: firmware for the wired DAREU A970 mouse (USB 260D:1059)

  a970 info                         which firmware runs; restarts the mouse once
  a970 install FIRMWARE.bin         install, after a 25-second check with FIRMWARE-check.bin,
       [--check FILE] [--fallback FILE] which must have been built with it. If the check fails,
       [--no-check] [--port PORT]   FALLBACK goes on instead. The original's settings are saved
       [--force]                    before anything can destroy them; if they cannot be, nothing
                                    goes on, unless with --force. Over anything not ours,
                                    --no-check needs --force
  a970 restore DAREU-FILE           put the original firmware V108 back. DAREU-FILE is
       [--settings FILE]            DAREU_A970_Mouse_20221031.zip from dareu.com, the installer
       [--clear-settings]           inside it, or its updater 3337.exe
       [--port PORT]
  a970 dump FILE                    save all 64 KiB of flash; needs our firmware
  a970 backup FILE                  save the original's settings area; needs our firmware.
                                    restore --settings takes files that install or backup saved
  a970 recover FIRMWARE.bin --port PORT
                                    program a loader that already waits on this USB port
  a970 ask OPCODE [BYTE...]         send one request to our firmware and print the 64 bytes it
                                    answers. docs/board.md lists them. Numbers: 24 or 0x18

install, restore and recover only check their files unless --write is given.
Use one A970 at a time, plugged in directly.
";

struct Args {
    words: Vec<String>,
    options: Vec<(String, Option<String>)>,
}

impl Args {
    fn parse() -> Result<Args, Error> {
        let (mut words, mut options) = (Vec::new(), Vec::new());
        let mut all = std::env::args().skip(1);
        while let Some(arg) = all.next() {
            if let Some(name) = arg.strip_prefix("--") {
                let value = match name {
                    "check" | "fallback" | "settings" | "port" | "version" => {
                        Some(all.next().ok_or_else(|| Error::Image(format!("--{name} needs a value")))?)
                    }
                    "write" | "no-check" | "clear-settings" | "force" | "help" => None,
                    _ => return Err(Error::Image(format!("unknown option --{name}"))),
                };
                options.push((name.to_owned(), value));
            } else {
                words.push(arg);
            }
        }
        Ok(Args { words, options })
    }

    fn flag(&self, name: &str) -> bool {
        self.options.iter().any(|(n, _)| n == name)
    }

    fn value(&self, name: &str) -> Option<&str> {
        self.options.iter().find(|(n, _)| n == name).and_then(|(_, v)| v.as_deref())
    }

    fn file(&self, index: usize) -> Result<PathBuf, Error> {
        self.words.get(index).map(PathBuf::from).ok_or_else(|| Error::Image("a file name is missing".into()))
    }
}

fn read(path: &Path) -> Result<Vec<u8>, Error> {
    std::fs::read(path).map_err(|e| Error::Image(format!("{}: {e}", path.display())))
}

/// Never writes over a file that exists.
fn save(path: &Path, data: &[u8]) -> Result<(), Error> {
    use std::io::Write;
    let mut file = std::fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(path)
        .map_err(|e| Error::Image(format!("{}: {e}", path.display())))?;
    file.write_all(data).map_err(|e| Error::Image(format!("{}: {e}", path.display())))
}

fn firmware(path: &Path) -> Result<Vec<u8>, Error> {
    let raw = read(path)?;
    image::validate(&raw).map_err(|e| Error::Image(format!("{}: {e}", path.display())))?;
    println!("{}: {} bytes, digest {:04x}", path.display(), raw.len(), image::digest(&raw));
    Ok(raw)
}

/// FIRMWARE.bin -> FIRMWARE-check.bin, the timed build of the same layout.
fn check_name(path: &Path) -> PathBuf {
    let stem = path.file_stem().and_then(|s| s.to_str()).unwrap_or("firmware");
    path.with_file_name(format!("{stem}-check.bin"))
}

/// 24 or 0x18.
fn byte(word: &str) -> Result<u8, Error> {
    let number = match word.strip_prefix("0x") {
        Some(hex) => u8::from_str_radix(hex, 16),
        None => word.parse(),
    };
    number.map_err(|_| Error::Image(format!("{word}: expected a number from 0 to 255, or 0x00 to 0xff")))
}

fn run(args: &Args) -> Result<(), Error> {
    let mut log = |line: &str| println!("{line}");
    let write = args.flag("write");
    match args.words.first().map(String::as_str) {
        Some("info") => {
            flows::info(&usb::System, &mut log)?;
        }
        Some("dump") => {
            let path = args.file(1)?;
            let (flash, options) = flows::dump(&usb::System, &mut log)?;
            save(&path, &flash)?;
            save(&path.with_extension("options.bin"), &options)?;
            println!("Saved {} and its option bytes", path.display());
        }
        Some("backup") => {
            let path = args.file(1)?;
            save(&path, &flows::settings_file(&flows::backup(&usb::System, &mut log)?))?;
            println!("Saved the original's settings in {}", path.display());
        }
        Some("install") => {
            let path = args.file(1)?;
            let raw = firmware(&path)?;
            let check = match (args.value("check"), args.flag("no-check")) {
                (_, true) => None,
                (Some(given), _) => Some(firmware(Path::new(given))?),
                (None, false) => Some(firmware(&check_name(&path)).map_err(|e| {
                    Error::Image(format!("{e}\nThe check build goes with the firmware; --no-check installs without it"))
                })?),
            };
            let fallback = args.value("fallback").map(|f| firmware(Path::new(f))).transpose()?;
            if let Some(check) = &check {
                image::check_pair(check, &raw)?;
                println!("The check build is whole and was made with this firmware");
            }
            if flows::reaches_original_settings(&raw) {
                println!("This firmware is large enough to write over the original's settings area, which is saved first.");
            }
            if !write {
                println!("Files checked. Add --write to install.");
                return Ok(());
            }
            // Saved as soon as they are read, before the new firmware goes on.
            let path = PathBuf::from("a970-original-settings.bin");
            let mut keep = |area: &[u8]| -> Result<(), Error> {
                let file = flows::settings_file(area);
                match std::fs::read(&path) {
                    Ok(old) if old == file => return Ok(()),
                    Ok(_) => return Err(Error::Image(format!("{} holds other settings, perhaps the better ones: keep it, and move it away before you go on", path.display()))),
                    Err(_) => {}
                }
                save(&path, &file)?;
                println!("Saved the original's settings in {}; restore --settings puts them back", path.display());
                Ok(())
            };
            let backup = flows::Backup { keep: &mut keep, force: args.flag("force") };
            flows::install(&usb::System, &raw, check.as_deref(), fallback.as_deref(), args.value("port"), backup, &mut log)?;
        }
        Some("restore") => {
            let path = args.file(1)?;
            let original = dareu::v108(&read(&path)?)?;
            println!("{}: {} {} bytes, digest {:04x}", path.display(), original.version, original.raw.len(), image::digest(&original.raw));
            let saved = args
                .value("settings")
                .map(|f| read(Path::new(f)).and_then(|file| flows::settings_from_file(&file).map_err(|e| Error::Image(format!("{f}: {e}")))))
                .transpose()?;
            let settings = match (&saved, args.flag("clear-settings")) {
                (Some(_), true) => return Err(Error::Image("--settings and --clear-settings exclude each other".into())),
                (Some(area), false) => flows::Settings::Write(area),
                (None, true) => flows::Settings::Clear,
                (None, false) => flows::Settings::Keep,
            };
            if !write {
                println!("Files checked. Add --write to restore.");
                return Ok(());
            }
            flows::restore(&usb::System, &original, settings, args.value("port"), &mut log)?;
        }
        Some("recover") => {
            let raw = firmware(&args.file(1)?)?;
            let port = args.value("port").ok_or_else(|| Error::Image("recover needs --port".into()))?;
            let version = args.value("version").unwrap_or(flows::OURS);
            image::version_record(version)?;
            if !write {
                println!("Files checked. Add --write to program the loader on port {port}.");
                return Ok(());
            }
            flows::recover(&usb::System, &raw, version, port, &mut log)?;
        }
        Some("ask") => {
            let bytes = args.words[1..].iter().map(|word| byte(word)).collect::<Result<Vec<u8>, Error>>()?;
            let (&opcode, data) = bytes.split_first().ok_or_else(|| Error::Image("ask needs an opcode".into()))?;
            for (row, part) in flows::ask(&usb::System, opcode, data)?.chunks(16).enumerate() {
                println!("{:2}  {}", 16 * row, part.iter().map(|b| format!("{b:02x}")).collect::<Vec<_>>().join(" "));
            }
        }
        _ => print!("{HELP}"),
    }
    Ok(())
}

fn main() -> ExitCode {
    let result = Args::parse().and_then(|args| {
        if args.flag("help") {
            print!("{HELP}");
            Ok(())
        } else {
            run(&args)
        }
    });
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("a970: {e}");
            ExitCode::FAILURE
        }
    }
}
