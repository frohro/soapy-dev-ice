#!/usr/bin/env python3
"""
test_driver.py — End-to-end RX, TX, and Full-Duplex test for the
Pico-Dev-iCE DDC/DUC SDR & WWU 2026 SDR SoapySDR driver.

Usage:
    python3 test_driver.py --mode rx --freq 7100000 --rate 48000
    python3 test_driver.py --mode tx --tx-freq 7100000 --tone-hz 1000 --tx-gain -6
    python3 test_driver.py --mode duplex --freq 7100000 --tx-freq 7100000 --tone-hz 1500
"""
import sys
import argparse
import threading
import numpy as np

try:
    import SoapySDR
    from SoapySDR import SOAPY_SDR_RX, SOAPY_SDR_TX, SOAPY_SDR_CF32
except ImportError as e:
    print(f"ERROR: SoapySDR Python bindings not found ({e}).")
    print("  On Ubuntu/Debian: sudo apt install python3-soapysdr")
    sys.exit(1)


def run_rx(sdr, rate, duration_s=0.3):
    n_samples = int(rate * duration_s)
    print(f"\n[RX] Capturing {n_samples} samples ({duration_s:.2f} s)...")

    stream = sdr.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32)
    sdr.activateStream(stream)

    buf = np.zeros(n_samples, dtype=np.complex64)
    total = 0
    chunk_sz = 2048
    while total < n_samples:
        chunk = min(chunk_sz, n_samples - total)
        sr = sdr.readStream(stream, [buf[total:]], chunk, timeoutUs=2_000_000)
        if sr.ret < 0:
            print(f"[RX] ERROR: readStream returned {sr.ret}")
            break
        if sr.flags & SoapySDR.SOAPY_SDR_OVERFLOW:
            print("[RX] WARNING: overflow flag set")
        total += sr.ret

    sdr.deactivateStream(stream)
    sdr.closeStream(stream)

    samples = buf[:total]
    if len(samples) > 0:
        power_dbfs = 10 * np.log10(np.mean(np.abs(samples) ** 2) + 1e-12)
        peak_dbfs = 20 * np.log10(np.max(np.abs(samples)) + 1e-12)
        print(f"[RX] Captured {total}/{n_samples} samples:")
        print(f"     Mean power : {power_dbfs:.1f} dBFS")
        print(f"     Peak level : {peak_dbfs:.1f} dBFS")
        print(f"     I DC offset: {np.mean(samples.real):.6f}")
        print(f"     Q DC offset: {np.mean(samples.imag):.6f}")

    return total >= n_samples * 0.9


def run_tx(sdr, rate, tone_hz, duration_s=0.5):
    if sdr.getNumChannels(SOAPY_SDR_TX) < 1:
        print("[TX] ERROR: Device reports 0 TX channels (is full-duplex 16-bit UAC1 active?).")
        return False

    n_samples = int(rate * duration_s)
    print(f"\n[TX] Transmitting {tone_hz:+.0f} Hz complex tone for {duration_s:.2f} s ({n_samples} samples)...")

    t = np.arange(n_samples, dtype=np.float64) / rate
    tone = (0.5 * np.exp(1j * 2.0 * np.pi * tone_hz * t)).astype(np.complex64)

    stream = sdr.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CF32)
    sdr.activateStream(stream)

    total = 0
    chunk_sz = 2048
    while total < n_samples:
        chunk = min(chunk_sz, n_samples - total)
        sr = sdr.writeStream(stream, [tone[total:total + chunk]], chunk, timeoutUs=2_000_000)
        if sr.ret < 0:
            print(f"[TX] ERROR: writeStream returned {sr.ret}")
            break
        total += sr.ret

    sdr.deactivateStream(stream)
    sdr.closeStream(stream)
    print(f"[TX] Sent {total}/{n_samples} samples.")
    return total >= n_samples * 0.9


def run_duplex(sdr, rate, tone_hz, duration_s=0.5):
    if sdr.getNumChannels(SOAPY_SDR_TX) < 1:
        print("[DUPLEX] ERROR: Device reports 0 TX channels.")
        return False

    n_samples = int(rate * duration_s)
    print(f"\n[DUPLEX] Simultaneous RX + TX ({tone_hz:+.0f} Hz tone, {duration_s:.2f} s)...")

    rx_stream = sdr.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32)
    tx_stream = sdr.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CF32)

    sdr.activateStream(rx_stream)
    sdr.activateStream(tx_stream)

    rx_buf = np.zeros(n_samples, dtype=np.complex64)
    rx_total = 0
    tx_total = 0

    t = np.arange(n_samples, dtype=np.float64) / rate
    tx_tone = (0.5 * np.exp(1j * 2.0 * np.pi * tone_hz * t)).astype(np.complex64)

    def tx_worker():
        nonlocal tx_total
        chunk_sz = 1024
        while tx_total < n_samples:
            chunk = min(chunk_sz, n_samples - tx_total)
            sr = sdr.writeStream(tx_stream, [tx_tone[tx_total:tx_total + chunk]], chunk, timeoutUs=2_000_000)
            if sr.ret < 0:
                print(f"[DUPLEX TX] ERROR: writeStream returned {sr.ret}")
                break
            tx_total += sr.ret

    th = threading.Thread(target=tx_worker)
    th.start()

    chunk_sz = 1024
    while rx_total < n_samples:
        chunk = min(chunk_sz, n_samples - rx_total)
        sr = sdr.readStream(rx_stream, [rx_buf[rx_total:]], chunk, timeoutUs=2_000_000)
        if sr.ret < 0:
            print(f"[DUPLEX RX] ERROR: readStream returned {sr.ret}")
            break
        rx_total += sr.ret

    th.join()

    sdr.deactivateStream(tx_stream)
    sdr.deactivateStream(rx_stream)
    sdr.closeStream(tx_stream)
    sdr.closeStream(rx_stream)

    samples = rx_buf[:rx_total]
    if len(samples) > 0:
        # Estimate peak tone frequency in captured RX spectrum
        win = np.hanning(len(samples))
        spec = np.fft.fftshift(np.fft.fft(samples * win))
        freqs = np.fft.fftshift(np.fft.fftfreq(len(samples), 1.0 / rate))
        peak_idx = int(np.argmax(np.abs(spec)))
        peak_freq = freqs[peak_idx]
        power_dbfs = 10 * np.log10(np.mean(np.abs(samples) ** 2) + 1e-12)
        print(f"[DUPLEX] RX={rx_total}/{n_samples}, TX={tx_total}/{n_samples}")
        print(f"         RX mean power: {power_dbfs:.1f} dBFS, strongest bin: {peak_freq:+.1f} Hz")

    return (rx_total >= n_samples * 0.9) and (tx_total >= n_samples * 0.9)


