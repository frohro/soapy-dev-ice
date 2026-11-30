// Streaming.cpp — Full-duplex miniaudio I/Q capture/playback + SoapySDR stream API
// for Pico-Dev-iCE DDC/DUC SDR and WWU 2026 SDR.
//
// miniaudio is the audio backend (single-header, cross-platform).
// #define MINIAUDIO_IMPLEMENTATION must appear in exactly ONE translation unit.
//
// Full-Duplex Data Flow (16-bit UAC1):
//   RX: FPGA DDC -> I2S -> RP2040 -> USB UAC1 (S16_LE) -> miniaudio capture -> _rxRing -> readStream()
//   TX: writeStream() -> _txRing -> miniaudio playback (scale + clamp) -> USB UAC1 (S16_LE) -> RP2040 -> I2S -> FPGA DUC

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
#include "AudioImpl.hpp"
#include "Soapy2026SDR.hpp"

#include <SoapySDR/Logger.hpp>
#include <SoapySDR/Formats.hpp>
#include <chrono>
#include <cstring>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>
#include <algorithm>

// ─── miniaudio data callback (called on audio thread) ────────────────────────

static void maDataCallback(ma_device *dev, void *output,
                           const void *input, ma_uint32 frameCount)
{
    if (!dev || !dev->pUserData) return;
    auto *self = static_cast<Soapy2026SDR *>(dev->pUserData);
    self->_audioCallback(output, input, frameCount);
}

