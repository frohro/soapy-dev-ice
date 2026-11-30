// Settings.cpp — Constructor, DDC/DUC & Si5351a frequency control, sample rate, RX PGA & TX drive gain, and settings.
//
// Supports both:
//   - Pico-Dev-iCE Full-Duplex DDC/DUC SDR (16-bit UAC1 I/Q, FREQ/TXFREQ, PGA, REF, PTT/TX)
//   - WWU 2026 Tayloe SDR (Si5351 multi-synth math, 0.5-30 MHz, RX-only)

#include "Soapy2026SDR.hpp"
#include "AudioImpl.hpp"
#include <SoapySDR/Logger.hpp>
#include <stdexcept>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <sstream>

// ─── Constructor ─────────────────────────────────────────────────────────────

Soapy2026SDR::Soapy2026SDR(const SoapySDR::Kwargs &args)
    : _isDDC(false)
    , _txSupported(false)
    , _johnsonMode(false)
    , _johnsonAvailable(false)
    , _crystalFreq(30720000.0)
    , _rxFreq(7100000.0)
    , _txFreq(7100000.0)
    , _sdrMode("DDC")
    , _pgaCode(0)
    , _txHwGain(255)
    , _refMux(0)
    , _txAntenna("TX")
    , _txMode("IQ")
    , _txFreqCmd("TXFREQ")
    , _pttCmd("TX")
    , _pttAutoDisabled(false)
    , _pttState(false)
    , _txGainDb(0.0)
    , _txGainLinear(1.0f)
    , _audio(nullptr)
    , _deviceStarted(false)
    , _sampleRate(48000.0)
    , _audioBits(16)
    , _audioDeviceName("DDC SDR 2026")
    , _rxFormat(SOAPY_SDR_CF32)
    , _txFormat(SOAPY_SDR_CF32)
    , _rxActive(false)
    , _txActive(false)
    , _rxRingHead(0), _rxRingTail(0), _rxRingCount(0), _rxRingOverflow(false)
    , _txRingHead(0), _txRingTail(0), _txRingCount(0), _txHasWritten(false), _txRingUnderflow(false)
{
    if (args.count("audio_label"))
        _audioDeviceName = args.at("audio_label");
    if (args.count("tx_freq_cmd") && !args.at("tx_freq_cmd").empty())
        _txFreqCmd = args.at("tx_freq_cmd");
    if (args.count("ptt_cmd") && !args.at("ptt_cmd").empty())
        _pttCmd = args.at("ptt_cmd");
    if (args.count("tx_gain") && !args.at("tx_gain").empty()) {
        int g = std::atoi(args.at("tx_gain").c_str());
        _txHwGain = static_cast<uint8_t>(std::max(0, std::min(255, g)));
    }
    if (args.count("tx_mode") && !args.at("tx_mode").empty())
        _txMode = args.at("tx_mode");

    bool audioBitsExplicit = false;
    if (args.count("audio_bits")) {
        int b = std::atoi(args.at("audio_bits").c_str());
        if (b == 16 || b == 24) {
            _audioBits = b;
            audioBitsExplicit = true;
        }
    }

    // ── Open serial port ──────────────────────────────────────────────────
    _serialPath = args.count("serial_port") ? args.at("serial_port") : "";
    if (_serialPath.empty())
        throw std::runtime_error("Soapy2026SDR: no serial_port specified");

    if (!_serial.open(_serialPath, 115200))
        throw std::runtime_error("Soapy2026SDR: cannot open " + _serialPath);

    SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: opened serial %s", _serialPath.c_str());

    // ── Board reset + ready handshake ─────────────────────────────────────
    {
        std::lock_guard<std::mutex> lk(_serialMutex);
        char ctrlcd[] = {0x03, 0x04, 0};
        _serial.writeLine(std::string(ctrlcd));
        _serial.flushInput();

        // Wait for "SDR ready"
        for (int i = 0; i < 30; i++) {
            std::string line = _serialReadLineLocked(200);
            if (line.find("SDR ready") != std::string::npos) break;
        }
    }

    // ── Query firmware parameters ─────────────────────────────────────────
    _firmwareVersion = _getParam("VER");
    SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: firmware %s", _firmwareVersion.c_str());

    std::string xtalStr = _getParam("XTAL");
    double xtal = std::atof(xtalStr.c_str());
    if (xtal > 0.0) _crystalFreq = xtal;
    SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: master clock %.3f Hz", _crystalFreq);

    std::string modeStr = _getParam("MODE");
    _sdrMode = modeStr.empty() ? "DIRECT" : modeStr;

    if (_sdrMode == "DDC" || _sdrMode == "DUC" || _sdrMode == "DUPLEX" ||
        _firmwareVersion.find("DDC") != std::string::npos ||
        _firmwareVersion.find("DUC") != std::string::npos) {
        _isDDC = true;
        if (!audioBitsExplicit) _audioBits = 16; // Full-duplex firmware uses 16-bit UAC1
        if (!args.count("audio_label")) {
            _audioDeviceName = "DDC SDR 2026";
        }
        SoapySDR_logf(SOAPY_SDR_INFO,
                      "2026SDR: detected Pico-Dev-iCE DDC/DUC architecture (%d-bit UAC1)",
                      _audioBits);
    } else {
        _isDDC = false;
        if (!audioBitsExplicit) _audioBits = 24; // Legacy Tayloe PCM1808 uses 24-bit UAC1
        _johnsonMode      = (_sdrMode == "JOHNSON");
        _johnsonAvailable = (_sdrMode == "JOHNSON");
        if (!args.count("audio_label")) {
            _audioDeviceName = "WWU SDR";
        }
        SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: detected Tayloe architecture, mode %s",
                      _johnsonMode ? "JOHNSON" : "DIRECT");
    }

    // ── Set initial sample rate ───────────────────────────────────────────
    _setParam("RATE", std::to_string((int)_sampleRate));

    // ── Set initial gain & antenna if DDC/DUC ─────────────────────────────
    if (_isDDC) {
        _pgaCode = 0; // 0 = straight path (+40 dB nominal gain)
        _setParam("PGA", "0");
        _refMux = 0;  // 0 = SDR RF Antenna RX
        _setParam("REF", "0");
        _setParam("TXMODE", _txMode);
        _setParam("TXGAIN", std::to_string((int)_txHwGain));
    }

    // ── Pre-allocate RX and TX ring buffers ───────────────────────────────
    _rxRing.assign(RX_RING_FRAMES * 2, 0.0f);
    _txRing.assign(TX_RING_FRAMES * 2, 0.0f);

    // ── Initialize miniaudio (sets up _audio and _txSupported) ────────────
    {
        std::lock_guard<std::mutex> lk(_audioMutex);
        _setupAudio(); // defined in Streaming.cpp
    }
}

