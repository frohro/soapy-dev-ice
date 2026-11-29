# SoapySDR Driver for Pico-Dev-iCE DDC/DUC SDR & WWU 2026 SDR

A native [SoapySDR](https://github.com/pothosware/SoapySDR) module and hardware driver for the **Pico-Dev-iCE DDC/DUC SDR** (RP2040 + iCE40UP5K FPGA Software Defined Radio board) and the **WWU 2026 SDR** board.

Supports **full-duplex RX & TX** over **16-bit UAC1 stereo I/Q** (`ma_device_type_duplex`, `S16_LE`) and **USB CDC** control commands, with automatic fallback to 24-bit capture-only for legacy RX firmware.

---

## Full-Duplex RX/TX Architecture

* **USB Audio (16-bit UAC1 Duplex):** Opens a single `miniaudio` `ma_device_type_duplex` stream on the board's ALSA card (`hw:CARD=D2026,DEV=0`) with `ma_format_s16` (`S16_LE`), 2 channels (`L = I`, `R = Q`), and `noAutoResample = MA_TRUE`.
* **Independent RX & TX Streams:**
  * `SOAPY_SDR_RX` (`readStream`): Captures incoming DDC I/Q into `_rxRing` and delivers `CF32` or `CS16`.
  * `SOAPY_SDR_TX` (`writeStream`): Accepts `CF32` or `CS16` into `_txRing`, applies TX digital drive scaling (`-60 dB` to `0 dB`), and feeds the UAC1 playback endpoint. When TX is inactive or underruns, the audio callback outputs exact zeros.
* **CDC Control Protocol (Thread-Safe):**
  * **RX Frequency:** `FREQ,<hz>\r\n`
  * **TX Frequency:** Sends `TXFREQ,<hz>\r\n` by default; if firmware replies `ERR`, automatically falls back to shared `FREQ,<hz>\r\n` (or configure via `tx_freq_cmd=FREQ`).
  * **PTT / T/R Control:** On `activateStream(SOAPY_SDR_TX)` / `deactivateStream(SOAPY_SDR_TX)`, sends `TX,1` / `TX,0` by default (configurable via `ptt_cmd=TX|PTT|TR|TR_INV|NONE`, auto-disables cleanly if firmware does not use a CDC PTT command).
  * **Sample Rate:** `RATE,<48000|96000>\r\n`
  * **RX Gain (PGA):** `PGA,<code>\r\n` (`-15 dB` to `+40 dB`)
  * **Antenna Mux:** `REF,<0|1>\r\n` (`RX` vs `VNA`)

---

## Building and Installing

```bash
cd Soapy-Dev-iCE
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local
make -j$(nproc)
sudo make install
sudo ldconfig
```

Verify RX & TX channels with SoapySDR:
```bash
SoapySDRUtil --probe="driver=2026sdr"
```

Run the RX, TX, or Full-Duplex test:
```bash
python3 test_driver.py --mode duplex --freq 7100000 --rate 48000 --tone-hz 1500
```

## Optional Device Arguments

Pass via SoapySDR device kwargs (e.g. `driver=2026sdr,ptt_cmd=PTT`):
* `audio_bits=16|24`: Force 16-bit (default for DDC/DUC) or 24-bit UAC1 sample width.
* `tx_freq_cmd=TXFREQ|FREQ`: Override CDC command used for `setFrequency(SOAPY_SDR_TX, ...)`.
* `ptt_cmd=TX|PTT|TR|TR_INV|NONE`: Select CDC command emitted on TX stream activate/deactivate (`TR_INV` sends `TR,0` for TX and `TR,1` for RX).