// Public: called from maDataCallback on the audio thread
void Soapy2026SDR::_audioCallback(void *output, const void *input, unsigned int frameCount)
{
    // ── 1. TX Playback (Host -> USB UAC1 -> FPGA DUC) ────────────────────────
    if (output != nullptr) {
        const size_t bytesPerFrame = (_audioBits == 16) ? 4 : 6;
        bool needNotifyTx = false;

        {
            std::lock_guard<std::mutex> lock(_txRingMutex);

            if (!_txActive.load(std::memory_order_acquire) || _txRingCount == 0) {
                std::memset(output, 0, frameCount * bytesPerFrame);
                if (_txActive.load(std::memory_order_acquire) && _txHasWritten) {
                    _txRingUnderflow = true;
                }
            } else {
                const size_t toCopy = std::min<size_t>(frameCount, _txRingCount);
                const float gain = _txGainLinear.load(std::memory_order_relaxed);

                if (_audioBits == 16) {
                    auto *dst = static_cast<int16_t *>(output);
                    for (size_t i = 0; i < toCopy; i++) {
                        float I = _txRing[_txRingHead]     * gain;
                        float Q = _txRing[_txRingHead + 1] * gain;

                        I = std::max(-1.0f, std::min(1.0f, I));
                        Q = std::max(-1.0f, std::min(1.0f, Q));

                        long iVal = std::lrintf(I * 32767.0f);
                        long qVal = std::lrintf(Q * 32767.0f);
                        dst[i * 2 + 0] = static_cast<int16_t>(std::max(-32768L, std::min(32767L, iVal)));
                        dst[i * 2 + 1] = static_cast<int16_t>(std::max(-32768L, std::min(32767L, qVal)));

                        _txRingHead = (_txRingHead + 2) % _txRing.size();
                        _txRingCount--;
                    }
                } else {
                    auto *dst = static_cast<uint8_t *>(output);
                    for (size_t i = 0; i < toCopy; i++) {
                        float I = std::max(-1.0f, std::min(1.0f, _txRing[_txRingHead]     * gain));
                        float Q = std::max(-1.0f, std::min(1.0f, _txRing[_txRingHead + 1] * gain));

                        int32_t rawI = static_cast<int32_t>(std::llround(I * 8388607.0f));
                        int32_t rawQ = static_cast<int32_t>(std::llround(Q * 8388607.0f));
                        rawI = std::max(-8388608, std::min(8388607, rawI));
                        rawQ = std::max(-8388608, std::min(8388607, rawQ));

                        uint8_t *p = dst + i * 6;
                        p[0] = (uint8_t)(rawI & 0xFF);
                        p[1] = (uint8_t)((rawI >> 8) & 0xFF);
                        p[2] = (uint8_t)((rawI >> 16) & 0xFF);
                        p[3] = (uint8_t)(rawQ & 0xFF);
                        p[4] = (uint8_t)((rawQ >> 8) & 0xFF);
                        p[5] = (uint8_t)((rawQ >> 16) & 0xFF);

                        _txRingHead = (_txRingHead + 2) % _txRing.size();
                        _txRingCount--;
                    }
                }

                if (toCopy < frameCount) {
                    uint8_t *tail = static_cast<uint8_t *>(output) + toCopy * bytesPerFrame;
                    std::memset(tail, 0, (frameCount - toCopy) * bytesPerFrame);
                    if (_txHasWritten) {
                        _txRingUnderflow = true;
                    }
                }

                needNotifyTx = (toCopy > 0);
            }
        }

        if (needNotifyTx) {
            _txRingCond.notify_all();
        }
    }

    // ── 2. RX Capture (FPGA DDC -> USB UAC1 -> Host) ─────────────────────────
    if (input != nullptr && _rxActive.load(std::memory_order_acquire)) {
        {
            std::lock_guard<std::mutex> lock(_rxRingMutex);

            if (_audioBits == 16) {
                // Interleaved S16_LE (4 bytes per stereo frame: I=ch0, Q=ch1)
                const int16_t *src = static_cast<const int16_t *>(input);
                for (unsigned int i = 0; i < frameCount; i++) {
                    if (_rxRingCount >= RX_RING_FRAMES) {
                        _rxRingHead = (_rxRingHead + 2) % _rxRing.size();
                        _rxRingCount--;
                        _rxRingOverflow = true;
                    }
                    float I = static_cast<float>(src[i * 2 + 0]) / 32768.0f;
                    float Q = static_cast<float>(src[i * 2 + 1]) / 32768.0f;
                    _rxRing[_rxRingTail]     = I;
                    _rxRing[_rxRingTail + 1] = Q;
                    _rxRingTail = (_rxRingTail + 2) % _rxRing.size();
                    _rxRingCount++;
                }
            } else {
                // Legacy interleaved S24_3LE (6 bytes per stereo frame)
                const uint8_t *src = static_cast<const uint8_t *>(input);
                for (unsigned int i = 0; i < frameCount; i++) {
                    if (_rxRingCount >= RX_RING_FRAMES) {
                        _rxRingHead = (_rxRingHead + 2) % _rxRing.size();
                        _rxRingCount--;
                        _rxRingOverflow = true;
                    }
                    const uint8_t *p = src + i * 6;
                    int32_t rawI = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16));
                    if (rawI & 0x800000) rawI |= 0xFF000000;
                    int32_t rawQ = (int32_t)((uint32_t)p[3] | ((uint32_t)p[4] << 8) | ((uint32_t)p[5] << 16));
                    if (rawQ & 0x800000) rawQ |= 0xFF000000;

                    float I = static_cast<float>(rawI) / 8388608.0f;
                    float Q = static_cast<float>(rawQ) / 8388608.0f;
                    _rxRing[_rxRingTail]     = I;
                    _rxRing[_rxRingTail + 1] = Q;
                    _rxRingTail = (_rxRingTail + 2) % _rxRing.size();
                    _rxRingCount++;
                }
            }
        }

        _rxRingCond.notify_one();
    }
}

// ─── Audio device setup / teardown ───────────────────────────────────────────