Soapy2026SDR::~Soapy2026SDR()
{
    _rxActive = false;
    _txActive = false;
    if (_pttState) {
        _setPtt(false);
    }
    {
        std::lock_guard<std::mutex> lk(_audioMutex);
        _teardownAudio(); // defined in Streaming.cpp
    }
    _serial.close();
}

// ─── Identification ───────────────────────────────────────────────────────────

std::string Soapy2026SDR::getDriverKey() const { return "2026SDR"; }

std::string Soapy2026SDR::getHardwareKey() const
{
    if (_isDDC) return _txSupported ? "Pico-Dev-iCE-DDC-DUC" : "Pico-Dev-iCE-DDC";
    return _johnsonAvailable ? "WWU-2026-v0.2" : "WWU-2026-v0.1";
}

SoapySDR::Kwargs Soapy2026SDR::getHardwareInfo() const
{
    SoapySDR::Kwargs info;
    info["firmware"]    = _firmwareVersion;
    info["crystal_hz"]  = std::to_string(_crystalFreq);
    info["mixer_mode"]  = _sdrMode;
    info["is_ddc"]      = _isDDC ? "yes" : "no";
    info["full_duplex"] = _txSupported ? "yes" : "no";
    info["audio_bits"]  = std::to_string(_audioBits);
    info["serial_port"] = _serialPath;
    info["audio_label"] = _audioDeviceName;
    return info;
}

