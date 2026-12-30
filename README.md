# FNIRSI DLA driver for bitoscope

Driver for the FNIRSI DLA USB logic analyzers, for use with the bitoscope host.

The driver is installed and updated independently of bitoscope: at start-up the application and the
driver negotiate the protocol version, so older and newer versions can work together.

## Supported devices

The driver asks every connected unit for its model and lists it under that name:

- FNIRSI DLA-16 Plus: supported with FNIRSI's own firmware and with the open source firmware
  ([fnirsi-dla-firmware](https://github.com/megabyte1024/fnirsi-dla-firmware)) 0.89 or newer.
- FNIRSI DLA-32 Plus: supported with the open source firmware 0.91 or newer. With FNIRSI's own firmware it is listed, but
  captures are refused; install the open source bootloader and firmware first. The open source firmware 0.91 was tested
  on a real DLA-32 Plus: all 32 inputs and all fast modes, no wrong samples. **bitoscope itself has not been tested with
  it yet.**

bitoscope can install the firmware: File > Update firmware... in its window, or `bitoscope_cli --flash-firmware FILE`. The
driver refuses firmware made for the other model. An analyzer that waits for new firmware is listed as
"FNIRSI DLA (bootloader)".

The open source firmware needs its own bootloader on the analyzer. An analyzer as FNIRSI sells it has FNIRSI's bootloader:
there the driver installs FNIRSI's firmware file and refuses the open source firmware before anything is written.
Install the open source bootloader first, as the README of
[fnirsi-dla-firmware](https://github.com/megabyte1024/fnirsi-dla-firmware) describes.

A unit that cannot be used now, for example because another program is using it, is listed as
"FNIRSI DLA", unavailable, with the reason. While bitoscope has a unit open, no other program can use it.

## Sample rates

The analyzer works over USB 3 and over USB 2. The fastest rate depends on how many channels are used.

| Channels used | Sample rates over USB 3, MHz |
|---|---|
| 1 to 2 | 1000, 500, 250, 200, 125, 100, 50, 40, 25, 20, 10, 5, 4, 2, 1 |
| 3 to 4 | 500, 250, 200, 125, 100, 50, 40, 25, 20, 10, 5, 4, 2, 1 |
| 5 to 8 | 250, 200, 125, 100, 50, 40, 25, 20, 10, 5, 4, 2, 1 |
| 9 to 16 | 125, 100, 50, 40, 25, 20, 10, 5, 4, 2, 1 |
| 17 to 32 (DLA-32 Plus) | 50, 40, 25, 20, 10, 5, 4, 2, 1 |

USB 2 needs the open source firmware 0.92 or newer; with FNIRSI's firmware the driver works only over USB 3.

| Channels used | Sample rates over USB 2, MHz |
|---|---|
| 1 | 250, 200, 125, 100, 50, 40, 25, 20, 10, 5, 4, 2, 1 |
| 2 | 125, 100, 50, 40, 25, 20, 10, 5, 4, 2, 1 |
| 3 to 4 | 50, 40, 25, 20, 10, 5, 4, 2, 1 |
| 5 to 8 | 40, 25, 20, 10, 5, 4, 2, 1 |
| 9 to 16 | 20, 10, 5, 4, 2, 1 |
| 17 to 32 (DLA-32 Plus) | 10, 5, 4, 2, 1 |

For the fast sample rates use a USB 3 port and a USB 3 cable. Many USB-C cables carry only USB 2.

## Windows: two drivers

On Windows the analyzer works with either of two drivers; bitoscope finds out which one Windows uses for
each unit, with no setup. The unit's name says which: "FNIRSI DLA-16 Plus (WinUSB)" or "FNIRSI DLA-16 Plus
(WCH driver)".

- **WinUSB** ("WCH USB3.0 DEVICE" or "DLA-16 Plus (open firmware)" in Device Manager): all sample rates. After a failed
  capture a replug is usually not needed.
- **WCH's own driver** ("USB CH372/CH375", the one the manufacturer's application installs): all sample rates, but over
  USB 3 the fastest rate for 2 to 16 channels only in short captures. Such a capture starts with a warning and ends with an
  error if the driver is too slow; nothing broken is saved. For long captures choose the next lower rate or WinUSB.
  After a failed capture with FNIRSI's firmware unplug the analyzer and plug it in again; with the open source
  firmware the next capture starts at once. While the manufacturer's application (DLA-Logic) runs, the unit is
  listed as in use.

To switch: Device Manager > the analyzer > Update driver > Browse my computer > Let me pick from a list, then
choose the other driver. If WinUSB is not in the list, install it with [Zadig](https://zadig.akeo.ie/). Then unplug the
analyzer and plug it in again: right after a switch it often does not answer until it is replugged.

## Linux: access to the analyzer

Your user needs access to the analyzer, for example with a file `/etc/udev/rules.d/60-dla.rules`:

```
SUBSYSTEM=="usb", ATTR{idVendor}=="1a86", ATTR{idProduct}=="5537", TAG+="uaccess"
```

then `sudo udevadm control --reload` and plug the analyzer in again. Without access bitoscope lists the analyzer as
unavailable: "no permission to open USB device 1a86:5537 (check udev rules)".

## Linux: USB memory limit

Linux limits the memory all programs together may use for USB transfers, usually to 16 MB. If a capture fails with
`LIBUSB_ERROR_NO_MEM`, the limit is lower on your system or other programs (a camera, for example) use part of it.
Close them, or raise the limit.

Until the next restart:

```sh
echo 64 | sudo tee /sys/module/usbcore/parameters/usbfs_memory_mb
```

For good, on systems that start with GRUB (Debian, Ubuntu and others): add `usbcore.usbfs_memory_mb=64` to
`GRUB_CMDLINE_LINUX_DEFAULT` in `/etc/default/grub`, then run `sudo update-grub` and restart.

## Features

- Logic analyzer: any number of channels, up to 16 on the DLA-16 Plus and 32 on the DLA-32 Plus, sample rates from 1 MHz to
  1 GHz (see "Sample rates"). The channels can be any of the analyzer's inputs.
- Works over USB 3 and, with the open source firmware 0.92 or newer, over USB 2.
- Adjustable input threshold, -5.00 V to +5.00 V (default 1.60 V).
- Glitch filter, off by default: pulses shorter than a set width (2 ns to 1 us) do not show, at every sample rate. Each
  channel can be left out of it; all channels stay aligned in time. Needs the open source firmware
  0.90 or newer.
- Signal generator: square wave (PWM) on outputs P0-P3, 1 Hz to 100 MHz, adjustable duty cycle. It cannot be changed while
  a capture runs.

## Prerequisites

Linux and Windows; macOS is not supported yet.

- CMake 3.30 or newer. KDE neon's own CMake is new enough; Ubuntu 24.04's own `cmake` package (3.28) is not:
  there leave `cmake` out of the `apt` command below, or it is found first, and install a newer one, for example with
  `sudo snap install cmake --classic`
- A C++23 compiler: GCC 13 or newer on Linux, MSVC from Visual Studio 2022 or newer (or its Build Tools, with
  the "Desktop development with C++" workload) on Windows
- Git, to fetch Cap'n Proto as a submodule
- libusb-1.0

### Linux

Package names are Debian/Ubuntu ones:

```sh
sudo apt install build-essential cmake git pkg-config libusb-1.0-0-dev
```

### Windows

libusb from vcpkg, installed into `C:\vcpkg` (the same in Command Prompt and PowerShell):

```bat
git clone https://github.com/microsoft/vcpkg.git C:\vcpkg
C:\vcpkg\bootstrap-vcpkg.bat
C:\vcpkg\vcpkg install libusb:x64-windows
```

## How to compile

### Linux

```sh
git clone --recursive https://github.com/megabyte1024/bitoscope-fnirsi-dla.git
cd bitoscope-fnirsi-dla
cmake -S third_party -B build-deps -DCMAKE_BUILD_TYPE=Release
cmake --build build-deps --target install
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel $(cmake -P cmake/BitoscopeBuildJobs.cmake)
```

### Windows

Command Prompt or PowerShell:

```bat
git clone --recursive https://github.com/megabyte1024/bitoscope-fnirsi-dla.git
cd bitoscope-fnirsi-dla
cmake -S third_party -B build-deps
cmake --build build-deps --config Release --target install
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build build --config Release
```

## Install

bitoscope looks for drivers in the `drivers/` folder next to `bitoscope_gui`. Copy the driver
executable there (on Windows together with `libusb-1.0.dll` beside it), or let CMake do it by passing the folder that holds
`bitoscope_gui` as the prefix:

```sh
cmake --install build --prefix /path/to/bitoscope_gui_folder
```

On Windows add `--config Release`.

## Output

- `build/bin/fnirsi_dla`: the driver executable (`build\bin\Release\fnirsi_dla.exe` on Windows, with `libusb-1.0.dll`
  beside it)
- `build/drivers/fnirsi_dla/`: the hardware check tools `fnirsi_dla_loopback_check` and
  `fnirsi_dla_max_throughput_soak_test`, and the speed test `fnirsi_dla_pwm_check_throughput`, which needs no analyzer
  (on Windows in its subfolder `Release`)

## License

MIT, see `LICENSE`.