#ifdef __linux__
// Scan /proc/asound/cards to find the ALSA short card name for a device
// whose description contains the given search string (case-insensitive).
static std::string _findAlsaCardName(const std::string &needle)
{
    auto toLower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), ::tolower);
        return s;
    };
    std::string lcNeedle = toLower(needle);

    FILE *f = fopen("/proc/asound/cards", "r");
    if (!f) return "";

    char line[256];
    std::string shortName;
    while (fgets(line, sizeof(line), f)) {
        std::string l = line;
        auto lb = l.find('[');
        auto rb = l.find(']');
        if (lb == std::string::npos || rb == std::string::npos) continue;
        std::string candidate = l.substr(lb + 1, rb - lb - 1);
        while (!candidate.empty() && candidate.back() == ' ') candidate.pop_back();
        while (!candidate.empty() && candidate.front() == ' ') candidate.erase(candidate.begin());
        if (toLower(l).find(lcNeedle) != std::string::npos) {
            shortName = candidate;
            break;
        }
    }
    fclose(f);
    return shortName;
}
#endif

static bool _findDeviceByName(ma_context *ctx,
                              const std::vector<std::string> &needles,
                              bool wantPlayback,
                              ma_device_id &outCaptureId,
                              ma_device_id &outPlaybackId,
                              bool &hasCapture,
                              bool &hasPlayback)
{
    hasCapture = false;
    hasPlayback = false;

    ma_device_info *pPlay = nullptr;
    ma_uint32 playCount = 0;
    ma_device_info *pCap = nullptr;
    ma_uint32 capCount = 0;
    if (ma_context_get_devices(ctx, &pPlay, &playCount, &pCap, &capCount) != MA_SUCCESS) {
        return false;
    }

    auto toLower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), ::tolower);
        return s;
    };

    for (const auto &needle : needles) {
        std::string lc = toLower(needle);
        for (ma_uint32 i = 0; i < capCount; i++) {
            if (toLower(pCap[i].name).find(lc) != std::string::npos) {
                outCaptureId = pCap[i].id;
                hasCapture = true;
                break;
            }
        }
        if (wantPlayback) {
            for (ma_uint32 i = 0; i < playCount; i++) {
                if (toLower(pPlay[i].name).find(lc) != std::string::npos) {
                    outPlaybackId = pPlay[i].id;
                    hasPlayback = true;
                    break;
                }
            }
        }
        if (hasCapture && (!wantPlayback || hasPlayback)) {
            return true;
        }
    }
    return hasCapture;
}