// ─── Channels ────────────────────────────────────────────────────────────────

size_t Soapy2026SDR::getNumChannels(int direction) const
{
    if (direction == SOAPY_SDR_RX) return 1;
    if (direction == SOAPY_SDR_TX) return _txSupported ? 1 : 0;
    return 0;
}

bool Soapy2026SDR::getFullDuplex(int, size_t) const
{
    return _txSupported;
}

// ─── Antenna ─────────────────────────────────────────────────────────────────

std::vector<std::string> Soapy2026SDR::listAntennas(int dir, size_t) const
{
    if (dir == SOAPY_SDR_TX) {
        return _txSupported ? std::vector<std::string>{"TX"} : std::vector<std::string>{};
    }
    if (_isDDC) {
        return {"RX", "VNA"};
    }
    return {"RX"};
}

void Soapy2026SDR::setAntenna(int dir, size_t, const std::string &name)
{
    if (dir == SOAPY_SDR_TX) {
        _txAntenna = name.empty() ? "TX" : name;
        return;
    }
    if (!_isDDC) return;
    if (name == "VNA" || name == "vna" || name == "1") {
        _refMux = 1;
        _setParam("REF", "1");
        SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: REF mux set to VNA (1)");
    } else {
        _refMux = 0;
        _setParam("REF", "0");
        SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: REF mux set to SDR RF RX (0)");
    }
}

std::string Soapy2026SDR::getAntenna(int dir, size_t) const
{
    if (dir == SOAPY_SDR_TX) return _txAntenna;
    if (_isDDC && _refMux == 1) return "VNA";
    return "RX";
}

// ─── Gain (RX PGA Digital Step Attenuator & TX Digital Drive) ────────────────

std::vector<std::string> Soapy2026SDR::listGains(int dir, size_t) const
{
    if (dir == SOAPY_SDR_TX) {
        if (!_txSupported) return {};
        return _isDDC ? std::vector<std::string>{"TXGAIN", "TX"}
                      : std::vector<std::string>{"TX"};
    }
    if (_isDDC) {
        return {"PGA"};
    }
    return {};
}

SoapySDR::Range Soapy2026SDR::getGainRange(int dir, size_t, const std::string &name) const
{
    if (dir == SOAPY_SDR_TX) {
        if (!_txSupported) return SoapySDR::Range(0.0, 0.0);
        if (_isDDC && (name == "TXGAIN" || name == "tx_gain")) {
            return SoapySDR::Range(0.0, 255.0, 1.0);
        }
        return SoapySDR::Range(-60.0, 0.0, 1.0);
    }
    if (_isDDC) {
        return SoapySDR::Range(-15.0, 40.0, 5.0);
    }
    return SoapySDR::Range(0.0, 0.0);
}

SoapySDR::Range Soapy2026SDR::getGainRange(int dir, size_t ch) const
{
    return getGainRange(dir, ch, (dir == SOAPY_SDR_TX) ? "TX" : "PGA");
}

void Soapy2026SDR::setGain(int dir, size_t ch, const std::string &name, double value)
{
    if (ch != 0) return;

    if (dir == SOAPY_SDR_TX) {
        if (!_txSupported) return;
        if (_isDDC && (name == "TXGAIN" || name == "tx_gain")) {
            int code = static_cast<int>(std::lround(std::max(0.0, std::min(255.0, value))));
            _txHwGain = static_cast<uint8_t>(code);
            _setParam("TXGAIN", std::to_string(code));
            SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: hardware TXGAIN set to %d", code);
            return;
        }
        double clamped = std::max(-60.0, std::min(0.0, value));
        _txGainDb = clamped;
        float lin = (clamped <= -60.0) ? 0.0f : std::pow(10.0f, static_cast<float>(clamped) / 20.0f);
        _txGainLinear.store(lin);
        SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: TX digital gain set to %.1f dB (scale %.4f)",
                      _txGainDb, lin);
        return;
    }

    if (!_isDDC || dir != SOAPY_SDR_RX) return;

    // Map nominal dB gain to PGA codes:
    // +40 dB -> 0x0 (straight path, 0 dB attenuation)
    // +35 dB -> 0x1 (5 dB attenuation)
    // +25 dB -> 0x3 (15 dB attenuation)
    // -15 dB -> 0xF (55 dB attenuation)
    uint8_t code = 0x0;
    if (value >= 37.5) {
        code = 0x0; // +40 dB
    } else if (value >= 30.0) {
        code = 0x1; // +35 dB
    } else if (value >= 5.0) {
        code = 0x3; // +25 dB
    } else {
        code = 0xF; // -15 dB
    }

    _pgaCode = code;
    _setParam("PGA", std::to_string((int)code));
    SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: PGA gain set to %.1f dB (mask 0x%X)",
                  getGain(dir, ch, name), code);
}