def main():
    parser = argparse.ArgumentParser(description="Test Pico-Dev-iCE / WWU 2026 Full-Duplex SoapySDR Driver")
    parser.add_argument("--mode", choices=["rx", "tx", "duplex"], default="duplex",
                        help="Test mode: rx, tx, or duplex (default: duplex)")
    parser.add_argument("--freq", type=float, default=7_100_000,
                        help="RX frequency in Hz (default: 7.1 MHz)")
    parser.add_argument("--tx-freq", type=float, default=None,
                        help="TX frequency in Hz (default: same as --freq)")
    parser.add_argument("--rate", type=float, default=48000,
                        help="Sample rate in Hz (48000 or 96000)")
    parser.add_argument("--gain", type=float, default=40.0,
                        help="RX PGA Gain in dB (-15 to 40 dB)")
    parser.add_argument("--tx-gain", type=float, default=-6.0,
                        help="TX digital drive gain in dB (-60 to 0 dB)")
    parser.add_argument("--txgain", type=int, default=255,
                        help="Hardware FPGA TXGAIN 0..255 (default: 255)")
    parser.add_argument("--tone-hz", type=float, default=1500.0,
                        help="TX baseband test tone offset in Hz (default: +1500 Hz)")
    parser.add_argument("--antenna", type=str, default="RX",
                        help="RX Antenna selection (RX or VNA)")
    parser.add_argument("--ptt-cmd", type=str, default=None,
                        help="Override CDC PTT command (TX, PTT, TR, TR_INV, NONE)")
    args = parser.parse_args()

    tx_freq = args.tx_freq if args.tx_freq is not None else args.freq

    print("Searching for SDR board...")
    devs = SoapySDR.Device.enumerate({"driver": "2026sdr"})
    if not devs:
        devs = SoapySDR.Device.enumerate({"driver": "devicesdr"})
    if not devs:
        print("ERROR: No compatible SDR board found.")
        sys.exit(1)

    dev_info = dict(devs[0])
    dev_args = devs[0]
    if args.ptt_cmd is not None:
        dev_args["ptt_cmd"] = args.ptt_cmd

    print(f"  Found: {dev_info.get('label', 'Unknown')}")
    sdr = SoapySDR.Device(dev_args)

    print(f"  Hardware     : {sdr.getHardwareKey()}")
    print(f"  Firmware     : {sdr.readSetting('firmware_version')}")
    print(f"  Full-Duplex  : {sdr.readSetting('full_duplex')} ({sdr.readSetting('audio_bits')}-bit UAC1)")
    print(f"  RX Channels  : {sdr.getNumChannels(SOAPY_SDR_RX)}")
    print(f"  TX Channels  : {sdr.getNumChannels(SOAPY_SDR_TX)}")

    sdr.setSampleRate(SOAPY_SDR_RX, 0, args.rate)
    sdr.setFrequency(SOAPY_SDR_RX, 0, args.freq)
    if args.antenna in sdr.listAntennas(SOAPY_SDR_RX, 0):
        sdr.setAntenna(SOAPY_SDR_RX, 0, args.antenna)
    if sdr.listGains(SOAPY_SDR_RX, 0):
        sdr.setGain(SOAPY_SDR_RX, 0, args.gain)

    if sdr.getNumChannels(SOAPY_SDR_TX) > 0:
        sdr.setFrequency(SOAPY_SDR_TX, 0, tx_freq)
        if "TXGAIN" in sdr.listGains(SOAPY_SDR_TX, 0):
            sdr.setGain(SOAPY_SDR_TX, 0, "TXGAIN", args.txgain)
        sdr.setGain(SOAPY_SDR_TX, 0, args.tx_gain)

    ok = False
    if args.mode == "rx":
        ok = run_rx(sdr, args.rate)
    elif args.mode == "tx":
        ok = run_tx(sdr, args.rate, args.tone_hz)
    else:
        ok = run_duplex(sdr, args.rate, args.tone_hz)

    if ok:
        print("\nPASS — full-duplex driver test succeeded.")
    else:
        print("\nFAIL — driver test did not complete expected sample count.")
        sys.exit(1)


if __name__ == "__main__":
    main()
