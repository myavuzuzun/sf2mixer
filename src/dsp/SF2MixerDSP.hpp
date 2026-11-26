#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <memory>
#include <string>
#include <vector>
#include "../common/ScopedDenormals.hpp"
#include "../../include/tsf.h"

namespace Fraudize {

enum SF2MixerParam {
    PARAM_MORPH = 0,
    PARAM_WARP = 1,
    PARAM_EVOLVE = 2,
    PARAM_TUNE_B = 3,
    PARAM_FORMANT = 4,
    PARAM_STRETCH = 5,
    PARAM_MODE = 6,
    NUM_PARAMS = 7
};

enum SF2MorphMode {
    MODE_FUSE = 0,
    MODE_XBREED = 1,
    MODE_INTERSECT = 2
};

enum SF2Slot {
    SLOT_A = 0,
    SLOT_B = 1
};

class SF2MixerEngine {
public:
    static constexpr int MAX_VOICES = 12;
    static constexpr int WIN_SIZE = 1024;
    static constexpr int FFT_SIZE = 1024;
    static constexpr int NUM_BINS = FFT_SIZE / 2 + 1; // 513
    static constexpr int HOP_SIZE = 512;
    static constexpr int BLOCK_CHUNK = 64;
    static constexpr int COARSE_BANDS = 64;
    static constexpr int STAGE_TWIDDLE_COUNT = 1024; // sum(len/2 for len=8..1024) = 1020, padded to 1024

    struct RawMidi {
        int32_t offset;
        uint8_t msg1;
        uint8_t msg2;
        uint8_t msg3;
    };

    SF2MixerEngine();
    ~SF2MixerEngine();

    void setSampleRate(float sr);
    float getSampleRate() const { return sampleRate; }
    void reset();

    void setParam(int index, float val);
    float getParam(int index) const;
    std::string getParamName(int index) const;
    std::string getParamDisplay(int index) const;
    static std::string formatParamDisplay(int index, float val);

    bool loadSoundFont(int slot, const std::string& path);
    void unloadSoundFont(int slot);
    bool isLoaded(int slot) const;
    std::string getSoundFontPath(int slot) const;
    std::string getSoundFontName(int slot) const;

    int getNumPresets(int slot) const;
    std::string getPresetName(int slot, int idx) const;
    int getCurrentPreset(int slot) const;
    void setPresetIndex(int slot, int idx);

    void processRawMidi(const RawMidi* events, size_t count);
    void render(float* outL, float* outR, int numFrames);

    // State serialization (parameters + both SF2 paths & preset indices)
    std::vector<uint8_t> saveState() const;
    void restoreState(const uint8_t* data, size_t size);

    bool isUiDirty() const { return uiDirty.load(std::memory_order_relaxed); }
    void clearUiDirty() { uiDirty.store(false, std::memory_order_relaxed); }
    void setUiDirty() { uiDirty.store(true, std::memory_order_relaxed); }

private:
    struct SoundFontSlot {
        tsf* masterSf = nullptr;
        std::string path;
        std::string fileName;
        std::vector<std::string> presetNames;
        int currentPreset = 0;
    };

    struct MorphVoice {
        bool active = false;
        bool releasing = false;
        bool heldSustain = false;
        int midiKey = -1;
        float velocity = 0.78f;
        uint64_t age = 0;
        uint64_t samplesPlaying = 0;
        int tailSamples = 0;

        tsf* tsfA = nullptr;
        tsf* tsfB = nullptr;

        // Time-domain ring buffers for STFT input (WIN_SIZE) & OLA output (WIN_SIZE)
        std::array<float, WIN_SIZE> inRingA{};
        std::array<float, WIN_SIZE> inRingB{};
        std::array<float, WIN_SIZE> olaOut{};
        int ringWritePos = 0;
        int olaReadPos = 0;
        int hopCounter = 0;

        // Phase vocoder state (NUM_BINS)
        std::array<float, NUM_BINS> prevPhiA{};
        std::array<float, NUM_BINS> prevPhiB{};
        std::array<float, NUM_BINS> synthPhi{};
        bool firstFrame = true;

        // Time-domain zero-latency attack transient tracker
        float fastEnvA = 0.0f;
        float slowEnvA = 0.0f;
        float fastEnvB = 0.0f;
        float slowEnvB = 0.0f;
        float lpStateA = 0.0f;
        float lpStateB = 0.0f;

        void resetDsp();
    };