void Soapy2026SDR::setGain(int dir, size_t ch, double value)
{
    setGain(dir, ch, (dir == SOAPY_SDR_TX) ? "TX" : "PGA", value);
}

double Soapy2026SDR::getGain(int dir, size_t, const std::string &name) const
{
    if (dir == SOAPY_SDR_TX) {
        if (!_txSupported) return 0.0;
        if (_isDDC && (name == "TXGAIN" || name == "tx_gain")) {
            return static_cast<double>(_txHwGain);
        }
        return _txGainDb;
    }
    if (!_isDDC) return 0.0;
    switch (_pgaCode & 0xF) {
        case 0x0: return 40.0;
        case 0x1: return 35.0;
        case 0x3: return 25.0;
        case 0xF: return -15.0;
        default:  return 40.0 - (double)_pgaCode * 3.5;
    }
}

double Soapy2026SDR::getGain(int dir, size_t ch) const
{
    return getGain(dir, ch, (dir == SOAPY_SDR_TX) ? "TX" : "PGA");
}

// ─── Sample Rate ─────────────────────────────────────────────────────────────

std::vector<double> Soapy2026SDR::listSampleRates(int, size_t) const
{
    return {48000.0, 96000.0};
}

SoapySDR::RangeList Soapy2026SDR::getSampleRateRange(int, size_t) const
{
    return {
        SoapySDR::Range(48000.0, 48000.0),
        SoapySDR::Range(96000.0, 96000.0)
    };
}

double Soapy2026SDR::getSampleRate(int, size_t) const { return _sampleRate; }

void Soapy2026SDR::setSampleRate(int, size_t, double rate)
{
    if (rate != 48000.0 && rate != 96000.0)
        throw std::runtime_error("2026SDR: unsupported sample rate (use 48000 or 96000)");
    if (rate == _sampleRate) return;

    std::lock_guard<std::mutex> lk(_audioMutex);
    _sampleRate = rate;
    _setParam("RATE", std::to_string((int)rate));

    bool wasStarted = _deviceStarted;
    _teardownAudio();
    _setupAudio();

    if (wasStarted && _audio) {
        AudioImpl *ai = static_cast<AudioImpl *>(_audio);
        if (ai->deviceOk && ma_device_start(&ai->device) == MA_SUCCESS) {
            _deviceStarted = true;
        }
    }
    SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: sample rate set to %.0f Hz", rate);
}

// ─── Frequency ───────────────────────────────────────────────────────────────

std::vector<std::string> Soapy2026SDR::listFrequencies(int, size_t) const
{ return {"RF"}; }

SoapySDR::RangeList Soapy2026SDR::getFrequencyRange(int, size_t,
                                                      const std::string &) const
{
    if (_isDDC) {
        return {SoapySDR::Range(0.0, 30e6)};
    }
    double lo = _johnsonAvailable ? 500e3 : 3.8e6;
    return {SoapySDR::Range(lo, 30e6)};
}

double Soapy2026SDR::getFrequency(int dir, size_t, const std::string &) const
{
    return (dir == SOAPY_SDR_TX) ? _txFreq : _rxFreq;
}