void Soapy2026SDR::_setupAudio()
{
    AudioImpl *ai = new AudioImpl();

#ifdef __linux__
    // Direct ALSA backend bypasses PipeWire / PulseAudio resampling
    ma_backend backends[] = { ma_backend_alsa };
    ma_context_config ctxCfg = ma_context_config_init();
    if (ma_context_init(backends, 1, &ctxCfg, &ai->context) != MA_SUCCESS) {
        delete ai;
        throw std::runtime_error("2026SDR: failed to initialize miniaudio ALSA context");
    }
#else
    ma_context_config ctxCfg = ma_context_config_init();
    if (ma_context_init(nullptr, 0, &ctxCfg, &ai->context) != MA_SUCCESS) {
        delete ai;
        throw std::runtime_error("2026SDR: failed to initialize miniaudio context");
    }
#endif
    ai->contextOk = true;

    std::vector<std::string> searchNeedles;
    if (!_audioDeviceName.empty()) {
        searchNeedles.push_back(_audioDeviceName);
    }
    searchNeedles.push_back("DDC SDR 2026");
    searchNeedles.push_back("DDC SDR");
    searchNeedles.push_back("D2026");
    searchNeedles.push_back("WWU SDR");
    searchNeedles.push_back("sdr");

    ma_device_id capId;
    ma_device_id playId;
    MA_ZERO_OBJECT(&capId);
    MA_ZERO_OBJECT(&playId);
    ma_device_id *pCapId = nullptr;
    ma_device_id *pPlayId = nullptr;
    std::string hwDeviceStr;

#ifdef __linux__
    for (const auto &needle : searchNeedles) {
        std::string cardName = _findAlsaCardName(needle);
        if (!cardName.empty()) {
            hwDeviceStr = "hw:CARD=" + cardName + ",DEV=0";
            strncpy(capId.alsa, hwDeviceStr.c_str(), sizeof(capId.alsa) - 1);
            strncpy(playId.alsa, hwDeviceStr.c_str(), sizeof(playId.alsa) - 1);
            pCapId  = &capId;
            pPlayId = &playId;
            SoapySDR_logf(SOAPY_SDR_INFO,
                "2026SDR: matched ALSA card '%s' for '%s' → device '%s'",
                cardName.c_str(), needle.c_str(), hwDeviceStr.c_str());
            break;
        }
    }
#endif

    if (!pCapId) {
        bool hasCap = false, hasPlay = false;
        if (_findDeviceByName(&ai->context, searchNeedles, _isDDC,
                              capId, playId, hasCap, hasPlay)) {
            if (hasCap)  pCapId  = &capId;
            if (hasPlay) pPlayId = &playId;
        } else {
            SoapySDR_logf(SOAPY_SDR_WARNING,
                "2026SDR: could not find matching SDR audio card; using default device");
        }
    }

    auto tryInit = [&](bool duplex, int bits) -> bool {
        ma_format fmt = (bits == 16) ? ma_format_s16 : ma_format_s24;
        ma_device_config devCfg = ma_device_config_init(
            duplex ? ma_device_type_duplex : ma_device_type_capture);

        devCfg.capture.pDeviceID   = pCapId;
        devCfg.capture.format      = fmt;
        devCfg.capture.channels    = 2; // stereo: L=I, R=Q

        if (duplex) {
            devCfg.playback.pDeviceID = pPlayId ? pPlayId : pCapId;
            devCfg.playback.format    = fmt;
            devCfg.playback.channels  = 2; // stereo: L=I, R=Q
        }

        devCfg.sampleRate          = (ma_uint32)_sampleRate;
        devCfg.dataCallback        = maDataCallback;
        devCfg.pUserData           = this;
        devCfg.alsa.noAutoResample = MA_TRUE;

        if (ma_device_init(&ai->context, &devCfg, &ai->device) == MA_SUCCESS) {
            _audioBits = bits;
            _txSupported = duplex;
            ai->deviceOk = true;
            return true;
        }
        return false;
    };

    bool initialized = false;
    if (_isDDC) {
        // Primary path for full-duplex DDC/DUC firmware: 16-bit (or configured) duplex UAC1
        initialized = tryInit(true, _audioBits);
        if (!initialized) {
            SoapySDR_logf(SOAPY_SDR_WARNING,
                "2026SDR: full-duplex %d-bit init failed on '%s'; falling back to capture-only",
                _audioBits, hwDeviceStr.empty() ? "default" : hwDeviceStr.c_str());
            initialized = tryInit(false, _audioBits);
        }
        if (!initialized && _audioBits == 16) {
            // Fallback for older 24-bit RX-only DDC firmware
            initialized = tryInit(false, 24);
        }
    } else {
        initialized = tryInit(false, _audioBits);
    }

    if (!initialized) {
        ma_context_uninit(&ai->context);
        delete ai;
        throw std::runtime_error("2026SDR: failed to open audio device '"
                                 + (hwDeviceStr.empty() ? std::string("default") : hwDeviceStr) + "'");
    }

    _audio = static_cast<void *>(ai);
    _deviceStarted = false;

    SoapySDR_logf(SOAPY_SDR_INFO,
                  "2026SDR: audio %s initialized (%d-bit UAC1, %.0f Hz) on %s",
                  _txSupported ? "full-duplex (RX+TX)" : "capture-only (RX)",
                  _audioBits,
                  _sampleRate,
                  hwDeviceStr.empty() ? "default" : hwDeviceStr.c_str());
}

void Soapy2026SDR::_teardownAudio()
{
    if (!_audio) return;
    AudioImpl *ai = static_cast<AudioImpl *>(_audio);

    if (ai->deviceOk) {
        if (_deviceStarted) {
            ma_device_stop(&ai->device);
            _deviceStarted = false;
        }
        ma_device_uninit(&ai->device);
    }
    if (ai->contextOk) {
        ma_context_uninit(&ai->context);
    }
    delete ai;
    _audio = nullptr;
}

