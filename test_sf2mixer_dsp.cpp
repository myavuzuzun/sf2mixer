#include <cstdio>
#include <cmath>
#include <vector>
#include <string>
#include <cassert>
#include "src/dsp/SF2MixerDSP.hpp"

using namespace Fraudize;

static bool checkBufferClean(const std::vector<float>& L, const std::vector<float>& R, float& outPeak, float& outRms) {
    outPeak = 0.0f;
    double sumSq = 0.0;
    for (size_t i = 0; i < L.size(); ++i) {
        if (!std::isfinite(L[i]) || !std::isfinite(R[i])) return false;
        float p = std::max(std::fabs(L[i]), std::fabs(R[i]));
        if (p > outPeak) outPeak = p;
        sumSq += static_cast<double>(L[i]) * L[i] + static_cast<double>(R[i]) * R[i];
    }
    outRms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(L.size() * 2)));
    return outPeak <= 1.15f;
}

int main() {
    printf("=== Testing sf2mixer DSP Engine ===\n");

    SF2MixerEngine engine;
    engine.setSampleRate(44100.0f);

    std::vector<float> outL(4096, 0.0f);
    std::vector<float> outR(4096, 0.0f);

    // 1. Empty engine produces silence
    {
        SF2MixerEngine::RawMidi noteOn = { 0, 0x90, 60, 100 };
        engine.processRawMidi(&noteOn, 1);
        engine.render(outL.data(), outR.data(), 4096);
        float peak = 0.0f, rms = 0.0f;
        assert(checkBufferClean(outL, outR, peak, rms));
        assert(peak == 0.0f);
        printf("[PASS] Empty state renders silence cleanly.\n");
    }

    const std::string sfPath = "../basicsf2daw/assets/TimGM6mb.sf2";
    bool okA = engine.loadSoundFont(SLOT_A, sfPath);
    if (!okA) {
        printf("[SKIP] Test SF2 not found at %s\n", sfPath.c_str());
        return 0;
    }

    // 2. Single-slot A playback
    engine.setPresetIndex(SLOT_A, 0); // Acoustic Grand Piano
    {
        SF2MixerEngine::RawMidi noteOn = { 0, 0x90, 60, 110 };
        engine.processRawMidi(&noteOn, 1);
        engine.render(outL.data(), outR.data(), 4096);
        float peak = 0.0f, rms = 0.0f;
        assert(checkBufferClean(outL, outR, peak, rms));
        assert(peak > 0.02f);
        printf("[PASS] Single-slot A (Piano) rendered: peak=%.4f rms=%.4f\n", peak, rms);
    }

    // 3. Load Slot B (Nylon Guitar) and test Morph/Warp combinations
    bool okB = engine.loadSoundFont(SLOT_B, sfPath);
    assert(okB);
    int guitarIdx = std::min(24, engine.getNumPresets(SLOT_B) - 1);
    engine.setPresetIndex(SLOT_B, guitarIdx);
    printf("[INFO] Slot A='%s' (%d presets), Slot B='%s'\n",
           engine.getPresetName(SLOT_A, 0).c_str(), engine.getNumPresets(SLOT_A),
           engine.getPresetName(SLOT_B, guitarIdx).c_str());

    const float morphSteps[5] = { 0.0f, 0.25f, 0.50f, 0.75f, 1.0f };
    const float warpSteps[3] = { 0.0f, 0.55f, 1.0f };

    for (float m : morphSteps) {
        for (float w : warpSteps) {
            engine.reset();
            engine.setParam(PARAM_MORPH, m);
            engine.setParam(PARAM_WARP, w);

            // Polyphonic triad (C4, E4, G4)
            SF2MixerEngine::RawMidi chord[3] = {
                { 0,   0x90, 60, 100 },
                { 64,  0x90, 64, 96  },
                { 128, 0x90, 67, 104 }
            };
            engine.processRawMidi(chord, 3);

            float maxPeak = 0.0f;
            float avgRms = 0.0f;
            for (int blk = 0; blk < 4; ++blk) {
                engine.render(outL.data(), outR.data(), 4096);
                float p = 0.0f, r = 0.0f;
                assert(checkBufferClean(outL, outR, p, r));
                maxPeak = std::max(maxPeak, p);
                avgRms += r * 0.25f;
            }
            assert(maxPeak > 0.02f);
            printf("  [PASS] Morph=%.2f Warp=%.2f -> peak=%.4f rms=%.4f\n", m, w, maxPeak, avgRms);
        }
    }

    // 3b. Verify Morph=0.50 is genuinely warped (distinct from naive 0.5*(A+B) layering)
    {
        auto renderNote = [&](float morphVal, float warpVal, std::vector<float>& capL) {
            engine.reset();
            engine.setParam(PARAM_MORPH, morphVal);
            engine.setParam(PARAM_WARP, warpVal);
            SF2MixerEngine::RawMidi note = { 0, 0x90, 60, 100 };
            engine.processRawMidi(&note, 1);
            capL.assign(8192, 0.0f);
            std::vector<float> tmpR(8192, 0.0f);
            engine.render(capL.data(), tmpR.data(), 8192);
        };
        std::vector<float> bufA, bufB, bufMorph;
        renderNote(0.0f, 0.5f, bufA);
        renderNote(1.0f, 0.5f, bufB);
        renderNote(0.5f, 0.75f, bufMorph);

        double diffSq = 0.0, refSq = 0.0;
        for (size_t i = 2048; i < 8192; ++i) {
            float naive = 0.5f * (bufA[i] + bufB[i]);
            float d = bufMorph[i] - naive;
            diffSq += static_cast<double>(d) * d;
            refSq += static_cast<double>(naive) * naive;
        }
        float relDiff = static_cast<float>(std::sqrt(diffSq / (refSq + 1e-9)));
        printf("[PASS] Morph=0.50 vs naive 50/50 sum relative RMS difference: %.3f\n", relDiff);
        assert(relDiff > 0.25f);
    }

    // 3c. Verify new creative morph features (EVOLVE, TUNE B, FORMANT, STRETCH, X-BREED, INTERSECT)
    {
        auto renderLongNote = [&](float morph, float warp, float evolve, float tuneB, float formant, float stretch, float mode,
                                  int frames, std::vector<float>& capL) {
            engine.reset();
            engine.setParam(PARAM_MORPH, morph);
            engine.setParam(PARAM_WARP, warp);
            engine.setParam(PARAM_EVOLVE, evolve);
            engine.setParam(PARAM_TUNE_B, tuneB);
            engine.setParam(PARAM_FORMANT, formant);
            engine.setParam(PARAM_STRETCH, stretch);
            engine.setParam(PARAM_MODE, mode);
            SF2MixerEngine::RawMidi note = { 0, 0x90, 60, 108 };
            engine.processRawMidi(&note, 1);
            capL.assign(static_cast<size_t>(frames), 0.0f);
            std::vector<float> tmpR(static_cast<size_t>(frames), 0.0f);
            engine.render(capL.data(), tmpR.data(), frames);
            float p = 0.0f, r = 0.0f;
            assert(checkBufferClean(capL, tmpR, p, r));
            assert(p > 0.015f);
        };
        auto relDiffRange = [](const std::vector<float>& a, const std::vector<float>& b, size_t start, size_t end) {
            double dSq = 0.0, rSq = 0.0;
            for (size_t i = start; i < end; ++i) {
                float d = a[i] - b[i];
                dSq += static_cast<double>(d) * d;
                rSq += static_cast<double>(a[i]) * a[i];
            }
            return static_cast<float>(std::sqrt(dSq / (rSq + 1e-9)));
        };

        std::vector<float> baseFuse, evolved, tunedB, formHi, formLo, stretchUp, stretchDn, xbreed, intersect;
        renderLongNote(0.50f, 0.55f, 0.50f, 0.50f, 0.50f, 0.50f, 0.00f, 24576, baseFuse);
        renderLongNote(0.50f, 0.55f, 1.00f, 0.50f, 0.50f, 0.50f, 0.00f, 24576, evolved);
        renderLongNote(0.50f, 0.55f, 0.50f, 0.75f, 0.50f, 0.50f, 0.00f, 24576, tunedB);   // +12 st
        renderLongNote(0.50f, 0.55f, 0.50f, 0.50f, 0.85f, 0.50f, 0.00f, 24576, formHi);   // +8.4 st
        renderLongNote(0.50f, 0.55f, 0.50f, 0.50f, 0.15f, 0.50f, 0.00f, 24576, formLo);   // -8.4 st
        renderLongNote(0.50f, 0.55f, 0.50f, 0.50f, 0.50f, 0.95f, 0.00f, 24576, stretchUp);
        renderLongNote(0.50f, 0.55f, 0.50f, 0.50f, 0.50f, 0.05f, 0.00f, 24576, stretchDn);
        renderLongNote(0.50f, 0.70f, 0.50f, 0.50f, 0.50f, 0.50f, 0.50f, 24576, xbreed);
        renderLongNote(0.50f, 0.70f, 0.50f, 0.50f, 0.50f, 0.50f, 1.00f, 24576, intersect);

        float dEvolve   = relDiffRange(baseFuse, evolved,   2048, 24576);
        float dTuneB    = relDiffRange(baseFuse, tunedB,    2048, 24576);
        float dFormant  = relDiffRange(formHi,   formLo,    2048, 24576);
        float dStretch  = relDiffRange(stretchUp,stretchDn, 2048, 24576);
        float dXBreed   = relDiffRange(baseFuse, xbreed,    2048, 24576);
        float dInter    = relDiffRange(baseFuse, intersect, 2048, 24576);

        printf("[PASS] Diffs vs baseline -> Evolve=%.3f TuneB=%.3f Formant=%.3f Stretch=%.3f XBreed=%.3f Intersect=%.3f\n",
               dEvolve, dTuneB, dFormant, dStretch, dXBreed, dInter);
        assert(dEvolve > 0.10f);
        assert(dTuneB > 0.25f);
        assert(dFormant > 0.10f);
        assert(dStretch > 0.20f);
        assert(dXBreed > 0.15f);
        assert(dInter > 0.15f);
    }

    // 4. Verify state save & restore round-trip (v2 all 7 parameters)
    engine.setParam(PARAM_MORPH, 0.37f);
    engine.setParam(PARAM_WARP, 0.82f);
    engine.setParam(PARAM_EVOLVE, 0.88f);
    engine.setParam(PARAM_TUNE_B, 0.75f);
    engine.setParam(PARAM_FORMANT, 0.28f);
    engine.setParam(PARAM_STRETCH, 0.64f);
    engine.setParam(PARAM_MODE, 0.50f);
    engine.setPresetIndex(SLOT_A, 4);
    engine.setPresetIndex(SLOT_B, guitarIdx);
    std::vector<uint8_t> saved = engine.saveState();

    SF2MixerEngine restored;
    restored.setSampleRate(44100.0f);
    restored.restoreState(saved.data(), saved.size());

    assert(std::fabs(restored.getParam(PARAM_MORPH) - 0.37f) < 1e-4f);
    assert(std::fabs(restored.getParam(PARAM_WARP) - 0.82f) < 1e-4f);
    assert(std::fabs(restored.getParam(PARAM_EVOLVE) - 0.88f) < 1e-4f);
    assert(std::fabs(restored.getParam(PARAM_TUNE_B) - 0.75f) < 1e-4f);
    assert(std::fabs(restored.getParam(PARAM_FORMANT) - 0.28f) < 1e-4f);
    assert(std::fabs(restored.getParam(PARAM_STRETCH) - 0.64f) < 1e-4f);
    assert(std::fabs(restored.getParam(PARAM_MODE) - 0.50f) < 1e-4f);
    assert(restored.isLoaded(SLOT_A) && restored.isLoaded(SLOT_B));
    assert(restored.getCurrentPreset(SLOT_A) == 4);
    assert(restored.getCurrentPreset(SLOT_B) == guitarIdx);
    printf("[PASS] v2 State save/restore round-trip verified (%zu bytes).\n", saved.size());

    printf("=== ALL sf2mixer DSP TESTS PASSED ===\n");
    return 0;
}