void Soapy2026SDR::setFrequency(int dir, size_t ch, const std::string &name,
                                 double freq, const SoapySDR::Kwargs &)
{
    if (ch != 0 || name != "RF") return;
    if (dir != SOAPY_SDR_RX && dir != SOAPY_SDR_TX) return;

    if (_isDDC) {
        freq = std::max(0.0, std::min(30e6, freq));
        if (dir == SOAPY_SDR_TX) {
            if (!_txSupported) return;
            _programFrequencyDDC(_txFreqCmd, freq);
            _txFreq = freq;
            if (_txFreqCmd == "FREQ") {
                // Shared NCO firmware tunes both DDC and DUC with FREQ
                _rxFreq = freq;
            }
        } else {
            _programFrequencyDDC("FREQ", freq);
            _rxFreq = freq;
            if (_txFreqCmd == "FREQ") {
                _txFreq = freq;
            }
        }
    } else {
        if (dir != SOAPY_SDR_RX) return;
        double lo = _johnsonAvailable ? 500e3 : 3.8e6;
        freq = std::max(lo, std::min(30e6, freq));

        if (_johnsonAvailable) {
            bool needJohnson = (freq < 3.8e6);
            if (needJohnson != _johnsonMode) {
                _johnsonMode = needJohnson;
                _setParam("MODE", _johnsonMode ? "JOHNSON" : "DIRECT");
                SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: switched to %s mode",
                              _johnsonMode ? "JOHNSON" : "DIRECT");
            }
        }

        _programSi5351(freq);
        _rxFreq = freq;
    }
}

// ─── DDC / DUC Frequency Programming ─────────────────────────────────────────

void Soapy2026SDR::_programFrequencyDDC(const std::string &cmdName, double rfHz)
{
    uint32_t freqHz = (uint32_t)std::round(rfHz);

    auto sendFreq = [&](const std::string &c) -> std::string {
        std::lock_guard<std::mutex> lk(_serialMutex);
        std::ostringstream cmd;
        cmd << c << "," << freqHz;
        _serialWriteLocked(cmd.str());

        std::string lastLine;
        for (int attempt = 0; attempt < 4; attempt++) {
            std::string line = _serialReadLineLocked(200);
            if (line.empty()) continue;
            lastLine = line;
            if (lastLine.find("OK") != std::string::npos ||
                lastLine.find("ERR") != std::string::npos)
                break;
        }
        return lastLine;
    };

    std::string ok = sendFreq(cmdName);

    // If TXFREQ is not implemented in firmware, fall back seamlessly to shared FREQ
    if (cmdName == "TXFREQ" &&
        (ok.empty() || ok.find("ERR") != std::string::npos)) {
        SoapySDR_logf(SOAPY_SDR_INFO,
                      "2026SDR [DUC]: TXFREQ rejected/unanswered ('%s'); falling back to shared FREQ",
                      ok.c_str());
        _txFreqCmd = "FREQ";
        ok = sendFreq("FREQ");
    }

    _pllStatus = ok;
    SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR [%s]: tuned to %u Hz (status: %s)",
                  cmdName.c_str(), freqHz, ok.c_str());
}

// ─── PTT / T/R Control ───────────────────────────────────────────────────────

void Soapy2026SDR::_setPtt(bool enable)
{
    if (!_isDDC || _pttAutoDisabled || _pttCmd == "NONE") {
        _pttState = enable;
        return;
    }

    std::string cmd = _pttCmd;
    std::string val = enable ? "1" : "0";
    if (_pttCmd == "TR_INV") {
        cmd = "TR";
        val = enable ? "0" : "1"; // hardware ~T/R: 0 = TX, 1 = RX
    }

    bool ok = _setParam(cmd, val, 400, 4);
    if (!ok) {
        SoapySDR_logf(SOAPY_SDR_INFO,
                      "2026SDR: PTT command '%s,%s' not acknowledged by firmware; disabling automatic CDC PTT",
                      cmd.c_str(), val.c_str());
        _pttAutoDisabled = true;
    } else {
        SoapySDR_logf(SOAPY_SDR_INFO, "2026SDR: CDC PTT %s (%s,%s)",
                      enable ? "ON" : "OFF", cmd.c_str(), val.c_str());
    }
    _pttState = enable;
}

