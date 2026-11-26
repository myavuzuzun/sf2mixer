#define TSF_IMPLEMENTATION
#include "../../include/tsf.h"
#include "SF2MixerDSP.hpp"

#include <cstdio>
#include <emmintrin.h>

namespace Fraudize {

namespace {

static constexpr float PI_F = 3.14159265358979323846f;
static constexpr float TWO_PI_F = 6.28318530717958647692f;

inline float fastTanh(float x) {
    if (x < -3.5f) return -1.0f;
    if (x > 3.5f) return 1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

inline float fastRound(float x) {
    return static_cast<float>(static_cast<int>(x + (x >= 0.0f ? 0.5f : -0.5f)));
}

inline float fastWrapPi(float x) {
    constexpr float INV_TWO_PI = 1.0f / TWO_PI_F;
    return x - fastRound(x * INV_TWO_PI) * TWO_PI_F;
}

inline float fastAtan2(float y, float x) {
    constexpr float PI_4 = 0.78539816339f;
    constexpr float THREE_PI_4 = 2.35619449019f;
    float ay = std::fabs(y) + 1e-12f;
    float r, angle;
    if (x >= 0.0f) {
        r = (x - ay) / (x + ay);
        angle = PI_4 + (0.1963f * r * r - 0.9817f) * r;
    } else {
        r = (x + ay) / (ay - x);
        angle = THREE_PI_4 + (0.1963f * r * r - 0.9817f) * r;
    }
    return (y < 0.0f) ? -angle : angle;
}

inline void fastSinCos(float x, float& outS, float& outC) {
    constexpr float HALF_PI = 1.57079632679f;
    constexpr float B = 4.0f / PI_F;
    constexpr float C = -4.0f / (PI_F * PI_F);
    float y = B * x + C * x * std::fabs(x);
    outS = 0.225f * (y * std::fabs(y) - y) + y;

    float xc = x + HALF_PI;
    if (xc > PI_F) xc -= TWO_PI_F;
    float yc = B * xc + C * xc * std::fabs(xc);
    outC = 0.225f * (yc * std::fabs(yc) - yc) + yc;
}

void optimalTransport1D(
    const float* __restrict pA, const float* __restrict pB, int n, float morph,
    float* __restrict outMass, const float* __restrict dPhiA, const float* __restrict dPhiB, float* __restrict outDPhiWeighted
) {
    std::memset(outMass, 0, sizeof(float) * static_cast<size_t>(n));
    if (outDPhiWeighted) {
        std::memset(outDPhiWeighted, 0, sizeof(float) * static_cast<size_t>(n));
    }

    int i = 0;
    int j = 0;
    while (i < n && pA[i] <= 1e-7f) ++i;
    while (j < n && pB[j] <= 1e-7f) ++j;
    if (i >= n || j >= n) return;

    float remA = pA[i];
    float remB = pB[j];
    const float oneMinusM = 1.0f - morph;

    while (i < n && j < n) {
        float dm = (remA < remB) ? remA : remB;
        float kOut = oneMinusM * static_cast<float>(i) + morph * static_cast<float>(j);
        int k0 = static_cast<int>(kOut);
        if (k0 >= n - 1) {
            k0 = n - 1;
            outMass[k0] += dm;
            if (outDPhiWeighted && dPhiA && dPhiB) {
                outDPhiWeighted[k0] += dm * (oneMinusM * dPhiA[i] + morph * dPhiB[j]);
            }
        } else {
            float frac = kOut - static_cast<float>(k0);
            float w0 = dm * (1.0f - frac);
            float w1 = dm * frac;
            outMass[k0] += w0;
            outMass[k0 + 1] += w1;
            if (outDPhiWeighted && dPhiA && dPhiB) {
                float dp = oneMinusM * dPhiA[i] + morph * dPhiB[j];
                outDPhiWeighted[k0] += w0 * dp;
                outDPhiWeighted[k0 + 1] += w1 * dp;
            }
        }
        remA -= dm;
        remB -= dm;
        if (remA <= 1e-9f) {
            ++i;
            while (i < n && pA[i] <= 1e-7f) ++i;
            remA = (i < n) ? pA[i] : 0.0f;
        }
        if (remB <= 1e-9f) {
            ++j;
            while (j < n && pB[j] <= 1e-7f) ++j;
            remB = (j < n) ? pB[j] : 0.0f;
        }
    }
}

} // namespace

void SF2MixerEngine::MorphVoice::resetDsp() {
    inRingA.fill(0.0f);
    inRingB.fill(0.0f);
    olaOut.fill(0.0f);
    prevPhiA.fill(0.0f);
    prevPhiB.fill(0.0f);
    synthPhi.fill(0.0f);
    ringWritePos = 0;
    olaReadPos = 0;
    hopCounter = 0;
    firstFrame = true;
    fastEnvA = slowEnvA = 0.0f;
    fastEnvB = slowEnvB = 0.0f;
    lpStateA = lpStateB = 0.0f;
}

void SF2MixerEngine::initFftTables() {
    constexpr float OLA_SCALE = (2.0f * static_cast<float>(HOP_SIZE)) / static_cast<float>(WIN_SIZE);
    for (int n = 0; n < WIN_SIZE; ++n) {
        float w = std::sin(PI_F * (static_cast<float>(n) + 0.5f) / static_cast<float>(WIN_SIZE));
        ws->sineWindow[n] = w;
        ws->synthWindow[n] = OLA_SCALE * w;
    }
    // Pre-pack contiguous stage twiddles for SSE2 stages (len = 8..1024)
    int offset = 0;
    for (int len = 8; len <= FFT_SIZE; len <<= 1) {
        int half = len >> 1;
        for (int j = 0; j < half; ++j) {
            float angle = -TWO_PI_F * static_cast<float>(j) / static_cast<float>(len);
            ws->stageTwCos[offset + j] = std::cos(angle);
            ws->stageTwSin[offset + j] = std::sin(angle);
        }
        offset += half;
    }
    // 10-bit reversal for FFT_SIZE = 1024
    for (int i = 0; i < FFT_SIZE; ++i) {
        uint16_t rev = 0;
        int x = i;
        for (int b = 0; b < 10; ++b) {
            rev = static_cast<uint16_t>((rev << 1) | (x & 1));
            x >>= 1;
        }
        ws->bitRev[i] = rev;
    }
    for (int k = 0; k < NUM_BINS; ++k) {
        float adv = TWO_PI_F * static_cast<float>(k * HOP_SIZE) / static_cast<float>(FFT_SIZE);
        ws->expectedAdv[k] = fastWrapPi(adv);
    }
}

void SF2MixerEngine::fft1024(float* __restrict re, float* __restrict im, bool inverse) const {
    for (int i = 0; i < FFT_SIZE; ++i) {
        int j = ws->bitRev[i];
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }

    // Stage 1 (len = 2, zero multiplies)
    for (int i = 0; i < FFT_SIZE; i += 2) {
        float r0 = re[i], i0 = im[i];
        float r1 = re[i + 1], i1 = im[i + 1];
        re[i] = r0 + r1; im[i] = i0 + i1;
        re[i + 1] = r0 - r1; im[i + 1] = i0 - i1;
    }

    // Stage 2 (len = 4, trivial twiddles: (1,0) and (0,-sign))
    const float jSign = inverse ? 1.0f : -1.0f;
    for (int i = 0; i < FFT_SIZE; i += 4) {
        float r0 = re[i],     i0 = im[i];
        float r2 = re[i + 2], i2 = im[i + 2];
        re[i]     = r0 + r2; im[i]     = i0 + i2;
        re[i + 2] = r0 - r2; im[i + 2] = i0 - i2;

        float r1 = re[i + 1], i1 = im[i + 1];
        float r3 = re[i + 3], i3 = im[i + 3];
        float tr = -i3 * jSign;
        float ti =  r3 * jSign;
        re[i + 1] = r1 + tr; im[i + 1] = i1 + ti;
        re[i + 3] = r1 - tr; im[i + 3] = i1 - ti;
    }

    // Stages 3..10 (len = 8..1024) vectorized 4-wide via SSE2 with contiguous stage twiddles
    const __m128 vSign = _mm_set1_ps(inverse ? -1.0f : 1.0f);
    const float* __restrict baseCos = ws->stageTwCos.data();
    const float* __restrict baseSin = ws->stageTwSin.data();
    int twOffset = 0;

    for (int len = 8; len <= FFT_SIZE; len <<= 1) {
        int half = len >> 1;
        const float* __restrict sCos = baseCos + twOffset;
        const float* __restrict sSin = baseSin + twOffset;
        twOffset += half;

        for (int i = 0; i < FFT_SIZE; i += len) {
            float* __restrict rPtr1 = re + i;
            float* __restrict iPtr1 = im + i;
            float* __restrict rPtr2 = rPtr1 + half;
            float* __restrict iPtr2 = iPtr1 + half;

            for (int j = 0; j < half; j += 4) {
                __m128 r1 = _mm_load_ps(rPtr1 + j);
                __m128 i1 = _mm_load_ps(iPtr1 + j);
                __m128 r2 = _mm_load_ps(rPtr2 + j);
                __m128 i2 = _mm_load_ps(iPtr2 + j);
                __m128 wr = _mm_load_ps(sCos + j);
                __m128 wi = _mm_mul_ps(_mm_load_ps(sSin + j), vSign);

                __m128 tr = _mm_sub_ps(_mm_mul_ps(r2, wr), _mm_mul_ps(i2, wi));
                __m128 ti = _mm_add_ps(_mm_mul_ps(r2, wi), _mm_mul_ps(i2, wr));

                _mm_store_ps(rPtr1 + j, _mm_add_ps(r1, tr));
                _mm_store_ps(iPtr1 + j, _mm_add_ps(i1, ti));
                _mm_store_ps(rPtr2 + j, _mm_sub_ps(r1, tr));
                _mm_store_ps(iPtr2 + j, _mm_sub_ps(i1, ti));
            }
        }
    }

    if (inverse) {
        const __m128 invN = _mm_set1_ps(1.0f / static_cast<float>(FFT_SIZE));
        for (int i = 0; i < FFT_SIZE; i += 4) {
            _mm_store_ps(re + i, _mm_mul_ps(_mm_load_ps(re + i), invN));
            _mm_store_ps(im + i, _mm_mul_ps(_mm_load_ps(im + i), invN));
        }
    }
}

void SF2MixerEngine::processStftHop(MorphVoice& v, float morph, float warp, float formant, float stretch, int mode) {
    constexpr int HALF_WIN = WIN_SIZE / 2; // 512

    // 1. Pack BOTH real signals (A in real, B in imag) into ONE zero-centered 1024-pt complex FFT
    float* __restrict fftRe = ws->fftRe.data();
    float* __restrict fftIm = ws->fftIm.data();
    const float* __restrict win = ws->sineWindow.data();
    const float* __restrict ringA = v.inRingA.data();
    const float* __restrict ringB = v.inRingB.data();

    int rp = v.ringWritePos;
    for (int n = 0; n < WIN_SIZE; ++n) {
        int idx = (rp + n) & (WIN_SIZE - 1);
        float w = win[n];
        int dst = (n + HALF_WIN) & (FFT_SIZE - 1);
        fftRe[dst] = ringA[idx] * w;
        fftIm[dst] = ringB[idx] * w;
    }

    fft1024(fftRe, fftIm, false);

    // 2. Unpack Hermitian-symmetric spectra for A & B + compute magnitudes & instantaneous phase advances
    float sumMagA = 0.0f;
    float sumMagB = 0.0f;
    int activeMaxBin = 64;

    auto extractBin = [&](int k, float ra, float ia, float rb, float ib) {
        float maSq = ra * ra + ia * ia;
        float mbSq = rb * rb + ib * ib;
        float ma = (maSq > 1e-10f) ? std::sqrt(maSq) : 0.0f;
        float mb = (mbSq > 1e-10f) ? std::sqrt(mbSq) : 0.0f;
        ws->magA[k] = ma;
        ws->magB[k] = mb;
        sumMagA += ma;
        sumMagB += mb;

        if (ma > 0.0f || mb > 0.0f) {
            if (k + 1 > activeMaxBin) activeMaxBin = k + 1;
            float pa = (ma > 0.0f) ? fastAtan2(ia, ra) : v.prevPhiA[k];
            float pb = (mb > 0.0f) ? fastAtan2(ib, rb) : v.prevPhiB[k];
            float expA = ws->expectedAdv[k];
            if (v.firstFrame) {
                ws->dPhiA[k] = expA;
                ws->dPhiB[k] = expA;
                v.synthPhi[k] = (morph < 0.5f) ? pa : pb;
            } else {
                ws->dPhiA[k] = expA + fastWrapPi(pa - v.prevPhiA[k] - expA);
                ws->dPhiB[k] = expA + fastWrapPi(pb - v.prevPhiB[k] - expA);
            }
            v.prevPhiA[k] = pa;
            v.prevPhiB[k] = pb;
        } else {
            ws->dPhiA[k] = ws->expectedAdv[k];
            ws->dPhiB[k] = ws->expectedAdv[k];
        }
    };

    extractBin(0, fftRe[0], 0.0f, fftIm[0], 0.0f);
    extractBin(NUM_BINS - 1, fftRe[NUM_BINS - 1], 0.0f, fftIm[NUM_BINS - 1], 0.0f);

    for (int k = 1; k < NUM_BINS - 1; ++k) {
        int nk = FFT_SIZE - k;
        float re1 = fftRe[k], im1 = fftIm[k];
        float re2 = fftRe[nk], im2 = fftIm[nk];
        extractBin(
            k,
            0.5f * (re1 + re2), 0.5f * (im1 - im2),
            0.5f * (im1 + im2), 0.5f * (re2 - re1)
        );
    }

    if (sumMagA < 1e-6f && sumMagB < 1e-6f) {
        v.firstFrame = false;
        return;
    }

    int nActive = std::min(NUM_BINS, activeMaxBin + 8);
    const int nBands = std::min(COARSE_BANDS, (nActive + 7) >> 3);

    // 3. Coarse 64-band Spectral Envelope (needed for FUSE, X-BREED tonality/contour, and FORMANT)
    float sumBandA = 0.0f, sumBandB = 0.0f;
    for (int b = 0; b < nBands; ++b) {
        int kStart = b * 8;
        int kEnd = std::min(nActive, kStart + 8);
        float aSum = 0.0f, bSum = 0.0f;
        for (int k = kStart; k < kEnd; ++k) {
            aSum += ws->magA[k];
            bSum += ws->magB[k];
        }
        float invW = 1.0f / static_cast<float>(kEnd - kStart);
        float eA = aSum * invW;
        float eB = bSum * invW;
        ws->pBandA[b] = eA;
        ws->pBandB[b] = eB;
        sumBandA += eA;
        sumBandB += eB;
        float invEA = 1.0f / (eA + 1e-4f);
        float invEB = 1.0f / (eB + 1e-4f);
        for (int k = kStart; k < kEnd; ++k) {
            ws->envA[k] = invEA;
            ws->envB[k] = invEB;
        }
    }
    const float invBandA = (sumBandA > 1e-7f) ? (1.0f / sumBandA) : 0.0f;
    const float invBandB = (sumBandB > 1e-7f) ? (1.0f / sumBandB) : 0.0f;
    const float uniformBand = 1.0f / static_cast<float>(std::max(1, nBands));
    for (int b = 0; b < nBands; ++b) {
        ws->pBandA[b] = (sumBandA > 1e-7f) ? (ws->pBandA[b] * invBandA) : uniformBand;
        ws->pBandB[b] = (sumBandB > 1e-7f) ? (ws->pBandB[b] * invBandB) : uniformBand;
    }

    const float formantSemis = decodeFormantSemis(formant);
    const bool doFormant = (formantSemis != 0.0f);
    if (mode == MODE_FUSE || doFormant) {
        optimalTransport1D(ws->pBandA.data(), ws->pBandB.data(), nBands, morph, ws->otBand.data(), nullptr, nullptr, nullptr);
    }

    auto sampleOtEnv = [&](float kf) -> float {
        float posB = (kf + 0.5f) * 0.125f - 0.5f;
        if (posB >= static_cast<float>(nBands - 1)) {
            float excess = posB - static_cast<float>(nBands - 1);
            return 0.125f * ws->otBand[nBands - 1] * std::max(0.05f, 1.0f - excess * 0.12f);
        }
        int b0 = std::clamp(static_cast<int>(posB), 0, nBands - 1);
        int b1 = std::min(b0 + 1, nBands - 1);
        float frac = std::max(0.0f, posB - static_cast<float>(b0));
        return 0.125f * (ws->otBand[b0] * (1.0f - frac) + ws->otBand[b1] * frac);
    };

    // Morphed total spectral energy
    const float oneMinusM = 1.0f - morph;
    const float linEnergy = oneMinusM * sumMagA + morph * sumMagB;
    const float geoEnergy = (sumMagA > 1e-6f && sumMagB > 1e-6f)
        ? std::exp2(oneMinusM * std::log2(sumMagA) + morph * std::log2(sumMagB))
        : linEnergy * 0.5f;
    const float bridge = std::sin(PI_F * morph);
    const float envLock = (0.20f + 0.50f * warp) * bridge;
    const float energyOut = (1.0f - envLock) * linEnergy + envLock * std::max(geoEnergy, linEnergy * 0.45f);

    if (mode == MODE_FUSE) {
        // Compute spectral overlap (Bhattacharyya coefficient) so Fuse adapts cleanly
        // between overlapping timbres (Piano+Guitar, Organ+Cello) and disjoint ones (Bass+Flute)
        const float invSumA = (sumMagA > 1e-7f) ? (1.0f / sumMagA) : 0.0f;
        const float invSumB = (sumMagB > 1e-7f) ? (1.0f / sumMagB) : 0.0f;
        const float uniformActive = 1.0f / static_cast<float>(nActive);
        float overlapCoeff = 0.0f;
        for (int k = 0; k < nActive; ++k) {
            float pa = (sumMagA > 1e-7f) ? (ws->magA[k] * invSumA) : uniformActive;
            float pb = (sumMagB > 1e-7f) ? (ws->magB[k] * invSumB) : uniformActive;
            ws->pA[k] = pa;
            ws->pB[k] = pb;
            overlapCoeff += std::sqrt(pa * pb);
            ws->otEnv[k] = sampleOtEnv(static_cast<float>(k));
        }
        const float overlapBlend = std::clamp(overlapCoeff * 1.45f, 0.0f, 1.0f);

        // Direct bin-level OT: slides individual harmonic peaks + carries instantaneous frequency
        optimalTransport1D(ws->pA.data(), ws->pB.data(), nActive, morph, ws->otMag.data(), ws->dPhiA.data(), ws->dPhiB.data(), ws->otDPhiSum.data());

        // Progressive fusion across Warp 0% -> 100%:
        // - Low Warp: smooth formant-locked spectral blend
        // - High Warp: tight cross-harmonic + transported-formant fusion (never reverting to dry A+B!)
        const float warpBridge = warp * bridge;
        const float binOtMix = 0.25f + 0.25f * warp;
        const float fuseGeomMix = warpBridge * (0.45f + 0.55f * overlapBlend);
        const float envSculpt = 0.65f * warpBridge;
        const float sharpMix = (warp > 0.45f) ? ((warp - 0.45f) * 1.35f * bridge) : 0.0f;
        const float invUniform = static_cast<float>(nActive);

        for (int k = 0; k < nActive; ++k) {
            float fineA = ws->magA[k] * ws->envA[k];
            float fineB = ws->magB[k] * ws->envB[k];
            float fineLin = oneMinusM * fineA + morph * fineB;
            float fineGeom = std::sqrt(fineA * fineB);
            float fineCross = (1.0f - bridge) * fineLin + bridge * fineGeom;

            float formantHarmMag = ws->otEnv[k] * fineCross;
            float binOtMag = ws->otMag[k];

            float morphBlend = (1.0f - binOtMix) * formantHarmMag + binOtMix * binOtMag;
            float disjointFloor = (1.0f - overlapBlend) * 0.35f * binOtMag;
            float crossCore = std::sqrt(std::max(0.0f, binOtMag * (formantHarmMag + disjointFloor)));

            float mOut = (1.0f - fuseGeomMix) * morphBlend + fuseGeomMix * crossCore;

            if (envSculpt > 0.0f && mOut > 1e-7f) {
                float envRatio = std::clamp(ws->otEnv[k] * invUniform, 0.12f, 3.5f);
                mOut *= (1.0f - envSculpt) + envSculpt * envRatio;
            }
            if (sharpMix > 0.0f && mOut > 1e-6f) {
                float mSharp = mOut * std::sqrt(mOut * invUniform);
                mOut = (1.0f - sharpMix) * mOut + sharpMix * mSharp;
            }
            ws->magOut[k] = mOut;

            float domDPhi = (ws->magA[k] * oneMinusM >= ws->magB[k] * morph) ? ws->dPhiA[k] : ws->dPhiB[k];
            if (binOtMag > 1e-6f) {
                float otDPhi = ws->otDPhiSum[k] / binOtMag;
                float phaseOtWeight = 0.15f + 0.85f * warp;
                ws->dPhiOut[k] = (1.0f - phaseOtWeight) * domDPhi + phaseOtWeight * otDPhi;
            } else {
                ws->dPhiOut[k] = domDPhi;
            }
        }
    } else if (mode == MODE_XBREED) {
        // Tonal peaks of one sound shaped & excited by envelope contour & non-peak residual of the other
        const float bandsF = static_cast<float>(std::max(1, nBands));
        const float warpResid = 0.25f + 1.35f * warp;
        for (int k = 0; k < nActive; ++k) {
            float ma = ws->magA[k];
            float mb = ws->magB[k];
            float peakA = ma * ws->envA[k];
            float peakB = mb * ws->envB[k];
            float wTonA = std::clamp((peakA - 0.85f) * 0.60f, 0.0f, 1.0f);
            float wTonB = std::clamp((peakB - 0.85f) * 0.60f, 0.0f, 1.0f);

            float tonalA = ma * wTonA;
            float residA = ma * (1.0f - wTonA);
            float tonalB = mb * wTonB;
            float residB = mb * (1.0f - wTonB);

            int b = std::min(nBands - 1, k >> 3);
            float envShapeA = ws->pBandA[b] * bandsF;
            float envShapeB = ws->pBandB[b] * bandsF;

            float crossAB = tonalA * (0.20f + (0.55f + 0.70f * warp) * envShapeB) + residB * warpResid;
            float crossBA = tonalB * (0.20f + (0.55f + 0.70f * warp) * envShapeA) + residA * warpResid;
            ws->magOut[k] = oneMinusM * crossAB + morph * crossBA;

            ws->dPhiOut[k] = (tonalA * oneMinusM + 0.25f * ma * oneMinusM >= tonalB * morph + 0.25f * mb * morph)
                ? ws->dPhiA[k] : ws->dPhiB[k];
        }
    } else {
        // MODE_INTERSECT: Shared harmonic intersection (carves out non-overlapping partials)
        const float sharpWeight = warp * 0.72f;
        for (int k = 0; k < nActive; ++k) {
            float ma = ws->magA[k];
            float mb = ws->magB[k];
            float minAB = (ma < mb) ? ma : mb;
            float geomAB = std::sqrt(ma * mb);
            float common = (1.0f - warp) * geomAB + warp * minAB;
            float avgAB = 0.5f * (ma + mb) + 1e-6f;
            float overlapRatio = common / avgAB;
            float morphTilt = 0.35f + 0.65f * ((oneMinusM * ma + morph * mb) / avgAB);
            float mask = (1.0f - sharpWeight) + sharpWeight * overlapRatio;
            ws->magOut[k] = common * mask * morphTilt;
            ws->dPhiOut[k] = (ma * oneMinusM >= mb * morph) ? ws->dPhiA[k] : ws->dPhiB[k];
        }
    }

    // 3b. Fundamental-Anchored Inharmonic Partial Stretch (STRETCH)
    const float stretchAmt = (stretch - 0.5f) * 2.0f;
    if (std::fabs(stretchAmt) >= 0.01f && nActive > 6) {
        int scanEnd = std::min(nActive - 2, 160);
        float maxScanMag = 0.0f;
        for (int k = 2; k <= scanEnd; ++k) {
            if (ws->magOut[k] > maxScanMag) maxScanMag = ws->magOut[k];
        }
        int kFund = 4;
        if (maxScanMag > 1e-7f) {
            float thresh = 0.12f * maxScanMag;
            for (int k = 2; k <= scanEnd; ++k) {
                if (ws->magOut[k] > thresh && ws->magOut[k] > ws->magOut[k - 1] && ws->magOut[k] >= ws->magOut[k + 1]) {
                    kFund = k;
                    break;
                }
            }
        }
        kFund = std::clamp(kFund, 2, std::max(2, nActive - 3));

        // Reuse pA (mag copy), pB (dPhi copy), and otMag (dominant contributor weight)
        std::memcpy(ws->pA.data(), ws->magOut.data(), sizeof(float) * static_cast<size_t>(nActive));
        std::memcpy(ws->pB.data(), ws->dPhiOut.data(), sizeof(float) * static_cast<size_t>(nActive));

        int prevActive = nActive;
        int clearLimit = (stretchAmt > 0.0f) ? NUM_BINS : prevActive;
        std::memset(ws->magOut.data() + kFund + 1, 0, sizeof(float) * static_cast<size_t>(clearLimit - (kFund + 1)));
        std::memset(ws->otMag.data() + kFund + 1, 0, sizeof(float) * static_cast<size_t>(clearLimit - (kFund + 1)));
        for (int k = kFund + 1; k < clearLimit; ++k) {
            ws->dPhiOut[k] = ws->expectedAdv[k];
        }

        int newActive = prevActive;
        const float invFundScale = 1.0f / std::max(4.0f, static_cast<float>(kFund));
        const bool compress = (stretchAmt < 0.0f);
        const float sPos = compress ? -stretchAmt : stretchAmt;

        for (int k = kFund + 1; k < prevActive; ++k) {
            float m = ws->pA[k];
            if (m <= 1e-7f) continue;

            float d = static_cast<float>(k - kFund);
            float normD = std::min(d * invFundScale, 14.0f);
            float kDst = compress
                ? (static_cast<float>(kFund) + d / (1.0f + 0.12f * sPos * normD))
                : (static_cast<float>(kFund) + d * (1.0f + 0.065f * sPos * normD));

            if (kDst >= static_cast<float>(NUM_BINS - 1)) continue;

            int k0 = static_cast<int>(kDst);
            float frac = kDst - static_cast<float>(k0);
            int k1 = std::min(k0 + 1, NUM_BINS - 1);
            if (k1 + 1 > newActive) newActive = std::min(NUM_BINS, k1 + 4);

            float dev = fastWrapPi(ws->pB[k] - ws->expectedAdv[k]);
            float w0 = m * (1.0f - frac);
            float w1 = m * frac;

            ws->magOut[k0] += w0;
            if (w0 > ws->otMag[k0]) {
                ws->otMag[k0] = w0;
                ws->dPhiOut[k0] = ws->expectedAdv[k0] + fastWrapPi((kDst - static_cast<float>(k0)) * PI_F + dev);
            }
            if (k1 > k0 && w1 > 1e-8f) {
                ws->magOut[k1] += w1;
                if (w1 > ws->otMag[k1]) {
                    ws->otMag[k1] = w1;
                    ws->dPhiOut[k1] = ws->expectedAdv[k1] + fastWrapPi((kDst - static_cast<float>(k1)) * PI_F + dev);
                }
            }
        }
        nActive = newActive;
    }

    // 3c. Independent Body / Formant Resonance Shift (FORMANT)
    if (doFormant) {
        const float invRatio = std::exp2(-formantSemis * (1.0f / 12.0f));
        for (int k = 0; k < nActive; ++k) {
            float m = ws->magOut[k];
            if (m <= 1e-7f) continue;
            float baseE = sampleOtEnv(static_cast<float>(k));
            float shiftedE = sampleOtEnv(static_cast<float>(k) * invRatio);
            float gain = std::clamp(shiftedE / (baseE + 1e-5f), 0.15f, 4.5f);
            ws->magOut[k] = m * gain;
        }
    }

    // Energy normalization
    float rawEnergy = 0.0f;
    for (int k = 0; k < nActive; ++k) {
        rawEnergy += ws->magOut[k];
    }
    if (rawEnergy > 1e-9f) {
        float normScale = energyOut / rawEnergy;
        if (mode == MODE_INTERSECT && normScale > 4.5f) {
            normScale = 4.5f; // Avoid noise-floor pumping when spectra barely overlap
        }
        for (int k = 0; k < nActive; ++k) {
            ws->magOut[k] *= normScale;
        }
    }

    // 4. Unified Identity Phase Locking + once-per-peak sin/cos computation
    int numPeaks = 0;
    for (int k = 1; k < nActive - 1; ++k) {
        if (ws->magOut[k] > ws->magOut[k - 1] && ws->magOut[k] >= ws->magOut[k + 1] && ws->magOut[k] > 1e-6f) {
            if (!v.firstFrame) {
                v.synthPhi[k] = fastWrapPi(v.synthPhi[k] + ws->dPhiOut[k]);
            }
            float ps, pc;
            fastSinCos(v.synthPhi[k], ps, pc);
            ws->peakList[numPeaks] = k;
            ws->peakSin[numPeaks] = ps;
            ws->peakCos[numPeaks] = pc;
            ++numPeaks;
        } else if (v.firstFrame) {
            // Keep peak-adjacent bins initialized on frame 0
        }
    }

    std::memset(fftRe, 0, sizeof(float) * static_cast<size_t>(FFT_SIZE));
    std::memset(fftIm, 0, sizeof(float) * static_cast<size_t>(FFT_SIZE));
    fftRe[0] = ws->magOut[0];
    if (nActive >= NUM_BINS) {
        fftRe[NUM_BINS - 1] = ws->magOut[NUM_BINS - 1];
    }

    // 5. Reconstruct Hermitian-symmetric spectrum directly using locked peak phasors (15x fewer sin/cos!)
    const int kLimit = std::min(nActive, NUM_BINS - 1);
    if (numPeaks > 0) {
        int pIdx = 0;
        for (int k = 1; k < kLimit; ++k) {
            while (pIdx + 1 < numPeaks &&
                   std::abs(ws->peakList[pIdx + 1] - k) < std::abs(ws->peakList[pIdx] - k)) {
                ++pIdx;
            }
            int p = ws->peakList[pIdx];
            if (k != p) {
                v.synthPhi[k] = v.synthPhi[p];
            }
            float m = ws->magOut[k];
            if (m <= 1e-7f) continue;
            float reVal = m * ws->peakCos[pIdx];
            float imVal = m * ws->peakSin[pIdx];
            fftRe[k] = reVal;
            fftIm[k] = imVal;
            fftRe[FFT_SIZE - k] = reVal;
            fftIm[FFT_SIZE - k] = -imVal;
        }
    } else {
        for (int k = 1; k < kLimit; ++k) {
            if (!v.firstFrame) {
                v.synthPhi[k] = fastWrapPi(v.synthPhi[k] + ws->dPhiOut[k]);
            }
            float m = ws->magOut[k];
            if (m <= 1e-7f) continue;
            float s, c;
            fastSinCos(v.synthPhi[k], s, c);
            float reVal = m * c;
            float imVal = m * s;
            fftRe[k] = reVal;
            fftIm[k] = imVal;
            fftRe[FFT_SIZE - k] = reVal;
            fftIm[FFT_SIZE - k] = -imVal;
        }
    }
    v.firstFrame = false;

    fft1024(fftRe, fftIm, true);

    // 6. Un-rotate & COLA synthesis overlap-add (pre-scaled synthWindow)
    const float* __restrict synthWin = ws->synthWindow.data();
    int op = v.olaReadPos;
    float* __restrict ola = v.olaOut.data();
    for (int n = 0; n < WIN_SIZE; ++n) {
        int src = (n + HALF_WIN) & (FFT_SIZE - 1);
        float sOut = fftRe[src] * synthWin[n];
        int dst = (op + n) & (WIN_SIZE - 1);
        ola[dst] += sOut;
    }
}

void SF2MixerEngine::updateFilterCoefficients() {
    fastAttCoeff = 1.0f - std::exp(-1.0f / (0.002f * sampleRate));
    fastRelCoeff = 1.0f - std::exp(-1.0f / (0.015f * sampleRate));
    slowAttCoeff = 1.0f - std::exp(-1.0f / (0.008f * sampleRate));
    slowRelCoeff = 1.0f - std::exp(-1.0f / (0.060f * sampleRate));
    lpAlphaCoeff = 1.0f - std::exp(-TWO_PI_F * 900.0f / sampleRate);
    invEvolveSamples = 1.0f / (0.85f * std::max(8000.0f, sampleRate));
}

SF2MixerEngine::SF2MixerEngine()
    : voices(MAX_VOICES), ws(std::make_unique<StftWorkspace>()) {
    pendingMidi.reserve(128);
    renderMidiScratch.reserve(128);
    initFftTables();
    updateFilterCoefficients();
    for (auto& v : voices) {
        v.resetDsp();
    }
}

SF2MixerEngine::~SF2MixerEngine() {
    std::lock_guard<std::mutex> lock(sfMutex);
    for (auto& v : voices) {
        if (v.tsfA) { tsf_close(v.tsfA); v.tsfA = nullptr; }
        if (v.tsfB) { tsf_close(v.tsfB); v.tsfB = nullptr; }
    }
    for (int s = 0; s < 2; ++s) {
        if (slots[s].masterSf) {
            tsf_close(slots[s].masterSf);
            slots[s].masterSf = nullptr;
        }
    }
}

void SF2MixerEngine::setSampleRate(float sr) {
    if (sr < 8000.0f) return;
    std::lock_guard<std::mutex> lock(sfMutex);
    sampleRate = sr;
    updateFilterCoefficients();
    float tuneB = decodeTuneBSemis(paramTuneB.load(std::memory_order_relaxed));
    lastAppliedTuneB = tuneB;
    for (auto& v : voices) {
        if (v.tsfA) tsf_set_output(v.tsfA, TSF_STEREO_INTERLEAVED, static_cast<int>(sr), 0.0f);
        if (v.tsfB) {
            tsf_set_output(v.tsfB, TSF_STEREO_INTERLEAVED, static_cast<int>(sr), 0.0f);
            tsf_channel_set_tuning(v.tsfB, 0, tuneB);
        }
        v.resetDsp();
    }
}

void SF2MixerEngine::reset() {
    std::lock_guard<std::mutex> lock(sfMutex);
    allNotesOff(true);
    sustainPedal = false;
    pitchWheel = 8192;
}

void SF2MixerEngine::setParam(int index, float val) {
    float c = std::clamp(val, 0.0f, 1.0f);
    switch (index) {
        case PARAM_MORPH:   paramMorph.store(c, std::memory_order_relaxed);   uiDirty.store(true, std::memory_order_relaxed); break;
        case PARAM_WARP:    paramWarp.store(c, std::memory_order_relaxed);    uiDirty.store(true, std::memory_order_relaxed); break;
        case PARAM_EVOLVE:  paramEvolve.store(c, std::memory_order_relaxed);  uiDirty.store(true, std::memory_order_relaxed); break;
        case PARAM_TUNE_B:  paramTuneB.store(c, std::memory_order_relaxed);   uiDirty.store(true, std::memory_order_relaxed); break;
        case PARAM_FORMANT: paramFormant.store(c, std::memory_order_relaxed); uiDirty.store(true, std::memory_order_relaxed); break;
        case PARAM_STRETCH: paramStretch.store(c, std::memory_order_relaxed); uiDirty.store(true, std::memory_order_relaxed); break;
        case PARAM_MODE:    paramMode.store(c, std::memory_order_relaxed);    uiDirty.store(true, std::memory_order_relaxed); break;
        default: break;
    }
}

float SF2MixerEngine::getParam(int index) const {
    switch (index) {
        case PARAM_MORPH:   return paramMorph.load(std::memory_order_relaxed);
        case PARAM_WARP:    return paramWarp.load(std::memory_order_relaxed);
        case PARAM_EVOLVE:  return paramEvolve.load(std::memory_order_relaxed);
        case PARAM_TUNE_B:  return paramTuneB.load(std::memory_order_relaxed);
        case PARAM_FORMANT: return paramFormant.load(std::memory_order_relaxed);
        case PARAM_STRETCH: return paramStretch.load(std::memory_order_relaxed);
        case PARAM_MODE:    return paramMode.load(std::memory_order_relaxed);
        default: return 0.0f;
    }
}

std::string SF2MixerEngine::getParamName(int index) const {
    switch (index) {
        case PARAM_MORPH:   return "Morph";
        case PARAM_WARP:    return "Warp";
        case PARAM_EVOLVE:  return "Evolve";
        case PARAM_TUNE_B:  return "Tune B";
        case PARAM_FORMANT: return "Formant";
        case PARAM_STRETCH: return "Stretch";
        case PARAM_MODE:    return "Mode";
        default: return "";
    }
}

std::string SF2MixerEngine::getParamDisplay(int index) const {
    return formatParamDisplay(index, getParam(index));
}

std::string SF2MixerEngine::formatParamDisplay(int index, float val) {
    char buf[32];
    float c = std::clamp(val, 0.0f, 1.0f);
    switch (index) {
        case PARAM_MORPH:
        case PARAM_WARP:
            std::snprintf(buf, sizeof(buf), "%.0f%%", c * 100.0f);
            return buf;
        case PARAM_EVOLVE: {
            float signedPct = (c - 0.5f) * 200.0f;
            if (std::fabs(signedPct) < 1.5f) return "STATIC";
            if (signedPct > 0.0f) std::snprintf(buf, sizeof(buf), "A->B %.0f%%", signedPct);
            else                  std::snprintf(buf, sizeof(buf), "B->A %.0f%%", -signedPct);
            return buf;
        }
        case PARAM_TUNE_B: {
            float st = decodeTuneBSemis(c);
            if (st == 0.0f) return "0.0 st";
            std::snprintf(buf, sizeof(buf), "%+.1f st", st);
            return buf;
        }
        case PARAM_FORMANT: {
            float st = decodeFormantSemis(c);
            if (st == 0.0f) return "0.0 st";
            std::snprintf(buf, sizeof(buf), "%+.1f st", st);
            return buf;
        }
        case PARAM_STRETCH: {
            float signedPct = (c - 0.5f) * 200.0f;
            if (std::fabs(signedPct) < 1.5f) return "0%";
            std::snprintf(buf, sizeof(buf), "%+.0f%%", signedPct);
            return buf;
        }
        case PARAM_MODE: {
            int m = decodeMode(c);
            if (m == MODE_FUSE) return "FUSE";
            if (m == MODE_XBREED) return "X-BREED";
            return "INTERSECT";
        }
        default:
            return "";
    }
}

bool SF2MixerEngine::loadSoundFont(int slot, const std::string& path) {
    if (slot < 0 || slot > 1 || path.empty()) return false;

    tsf* newMaster = nullptr;
    {
        std::lock_guard<std::mutex> lock(sfMutex);
        int other = 1 - slot;
        if (slots[other].masterSf &&
#ifdef _WIN32
            _stricmp(slots[other].path.c_str(), path.c_str()) == 0
#else
            slots[other].path == path
#endif
        ) {
            newMaster = tsf_copy(slots[other].masterSf);
        }
    }

    if (!newMaster) {
        newMaster = tsf_load_filename(path.c_str());
    }
    if (!newMaster) return false;

    std::vector<std::string> newNames;
    int count = tsf_get_presetcount(newMaster);
    newNames.reserve(static_cast<size_t>(std::max(0, count)));
    for (int i = 0; i < count; ++i) {
        const char* name = tsf_get_presetname(newMaster, i);
        newNames.push_back(name ? name : ("Preset " + std::to_string(i)));
    }

    size_t lastSlash = path.find_last_of("\\/");
    std::string newFileName = (lastSlash != std::string::npos) ? path.substr(lastSlash + 1) : path;

    std::array<tsf*, MAX_VOICES> newVoiceHandles{};
    float srSnapshot = sampleRate;
    float tuneBSnapshot = decodeTuneBSemis(paramTuneB.load(std::memory_order_relaxed));
    for (int i = 0; i < MAX_VOICES; ++i) {
        newVoiceHandles[i] = tsf_copy(newMaster);
        if (newVoiceHandles[i]) {
            tsf_set_max_voices(newVoiceHandles[i], 8);
            tsf_set_output(newVoiceHandles[i], TSF_STEREO_INTERLEAVED, static_cast<int>(srSnapshot), 0.0f);
            tsf_channel_set_presetindex(newVoiceHandles[i], 0, 0);
            if (slot == SLOT_B && tuneBSnapshot != 0.0f) {
                tsf_channel_set_tuning(newVoiceHandles[i], 0, tuneBSnapshot);
            }
        }
    }

    tsf* oldMaster = nullptr;
    std::array<tsf*, MAX_VOICES> oldVoiceHandles{};

    {
        std::lock_guard<std::mutex> lock(sfMutex);
        oldMaster = slots[slot].masterSf;
        slots[slot].masterSf = newMaster;
        slots[slot].path = path;
        slots[slot].fileName = newFileName;
        slots[slot].presetNames = std::move(newNames);
        slots[slot].currentPreset = 0;

        for (int i = 0; i < MAX_VOICES; ++i) {
            if (slot == SLOT_A) {
                oldVoiceHandles[i] = voices[i].tsfA;
                voices[i].tsfA = newVoiceHandles[i];
            } else {
                oldVoiceHandles[i] = voices[i].tsfB;
                voices[i].tsfB = newVoiceHandles[i];
            }
            if (voices[i].tsfA) tsf_channel_kill_all(voices[i].tsfA, 0);
            if (voices[i].tsfB) tsf_channel_kill_all(voices[i].tsfB, 0);
            voices[i].active = false;
            voices[i].releasing = false;
            voices[i].heldSustain = false;
            voices[i].midiKey = -1;
            voices[i].resetDsp();
        }
        uiDirty.store(true, std::memory_order_relaxed);
    }

    for (tsf* h : oldVoiceHandles) {
        if (h) tsf_close(h);
    }
    if (oldMaster) tsf_close(oldMaster);

    return true;
}

void SF2MixerEngine::unloadSoundFont(int slot) {
    if (slot < 0 || slot > 1) return;
    tsf* oldMaster = nullptr;
    std::array<tsf*, MAX_VOICES> oldVoiceHandles{};

    {
        std::lock_guard<std::mutex> lock(sfMutex);
        oldMaster = slots[slot].masterSf;
        slots[slot].masterSf = nullptr;
        slots[slot].path.clear();
        slots[slot].fileName.clear();
        slots[slot].presetNames.clear();
        slots[slot].currentPreset = 0;

        for (int i = 0; i < MAX_VOICES; ++i) {
            if (slot == SLOT_A) {
                oldVoiceHandles[i] = voices[i].tsfA;
                voices[i].tsfA = nullptr;
            } else {
                oldVoiceHandles[i] = voices[i].tsfB;
                voices[i].tsfB = nullptr;
            }
            voices[i].active = false;
            voices[i].releasing = false;
            voices[i].heldSustain = false;
            voices[i].midiKey = -1;
        }
        uiDirty.store(true, std::memory_order_relaxed);
    }

    for (tsf* h : oldVoiceHandles) {
        if (h) tsf_close(h);
    }
    if (oldMaster) tsf_close(oldMaster);
}

bool SF2MixerEngine::isLoaded(int slot) const {
    if (slot < 0 || slot > 1) return false;
    std::lock_guard<std::mutex> lock(sfMutex);
    return slots[slot].masterSf != nullptr;
}

std::string SF2MixerEngine::getSoundFontPath(int slot) const {
    if (slot < 0 || slot > 1) return "";
    std::lock_guard<std::mutex> lock(sfMutex);
    return slots[slot].path;
}

std::string SF2MixerEngine::getSoundFontName(int slot) const {
    if (slot < 0 || slot > 1) return "";
    std::lock_guard<std::mutex> lock(sfMutex);
    return slots[slot].fileName;
}

int SF2MixerEngine::getNumPresets(int slot) const {
    if (slot < 0 || slot > 1) return 0;
    std::lock_guard<std::mutex> lock(sfMutex);
    return static_cast<int>(slots[slot].presetNames.size());
}

std::string SF2MixerEngine::getPresetName(int slot, int idx) const {
    if (slot < 0 || slot > 1) return "None";
    std::lock_guard<std::mutex> lock(sfMutex);
    if (idx >= 0 && idx < static_cast<int>(slots[slot].presetNames.size())) {
        return slots[slot].presetNames[idx];
    }
    return "None";
}

int SF2MixerEngine::getCurrentPreset(int slot) const {
    if (slot < 0 || slot > 1) return 0;
    std::lock_guard<std::mutex> lock(sfMutex);
    return slots[slot].currentPreset;
}

void SF2MixerEngine::setPresetIndex(int slot, int idx) {
    if (slot < 0 || slot > 1) return;
    std::lock_guard<std::mutex> lock(sfMutex);
    int n = static_cast<int>(slots[slot].presetNames.size());
    if (n <= 0) return;
    int clamped = std::clamp(idx, 0, n - 1);
    slots[slot].currentPreset = clamped;

    for (auto& v : voices) {
        tsf* handle = (slot == SLOT_A) ? v.tsfA : v.tsfB;
        if (handle) {
            tsf_channel_kill_all(handle, 0);
            tsf_channel_set_presetindex(handle, 0, clamped);
        }
    }
    uiDirty.store(true, std::memory_order_relaxed);
}

void SF2MixerEngine::processRawMidi(const RawMidi* events, size_t count) {
    if (!events || count == 0) return;
    std::lock_guard<std::mutex> lock(midiMutex);
    pendingMidi.insert(pendingMidi.end(), events, events + count);
}

void SF2MixerEngine::triggerNoteOn(int key, float vel) {
    if (!slots[SLOT_A].masterSf && !slots[SLOT_B].masterSf) return;

    int chosen = -1;
    for (int i = 0; i < MAX_VOICES; ++i) {
        if (!voices[i].active) {
            chosen = i;
            break;
        }
    }
    if (chosen < 0) {
        uint64_t oldestAge = UINT64_MAX;
        for (int i = 0; i < MAX_VOICES; ++i) {
            if (voices[i].releasing && voices[i].age < oldestAge) {
                oldestAge = voices[i].age;
                chosen = i;
            }
        }
    }
    if (chosen < 0) {
        uint64_t oldestAge = UINT64_MAX;
        for (int i = 0; i < MAX_VOICES; ++i) {
            if (voices[i].age < oldestAge) {
                oldestAge = voices[i].age;
                chosen = i;
            }
        }
    }
    if (chosen < 0) return;

    MorphVoice& v = voices[chosen];
    if (v.tsfA) tsf_channel_kill_all(v.tsfA, 0);
    if (v.tsfB) tsf_channel_kill_all(v.tsfB, 0);

    v.active = true;
    v.releasing = false;
    v.heldSustain = false;
    v.midiKey = key;
    v.velocity = std::clamp(vel, 0.0f, 1.0f);
    v.age = ++voiceCounter;
    v.samplesPlaying = 0;
    v.tailSamples = WIN_SIZE + 512;
    v.resetDsp();
    // Stagger initial STFT hop phase slightly after the 512-sample ramp so every voice gets >= 512 clean samples
    v.hopCounter = -((chosen * 16) & (HOP_SIZE - 1));

    if (v.tsfA) {
        tsf_channel_set_presetindex(v.tsfA, 0, slots[SLOT_A].currentPreset);
        tsf_channel_set_pitchwheel(v.tsfA, 0, pitchWheel);
        tsf_channel_note_on(v.tsfA, 0, key, vel);
    }
    if (v.tsfB) {
        tsf_channel_set_presetindex(v.tsfB, 0, slots[SLOT_B].currentPreset);
        tsf_channel_set_tuning(v.tsfB, 0, decodeTuneBSemis(paramTuneB.load(std::memory_order_relaxed)));
        tsf_channel_set_pitchwheel(v.tsfB, 0, pitchWheel);
        tsf_channel_note_on(v.tsfB, 0, key, vel);
    }
}

void SF2MixerEngine::triggerNoteOff(int key) {
    for (auto& v : voices) {
        if (v.active && !v.releasing && !v.heldSustain && v.midiKey == key) {
            if (sustainPedal) {
                v.heldSustain = true;
            } else {
                v.releasing = true;
                if (v.tsfA) tsf_channel_note_off(v.tsfA, 0, key);
                if (v.tsfB) tsf_channel_note_off(v.tsfB, 0, key);
            }
        }
    }
}

void SF2MixerEngine::allNotesOff(bool immediate) {
    for (auto& v : voices) {
        if (immediate) {
            if (v.tsfA) tsf_channel_kill_all(v.tsfA, 0);
            if (v.tsfB) tsf_channel_kill_all(v.tsfB, 0);
            v.active = false;
            v.releasing = false;
            v.heldSustain = false;
            v.midiKey = -1;
            v.resetDsp();
        } else if (v.active && !v.releasing) {
            v.heldSustain = false;
            v.releasing = true;
            if (v.tsfA) tsf_channel_note_off_all(v.tsfA, 0);
            if (v.tsfB) tsf_channel_note_off_all(v.tsfB, 0);
        }
    }
}

void SF2MixerEngine::handleMidiEvent(uint8_t msg1, uint8_t msg2, uint8_t msg3) {
    uint8_t status = msg1 & 0xF0;
    if (status == 0x90) {
        if (msg3 > 0) {
            triggerNoteOn(msg2 & 0x7F, static_cast<float>(msg3 & 0x7F) / 127.0f);
        } else {
            triggerNoteOff(msg2 & 0x7F);
        }
    } else if (status == 0x80) {
        triggerNoteOff(msg2 & 0x7F);
    } else if (status == 0xB0) {
        int cc = msg2 & 0x7F;
        int val = msg3 & 0x7F;
        if (cc == 64) {
            bool down = (val >= 64);
            if (sustainPedal && !down) {
                for (auto& v : voices) {
                    if (v.active && v.heldSustain) {
                        v.heldSustain = false;
                        v.releasing = true;
                        if (v.tsfA) tsf_channel_note_off(v.tsfA, 0, v.midiKey);
                        if (v.tsfB) tsf_channel_note_off(v.tsfB, 0, v.midiKey);
                    }
                }
            }
            sustainPedal = down;
        } else if (cc == 120) {
            allNotesOff(true);
        } else if (cc == 123) {
            allNotesOff(false);
        } else if (cc == 121) {
            sustainPedal = false;
            pitchWheel = 8192;
            for (auto& v : voices) {
                if (v.tsfA) tsf_channel_set_pitchwheel(v.tsfA, 0, pitchWheel);
                if (v.tsfB) tsf_channel_set_pitchwheel(v.tsfB, 0, pitchWheel);
            }
        }
    } else if (status == 0xE0) {
        pitchWheel = ((msg3 & 0x7F) << 7) | (msg2 & 0x7F);
        for (auto& v : voices) {
            if (v.active) {
                if (v.tsfA) tsf_channel_set_pitchwheel(v.tsfA, 0, pitchWheel);
                if (v.tsfB) tsf_channel_set_pitchwheel(v.tsfB, 0, pitchWheel);
            }
        }
    }
}

void SF2MixerEngine::render(float* outL, float* outR, int numFrames) {
    if (!outL || !outR || numFrames <= 0) return;
    ScopedDenormalsZero sdz;

    std::memset(outL, 0, sizeof(float) * static_cast<size_t>(numFrames));
    std::memset(outR, 0, sizeof(float) * static_cast<size_t>(numFrames));

    renderMidiScratch.clear();
    {
        std::lock_guard<std::mutex> mlock(midiMutex);
        if (!pendingMidi.empty()) {
            renderMidiScratch.swap(pendingMidi);
        }
    }

    if (renderMidiScratch.size() > 1) {
        std::stable_sort(renderMidiScratch.begin(), renderMidiScratch.end(), [](const RawMidi& a, const RawMidi& b) {
            if (a.offset != b.offset) return a.offset < b.offset;
            const bool aOff = ((a.msg1 & 0xF0) == 0x80) || (((a.msg1 & 0xF0) == 0x90) && a.msg3 == 0);
            const bool bOff = ((b.msg1 & 0xF0) == 0x80) || (((b.msg1 & 0xF0) == 0x90) && b.msg3 == 0);
            return aOff && !bOff;
        });
    }

    std::unique_lock<std::mutex> sflock(sfMutex, std::try_to_lock);
    if (!sflock.owns_lock()) {
        return;
    }

    const bool hasA = (slots[SLOT_A].masterSf != nullptr);
    const bool hasB = (slots[SLOT_B].masterSf != nullptr);
    if (!hasA && !hasB) return;

    const float targetMorph = paramMorph.load(std::memory_order_relaxed);
    const float targetWarp = paramWarp.load(std::memory_order_relaxed);
    const float targetEvolve = paramEvolve.load(std::memory_order_relaxed);
    const float targetTuneB = decodeTuneBSemis(paramTuneB.load(std::memory_order_relaxed));
    const float targetFormant = paramFormant.load(std::memory_order_relaxed);
    const float targetStretch = paramStretch.load(std::memory_order_relaxed);
    const int activeMode = decodeMode(paramMode.load(std::memory_order_relaxed));

    if (std::fabs(targetTuneB - lastAppliedTuneB) > 1e-4f) {
        lastAppliedTuneB = targetTuneB;
        for (auto& v : voices) {
            if (v.tsfB) {
                tsf_channel_set_tuning(v.tsfB, 0, targetTuneB);
            }
        }
    }

    const float fastAtt = fastAttCoeff;
    const float fastRel = fastRelCoeff;
    const float slowAtt = slowAttCoeff;
    const float slowRel = slowRelCoeff;
    const float lpAlpha = lpAlphaCoeff;
    const float invEvSamps = invEvolveSamples;

    size_t midiIdx = 0;
    int pos = 0;
    bool anyAudio = false;

    while (pos < numFrames) {
        while (midiIdx < renderMidiScratch.size() && renderMidiScratch[midiIdx].offset <= pos) {
            handleMidiEvent(renderMidiScratch[midiIdx].msg1, renderMidiScratch[midiIdx].msg2, renderMidiScratch[midiIdx].msg3);
            ++midiIdx;
        }

        int nextEventPos = numFrames;
        if (midiIdx < renderMidiScratch.size()) {
            nextEventPos = std::clamp(static_cast<int>(renderMidiScratch[midiIdx].offset), pos + 1, numFrames);
        }

        int chunk = std::min(BLOCK_CHUNK, nextEventPos - pos);

        for (auto& v : voices) {
            if (!v.active) continue;
            anyAudio = true;

            int activeA = (hasA && v.tsfA) ? tsf_active_voice_count(v.tsfA) : 0;
            int activeB = (hasB && v.tsfB) ? tsf_active_voice_count(v.tsfB) : 0;

            if (v.releasing && v.samplesPlaying > 4096 && v.slowEnvA < 0.0012f && v.slowEnvB < 0.0012f) {
                if (v.tsfA) tsf_channel_kill_all(v.tsfA, 0);
                if (v.tsfB) tsf_channel_kill_all(v.tsfB, 0);
                v.active = false;
                v.releasing = false;
                v.heldSustain = false;
                v.midiKey = -1;
                v.resetDsp();
                continue;
            }

            if (activeA == 0 && activeB == 0) {
                v.tailSamples -= chunk;
                if (v.tailSamples <= 0) {
                    v.active = false;
                    continue;
                }
            } else {
                v.tailSamples = WIN_SIZE + 512;
            }

            const bool evolveBlock = (std::fabs(smoothEvolve - 0.5f) > 0.008f || std::fabs(targetEvolve - 0.5f) > 0.008f);
            const bool needA = hasA && (evolveBlock || !(smoothMorph >= 0.998f && targetMorph >= 0.998f));
            const bool needB = hasB && (evolveBlock || !(smoothMorph <= 0.002f && targetMorph <= 0.002f));

            if (needA && v.tsfA) {
                tsf_render_float(v.tsfA, scratchA.data(), chunk, 0);
            } else {
                std::memset(scratchA.data(), 0, sizeof(float) * static_cast<size_t>(chunk * 2));
            }

            if (needB && v.tsfB) {
                tsf_render_float(v.tsfB, scratchB.data(), chunk, 0);
            } else {
                std::memset(scratchB.data(), 0, sizeof(float) * static_cast<size_t>(chunk * 2));
            }

            constexpr float TSF_DI_GAIN = 1.45f;

            for (int i = 0; i < chunk; ++i) {
                smoothMorph   += 0.004f * (targetMorph   - smoothMorph);
                smoothWarp    += 0.004f * (targetWarp    - smoothWarp);
                smoothEvolve  += 0.004f * (targetEvolve  - smoothEvolve);
                smoothFormant += 0.004f * (targetFormant - smoothFormant);
                smoothStretch += 0.004f * (targetStretch - smoothStretch);

                const float aL = scratchA[i * 2] * TSF_DI_GAIN;
                const float aR = scratchA[i * 2 + 1] * TSF_DI_GAIN;
                const float bL = scratchB[i * 2] * TSF_DI_GAIN;
                const float bR = scratchB[i * 2 + 1] * TSF_DI_GAIN;

                const bool shapeActive = (std::fabs(smoothFormant - 0.5f) > 0.005f || std::fabs(smoothStretch - 0.5f) > 0.005f);
                const float evolveSigned = (smoothEvolve - 0.5f) * 2.0f;
                const bool evolveActive = (std::fabs(evolveSigned) > 0.015f);

                float effMorph = smoothMorph;
                if (!hasB) {
                    effMorph = 0.0f;
                } else if (!hasA) {
                    effMorph = 1.0f;
                } else if (evolveActive) {
                    float tNorm = std::min(1.0f, static_cast<float>(v.samplesPlaying) * invEvSamps);
                    float velBias = (v.velocity - 0.5f) * 0.25f * evolveSigned;
                    effMorph = std::clamp(smoothMorph + (tNorm - 0.5f) * evolveSigned + velBias, 0.0f, 1.0f);
                }

                if (!shapeActive && (!hasB || effMorph <= 0.002f)) {
                    outL[pos + i] += aL;
                    outR[pos + i] += aR;
                    ++v.samplesPlaying;
                    continue;
                }
                if (!shapeActive && (!hasA || effMorph >= 0.998f)) {
                    outL[pos + i] += bL;
                    outR[pos + i] += bR;
                    ++v.samplesPlaying;
                    continue;
                }

                const float mA = 0.5f * (aL + aR);
                const float mB = 0.5f * (bL + bR);

                // Ramp STFT input in over first 512 samples so the 0-ms attack transient isn't echoed at t=1024
                const float stftInRamp = (v.samplesPlaying < 512)
                    ? (static_cast<float>(v.samplesPlaying) / 512.0f)
                    : 1.0f;

                // Push into circular analysis windows
                v.inRingA[v.ringWritePos] = mA * stftInRamp;
                v.inRingB[v.ringWritePos] = mB * stftInRamp;
                v.ringWritePos = (v.ringWritePos + 1) & (WIN_SIZE - 1);

                // Read and clear OLA output sample
                float stftMid = v.olaOut[v.olaReadPos];
                v.olaOut[v.olaReadPos] = 0.0f;
                v.olaReadPos = (v.olaReadPos + 1) & (WIN_SIZE - 1);

                // Trigger STFT morph/shape hop every HOP_SIZE samples
                if (++v.hopCounter >= HOP_SIZE) {
                    v.hopCounter = 0;
                    processStftHop(v, effMorph, smoothWarp, smoothFormant, smoothStretch, activeMode);
                }

                // Zero-latency transient cross-filter bridge for the first ~1024 samples
                // so MIDI keyboard response is instantaneous while STFT OLA ramps in
                const float absA = std::fabs(mA);
                const float absB = std::fabs(mB);
                v.fastEnvA += ((absA > v.fastEnvA) ? fastAtt : fastRel) * (absA - v.fastEnvA);
                v.slowEnvA += ((absA > v.slowEnvA) ? slowAtt : slowRel) * (absA - v.slowEnvA);
                v.fastEnvB += ((absB > v.fastEnvB) ? fastAtt : fastRel) * (absB - v.fastEnvB);
                v.slowEnvB += ((absB > v.slowEnvB) ? slowAtt : slowRel) * (absB - v.slowEnvB);
                v.lpStateA += lpAlpha * (mA - v.lpStateA);
                v.lpStateB += lpAlpha * (mB - v.lpStateB);

                float attackOut = 0.0f;
                const float morphBridge = std::sin(PI_F * effMorph);
                const float warpBridge = smoothWarp * morphBridge;
                if (v.samplesPlaying < 1024) {
                    float fadeOut = 1.0f - static_cast<float>(v.samplesPlaying) / 1024.0f;
                    if (hasA && hasB) {
                        float dryAtt = (1.0f - effMorph) * mA + effMorph * mB;
                        float hpA = mA - v.lpStateA;
                        float hpB = mB - v.lpStateB;
                        float uA = mA / (v.fastEnvA + 0.025f);
                        float uB = mB / (v.fastEnvB + 0.025f);
                        float linEnv = (1.0f - effMorph) * v.fastEnvA + effMorph * v.fastEnvB;
                        float geoEnv = std::sqrt(v.fastEnvA * v.fastEnvB);
                        float envScale = (1.0f - 0.65f * warpBridge) * linEnv + (0.65f * warpBridge) * geoEnv;
                        float carMix = fastTanh(((1.0f - effMorph) * uA + effMorph * uB) * (1.0f - 0.45f * warpBridge)
                                                + 0.45f * warpBridge * (uA * (0.5f + uB) + uB * (0.5f + uA)));
                        float xExcA = (hpA / (v.fastEnvA + 0.025f)) * v.fastEnvB;
                        float xExcB = (hpB / (v.fastEnvB + 0.025f)) * v.fastEnvA;
                        float ringBody = (v.lpStateA * uB + v.lpStateB * uA) * 0.50f;
                        float crossAtt = envScale * carMix
                                       + 0.35f * warpBridge * ((1.0f - effMorph) * xExcA + effMorph * xExcB + ringBody);
                        float grafted = (1.0f - warpBridge) * dryAtt + warpBridge * crossAtt;
                        attackOut = grafted * fadeOut;
                    } else {
                        attackOut = (hasA ? mA : mB) * fadeOut;
                    }
                }

                // Smoothly blend endpoints [0..0.04] and [0.96..1.0] with dry A/B (unless Formant/Stretch is active)
                const float dryMid = (1.0f - effMorph) * mA + effMorph * mB;
                const float endpointFade = shapeActive ? 1.0f : std::clamp(morphBridge * 4.0f, 0.0f, 1.0f);
                const float morphedMid = stftMid + attackOut;
                const float finalMid = (1.0f - endpointFade) * dryMid + endpointFade * morphedMid;

                // Attenuate dry stereo side leakage when morphing at high Warp so raw A/B don't separate in L/R
                const float sA = 0.5f * (aL - aR);
                const float sB = 0.5f * (bL - bR);
                const float sideGate = 1.0f - 0.85f * warpBridge;
                const float finalSide = ((1.0f - effMorph) * sA + effMorph * sB) * 0.55f * sideGate;

                outL[pos + i] += (finalMid + finalSide);
                outR[pos + i] += (finalMid - finalSide);
                ++v.samplesPlaying;
            }
        }

        pos += chunk;
    }

    while (midiIdx < renderMidiScratch.size()) {
        handleMidiEvent(renderMidiScratch[midiIdx].msg1, renderMidiScratch[midiIdx].msg2, renderMidiScratch[midiIdx].msg3);
        ++midiIdx;
    }

    if (anyAudio) {
        for (int i = 0; i < numFrames; ++i) {
            outL[i] = fastTanh(outL[i] * 0.90f) * 1.05f;
            outR[i] = fastTanh(outR[i] * 0.90f) * 1.05f;
        }
    }
}

std::vector<uint8_t> SF2MixerEngine::saveState() const {
    std::lock_guard<std::mutex> lock(sfMutex);
    std::vector<uint8_t> buf;

    auto appendBytes = [&](const void* ptr, size_t len) {
        const uint8_t* b = reinterpret_cast<const uint8_t*>(ptr);
        buf.insert(buf.end(), b, b + len);
    };
    auto appendStr = [&](const std::string& s) {
        uint32_t len = static_cast<uint32_t>(s.size());
        appendBytes(&len, sizeof(len));
        if (len > 0) appendBytes(s.data(), len);
    };

    const char magic[4] = { 'S', 'F', '2', 'M' };
    uint32_t version = 2;
    float m = paramMorph.load(std::memory_order_relaxed);
    float w = paramWarp.load(std::memory_order_relaxed);
    float ev = paramEvolve.load(std::memory_order_relaxed);
    float tb = paramTuneB.load(std::memory_order_relaxed);
    float fm = paramFormant.load(std::memory_order_relaxed);
    float st = paramStretch.load(std::memory_order_relaxed);
    float md = paramMode.load(std::memory_order_relaxed);
    int32_t pA = slots[SLOT_A].currentPreset;
    int32_t pB = slots[SLOT_B].currentPreset;

    appendBytes(magic, 4);
    appendBytes(&version, sizeof(version));
    appendBytes(&m, sizeof(m));
    appendBytes(&w, sizeof(w));
    appendBytes(&pA, sizeof(pA));
    appendBytes(&pB, sizeof(pB));
    appendStr(slots[SLOT_A].path);
    appendStr(slots[SLOT_B].path);
    appendBytes(&ev, sizeof(ev));
    appendBytes(&tb, sizeof(tb));
    appendBytes(&fm, sizeof(fm));
    appendBytes(&st, sizeof(st));
    appendBytes(&md, sizeof(md));

    return buf;
}

void SF2MixerEngine::restoreState(const uint8_t* data, size_t size) {
    if (!data || size < 24) return;
    if (std::memcmp(data, "SF2M", 4) != 0) return;

    size_t cursor = 4;
    auto readBytes = [&](void* dst, size_t len) -> bool {
        if (cursor + len > size) return false;
        std::memcpy(dst, data + cursor, len);
        cursor += len;
        return true;
    };
    auto readStr = [&](std::string& out) -> bool {
        uint32_t len = 0;
        if (!readBytes(&len, sizeof(len))) return false;
        if (len > 4096 || cursor + len > size) return false;
        out.assign(reinterpret_cast<const char*>(data + cursor), len);
        cursor += len;
        return true;
    };

    uint32_t version = 0;
    float m = 0.5f, w = 0.55f;
    float ev = 0.5f, tb = 0.5f, fm = 0.5f, st = 0.5f, md = 0.0f;
    int32_t pA = 0, pB = 0;
    std::string pathA, pathB;

    if (!readBytes(&version, sizeof(version)) || (version != 1 && version != 2)) return;
    if (!readBytes(&m, sizeof(m))) return;
    if (!readBytes(&w, sizeof(w))) return;
    if (!readBytes(&pA, sizeof(pA))) return;
    if (!readBytes(&pB, sizeof(pB))) return;
    if (!readStr(pathA)) return;
    if (!readStr(pathB)) return;

    if (version >= 2) {
        if (!readBytes(&ev, sizeof(ev))) return;
        if (!readBytes(&tb, sizeof(tb))) return;
        if (!readBytes(&fm, sizeof(fm))) return;
        if (!readBytes(&st, sizeof(st))) return;
        if (!readBytes(&md, sizeof(md))) return;
    }

    setParam(PARAM_MORPH, m);
    setParam(PARAM_WARP, w);
    setParam(PARAM_EVOLVE, ev);
    setParam(PARAM_TUNE_B, tb);
    setParam(PARAM_FORMANT, fm);
    setParam(PARAM_STRETCH, st);
    setParam(PARAM_MODE, md);

    if (!pathA.empty() && loadSoundFont(SLOT_A, pathA)) {
        setPresetIndex(SLOT_A, pA);
    }
    if (!pathB.empty() && loadSoundFont(SLOT_B, pathB)) {
        setPresetIndex(SLOT_B, pB);
    }
}

} // namespace Fraudize
