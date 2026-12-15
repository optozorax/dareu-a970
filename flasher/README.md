# a970

One small program to put firmware on the wired DAREU A970 (USB `260D:1059`), and to put the original back. It talks to the mouse's own USB loader, the one DAREU's updater uses, so nothing has to be opened or soldered. Windows and Linux.

```sh
a970 info                          # which firmware runs
a970 install default.bin --write   # 25 seconds with default-check.bin first, then for good
a970 restore DAREU_A970_Mouse_20221031.zip --write
a970 dump flash.bin                # all 64 KiB of flash, while our firmware runs
a970 ask 18 0                      # one request to our firmware, here the wheel's state
```

Without `--write`, `install`, `restore` and `recover` only check their files.

## Safe by design

- **A check build first, made with the firmware.** `make` records the firmware's checksum and length in its check build and ends the check build with a checksum of its own. `install` refuses one that is damaged, cut off or made with another firmware before it touches the mouse. It puts `NAME-check.bin` on the mouse first. It answers, its sensor must work, and it must stay silent at rest; then it returns to the loader by itself, and the real firmware follows. A build that fails these checks never goes on; faults they cannot see still can. `--fallback FILE` installs something else if the check fails.
- **Only this mouse.** Other devices share the loader's USB IDs, so the program only talks to a loader on the USB port where the mouse just was.
- **Only known files.** `restore` takes V108 from DAREU's zip, the installer inside it, or its updater `3337.exe`, and accepts them only by their SHA-256. DAREU's files are not part of this repository; download them from DAREU.
- **The original's settings.** V108 keeps its settings at `0xb800`–`0xddff`. Our layouts stay below, so they survive there, and `install` also saves them in `a970-original-settings.bin`, a file that starts with `A970SET1`, the area's `cksum` and length.
  - **Over the original,** the check build reads them as the first thing it does. If they cannot be read or saved, nothing else goes on, a `--fallback` neither. A check build left in flash counts as not ours, so the next `install` tries again.
  - **A firmware that reaches them,** over 35.5 KB, goes on only after the running one, ours, has read them and they are saved. Over the original it is refused: install a smaller one first.
  - **`--force`** goes on without them in both cases, but still tries first. `--no-check` cannot read them, so over anything not ours it needs `--force`.
  - **`restore`** leaves the area alone if it has V108's mark and the running firmware does not reach it. An earlier, larger firmware can have changed part of it without a trace, so use the saved file then: `--settings FILE` writes it back, only if its checksum holds, and reads it again before V108 goes on. `--clear-settings` erases the area.
- **A failed check is not a dead end.** The mouse waits in its loader. `a970 info` shows the USB port; `install` and `restore` take it with `--port`.

DAREU's own updater puts V108 back too: our firmware keeps the request it uses to start the loader, and it worked from `default` (`3337.exe /p /f` from DAREU's package, Windows only); other layouts have not been tried. It leaves the original's settings as they are.

## Linux

Copy [70-a970.rules](70-a970.rules) to `/etc/udev/rules.d/` and reload udev, or run the program as root.

## As a library

`a970_flash` has everything the program does, for other programs, a settings program for example: `flows` for the steps above, `loader` for the protocol in [docs/loader.md](../docs/loader.md), `mouse` for our firmware's commands.

```sh
cargo build --release   # target/release/a970
cargo test             # runs install, restore and dump on a simulated mouse (src/sim.rs);
                       # with A970_DAREU=FOLDER also DAREU's package: its zip and installer
                       # in FOLDER/official, the unpacked updater in FOLDER/extracted/files/update
```
