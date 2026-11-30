// Soapy2026SDR.hpp — SoapySDR device class for Pico-Dev-iCE DDC/DUC SDR and WWU 2026 SDR.
//
// Hardware:
//   1. Pico-Dev-iCE DDC/DUC SDR: RP2040 + iCE40UP5K FPGA (DDC/DUC NCO) + Full-Duplex 16-bit UAC1 + USB CDC
//   2. WWU 2026 SDR: RP2040 + PCM1808 stereo ADC + Si5351a LO (USB CDC/Audio)
//
// Audio backend: miniaudio (single-header, cross-platform, duplex S16_LE / legacy S24_3LE).
// Serial backend: SerialPort.hpp (termios/Win32).

#pragma once
#include <SoapySDR/Device.hpp>
#include <SoapySDR/Logger.hpp>
#include <SoapySDR/Formats.hpp>

#include <string>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <cstdint>
#include <utility>

#include "SerialPort.hpp"

// ─── Helper structs ───────────────────────────────────────────────────────────

struct Si5351Params {
    int64_t si5351_hz;       // frequency actually sent to the chip
    int     n;               // output divider
    int64_t a, b, c;         // MSNA multiplier = a + b/c
    int64_t p1, p2, p3;      // register values
};

// ─── Main driver class ────────────────────────────────────────────────────────

class Soapy2026SDR : public SoapySDR::Device
{
public:
    explicit Soapy2026SDR(const SoapySDR::Kwargs &args);
    ~Soapy2026SDR() override;

    /* ── Identification ─────────────────────────────────────────────────── */
    std::string getDriverKey()   const override;
    std::string getHardwareKey() const override;
    SoapySDR::Kwargs getHardwareInfo() const override;

    /* ── Channels ───────────────────────────────────────────────────────── */
    size_t getNumChannels(int direction) const override;
    bool getFullDuplex(int direction, size_t channel) const override;

    /* ── Stream ─────────────────────────────────────────────────────────── */
    std::vector<std::string> getStreamFormats(int dir, size_t ch) const override;
    std::string getNativeStreamFormat(int dir, size_t ch,
                                      double &fullScale) const override;
    SoapySDR::ArgInfoList getStreamArgsInfo(int dir, size_t ch) const override;
    SoapySDR::Stream *setupStream(int dir,
                                  const std::string &format,
                                  const std::vector<size_t> &channels,
                                  const SoapySDR::Kwargs &args) override;
    void closeStream(SoapySDR::Stream *stream) override;
    size_t getStreamMTU(SoapySDR::Stream *stream) const override;
    int activateStream(SoapySDR::Stream *stream, int flags,
                       long long timeNs, size_t numElems) override;
    int deactivateStream(SoapySDR::Stream *stream, int flags,
                         long long timeNs) override;
    int readStream(SoapySDR::Stream *stream, void *const *buffs,
                   size_t numElems, int &flags, long long &timeNs,
                   long timeoutUs) override;
    int writeStream(SoapySDR::Stream *stream, const void *const *buffs,
                    size_t numElems, int &flags, long long timeNs,
                    long timeoutUs) override;
    int readStreamStatus(SoapySDR::Stream *stream, size_t &chanMask,
                         int &flags, long long &timeNs, long timeoutUs) override;

    /* ── Antenna ────────────────────────────────────────────────────────── */
    std::vector<std::string> listAntennas(int dir, size_t ch) const override;
    void setAntenna(int dir, size_t ch, const std::string &name) override;
    std::string getAntenna(int dir, size_t ch) const override;

    /* ── Gain ───────────────────────────────────────────────────────────── */
    std::vector<std::string> listGains(int dir, size_t ch) const override;
    void setGain(int dir, size_t ch, const std::string &name, double value) override;
    void setGain(int dir, size_t ch, double value) override;
    double getGain(int dir, size_t ch, const std::string &name) const override;
    double getGain(int dir, size_t ch) const override;
    SoapySDR::Range getGainRange(int dir, size_t ch, const std::string &name) const override;
    SoapySDR::Range getGainRange(int dir, size_t ch) const override;

    /* ── Frequency ──────────────────────────────────────────────────────── */
    void setFrequency(int dir, size_t ch, const std::string &name,
                      double freq, const SoapySDR::Kwargs &args) override;
    double getFrequency(int dir, size_t ch,
                        const std::string &name) const override;
    std::vector<std::string> listFrequencies(int dir, size_t ch) const override;
    SoapySDR::RangeList getFrequencyRange(int dir, size_t ch,
                                          const std::string &name) const override;

    /* ── Sample Rate ────────────────────────────────────────────────────── */
    void setSampleRate(int dir, size_t ch, double rate) override;
    double getSampleRate(int dir, size_t ch) const override;
    std::vector<double> listSampleRates(int dir, size_t ch) const override;
    SoapySDR::RangeList getSampleRateRange(int dir, size_t ch) const override;