// ─── Settings / sensors ──────────────────────────────────────────────────────

SoapySDR::ArgInfoList Soapy2026SDR::getSettingInfo() const
{
    SoapySDR::ArgInfoList infos;
    auto make = [](const std::string &k, const std::string &desc, SoapySDR::ArgInfo::Type type) {
        SoapySDR::ArgInfo i;
        i.key = k; i.name = k; i.description = desc;
        i.type = type;
        return i;
    };
    infos.push_back(make("firmware_version", "Firmware version string", SoapySDR::ArgInfo::STRING));
    infos.push_back(make("crystal_freq_hz",  "Master clock frequency (Hz)", SoapySDR::ArgInfo::FLOAT));
    infos.push_back(make("mixer_mode",       "Current SDR mode: DDC, DIRECT, or JOHNSON", SoapySDR::ArgInfo::STRING));
    infos.push_back(make("audio_bits",       "UAC1 sample bit depth (16 or 24)", SoapySDR::ArgInfo::INT));
    infos.push_back(make("full_duplex",      "Whether full-duplex RX/TX is active (yes/no)", SoapySDR::ArgInfo::STRING));
    infos.push_back(make("pga_code",         "PGA digital step attenuator code (0..15)", SoapySDR::ArgInfo::INT));
    infos.push_back(make("tx_gain",          "Hardware FPGA TXGAIN scale (0..255)", SoapySDR::ArgInfo::INT));
    infos.push_back(make("tx_mode",          "DUC modulator mode (IQ, CW, TONE)", SoapySDR::ArgInfo::STRING));
    infos.push_back(make("ref_mux",          "RF Multiplexer (0=Antenna RX, 1=VNA)", SoapySDR::ArgInfo::INT));
    infos.push_back(make("tx_freq_cmd",      "CDC command for TX tuning (TXFREQ or FREQ)", SoapySDR::ArgInfo::STRING));
    infos.push_back(make("ptt_cmd",          "CDC PTT command prefix (TX, PTT, TR, TR_INV, or NONE)", SoapySDR::ArgInfo::STRING));
    infos.push_back(make("ptt",              "Manual PTT state (0=RX, 1=TX)", SoapySDR::ArgInfo::BOOL));
    infos.push_back(make("fpga_status",      "Active FPGA gateware image (RX/TX/DFU)", SoapySDR::ArgInfo::STRING));
    infos.push_back(make("fpga_load",        "Load FPGA image: RX or TX", SoapySDR::ArgInfo::STRING));
    infos.push_back(make("pll_status",       "Last tuning command status from firmware", SoapySDR::ArgInfo::STRING));
    return infos;
}

std::string Soapy2026SDR::readSetting(const std::string &key) const
{
    if (key == "firmware_version") return _firmwareVersion;
    if (key == "crystal_freq_hz")  return std::to_string(_crystalFreq);
    if (key == "mixer_mode")       return _sdrMode;
    if (key == "audio_bits")       return std::to_string(_audioBits);
    if (key == "full_duplex")      return _txSupported ? "yes" : "no";
    if (key == "pga_code")         return std::to_string((int)_pgaCode);
    if (key == "tx_gain")          return std::to_string((int)_txHwGain);
    if (key == "tx_mode")          return _txMode;
    if (key == "ref_mux")          return std::to_string(_refMux);
    if (key == "tx_freq_cmd")      return _txFreqCmd;
    if (key == "ptt_cmd")          return _pttCmd;
    if (key == "ptt")              return _pttState ? "true" : "false";
    if (key == "fpga_status") {
        if (_isDDC) {
            Soapy2026SDR *self = const_cast<Soapy2026SDR *>(this);
            return self->_getParam("FPGA,STATUS");
        }
        return "N/A";
    }
    if (key == "pll_status")       return _pllStatus;
    return "";
}