// ─── SoapySDR Stream API ─────────────────────────────────────────────────────

std::vector<std::string> Soapy2026SDR::getStreamFormats(int, size_t) const
{
    return {SOAPY_SDR_CF32, SOAPY_SDR_CS16};
}

std::string Soapy2026SDR::getNativeStreamFormat(int, size_t,
                                                  double &fullScale) const
{
    if (_audioBits == 16) {
        fullScale = 32768.0;
        return SOAPY_SDR_CS16;
    }
    fullScale = 1.0;
    return SOAPY_SDR_CF32;
}

SoapySDR::ArgInfoList Soapy2026SDR::getStreamArgsInfo(int dir, size_t) const
{
    SoapySDR::ArgInfoList infos;
    if (dir == SOAPY_SDR_TX) {
        SoapySDR::ArgInfo info;
        info.key = "ptt";
        info.name = "Automatic PTT";
        info.description = "Assert CDC PTT when TX stream is activated (true/false)";
        info.type = SoapySDR::ArgInfo::BOOL;
        info.value = "true";
        infos.push_back(info);
    }
    return infos;
}

SoapySDR::Stream *Soapy2026SDR::setupStream(int dir,
                                            const std::string &format,
                                            const std::vector<size_t> &channels,
                                            const SoapySDR::Kwargs &)
{
    if (dir != SOAPY_SDR_RX && dir != SOAPY_SDR_TX)
        throw std::runtime_error("2026SDR: invalid stream direction");
    if (dir == SOAPY_SDR_TX && !_txSupported)
        throw std::runtime_error("2026SDR: TX stream not supported on capture-only device");
    if (!channels.empty() && (channels.size() > 1 || channels[0] != 0))
        throw std::runtime_error("2026SDR: only channel 0 is supported");
    if (format != SOAPY_SDR_CF32 && format != SOAPY_SDR_CS16)
        throw std::runtime_error("2026SDR: unsupported format " + format);

    if (dir == SOAPY_SDR_RX) {
        _rxFormat = format;
        std::lock_guard<std::mutex> lk(_rxRingMutex);
        _rxRingHead = _rxRingTail = _rxRingCount = 0;
        _rxRingOverflow = false;
    } else {
        _txFormat = format;
        std::lock_guard<std::mutex> lk(_txRingMutex);
        _txRingHead = _txRingTail = _txRingCount = 0;
        _txHasWritten = false;
        _txRingUnderflow = false;
    }

    auto *handle = new StreamHandle{dir, format, false};
    return reinterpret_cast<SoapySDR::Stream *>(handle);
}

void Soapy2026SDR::closeStream(SoapySDR::Stream *stream)
{
    if (!stream) return;
    auto *handle = reinterpret_cast<StreamHandle *>(stream);
    if (handle->active) {
        deactivateStream(stream, 0, 0);
    }
    delete handle;
}

size_t Soapy2026SDR::getStreamMTU(SoapySDR::Stream *) const
{
    return 2048;
}

int Soapy2026SDR::activateStream(SoapySDR::Stream *stream, int, long long, size_t)
{
    if (!stream) return SOAPY_SDR_STREAM_ERROR;
    auto *handle = reinterpret_cast<StreamHandle *>(stream);

    std::lock_guard<std::mutex> audioLock(_audioMutex);
    AudioImpl *ai = static_cast<AudioImpl *>(_audio);
    if (!ai || !ai->deviceOk) return SOAPY_SDR_NOT_SUPPORTED;

    if (handle->direction == SOAPY_SDR_RX) {
        {
            std::lock_guard<std::mutex> lk(_rxRingMutex);
            _rxRingHead = _rxRingTail = _rxRingCount = 0;
            _rxRingOverflow = false;
        }
        _rxActive.store(true, std::memory_order_release);
    } else {
        {
            std::lock_guard<std::mutex> lk(_txRingMutex);
            _txRingHead = _txRingTail = _txRingCount = 0;
            _txHasWritten = false;
            _txRingUnderflow = false;
        }
        _txActive.store(true, std::memory_order_release);
        if (_isDDC) {
            _setParam("TXMODE", _txMode);
            _setParam("TXGAIN", std::to_string((int)_txHwGain));
        }
        _setPtt(true);
    }

    if (!_deviceStarted) {
        if (ma_device_start(&ai->device) != MA_SUCCESS) {
            if (handle->direction == SOAPY_SDR_RX) {
                _rxActive.store(false, std::memory_order_release);
            } else {
                _txActive.store(false, std::memory_order_release);
                _setPtt(false);
            }
            return SOAPY_SDR_STREAM_ERROR;
        }
        _deviceStarted = true;
    }

    handle->active = true;
    return 0;
}