    /* ── Settings / sensors ─────────────────────────────────────────────── */
    SoapySDR::ArgInfoList getSettingInfo() const override;
    std::string readSetting(const std::string &key) const override;
    void writeSetting(const std::string &key, const std::string &value) override;

    // Called from the miniaudio audio thread (must be public for C callback).
    void _audioCallback(void *output, const void *input, unsigned int frameCount);

private:
    struct StreamHandle {
        int         direction;
        std::string format;
        bool        active;
    };

    /* ── Serial helpers ─────────────────────────────────────────────────── */
    SerialPort          _serial;
    std::string         _serialPath;
    mutable std::mutex  _serialMutex;

    void        _serialWriteLocked(const std::string &line);
    std::string _serialReadLineLocked(int timeoutMs = 500);
    std::string _getParam(const std::string &cmd);
    bool        _setParam(const std::string &cmd, const std::string &val,
                          int timeoutMs = 300, int maxAttempts = 6);

    /* ── Hardware configuration ─────────────────────────────────────────── */
    bool        _isDDC;             // true = Pico-Dev-iCE FPGA DDC/DUC; false = Si5351 Tayloe
    bool        _txSupported;       // true when full-duplex / TX playback is available
    bool        _johnsonMode;       // true = chip outputs 4× RF (Tayloe mode)
    bool        _johnsonAvailable;  // true if v0.2 firmware (MODE,JOHNSON capable)
    double      _crystalFreq;       // Master clock / crystal freq in Hz
    double      _rxFreq;            // Current RX center frequency in Hz
    double      _txFreq;            // Current TX center frequency in Hz
    std::string _firmwareVersion;   // Firmware version string
    std::string _sdrMode;           // DDC, DIRECT, or JOHNSON
    std::string _pllStatus;         // Return status of tuning command
    uint8_t     _pgaCode;           // PGA attenuator code (0..15)
    uint8_t     _txHwGain;          // Hardware FPGA TXGAIN code (0..255)
    int         _refMux;            // REF Multiplexer (0 = RX Antenna, 1 = VNA)
    std::string _txAntenna;         // TX antenna label ("TX")
    std::string _txMode;            // DUC modulator mode ("IQ", "CW", "TONE")

    /* ── TX CDC & digital drive configuration ───────────────────────────── */
    std::string _txFreqCmd;         // "TXFREQ" (auto-falls back to "FREQ") or "FREQ"
    std::string _pttCmd;            // "TX", "PTT", "TR", "TR_INV", or "NONE"
    bool        _pttAutoDisabled;   // true if firmware rejected _pttCmd
    bool        _pttState;          // current asserted PTT state
    double      _txGainDb;          // Digital TX gain in dB [-60..0]
    std::atomic<float> _txGainLinear; // Linear TX scale factor [0..1]

    void        _setPtt(bool enable);

    /* ── DDC / DUC / Si5351a Tuning ─────────────────────────────────────── */
    void         _programFrequencyDDC(const std::string &cmd, double rfHz);
    Si5351Params _computeSi5351(double rfHz) const;
    void         _programSi5351(double rfHz);
    static std::pair<int64_t,int64_t> _limitDenominator(
        int64_t num, int64_t den, int64_t maxDen);

    /* ── miniaudio full-duplex capture + playback ───────────────────────── */
    void       *_audio;             // AudioImpl*; cast in Streaming.cpp
    std::mutex  _audioMutex;        // guards _audio, _deviceStarted, _rxActive, _txActive
    bool        _deviceStarted;
    double      _sampleRate;
    int         _audioBits;         // 16 (new full-duplex UAC1) or 24 (legacy S24_3LE)
    std::string _audioDeviceName;   // e.g. "DDC SDR 2026", "WWU SDR"
    std::string _rxFormat;
    std::string _txFormat;
    std::atomic<bool> _rxActive;
    std::atomic<bool> _txActive;

    /* ── RX Ring buffer (audio thread → readStream) ─────────────────────── */
    static constexpr size_t RX_RING_FRAMES = 131072; // ~2.7 s at 48 kHz
    std::vector<float>      _rxRing;                 // interleaved [I,Q,I,Q,...]
    size_t                  _rxRingHead;
    size_t                  _rxRingTail;
    size_t                  _rxRingCount;
    bool                    _rxRingOverflow;
    std::mutex              _rxRingMutex;
    std::condition_variable _rxRingCond;

    /* ── TX Ring buffer (writeStream → audio thread) ────────────────────── */
    static constexpr size_t TX_RING_FRAMES = 16384;  // ~341 ms max buffer at 48 kHz
    std::vector<float>      _txRing;                 // interleaved [I,Q,I,Q,...]
    size_t                  _txRingHead;
    size_t                  _txRingTail;
    size_t                  _txRingCount;
    bool                    _txHasWritten;
    bool                    _txRingUnderflow;
    std::mutex              _txRingMutex;
    std::condition_variable _txRingCond;

    void _setupAudio();
    void _teardownAudio();
};