void Soapy2026SDR::writeSetting(const std::string &key, const std::string &value)
{
    if (key == "pga_code" && _isDDC) {
        uint8_t code = (uint8_t)std::strtoul(value.c_str(), nullptr, 10);
        _pgaCode = code;
        _setParam("PGA", std::to_string((int)code));
    } else if (key == "tx_gain" && _isDDC) {
        int code = std::max(0, std::min(255, std::atoi(value.c_str())));
        _txHwGain = static_cast<uint8_t>(code);
        _setParam("TXGAIN", std::to_string(code));
    } else if (key == "tx_mode" && _isDDC && !value.empty()) {
        _txMode = value;
        _setParam("TXMODE", _txMode);
    } else if (key == "ref_mux" && _isDDC) {
        int mux = std::atoi(value.c_str());
        _refMux = mux ? 1 : 0;
        _setParam("REF", std::to_string(_refMux));
    } else if (key == "fpga_load" && _isDDC) {
        _setParam("FPGA,LOAD", value);
    } else if (key == "tx_freq_cmd" && !value.empty()) {
        _txFreqCmd = value;
    } else if (key == "ptt_cmd" && !value.empty()) {
        _pttCmd = value;
        _pttAutoDisabled = false;
    } else if (key == "ptt" && _isDDC) {
        bool en = (value == "1" || value == "true" || value == "TRUE");
        _pttAutoDisabled = false;
        _setPtt(en);
    }
}

// ─── Serial helpers ───────────────────────────────────────────────────────────

void Soapy2026SDR::_serialWriteLocked(const std::string &line)
{
    _serial.flushInput();
    _serial.writeLine(line);
}

std::string Soapy2026SDR::_serialReadLineLocked(int timeoutMs)
{
    return _serial.readLine(timeoutMs);
}

std::string Soapy2026SDR::_getParam(const std::string &cmd)
{
    std::lock_guard<std::mutex> lk(_serialMutex);
    _serialWriteLocked(cmd);
    std::string result;
    for (int attempt = 0; attempt < 10; attempt++) {
        std::string line = _serialReadLineLocked(500);
        if (line.empty()) continue;
        if (line == "OK") {
            if (!result.empty()) return result;
            return "OK";
        }
        if (line == "ERR" || line.find("ERROR") != std::string::npos) {
            return line;
        }
        auto comma = line.find(',');
        if (comma != std::string::npos) {
            result = line.substr(comma + 1);
        } else {
            result = line;
        }
    }
    return result;
}

bool Soapy2026SDR::_setParam(const std::string &cmd, const std::string &val,
                             int timeoutMs, int maxAttempts)
{
    std::lock_guard<std::mutex> lk(_serialMutex);
    _serialWriteLocked(cmd + "," + val);
    for (int attempt = 0; attempt < maxAttempts; attempt++) {
        std::string line = _serialReadLineLocked(timeoutMs);
        if (line.empty()) continue;
        if (line.find("ERR") != std::string::npos ||
            line.find("ERROR") != std::string::npos)
            return false;
        if (line.find("OK") != std::string::npos)
            return true;
    }
    return false;
}

// ─── Si5351a math (for Tayloe board) ──────────────────────────────────────────

std::pair<int64_t,int64_t>
Soapy2026SDR::_limitDenominator(int64_t num, int64_t den, int64_t maxDen)
{
    auto gcd = [](int64_t a, int64_t b) -> int64_t {
        if (a < 0) a = -a;
        if (b < 0) b = -b;
        while (b) { a %= b; std::swap(a, b); } return a;
    };
    int64_t g = gcd(num, den);
    if (g > 0) { num /= g; den /= g; }
    if (den <= maxDen) return {num, den};

    int64_t origNum = num, origDen = den;
    int64_t p0=0, q0=1, p1=1, q1=0;
    int64_t n = num, d = den;
    while (true) {
        int64_t a  = n / d;
        int64_t q2 = q0 + a * q1;
        if (q2 > maxDen) break;
        int64_t p2 = p0 + a * p1;
        p0 = p1; q0 = q1;
        p1 = p2; q1 = q2;
        int64_t newN = d; d = n - a * d; n = newN;
    }
    int64_t k  = (maxDen - q0) / q1;
    int64_t pa = p0 + k * p1, qa = q0 + k * q1;
    int64_t pb = p1,          qb = q1;

    double diff_a = std::abs((double)pa * origDen - (double)origNum * qa) * qb;
    double diff_b = std::abs((double)pb * origDen - (double)origNum * qb) * qa;
    return (diff_b <= diff_a) ? std::make_pair(pb, qb)
                              : std::make_pair(pa, qa);
}