int Soapy2026SDR::deactivateStream(SoapySDR::Stream *stream, int, long long)
{
    if (!stream) return SOAPY_SDR_STREAM_ERROR;
    auto *handle = reinterpret_cast<StreamHandle *>(stream);

    std::lock_guard<std::mutex> audioLock(_audioMutex);
    AudioImpl *ai = static_cast<AudioImpl *>(_audio);

    if (handle->direction == SOAPY_SDR_RX) {
        _rxActive.store(false, std::memory_order_release);
        _rxRingCond.notify_all();
    } else {
        _txActive.store(false, std::memory_order_release);
        _txRingCond.notify_all();
        _setPtt(false);
    }

    handle->active = false;

    if (!_rxActive.load(std::memory_order_acquire) &&
        !_txActive.load(std::memory_order_acquire) &&
        ai && ai->deviceOk && _deviceStarted) {
        ma_device_stop(&ai->device);
        _deviceStarted = false;
    }

    return 0;
}

int Soapy2026SDR::readStream(SoapySDR::Stream *stream,
                             void *const *buffs,
                             size_t numElems,
                             int   &flags,
                             long long &timeNs,
                             long  timeoutUs)
{
    flags  = 0;
    timeNs = 0;

    auto *handle = reinterpret_cast<StreamHandle *>(stream);
    if (!handle || handle->direction != SOAPY_SDR_RX) {
        return SOAPY_SDR_STREAM_ERROR;
    }
    if (!buffs || !buffs[0]) return SOAPY_SDR_STREAM_ERROR;
    if (numElems == 0) return 0;

    std::unique_lock<std::mutex> lock(_rxRingMutex);

    auto waitUntil = std::chrono::steady_clock::now()
                   + std::chrono::microseconds(timeoutUs);
    while (_rxRingCount < numElems) {
        if (!_rxActive.load(std::memory_order_acquire) && _rxRingCount == 0) {
            return SOAPY_SDR_TIMEOUT;
        }
        if (_rxRingCond.wait_until(lock, waitUntil) == std::cv_status::timeout) {
            if (_rxRingCount == 0)
                return SOAPY_SDR_TIMEOUT;
            break;
        }
    }

    if (_rxRingOverflow) {
        flags |= SOAPY_SDR_OVERFLOW;
        _rxRingOverflow = false;
    }

    const size_t toRead = std::min(numElems, _rxRingCount);

    if (handle->format == SOAPY_SDR_CS16) {
        auto *dst = static_cast<int16_t *>(buffs[0]);
        for (size_t i = 0; i < toRead; i++) {
            long iVal = std::lrintf(_rxRing[_rxRingHead]     * 32768.0f);
            long qVal = std::lrintf(_rxRing[_rxRingHead + 1] * 32768.0f);
            dst[i * 2 + 0] = static_cast<int16_t>(std::max(-32768L, std::min(32767L, iVal)));
            dst[i * 2 + 1] = static_cast<int16_t>(std::max(-32768L, std::min(32767L, qVal)));
            _rxRingHead = (_rxRingHead + 2) % _rxRing.size();
            _rxRingCount--;
        }
    } else {
        auto *dst = static_cast<float *>(buffs[0]);
        for (size_t i = 0; i < toRead; i++) {
            dst[i * 2 + 0] = _rxRing[_rxRingHead];
            dst[i * 2 + 1] = _rxRing[_rxRingHead + 1];
            _rxRingHead = (_rxRingHead + 2) % _rxRing.size();
            _rxRingCount--;
        }
    }

    return static_cast<int>(toRead);
}

