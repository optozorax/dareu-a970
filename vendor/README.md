# Not ours

`sensor-program.bin`, which every built firmware contains, is the program that the original A970 firmware (V108) uploads into the optical sensor at every start. It is not our work and not covered by this repository's MIT license. Its rights belong to its owners.

The firmware needs it: without an uploaded program the sensor does not track. This folder goes away at once if its owners ask.

The same 4,094 bytes sit at `0x7d44` in V108, the firmware inside DAREU's own updater, for anyone who prefers to take them from there. A test in [image.rs](../flasher/src/image.rs) compares them when `A970_DAREU` points it at the updater, see [flasher/README.md](../flasher/README.md).
