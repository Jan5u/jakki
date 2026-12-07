#include "audio.hpp"

#include "config.hpp"
#include "log.hpp"
#include "network.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace {

constexpr size_t kJitterPrebufferFrames = 2;
constexpr size_t kJitterMaxFrames = 8;
constexpr int kGateHoldFrames = 10;
constexpr size_t kPlaybackFrameSamples = static_cast<size_t>(Audio::kFrameSize) * Audio::kPlaybackChannels;
constexpr size_t kJitterPrebufferSamples = kJitterPrebufferFrames * kPlaybackFrameSamples;
constexpr size_t kJitterMaxSamples = kJitterMaxFrames * kPlaybackFrameSamples;

float rmsDb(const float *samples, size_t count) {
    if (!samples || count == 0) {
        return -100.0f;
    }
    double sum = 0.0;
    for (size_t i = 0; i < count; ++i) {
        sum += static_cast<double>(samples[i]) * samples[i];
    }
    double rms = std::sqrt(sum / static_cast<double>(count));
    if (rms < 1e-10) {
        return -100.0f;
    }
    return static_cast<float>(20.0 * std::log10(rms));
}

std::vector<AudioDevice> listDevices(bool isInput) {
    std::vector<AudioDevice> result;
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        return result;
    }
    int count = 0;
    SDL_AudioDeviceID *ids = isInput ? SDL_GetAudioRecordingDevices(&count) : SDL_GetAudioPlaybackDevices(&count);
    if (!ids) {
        return result;
    }
    result.reserve(count);
    for (int i = 0; i < count; ++i) {
        const char *name = SDL_GetAudioDeviceName(ids[i]);
        if (!name) {
            continue;
        }
        result.push_back(AudioDevice{name, name, isInput, ids[i]});
    }
    SDL_free(ids);
    return result;
}

} // namespace

Audio::Audio(Network &network, Config &config) : network(network), config(config) {
    inputDeviceId = config.getInputDevice();
    outputDeviceId = config.getOutputDevice();
    voiceGateThresholdDb.store(std::clamp(config.getVoiceGateThreshold(), -60.0f, 0.0f));
    voiceGateEnabled.store(config.getVoiceGateEnabled());
    inputVolume.store(std::clamp(config.getInputVolume(), 0.0f, 1.0f));
    outputVolume.store(std::clamp(config.getOutputVolume(), 0.0f, 1.0f));
}

Audio::~Audio() { stopAudio(); }

void Audio::startAudioThread() {
    stopAudio();

    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        logError("Audio: SDL_InitSubSystem(AUDIO) failed: {}", SDL_GetError());
        return;
    }
    ownsSdlAudio = true;

    int err = OPUS_OK;
    encoder.reset(opus_encoder_create(kSampleRate, kCaptureChannels, OPUS_APPLICATION_VOIP, &err));
    if (err != OPUS_OK || !encoder) {
        logError("Audio: opus_encoder_create failed: {}", opus_strerror(err));
        encoder.reset();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        ownsSdlAudio = false;
        return;
    }
    opus_encoder_ctl(encoder.get(), OPUS_SET_BITRATE(kBitrate));
    opus_encoder_ctl(encoder.get(), OPUS_SET_COMPLEXITY(10));
    opus_encoder_ctl(encoder.get(), OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    opus_encoder_ctl(encoder.get(), OPUS_SET_DTX(0));
    opus_encoder_ctl(encoder.get(), OPUS_SET_INBAND_FEC(0));

    {
        std::lock_guard lock(deviceMutex);
        openPlayback();
        openCapture();
    }

    gateHoldFrames = 0;
    running.store(true);
    encodeThread = std::jthread([this](std::stop_token st) { encodeLoop(st); });
    logInfo("Audio: pipeline started");
}

void Audio::stopAudio() {
    if (!running.exchange(false) && !ownsSdlAudio) {
        return;
    }

    if (encodeThread.joinable()) {
        encodeThread.request_stop();
        captureWake.notify_all();
        encodeThread.join();
    }

    {
        std::lock_guard lock(deviceMutex);
        closeCapture();
        closePlayback();
    }

    encoder.reset();
    {
        std::lock_guard lock(decoderMutex);
        decoders.clear();
    }
    {
        std::lock_guard lock(streamsMutex);
        userStreams.clear();
    }

    if (ownsSdlAudio) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        ownsSdlAudio = false;
    }
    logInfo("Audio: pipeline stopped");
}

// ---------------------------------------------------------------------------
// Devices
// ---------------------------------------------------------------------------

SDL_AudioDeviceID Audio::resolveDevice(const std::string &deviceId, bool isInput, bool &usedFallback) {
    const SDL_AudioDeviceID fallback = isInput ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    usedFallback = false;
    if (deviceId.empty() || deviceId == "default") {
        return fallback;
    }
    for (const auto &dev : listDevices(isInput)) {
        if (dev.id == deviceId) {
            return dev.nodeId;
        }
    }
    logWarn("Audio: {} device '{}' not found, using default", isInput ? "input" : "output", deviceId);
    usedFallback = true;
    return fallback;
}