int Soapy2026SDR::writeStream(SoapySDR::Stream *stream,
                              const void *const *buffs,
                              size_t numElems,
                              int   &flags,
                              long long,
                              long  timeoutUs)
{
    auto *handle = reinterpret_cast<StreamHandle *>(stream);
    if (!handle || handle->direction != SOAPY_SDR_TX || !_txSupported) {
        return SOAPY_SDR_STREAM_ERROR;
    }
    if (!buffs || !buffs[0]) return SOAPY_SDR_STREAM_ERROR;
    if (numElems == 0) return 0;

    const bool isCs16 = (handle->format == SOAPY_SDR_CS16);
    const float   *srcF32 = isCs16 ? nullptr : static_cast<const float *>(buffs[0]);
    const int16_t *srcS16 = isCs16 ? static_cast<const int16_t *>(buffs[0]) : nullptr;

    std::unique_lock<std::mutex> lock(_txRingMutex);

    auto waitUntil = std::chrono::steady_clock::now()
                   + std::chrono::microseconds(timeoutUs);

    size_t written = 0;
    while (written < numElems) {
        while (_txRingCount >= TX_RING_FRAMES) {
            if (!_txActive.load(std::memory_order_acquire)) {
                return (written > 0) ? static_cast<int>(written) : SOAPY_SDR_STREAM_ERROR;
            }
            if (_txRingCond.wait_until(lock, waitUntil) == std::cv_status::timeout) {
                return (written > 0) ? static_cast<int>(written) : SOAPY_SDR_TIMEOUT;
            }
        }

        const size_t space = TX_RING_FRAMES - _txRingCount;
        const size_t chunk = std::min(numElems - written, space);

        if (isCs16) {
            for (size_t i = 0; i < chunk; i++) {
                const size_t idx = (written + i) * 2;
                _txRing[_txRingTail]     = static_cast<float>(srcS16[idx + 0]) / 32768.0f;
                _txRing[_txRingTail + 1] = static_cast<float>(srcS16[idx + 1]) / 32768.0f;
                _txRingTail = (_txRingTail + 2) % _txRing.size();
                _txRingCount++;
            }
        } else {
            for (size_t i = 0; i < chunk; i++) {
                const size_t idx = (written + i) * 2;
                _txRing[_txRingTail]     = srcF32[idx + 0];
                _txRing[_txRingTail + 1] = srcF32[idx + 1];
                _txRingTail = (_txRingTail + 2) % _txRing.size();
                _txRingCount++;
            }
        }

        written += chunk;
        _txHasWritten = true;
    }

    (void)flags;
    return static_cast<int>(written);
}

int Soapy2026SDR::readStreamStatus(SoapySDR::Stream *stream,
                                   size_t &chanMask,
                                   int &flags,
                                   long long &timeNs,
                                   long)
{
    chanMask = 0;
    flags = 0;
    timeNs = 0;

    auto *handle = reinterpret_cast<StreamHandle *>(stream);
    if (!handle) return SOAPY_SDR_STREAM_ERROR;

    if (handle->direction == SOAPY_SDR_TX) {
        std::lock_guard<std::mutex> lock(_txRingMutex);
        if (_txRingUnderflow) {
            _txRingUnderflow = false;
            chanMask = 0x1;
            flags = SOAPY_SDR_UNDERFLOW;
            return 0;
        }
        return SOAPY_SDR_TIMEOUT;
    }

    std::lock_guard<std::mutex> lock(_rxRingMutex);
    if (_rxRingOverflow) {
        _rxRingOverflow = false;
        chanMask = 0x1;
        flags = SOAPY_SDR_OVERFLOW;
        return 0;
    }
    return SOAPY_SDR_TIMEOUT;
}