Si5351Params Soapy2026SDR::_computeSi5351(double rfHz) const
{
    double si5351d = rfHz * (_johnsonMode ? 4.0 : 1.0);
    int64_t si5351_hz = (int64_t)std::round(si5351d);

    int nStep    = _johnsonMode ? 1 : 2;
    int nMinBase = _johnsonMode ? 4 : 6;
    int nMaxBase = _johnsonMode ? 127 : 126;

    int nMin = std::max(nMinBase, (int)std::ceil(600000000.0 / si5351d));
    int nMax = std::min(nMaxBase, (int)(900000000.0 / si5351d));
    if (!_johnsonMode && nMin % 2 != 0) nMin++;

    if (nMin > nMax) {
        return {si5351_hz, nMin, 0, 0, 1, 0, 0, 1};
    }

    int     bestN = -1;
    int64_t exactM = 0;
    for (int n = nMin; n <= nMax; n += nStep) {
        double mf = si5351d * n / _crystalFreq;
        if (mf <= 14.0 || mf >= 91.0) continue;
        int64_t mi = (int64_t)std::round(mf);
        if (std::abs(mf - (double)mi) < 1e-4) {
            bestN = n; exactM = mi; break;
        }
    }

    int64_t a, b, c;
    int     nVal;
    if (bestN >= 0) {
        nVal = bestN; a = exactM; b = 0; c = 1;
    } else {
        nVal = nMin;
        int64_t num = si5351_hz * (int64_t)nVal;
        int64_t den = (int64_t)std::round(_crystalFreq);
        std::pair<int64_t,int64_t> frac = _limitDenominator(num, den, 1048575LL);
        a = frac.first / frac.second;
        b = frac.first - a * frac.second;
        c = frac.second;
    }

    int64_t floorTerm = (int64_t)std::floor(128.0 * b / c);
    int64_t p1 = 128 * a + floorTerm - 512;
    int64_t p2 = 128 * b - c * floorTerm;
    int64_t p3 = c;

    return {si5351_hz, nVal, a, b, c, p1, p2, p3};
}

void Soapy2026SDR::_programSi5351(double rfHz)
{
    Si5351Params p = _computeSi5351(rfHz);

    std::string ok;
    {
        std::lock_guard<std::mutex> lk(_serialMutex);
        std::ostringstream cmd;
        cmd << "FREQ,"
            << p.si5351_hz << ","
            << p.n << ","
            << p.a << ","
            << p.b << ","
            << p.c << ","
            << p.p1 << ","
            << p.p2 << ","
            << p.p3;

        _serialWriteLocked(cmd.str());

        for (int attempt = 0; attempt < 3; attempt++) {
            std::string line = _serialReadLineLocked(300);
            if (line.empty()) continue;
            ok = line;
            if (ok.rfind("OK", 0) == 0) break;
        }
    }

    _pllStatus = ok;
    if (ok.rfind("OK", 0) == 0) {
        std::vector<std::string> parts;
        std::istringstream ss(ok);
        std::string tok;
        while (std::getline(ss, tok, ',')) parts.push_back(tok);

        std::string ptype = (parts.size() >= 2) ? parts[1] : "?";
        int64_t offset = (parts.size() >= 3) ? std::atoll(parts[2].c_str()) : 0;

        SoapySDR_logf(SOAPY_SDR_INFO,
            "2026SDR: LO=%.0f Hz  type=%s  offset=%+lld Hz  N=%d  M=%lld+%lld/%lld",
            rfHz, ptype.c_str(), (long long)offset,
            p.n, (long long)p.a, (long long)p.b, (long long)p.c);
    } else {
        SoapySDR_logf(SOAPY_SDR_WARNING,
            "2026SDR: unexpected FREQ reply: '%s'", ok.c_str());
    }
}
