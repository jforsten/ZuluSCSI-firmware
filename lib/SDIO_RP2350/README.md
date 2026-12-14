# SDIO_RP2350: High performance SD-card access on RP2350 microcontroller

> **This is a patched copy, used by the USB media handoff prototype.**
> It is version 1.2.0 of https://github.com/rabbitholecomputing/SDIO_RP2350
> (tag `1.2.0`, commit `7946074d`) with one addition: the optional hooks
> `SDIO_SDFAT_ENTER()` and `SDIO_SDFAT_LEAVE()` around every `SdioCard`
> method that uses the card (`src/sdfat_sdcard_rp2350.cpp`,
> `include/sdio_rp2350_config_example.h`). Without them defined the library
> behaves as 1.2.0. The RP2350 build environments in `platformio.ini` use this
> copy instead of the git dependency. To be offered upstream; when upstream
> has the hooks, go back to the git dependency and delete this folder. Why:
> `research/usb-media-handoff/07-rp2350-port.md`.

This library implements 4-bit SDIO mode access to SD, MicroSD and eMMC memories.
It runs on RP2350 microcontroller and takes advantage of the PIO hardware to accelerate access.

The library is divider to low-level SDIO communication in `sdio_rp2350.cpp`, and a high-level driver
`sdfat_sdcard_rp2350.cpp` that interfaces with the [SdFat](https://github.com/greiman/SdFat) filesystem library.

## Performance

The code supports 3.3V access modes, where the highest specified SD card access mode is 50 MHz.
This results in data transfer rates close to 25 MB/s. Some overhead occurs due to request initiation
and checksum calculation, but for multi-sector burst transfers close to 25 MB/s read speed can be achieved.

There is additional support for `SDIO_HIGHSPEED_OVERCLOCK` mode where SDIO clock rate is increased to 75 MHz.
This can achieve up to 37 MB/s transfer speeds. Based on testing, it works on practically every card that
supports the normal 50 MHz high-speed mode.

The `sdfat_sdcard_rp2350.cpp` driver implements automatic communication check and reduces the clock
rate if needed. Early 2000s MMC cards do not support clock rates over 20 MHz.

## History

This library has been developed by Rabbit Hole Computing™ for use in its [ZuluSCSI firmware](https://github.com/ZuluSCSI/ZuluSCSI-firmware). It is a redesigned version of our earlier RP2040 SDIO library.

## License

The library is [licensed under MIT license](LICENSE.md).