    float sampleRate = 44100.0f;
    std::atomic<float> paramMorph{ 0.50f };
    std::atomic<float> paramWarp{ 0.55f };
    std::atomic<float> paramEvolve{ 0.50f };
    std::atomic<float> paramTuneB{ 0.50f };
    std::atomic<float> paramFormant{ 0.50f };
    std::atomic<float> paramStretch{ 0.50f };
    std::atomic<float> paramMode{ 0.00f };
    std::atomic<bool> uiDirty{ false };

    mutable std::mutex sfMutex;
    std::mutex midiMutex;

    SoundFontSlot slots[2];
    std::vector<MorphVoice> voices;
    uint64_t voiceCounter = 0;
    bool sustainPedal = false;
    int pitchWheel = 8192;

    float smoothMorph = 0.50f;
    float smoothWarp = 0.55f;
    float smoothEvolve = 0.50f;
    float smoothFormant = 0.50f;
    float smoothStretch = 0.50f;
    float lastAppliedTuneB = 0.0f;

    // Precomputed sample-rate envelope & cross-filter coefficients
    float fastAttCoeff = 0.01f;
    float fastRelCoeff = 0.001f;
    float slowAttCoeff = 0.003f;
    float slowRelCoeff = 0.0004f;
    float lpAlphaCoeff = 0.1f;
    float invEvolveSamples = 1.0f / (0.85f * 44100.0f);

    std::vector<RawMidi> pendingMidi;
    std::vector<RawMidi> renderMidiScratch;
    std::array<float, BLOCK_CHUNK * 2> scratchA{};
    std::array<float, BLOCK_CHUNK * 2> scratchB{};

    struct StftWorkspace {
        alignas(16) std::array<float, WIN_SIZE> sineWindow{};
        alignas(16) std::array<float, WIN_SIZE> synthWindow{};
        alignas(16) std::array<float, STAGE_TWIDDLE_COUNT> stageTwCos{};
        alignas(16) std::array<float, STAGE_TWIDDLE_COUNT> stageTwSin{};
        std::array<uint16_t, FFT_SIZE> bitRev{};
        std::array<float, NUM_BINS> expectedAdv{};

        alignas(16) std::array<float, FFT_SIZE> fftRe{};
        alignas(16) std::array<float, FFT_SIZE> fftIm{};
        std::array<float, NUM_BINS> magA{};
        std::array<float, NUM_BINS> magB{};
        std::array<float, NUM_BINS> dPhiA{};
        std::array<float, NUM_BINS> dPhiB{};
        std::array<float, NUM_BINS> envA{};
        std::array<float, NUM_BINS> envB{};
        std::array<float, NUM_BINS> pA{};
        std::array<float, NUM_BINS> pB{};
        std::array<float, COARSE_BANDS> pBandA{};
        std::array<float, COARSE_BANDS> pBandB{};
        std::array<float, COARSE_BANDS> otBand{};
        std::array<float, NUM_BINS> otEnv{};
        std::array<float, NUM_BINS> otMag{};
        std::array<float, NUM_BINS> otDPhiSum{};
        std::array<float, NUM_BINS> magOut{};
        std::array<float, NUM_BINS> dPhiOut{};
        std::array<int, NUM_BINS> peakList{};
        std::array<float, NUM_BINS> peakCos{};
        std::array<float, NUM_BINS> peakSin{};
    };
    std::unique_ptr<StftWorkspace> ws;

    static int decodeMode(float val) {
        if (val < 0.25f) return MODE_FUSE;
        if (val < 0.75f) return MODE_XBREED;
        return MODE_INTERSECT;
    }

    static float decodeTuneBSemis(float val) {
        float st = (std::clamp(val, 0.0f, 1.0f) - 0.5f) * 48.0f;
        return (std::fabs(st) < 0.15f) ? 0.0f : st;
    }

    static float decodeFormantSemis(float val) {
        float st = (std::clamp(val, 0.0f, 1.0f) - 0.5f) * 24.0f;
        return (std::fabs(st) < 0.10f) ? 0.0f : st;
    }

    void initFftTables();
    void updateFilterCoefficients();
    void fft1024(float* __restrict re, float* __restrict im, bool inverse) const;
    void processStftHop(MorphVoice& v, float morph, float warp, float formant, float stretch, int mode);

    void handleMidiEvent(uint8_t msg1, uint8_t msg2, uint8_t msg3);
    void triggerNoteOn(int key, float vel);
    void triggerNoteOff(int key);
    void allNotesOff(bool immediate);
};

} // namespace Fraudize
