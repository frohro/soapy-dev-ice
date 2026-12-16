# soapy-dev-ice

A [SoapySDR](https://github.com/pothosware/SoapySDR) driver for the [Pico-Dev-iCE](https://github.com/frohro/pico-dev-ice) DDC/DUC SDR (RP2040 + iCE40UP5K) and the WWU 2026 SDR board. It lets SoapySDR applications tune the radio over USB CDC and stream I/Q over USB audio.

| Board | Direction | Audio | Tuning range |
|---|---|---|---|
| Pico-Dev-iCE DDC/DUC | Full-duplex RX and TX | 16-bit | 0–30 MHz |
| WWU 2026 SDR | RX only | 24-bit | 3.8–30 MHz (from 500 kHz with v0.2 firmware) |

Sample rates are 48 and 96 kHz.

The board must already be running its SDR firmware. For the Pico-Dev-iCE, see the [transceiver firmware and gateware](https://github.com/frohro/pico-dev-ice/tree/HEAD/Software/transceiver).

## Build and install

### Linux (Ubuntu/Debian)

Tested on Ubuntu 24.04.

1. Install the build tools and SoapySDR.

   ```bash
   sudo apt update
   sudo apt install git build-essential cmake libsoapysdr-dev soapysdr-tools
   ```

2. Clone and build.

   ```bash
   git clone https://github.com/frohro/soapy-dev-ice.git
   cd soapy-dev-ice
   cmake -S Soapy-Dev-iCE -B build -DCMAKE_BUILD_TYPE=Release
   cmake --build build -j$(nproc)
   ```

3. Install.

   ```bash
   sudo cmake --install build
   ```

   This puts `lib2026sdrSupport.so` in `/usr/local/lib/SoapySDR/modules0.8/`.

4. Give yourself access to the serial port, then log out and back in.

   ```bash
   sudo usermod -aG dialout $USER
   ```

   If you use the board over SSH or on a headless machine, you will probably need the `audio` group too.

### macOS (not yet tested)

Install the Xcode command line tools and [Homebrew](https://brew.sh), then:

```bash
brew install cmake soapysdr
git clone https://github.com/frohro/soapy-dev-ice.git
cd soapy-dev-ice
cmake -S Soapy-Dev-iCE -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$(brew --prefix)"
cmake --build build
cmake --install build
```

If macOS asks for microphone access, allow it. The radio's I/Q arrives as an audio input.

### Windows (not yet tested)

You need Visual Studio Build Tools (C++) and a conda environment such as [radioconda](https://github.com/ryanvolz/radioconda). In a Developer PowerShell with the environment activated:

```powershell
conda install -c conda-forge soapysdr cmake
git clone https://github.com/frohro/soapy-dev-ice.git
cd soapy-dev-ice
cmake -S Soapy-Dev-iCE -B build -DCMAKE_PREFIX_PATH="$env:CONDA_PREFIX\Library" -DCMAKE_INSTALL_PREFIX="$env:CONDA_PREFIX\Library" -DCMAKE_CXX_FLAGS="/EHsc /DNOMINMAX"
cmake --build build --config Release
cmake --install build --config Release
```

`/DNOMINMAX` keeps the Windows `min`/`max` macros from colliding with `std::min` and `std::max`.

## Check the installation

```bash
SoapySDRUtil --check=2026sdr          # is the module loaded?
SoapySDRUtil --find="driver=2026sdr"  # is the board detected?
SoapySDRUtil --probe="driver=2026sdr" # what can it do?
```

The driver registers under two names, `2026sdr` and `devicesdr`, so an unfiltered `SoapySDRUtil --find` or an application's device list shows each board twice. Either entry works.

## Test with the radio

The test script needs the Python bindings and NumPy:

```bash
sudo apt install python3-soapysdr python3-numpy
```

Start with receive only:

```bash
python3 Soapy-Dev-iCE/test_driver.py --mode rx --freq 7100000
```

> **The `tx` and `duplex` modes transmit, and `duplex` is the default.** Connect a dummy load, or make sure you are licensed to transmit on the chosen frequency.

```bash
python3 Soapy-Dev-iCE/test_driver.py --mode duplex --freq 7100000 --tone-hz 1500
```

## Use with SDR applications

Install the driver, then choose **WWU Dev-iCE DDC/DUC SDR** (or **WWU 2026 SDR**) in any application that supports SoapySDR. For [SDR Oxide](https://github.com/dividebysandwich/sdroxide), use a build with SoapySDR support.

### Controls

| Control | Values |
|---|---|
| Stream formats | `CF32`, `CS16` |
| RX antenna | `RX`, `VNA` (Pico-Dev-iCE) |
| RX gain `PGA` | Four steps: −15, 25, 35, 40 dB (Pico-Dev-iCE) |
| TX gain `TX` | Digital drive, −60 to 0 dB |
| TX gain `TXGAIN` | FPGA scale, 0 to 255 |

### Device arguments

Add these to the device string, for example `driver=2026sdr,serial_port=/dev/ttyACM1`.

| Argument | Purpose |
|---|---|
| `serial_port` | Use this port only (`/dev/ttyACM0`, `COM5`, …) |
| `audio_label` | Name of the sound device to search for first |
| `audio_bits` | Force `16` or `24` |
| `tx_gain` | Initial `TXGAIN`, 0–255 |
| `tx_mode` | `IQ` (default), `CW`, or `TONE` |
| `tx_freq_cmd` | `TXFREQ` (default) or `FREQ` |
| `ptt_cmd` | `TX` (default), `PTT`, `TR`, `TR_INV`, or `NONE` |

## Troubleshooting

**Module not found.** Run `SoapySDRUtil --info` and check that the directory you installed to is listed as a search path. If not, set `SOAPY_SDR_PLUGIN_PATH` to the directory containing the module, or rebuild with a matching `CMAKE_INSTALL_PREFIX`.

**No devices found.** Check that the port exists (`ls /dev/ttyACM*`), that you are in the `dialout` group, and that no other program has the port open.

**Audio device fails to open, or there is no TX channel.** On Linux the driver opens the ALSA hardware device directly, so PipeWire, PulseAudio, or another SDR program can block it. Close other programs, or set the board's profile to **Off** in `pavucontrol`. Check that `arecord -l` and `aplay -l` both list the board.

**Other serial devices reset or behave oddly.** If no board with a known USB ID is found, the driver probes `/dev/ttyACM0`–`7` (`COM1`–`20` on Windows) and sends Ctrl-C and Ctrl-D. That soft-resets a MicroPython board. This can happen during any SoapySDR device search. Unplug the other board or remove the module if this is a problem.

## Uninstall

On Linux:

```bash
sudo rm /usr/local/lib/SoapySDR/modules0.8/lib2026sdrSupport.so
```

## What is in this repository

- `Soapy-Dev-iCE/`: the driver. This is all you need to build.
- `src/`, `public/`, `package.json`: an optional React web app, started in Google AI Studio, for browsing the driver source and build notes. To run it, use `npm install --legacy-peer-deps` and then `npm run dev`.