bool Audio::openCapture() {
    const SDL_AudioSpec spec{SDL_AUDIO_F32, kCaptureChannels, kSampleRate};
    SDL_AudioDeviceID dev = resolveDevice(inputDeviceId, true, captureOnFallback);
    captureStream = SDL_OpenAudioDeviceStream(dev, &spec, &Audio::onCaptureData, this);
    if (!captureStream) {
        logError("Audio: failed to open capture device (will retry when a device is added): {}", SDL_GetError());
        return false;
    }
    SDL_SetAudioStreamGain(captureStream, inputVolume.load());
    SDL_ResumeAudioStreamDevice(captureStream);
    return true;
}

bool Audio::openPlayback() {
    const SDL_AudioSpec spec{SDL_AUDIO_F32, kPlaybackChannels, kSampleRate};
    SDL_AudioDeviceID dev = resolveDevice(outputDeviceId, false, playbackOnFallback);
    playbackStream = SDL_OpenAudioDeviceStream(dev, &spec, &Audio::onPlaybackRequest, this);
    if (!playbackStream) {
        logError("Audio: failed to open playback device (will retry when a device is added): {}", SDL_GetError());
        return false;
    }
    SDL_SetAudioStreamGain(playbackStream, outputVolume.load());
    SDL_ResumeAudioStreamDevice(playbackStream);
    return true;
}

void Audio::closeCapture() {
    if (captureStream) {
        SDL_DestroyAudioStream(captureStream);
        captureStream = nullptr;
    }
}

void Audio::closePlayback() {
    if (playbackStream) {
        SDL_DestroyAudioStream(playbackStream);
        playbackStream = nullptr;
    }
}

void Audio::handleDeviceAdded(SDL_AudioDeviceID devid, bool recording) {
    std::lock_guard lock(deviceMutex);
    if (!running.load()) {
        return;
    }
    if (recording && !captureStream) {
        logInfo("Audio: input device added, opening capture");
        openCapture();
        return;
    }
    if (!recording && !playbackStream) {
        logInfo("Audio: output device added, opening playback");
        openPlayback();
        return;
    }

    const char *name = SDL_GetAudioDeviceName(devid);
    if (!name) {
        return;
    }
    if (recording && captureOnFallback && inputDeviceId == name) {
        logInfo("Audio: input device '{}' is back, reopening", name);
        closeCapture();
        openCapture();
    } else if (!recording && playbackOnFallback && outputDeviceId == name) {
        logInfo("Audio: output device '{}' is back, reopening", name);
        closePlayback();
        openPlayback();
    }
}

void Audio::handleDeviceRemoved(SDL_AudioDeviceID devid, bool recording) {
    std::lock_guard lock(deviceMutex);
    if (!running.load()) {
        return;
    }
    SDL_AudioStream *&stream = recording ? captureStream : playbackStream;
    if (!stream || SDL_GetAudioStreamDevice(stream) != devid) {
        return;
    }
    logInfo("Audio: {} device removed, falling back to default", recording ? "input" : "output");
    if (recording) {
        closeCapture();
        openCapture();
    } else {
        closePlayback();
        openPlayback();
    }
}

std::vector<AudioDevice> Audio::getInputDevices() const { return listDevices(true); }

std::vector<AudioDevice> Audio::getOutputDevices() const { return listDevices(false); }

void Audio::setInputDevice(const std::string &deviceId) {
    std::lock_guard lock(deviceMutex);
    inputDeviceId = deviceId;
    config.setInputDevice(deviceId);
    if (running.load()) {
        closeCapture();
        openCapture();
    }
}

void Audio::setOutputDevice(const std::string &deviceId) {
    std::lock_guard lock(deviceMutex);
    outputDeviceId = deviceId;
    config.setOutputDevice(deviceId);
    if (running.load()) {
        closePlayback();
        openPlayback();
    }
}

void Audio::setVolume(bool isInput, float volume) {
    volume = std::clamp(volume, 0.0f, 1.0f);
    std::lock_guard lock(deviceMutex);
    if (isInput) {
        inputVolume.store(volume);
        if (captureStream) {
            SDL_SetAudioStreamGain(captureStream, volume);
        }
    } else {
        outputVolume.store(volume);
        if (playbackStream) {
            SDL_SetAudioStreamGain(playbackStream, volume);
        }
    }
}

float Audio::getVolume(bool isInput) const { return isInput ? inputVolume.load() : outputVolume.load(); }

void Audio::setVoiceGateThreshold(float thresholdDb) {
    thresholdDb = std::clamp(thresholdDb, -60.0f, 0.0f);
    voiceGateThresholdDb.store(thresholdDb);
}

float Audio::getVoiceGateThreshold() const { return voiceGateThresholdDb.load(); }

void Audio::setVoiceGateEnabled(bool enabled) { voiceGateEnabled.store(enabled); }

bool Audio::isVoiceGateEnabled() const { return voiceGateEnabled.load(); }

