#pragma once

#include <SDL3/SDL_audio.h>
#include <opus.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class Network;
class Config;

struct AudioDevice {
    std::string id;
    std::string name;
    bool isInput = false;
    uint32_t nodeId = 0;
};

class Audio {
  public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kCaptureChannels = 1;
    static constexpr int kPlaybackChannels = 2;
    static constexpr int kFrameSize = 960;
    static constexpr int kMaxFrameSize = 5760;
    static constexpr int kMaxPacketBytes = 4000;
    static constexpr int kBitrate = 48000;
    Audio(Network &network, Config &config);
    ~Audio();
    Audio(const Audio &) = delete;
    Audio &operator=(const Audio &) = delete;
    Audio(Audio &&) = delete;
    Audio &operator=(Audio &&) = delete;
    void startAudioThread();
    void stopAudio();
    void handleIncomingVoicePacket(const std::string &userId, const std::vector<uint8_t> &payload);
    std::vector<AudioDevice> getInputDevices() const;
    std::vector<AudioDevice> getOutputDevices() const;
    void handleDeviceAdded(SDL_AudioDeviceID devid, bool recording);
    void handleDeviceRemoved(SDL_AudioDeviceID devid, bool recording);
    void setInputDevice(const std::string &deviceId);
    void setOutputDevice(const std::string &deviceId);
    void setVolume(bool isInput, float volume);
    float getVolume(bool isInput) const;
    void setVoiceGateThreshold(float thresholdDb);
    float getVoiceGateThreshold() const;
    void setVoiceGateEnabled(bool enabled);
    bool isVoiceGateEnabled() const;

  private:
    struct OpusDecoderDeleter {
        void operator()(OpusDecoder *d) const { opus_decoder_destroy(d); }
    };
    struct OpusEncoderDeleter {
        void operator()(OpusEncoder *e) const { opus_encoder_destroy(e); }
    };
    struct UserStream {
        std::deque<float> samples;
        bool playing = false;
    };
    static SDL_AudioDeviceID resolveDevice(const std::string &deviceId, bool isInput, bool &usedFallback);
    bool openCapture();
    bool openPlayback();
    void closeCapture();
    void closePlayback();
    void encodeLoop(std::stop_token st);
    static void SDLCALL onCaptureData(void *userdata, SDL_AudioStream *stream, int additional, int total);
    bool passesVoiceGate(const float *samples, size_t count);
    static void SDLCALL onPlaybackRequest(void *userdata, SDL_AudioStream *stream, int additional, int total);
    void fillPlayback(SDL_AudioStream *stream, int additionalBytes);
    Network &network;
    Config &config;
    std::atomic<bool> running{false};
    bool ownsSdlAudio = false;
    mutable std::mutex deviceMutex;
    SDL_AudioStream *captureStream = nullptr;
    SDL_AudioStream *playbackStream = nullptr;
    std::string inputDeviceId;
    std::string outputDeviceId;
    bool captureOnFallback = false;
    bool playbackOnFallback = false;
    std::unique_ptr<OpusEncoder, OpusEncoderDeleter> encoder;
    std::jthread encodeThread;
    std::mutex captureWakeMutex;
    std::condition_variable_any captureWake;
    std::atomic<bool> captureReady{false};
    std::mutex decoderMutex;
    std::unordered_map<std::string, std::unique_ptr<OpusDecoder, OpusDecoderDeleter>> decoders;
    std::mutex streamsMutex;
    std::unordered_map<std::string, UserStream> userStreams;
    std::vector<float> mixBuffer;
    std::atomic<float> inputVolume{1.0f};
    std::atomic<float> outputVolume{1.0f};
    std::atomic<float> voiceGateThresholdDb{-40.0f};
    std::atomic<bool> voiceGateEnabled{true};
    int gateHoldFrames = 0;
};