bool Audio::passesVoiceGate(const float *samples, size_t count) {
    if (!voiceGateEnabled.load(std::memory_order_relaxed)) {
        return true;
    }
    if (rmsDb(samples, count) >= voiceGateThresholdDb.load(std::memory_order_relaxed)) {
        gateHoldFrames = kGateHoldFrames;
        return true;
    }
    if (gateHoldFrames > 0) {
        --gateHoldFrames;
        return true;
    }
    return false;
}

void SDLCALL Audio::onCaptureData(void *userdata, SDL_AudioStream *, int, int) {
    auto *self = static_cast<Audio *>(userdata);
    self->captureReady.store(true, std::memory_order_release);
    self->captureWake.notify_one();
}

void Audio::encodeLoop(std::stop_token st) {
    constexpr int frameBytes = kFrameSize * kCaptureChannels * static_cast<int>(sizeof(float));
    std::vector<float> pcm(static_cast<size_t>(kFrameSize) * kCaptureChannels);
    std::vector<uint8_t> packet(kMaxPacketBytes);

    while (!st.stop_requested()) {
        bool gotFrame = false;
        {
            std::lock_guard lock(deviceMutex);
            if (captureStream && SDL_GetAudioStreamAvailable(captureStream) >= frameBytes) {
                gotFrame = SDL_GetAudioStreamData(captureStream, pcm.data(), frameBytes) == frameBytes;
            }
        }

        if (!gotFrame) {
            std::unique_lock lock(captureWakeMutex);
            captureWake.wait_for(lock, st, std::chrono::milliseconds(10), [this] { return captureReady.exchange(false, std::memory_order_acquire); });
            continue;
        }

        if (!passesVoiceGate(pcm.data(), pcm.size())) {
            continue;
        }

        int bytes = opus_encode_float(encoder.get(), pcm.data(), kFrameSize, packet.data(), kMaxPacketBytes);
        if (bytes < 0) {
            logError("Audio: opus_encode_float failed: {}", opus_strerror(bytes));
            continue;
        }
        if (bytes <= 2) {
            continue;
        }

        network.sendVoicePackets(std::vector<uint8_t>(packet.begin(), packet.begin() + bytes));
    }

    SDL_CleanupTLS();
}

void Audio::handleIncomingVoicePacket(const std::string &userId, const std::vector<uint8_t> &payload) {
    if (!running.load() || payload.empty()) {
        return;
    }

    std::vector<float> pcm(static_cast<size_t>(kMaxFrameSize) * kPlaybackChannels);
    int frames = 0;
    {
        std::lock_guard lock(decoderMutex);
        auto &decoder = decoders[userId];
        if (!decoder) {
            int err = OPUS_OK;
            decoder.reset(opus_decoder_create(kSampleRate, kPlaybackChannels, &err));
            if (err != OPUS_OK || !decoder) {
                logError("Audio: opus_decoder_create for '{}' failed: {}", userId, opus_strerror(err));
                decoders.erase(userId);
                return;
            }
        }
        frames = opus_decode_float(decoder.get(), payload.data(), static_cast<opus_int32>(payload.size()), pcm.data(), kMaxFrameSize, 0);
    }
    if (frames < 0) {
        logError("Audio: opus_decode_float for '{}' failed: {}", userId, opus_strerror(frames));
        return;
    }

    std::lock_guard lock(streamsMutex);
    auto &stream = userStreams[userId];
    stream.samples.insert(stream.samples.end(), pcm.begin(), pcm.begin() + static_cast<size_t>(frames) * kPlaybackChannels);

    if (stream.samples.size() > kJitterMaxSamples) {
        stream.samples.erase(stream.samples.begin(), stream.samples.begin() + (stream.samples.size() - kJitterPrebufferSamples));
    }
}

void SDLCALL Audio::onPlaybackRequest(void *userdata, SDL_AudioStream *stream, int additional, int) {
    if (additional > 0) {
        static_cast<Audio *>(userdata)->fillPlayback(stream, additional);
    }
}

void Audio::fillPlayback(SDL_AudioStream *stream, int additionalBytes) {
    const size_t sampleCount = static_cast<size_t>(additionalBytes) / sizeof(float);
    const size_t frameAligned = sampleCount - (sampleCount % kPlaybackChannels);
    if (frameAligned == 0) {
        return;
    }

    mixBuffer.assign(frameAligned, 0.0f);

    {
        std::lock_guard lock(streamsMutex);
        for (auto &[userId, user] : userStreams) {
            if (!user.playing) {
                if (user.samples.size() < kJitterPrebufferSamples) {
                    continue; // still buffering
                }
                user.playing = true;
            }

            size_t take = std::min(frameAligned, user.samples.size());
            for (size_t i = 0; i < take; ++i) {
                mixBuffer[i] += user.samples[i];
            }
            user.samples.erase(user.samples.begin(), user.samples.begin() + take);

            if (take < frameAligned) {
                user.playing = false;
            }
        }
    }

    for (float &s : mixBuffer) {
        s = std::clamp(s, -1.0f, 1.0f);
    }

    SDL_PutAudioStreamData(stream, mixBuffer.data(), static_cast<int>(frameAligned * sizeof(float)));
}
