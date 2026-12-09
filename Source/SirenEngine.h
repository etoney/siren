// Siren DSP engine (no JUCE, so the offline tests can build it on their own).
//
// Signal chain, in order:
//   input trim -> CLEANUP (low cut 24 dB/oct + POPS: a plosive tamer that ducks only the low end of P and B blasts)
//   -> DE-MUD (STFT dynamic resonance suppressor: ducks the narrow bumps that flare above the voice's own smooth
//      shape, plus a dynamic cut of boxy 180-550 Hz build-up, frame by frame, linked across L/R)
//   -> DE-ESS (split-band: only the band above FREQ is turned down, only while an S or T jumps out; LISTEN plays that band)
//   -> LEVELER (fast peak compressor, then a slow rider that evens out whole phrases)
//   -> SCULPT (Chest, Box cut, Presence, Air) -> POLISH (soft saturation, HEAT) -> mix / output trim.
// DELTA plays only what POPS + DE-MUD + DE-ESS take out. SCREAM mode keeps the grit of a screamed or distorted
// vocal: the de-esser only catches S spikes above the scream's own steady sizzle, DE-MUD goes easy on the upper
// mids, and HEAT pushes the upper mids into the saturator.
//
// The ORACLE analyser listens to the raw input (the recorded vocal) and keeps running measurements: octave-band
// balance, level and clipping, room / reverb tails after each phrase, echoes, stereo width, the floor between
// phrases (hiss vs mains hum), plosive pops, sibilance, and a pitch track that spots hard pitch correction.
// Oracle.h turns them into advice for the recording.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstring>
#include <vector>

namespace siren
{
constexpr float kPi = 3.14159265358979f;

inline float dbToGain (float db) { return std::pow (10.0f, db * 0.05f); }
inline float gainToDb (float g, float floorDb = -120.0f) { return g > 0.0f ? std::max (floorDb, 20.0f * std::log10 (g)) : floorDb; }
inline float powToDb (double p, float floorDb = -140.0f) { return p > 1e-30 ? std::max (floorDb, (float) (10.0 * std::log10 (p))) : floorDb; }

//==============================================================================
// RBJ biquad, transposed direct form II
struct Biquad
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1 = 0, z2 = 0;
    void reset() { z1 = z2 = 0; }
    inline float process (float x)
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void set (double B0, double B1, double B2, double A0, double A1, double A2)
    {
        b0 = (float) (B0 / A0); b1 = (float) (B1 / A0); b2 = (float) (B2 / A0); a1 = (float) (A1 / A0); a2 = (float) (A2 / A0);
    }
    void lowpass (double sr, double f, double q)
    {
        f = std::min (f, sr * 0.49);
        const double w = 2 * 3.14159265358979 * f / sr, c = std::cos (w), al = std::sin (w) / (2 * q);
        set ((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al);
    }
    void highpass (double sr, double f, double q)
    {
        f = std::min (f, sr * 0.49);
        const double w = 2 * 3.14159265358979 * f / sr, c = std::cos (w), al = std::sin (w) / (2 * q);
        set ((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al);
    }
    void bandpass (double sr, double f, double q)   // 0 dB peak gain
    {
        f = std::min (f, sr * 0.49);
        const double w = 2 * 3.14159265358979 * f / sr, c = std::cos (w), al = std::sin (w) / (2 * q);
        set (al, 0, -al, 1 + al, -2 * c, 1 - al);
    }
    void peak (double sr, double f, double q, double db)
    {
        f = std::min (f, sr * 0.49);
        const double A = std::pow (10.0, db / 40.0), w = 2 * 3.14159265358979 * f / sr, c = std::cos (w), al = std::sin (w) / (2 * q);
        set (1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
    }
    void lowShelf (double sr, double f, double db)
    {
        f = std::min (f, sr * 0.49);
        const double A = std::pow (10.0, db / 40.0), w = 2 * 3.14159265358979 * f / sr, c = std::cos (w), s = std::sin (w);
        const double al = s / 2 * std::sqrt (2.0), sa = 2 * std::sqrt (A) * al;
        set (A * ((A + 1) - (A - 1) * c + sa), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sa),
             (A + 1) + (A - 1) * c + sa, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sa);
    }
    void highShelf (double sr, double f, double db)
    {
        f = std::min (f, sr * 0.49);
        const double A = std::pow (10.0, db / 40.0), w = 2 * 3.14159265358979 * f / sr, c = std::cos (w), s = std::sin (w);
        const double al = s / 2 * std::sqrt (2.0), sa = 2 * std::sqrt (A) * al;
        set (A * ((A + 1) + (A - 1) * c + sa), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sa),
             (A + 1) - (A - 1) * c + sa, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sa);
    }
};

//==============================================================================
// Iterative radix-2 complex FFT with precomputed twiddles
class FFT
{
public:
    void prepare (int n)
    {
        N = n; logN = 0; while ((1 << logN) < N) ++logN;
        tw.resize ((size_t) N / 2);
        for (int i = 0; i < N / 2; ++i) tw[(size_t) i] = std::polar (1.0f, -2.0f * kPi * (float) i / (float) N);
        rev.resize ((size_t) N);
        for (int i = 0; i < N; ++i)
        {
            int r = 0; for (int b = 0; b < logN; ++b) if (i & (1 << b)) r |= 1 << (logN - 1 - b);
            rev[(size_t) i] = r;
        }
    }
    void forward (std::complex<float>* d) const { run (d, false); }
    void inverse (std::complex<float>* d) const { run (d, true); }   // unscaled
    int size() const { return N; }
private:
    void run (std::complex<float>* d, bool inv) const
    {
        for (int i = 0; i < N; ++i) if (i < rev[(size_t) i]) std::swap (d[i], d[rev[(size_t) i]]);
        for (int len = 2; len <= N; len <<= 1)
        {
            const int half = len >> 1, step = N / len;
            for (int i = 0; i < N; i += len)
                for (int j = 0; j < half; ++j)
                {
                    auto w = tw[(size_t) (j * step)]; if (inv) w = std::conj (w);
                    const auto u = d[i + j], v = d[i + j + half] * w;
                    d[i + j] = u + v; d[i + j + half] = u - v;
                }
        }
    }
    int N = 0, logN = 0;
    std::vector<std::complex<float>> tw;
    std::vector<int> rev;
};

//==============================================================================
struct Params
{
    float inputDb = 0;
    bool lowCutOn = true;  float lowCut = 90;        // Hz
    bool popOn = true;     float pops = 0.5f;        // plosive tamer amount
    bool tameOn = true;    float tameDepth = 0.45f, mud = 0.4f, tameSharp = 0.5f;
    bool deEssOn = true;   float deEss = 0.45f, deEssFreq = 6000; bool listen = false;
    bool levelOn = true;   float peaks = 0.4f, ride = 0.4f;
    bool sculptOn = true;  float chest = 0, box = 0, presence = 0, air = 0;   // dB; box is a cut amount (0..10)
    bool polishOn = true;  float heat = 0.15f;
    bool scream = false;
    float mix = 1.0f, outputDb = 0;
    bool delta = false;
};

//==============================================================================
// Everything the Oracle has measured on the raw input. Written by the audio thread, read by the UI.
struct OracleFeatures
{
    static constexpr int kBands = 9;   // octave bands centred 63 Hz .. 16 kHz
    std::atomic<float> activeSeconds { 0 };
    std::array<std::atomic<float>, kBands> bandDb {};
    std::atomic<float> sideDb { -100 }, levelDb { -100 };
    std::atomic<int> stops { 0 }, roomStops { 0 }, wetStops { 0 }, echoStops { 0 }, clips { 0 }, gapFrames { 0 };
    std::atomic<float> tail150 { -60 }, tail450 { -60 };     // average level 150 / 450 ms after a phrase ends, dB re the phrase
    std::atomic<float> gapDb { -140 }, humShare { 0 };       // the floor between phrases, and how much of it is mains hum
    std::atomic<int> pops { 0 };
    std::atomic<float> sibFrames { 0 }, sibDb { -60 };       // share of frames that are S sounds; how loud they are vs the voice
    std::atomic<float> sibPeakHz { 6500 };
    std::atomic<int> voicedFrames { 0 };
    std::atomic<float> lockedShare { 0 }, gridPull { 0 };    // pitch: share of dead-steady frames; how tightly they sit on a semitone grid
    std::atomic<float> resonance { 0 };
    std::atomic<bool> stereo { false };
    std::atomic<int> generation { 0 };   // bumped on reset
};

// Band edges for OracleFeatures::bandDb (Hz)
inline float bandLo (int b) { static const float e[] = { 44, 88, 177, 354, 707, 1414, 2828, 5657, 11314 }; return e[b]; }
inline float bandHi (int b) { static const float e[] = { 88, 177, 354, 707, 1414, 2828, 5657, 11314, 20000 }; return e[b]; }
inline const char* bandName (int b) { static const char* n[] = { "63", "125", "250", "500", "1k", "2k", "4k", "8k", "16k" }; return n[b]; }

//==============================================================================
// YIN pitch detector on a decimated (~8 kHz) buffer. Returns Hz, or 0 when unvoiced.
struct Pitch
{
    static constexpr int kW = 320, kMaxLag = 110, kLen = kW + kMaxLag + 2;
    std::array<float, 1024> ring {};
    int pos = 0;
    float rate = 8000;
    void push (float v) { ring[(size_t) pos] = v; pos = (pos + 1) & 1023; }
    float detect() const
    {
        float x[kLen];
        for (int i = 0; i < kLen; ++i) x[i] = ring[(size_t) ((pos - kLen + i + 2048) & 1023)];
        float d[kMaxLag + 1]; d[0] = 1;
        const int minLag = (int) (rate / 900.0f);
        float run = 0, best = 1e9f; int bestLag = -1;
        double energy = 0; for (int i = 0; i < kW; ++i) energy += (double) x[i] * x[i];
        if (energy < 1e-9) return 0;
        for (int lag = 1; lag <= kMaxLag; ++lag)
        {
            double s = 0;
            for (int i = 0; i < kW; ++i) { const float df = x[i] - x[i + lag]; s += (double) df * df; }
            run += (float) s;
            d[lag] = run > 0 ? (float) s * (float) lag / run : 1.0f;
        }
        for (int lag = std::max (2, minLag); lag < kMaxLag; ++lag)
            if (d[lag] < 0.15f) { while (lag + 1 < kMaxLag && d[lag + 1] < d[lag]) ++lag; bestLag = lag; best = d[lag]; break; }
        if (bestLag < 0) return 0;
        (void) best;
        const float a = d[bestLag - 1], b = d[bestLag], c = d[bestLag + 1];
        const float den = a - 2 * b + c;
        const float shift = std::abs (den) > 1e-9f ? 0.5f * (a - c) / den : 0.0f;
        return rate / ((float) bestLag + std::clamp (shift, -0.5f, 0.5f));
    }
};

//==============================================================================
class Engine
{
public:
    static constexpr int kDisplayPoints = 160;   // log-spaced 20 Hz .. 20 kHz

    // display data for the MIRROR screen (dB), written by the audio thread
    std::array<std::atomic<float>, kDisplayPoints> dispIn {}, dispOut {}, dispCut {};
    std::atomic<float> grPops { 0 }, grTame { 0 }, grDeEss { 0 }, grLevel { 0 };   // dB of reduction, for the plates
    std::atomic<float> inLevel { 0 }, outLevel { 0 };
    OracleFeatures oracle;

    void prepare (double sampleRate, int /*maxBlock*/)
    {
        sr = sampleRate;
        N = sr > 140000 ? 8192 : (sr > 70000 ? 4096 : 2048);
        hop = N / 4;
        fft.prepare (N);
        win.assign ((size_t) N, 0.0f); hann.assign ((size_t) N, 0.0f);
        for (int i = 0; i < N; ++i)
        {
            const float h = 0.5f - 0.5f * std::cos (2.0f * kPi * (float) i / (float) N);
            hann[(size_t) i] = h; win[(size_t) i] = std::sqrt (h);
        }
        const int nb = N / 2 + 1;
        for (int c = 0; c < 2; ++c)
        {
            inFifo[c].assign ((size_t) N, 0.0f); outAcc[c].assign ((size_t) N, 0.0f);
            preDelay[c].assign ((size_t) N, 0.0f); dryDelay[c].assign ((size_t) N, 0.0f);
            spec[c].assign ((size_t) N, {});
        }
        anaFifo.assign ((size_t) N, 0.0f); anaSpec.assign ((size_t) N, {});
        pw.assign ((size_t) nb, 0.0f); fineDb.assign ((size_t) nb, 0.0f); broadDb.assign ((size_t) nb, 0.0f);
        prefix.assign ((size_t) nb + 1, 0.0); gainDb.assign ((size_t) nb, 0.0f); focus.assign ((size_t) nb, 0.0f);
        mudW.assign ((size_t) nb, 0.0f); upperW.assign ((size_t) nb, 0.0f);
        smIn.assign ((size_t) nb, -120.0f); smOut.assign ((size_t) nb, -120.0f);
        fineHw.assign ((size_t) nb, 1); broadHw.assign ((size_t) nb, 1);
        for (int k = 0; k < nb; ++k)
        {
            const float f = std::max (binHz (k), 1.0f), lf = std::log2 (f);
            // the suppressor works from 120 Hz to 12 kHz, fading in and out at the edges
            const float lo = std::clamp ((lf - std::log2 (120.0f)) / 1.0f, 0.0f, 1.0f);
            const float hi = std::clamp ((std::log2 (12000.0f) - lf) / 0.5f, 0.0f, 1.0f);
            focus[(size_t) k] = lo * hi;
            broadHw[(size_t) k] = std::max (3, (int) std::lround ((double) k * (std::pow (2.0, 0.75) - 1.0)));
            // the boxy zone, 180-550 Hz with soft edges
            const float m = std::clamp (1.0f - std::abs (lf - std::log2 (315.0f)) / 0.8f, 0.0f, 1.0f);
            mudW[(size_t) k] = std::min (1.0f, m * 1.6f);
            upperW[(size_t) k] = std::clamp ((lf - std::log2 (1500.0f)) / 0.7f, 0.0f, 1.0f);   // SCREAM eases off up here
        }
        lastSharp = -1;
        for (int p = 0; p < kDisplayPoints; ++p)
        {
            dispIn[(size_t) p] = -120; dispOut[(size_t) p] = -120; dispCut[(size_t) p] = 0;
            const float f = 20.0f * std::pow (1000.0f, (float) p / (float) (kDisplayPoints - 1));
            dispBin[(size_t) p] = std::min (nb - 1, std::max (1, (int) std::lround (f / (float) sr * (float) N)));
        }
        pos = 0; hopCount = 0;
        frameLen = std::max (1, (int) std::lround (sr * 0.01));
        decim = std::max (1, (int) std::lround (sr / 8000.0));
        pitch.rate = (float) (sr / decim);
        // oracle detectors on the raw input
        oPopLp.lowpass (sr, 120, 0.7071); oSibHp[0].highpass (sr, 4500, 0.7071); oSibHp[1].highpass (sr, 4500, 0.7071);
        oPitchLp[0].lowpass (sr, 1200, 0.5412); oPitchLp[1].lowpass (sr, 1200, 1.3066);
        const float humHz[] = { 50, 60, 100, 120, 150, 180 };
        for (int i = 0; i < 6; ++i) oHum[i].bandpass (sr, humHz[i], 12.0);
        resetFilters();
        resetOracle();
        smoothed = target; first = true;
    }

    int latency() const { return N; }
    void setParams (const Params& p) { target = p; }

    void resetOracle()
    {
        auto& o = oracle;
        o.activeSeconds = 0; for (auto& b : o.bandDb) b = -100.0f;
        o.sideDb = -100; o.levelDb = -100;
        o.stops = 0; o.roomStops = 0; o.wetStops = 0; o.echoStops = 0; o.clips = 0; o.gapFrames = 0;
        o.tail150 = -60; o.tail450 = -60; o.gapDb = -140; o.humShare = 0; o.pops = 0;
        o.sibFrames = 0; o.sibDb = -60; o.sibPeakHz = 6500; o.voicedFrames = 0; o.lockedShare = 0; o.gridPull = 0; o.resonance = 0;
        o.stereo = false;
        ++o.generation;
        bandPow.fill (0); sibPow.fill (0); activeFrames = 0; activeSpecFrames = 0;
        midPowAcc = 0; sidePowAcc = 0; levelPowAcc = 0; resAcc = 0; gapPowAcc = 0; humAcc = 0; t150Acc = -60; t450Acc = -60;
        sibCount = 0; sibDbAcc = 0; voiced = 0; locked = 0; gridC = 0; gridS = 0; prevCents = -1e9f;
        runPeakDb = -120; watch = -1; hist.fill (-120); histPos = 0; msHist.fill (0); msPos = 0; popHold = 0; prevLowDb = -120;
        clipRun = 0; stereoSeen = false; decimCount = 0; decimAcc = 0;
        fAcc = {}; fN = 0;
    }

    // L and R may be the same pointer (mono). numCh 1 or 2.
    void process (float* const* ch, int numCh, int n)
    {
        numCh = std::clamp (numCh, 1, 2);
        int done = 0;
        while (done < n)
        {
            const int len = std::min (32, n - done);
            updateParams();
            float* d[2] = { ch[0] + done, ch[numCh > 1 ? 1 : 0] + done };
            processChunk (d, numCh, len);
            done += len;
        }
    }

private:
    //==========================================================================
    float binHz (int k) const { return (float) k * (float) sr / (float) N; }

    void resetFilters()
    {
        for (int c = 0; c < 2; ++c)
        {
            for (auto& b : hp[c]) b.reset();
            popLp[c].reset(); essHp[c].reset();
            chestF[c].reset(); boxF[c].reset(); presF[c].reset(); airF[c].reset();
            heatPre[c].reset(); heatPost[c].reset(); dcX[c] = dcY[c] = 0;
        }
        popSc.reset(); popMid.reset(); essSc.reset();
        popEnv = popMidEnv = 0; popLong = -6.0f; popGr = 0;
        essEnv = essFull = 0; essLong = -20.0f; essGr = 0; essShelfDb = 0;
        for (auto& b : essShelf) { b = Biquad(); }
        pkEnv = 0; pkLong = 1e-4f; pkMakeup = 0; lvlInLong = lvlOutLong = 1e-6f; rideEnv = 1e-4f; rideLong = 1e-4f; rideGainDb = 0;
        mudSmooth = 0; mudRel = 12.0f;
        std::fill (gainDb.begin(), gainDb.end(), 0.0f);
    }

    static float approach (float cur, float tgt, float k) { return cur + (tgt - cur) * k; }

    void updateParams()
    {
        const float k = first ? 1.0f : 0.25f;   // ~4 ms per 32-sample chunk at 48 kHz
        auto& s = smoothed; const auto& t = target;
        s.inputDb = approach (s.inputDb, t.inputDb, k);
        s.lowCut = approach (s.lowCut, t.lowCut, k);
        s.pops = approach (s.pops, t.pops, k);
        s.tameDepth = approach (s.tameDepth, t.tameDepth, k); s.mud = approach (s.mud, t.mud, k); s.tameSharp = t.tameSharp;
        s.deEss = approach (s.deEss, t.deEss, k); s.deEssFreq = approach (s.deEssFreq, t.deEssFreq, k);
        s.peaks = approach (s.peaks, t.peaks, k); s.ride = approach (s.ride, t.ride, k);
        s.chest = approach (s.chest, t.chest, k); s.box = approach (s.box, t.box, k);
        s.presence = approach (s.presence, t.presence, k); s.air = approach (s.air, t.air, k);
        s.heat = approach (s.heat, t.heat, k);
        s.mix = approach (s.mix, t.mix, k); s.outputDb = approach (s.outputDb, t.outputDb, k);
        // switches fade rather than click
        const bool on[kStages] = { t.lowCutOn, t.popOn, t.tameOn, t.deEssOn, t.levelOn, t.sculptOn, t.polishOn };
        for (int i = 0; i < kStages; ++i)
        {
            fade[i] = first ? (on[i] ? 1.0f : 0.0f) : approach (fade[i], on[i] ? 1.0f : 0.0f, 0.2f);
            if (std::abs (fade[i] - (on[i] ? 1.0f : 0.0f)) < 1e-3f) fade[i] = on[i] ? 1.0f : 0.0f;
        }
        auto toggle = [&] (float& f, bool v) { f = first ? (v ? 1.0f : 0.0f) : approach (f, v ? 1.0f : 0.0f, 0.2f); if (std::abs (f - (v ? 1.0f : 0.0f)) < 1e-3f) f = v ? 1.0f : 0.0f; };
        toggle (deltaFade, t.delta); toggle (listenFade, t.listen && t.deEssOn); toggle (screamFade, t.scream);
        s.delta = t.delta; s.listen = t.listen; s.scream = t.scream;
        first = false;

        for (int c = 0; c < 2; ++c)
        {
            hp[c][0].highpass (sr, s.lowCut, 0.5412); hp[c][1].highpass (sr, s.lowCut, 1.3066);   // 4th-order Butterworth
            popLp[c].lowpass (sr, 200, 0.7071);
            essHp[c].highpass (sr, s.deEssFreq, 0.7071);
            const float sc = fade[5];
            chestF[c].peak (sr, 160, 0.8, s.chest * sc);
            boxF[c].peak (sr, 420, 1.2, -s.box * sc);
            presF[c].peak (sr, 4000, 0.8, s.presence * sc);
            airF[c].highShelf (sr, 11000, s.air * sc);
            const float emph = 5.0f * screamFade * fade[6];
            heatPre[c].peak (sr, 2500, 0.7, emph); heatPost[c].peak (sr, 2500, 0.7, -emph);
        }
        popSc.lowpass (sr, 150, 0.7071); popMid.bandpass (sr, 1000, 0.5);
        essSc.highpass (sr, s.deEssFreq, 0.7071);
    }

    void processChunk (float* d[2], int numCh, int n)
    {
        const float inG = dbToGain (smoothed.inputDb), outG = dbToGain (smoothed.outputDb);
        const float fsr = (float) sr;
        auto coef = [fsr] (float sec) { return std::exp (-1.0f / (sec * fsr)); };
        const float aPopA = coef (0.001f), aPopR = coef (0.05f), aMidA = coef (0.004f), aMidR = coef (0.12f);
        const float aEssA = coef (0.0005f), aEssR = coef (0.04f), aEssFA = coef (0.001f), aEssFR = coef (0.015f);
        const float aPkA = coef (0.003f), aPkR = coef (0.08f), aLong = coef (2.0f);
        const float aRide = coef (0.35f), aRideLong = coef (4.0f), aRideGain = coef (0.18f);
        float peakIn = 0, peakOut = 0, maxPop = 0, maxEss = 0, maxLvl = 0;

        const float popAmt = smoothed.pops * fade[1];
        const float essAmt = smoothed.deEss * fade[3];
        const float scream = screamFade;
        // de-esser threshold (dB of the band over the whole voice); SCREAM rides it over the scream's own sizzle
        const float essThr = -3.0f - 13.0f * smoothed.deEss;
        const float pkAmt = smoothed.peaks * fade[4], rideAmt = smoothed.ride * fade[4];
        const float heat = smoothed.heat * fade[6];
        const float drive = 1.0f + 5.0f * heat + 3.0f * heat * scream, bias = 0.12f * heat;
        const float tb = std::tanh (bias);

        for (int i = 0; i < n; ++i)
        {
            float x[2], raw[2];
            for (int c = 0; c < 2; ++c) raw[c] = c < numCh ? d[c][i] : d[0][i];
            analyseSample (raw[0], raw[1], numCh > 1);
            for (int c = 0; c < 2; ++c) { x[c] = raw[c] * inG; peakIn = std::max (peakIn, std::abs (x[c])); }

            // CLEANUP: low cut
            for (int c = 0; c < 2; ++c)
            {
                if (fade[0] > 0) { const float v = hp[c][1].process (hp[c][0].process (x[c])); x[c] += (v - x[c]) * fade[0]; }
                else { hp[c][0].reset(); hp[c][1].reset(); }
            }
            float pre[2];
            for (int c = 0; c < 2; ++c) { pre[c] = preDelay[c][(size_t) pos]; preDelay[c][(size_t) pos] = x[c]; }

            // CLEANUP: POPS. A plosive is a burst where the lows jump far above the voice's mids, faster than any
            // note does. Only the band under 200 Hz is turned down, and only during the burst.
            {
                const float m = 0.5f * (x[0] + x[1]);
                const float lo = popSc.process (m), mid = popMid.process (m);
                const float pl = lo * lo, pm = mid * mid;
                popEnv = pl > popEnv ? aPopA * popEnv + (1 - aPopA) * pl : aPopR * popEnv + (1 - aPopR) * pl;
                popMidEnv = pm > popMidEnv ? aMidA * popMidEnv + (1 - aMidA) * pm : aMidR * popMidEnv + (1 - aMidR) * pm;
                const float ratio = powToDb (popEnv + 1e-12) - powToDb (popMidEnv + 1e-12);
                const bool loud = popEnv + popMidEnv > 1e-7f;
                if (loud && ratio < popLong + 6.0f) popLong += (ratio - popLong) * (1.0f / (0.6f * fsr));   // the voice's usual low/mid balance
                const float excess = std::max (0.0f, ratio - std::max (popLong, -20.0f) - (14.0f - 8.0f * smoothed.pops));
                const float tgt = loud && popAmt > 0 ? std::min (24.0f * popAmt, excess * (0.8f + 1.2f * popAmt)) : 0.0f;
                popGr = tgt > popGr ? tgt : popGr + (tgt - popGr) * 0.0015f * (48000.0f / fsr);
                maxPop = std::max (maxPop, popGr);
                const float g = dbToGain (-popGr) - 1.0f;
                for (int c = 0; c < 2; ++c) x[c] += g * popLp[c].process (x[c]);
            }

            // STFT (DE-MUD): read the delayed output, write the input
            float tamed[2], dry[2];
            for (int c = 0; c < 2; ++c)
            {
                tamed[c] = outAcc[c][(size_t) pos]; outAcc[c][(size_t) pos] = 0.0f;
                dry[c] = dryDelay[c][(size_t) pos]; dryDelay[c][(size_t) pos] = raw[c] * inG;
                inFifo[c][(size_t) pos] = x[c];
            }
            anaFifo[(size_t) pos] = 0.5f * (raw[0] + raw[1]);
            pos = (pos + 1) % N;
            if (++hopCount >= hop) { hopCount = 0; processFrame(); }

            // DE-ESS: a dynamic high shelf that dips the top end only while an S jumps out (a shelf keeps the phase
            // smooth where a split band would smear it). LISTEN plays the detector's band.
            float y[2], band[2];
            {
                const float m = 0.5f * (tamed[0] + tamed[1]);
                const float b = essSc.process (m);
                const float pb = b * b, pf = m * m;
                essEnv = pb > essEnv ? aEssA * essEnv + (1 - aEssA) * pb : aEssR * essEnv + (1 - aEssR) * pb;
                essFull = pf > essFull ? aEssFA * essFull + (1 - aEssFA) * pf : aEssFR * essFull + (1 - aEssFR) * pf;
                const float ratio = powToDb (essEnv + 1e-12) - powToDb (essFull + 1e-12);
                const bool loud = essFull > 1e-7f;
                if (loud) essLong += (ratio - essLong) * (1.0f / (1.2f * fsr));
                const float thr = essThr + scream * std::max (0.0f, essLong + 6.0f - essThr);
                const float excess = std::max (0.0f, ratio - thr);
                const float tgt = loud && essAmt > 0 ? std::min (6.0f + 14.0f * smoothed.deEss, excess * (1.0f + 1.5f * smoothed.deEss)) * std::min (1.0f, essAmt * 4.0f) : 0.0f;
                essGr = tgt > essGr ? essGr + (tgt - essGr) * 0.5f : essGr + (tgt - essGr) * (1.0f - aEssR);
                maxEss = std::max (maxEss, essGr);
                if (essGr < 0.05f) essGr = 0;
                if (((i & 7) == 0 && std::abs (essGr - essShelfDb) > 0.1f) || (essGr <= 0.0f && essShelfDb > 0.0f))
                {
                    essShelfDb = essGr;
                    for (int c = 0; c < 2; ++c) essShelf[c].highShelf (sr, smoothed.deEssFreq * 0.8f, -1.25f * essGr);
                }
                for (int c = 0; c < 2; ++c)
                {
                    band[c] = essHp[c].process (tamed[c]);
                    y[c] = essShelfDb > 0 || essAmt > 0 ? essShelf[c].process (tamed[c]) : tamed[c];
                }
            }
            // what POPS + DE-MUD + DE-ESS removed
            const float removed[2] = { pre[0] - y[0], pre[1] - y[1] };

            // LEVELER: 1) peaks: a fast RMS compressor over the phrase level, with automatic make-up so the
            // loudness stays put; 2) ride: slow gain that pulls each phrase toward the song's average level (held still
            // between phrases, so breaths and noise aren't pulled up)
            {
                const float lvl = 0.5f * (y[0] * y[0] + y[1] * y[1]);
                pkEnv = lvl > pkEnv ? aPkA * pkEnv + (1 - aPkA) * lvl : aPkR * pkEnv + (1 - aPkR) * lvl;
                rideEnv = aRide * rideEnv + (1 - aRide) * lvl;
                const bool voice = rideEnv > 1e-7f && rideEnv > rideLong * 0.03f;
                if (voice) { pkLong = aLong * pkLong + (1 - aLong) * std::max (lvl, 1e-9f); rideLong = aRideLong * rideLong + (1 - aRideLong) * rideEnv; }
                float grDb = 0;
                if (pkAmt > 0 && pkEnv > 1e-8f)
                {
                    const float thrDb = powToDb (pkLong) + 7.0f - 6.0f * smoothed.peaks;
                    const float ratio = 2.0f + 6.0f * smoothed.peaks, knee = 6.0f, over = powToDb (pkEnv) - thrDb;
                    if (over > knee * 0.5f) grDb = over * (1 - 1 / ratio);
                    else if (over > -knee * 0.5f) { const float t = over + knee * 0.5f; grDb = (1 - 1 / ratio) * t * t / (2 * knee); }
                    grDb *= std::min (1.0f, fade[4] * 4.0f);
                }
                float rideTgt = rideGainDb;
                if (voice) rideTgt = std::clamp ((powToDb (rideLong) - powToDb (rideEnv)) * rideAmt * 1.4f, -9.0f * rideAmt, 9.0f * rideAmt);
                if (rideAmt <= 0) rideTgt = 0;
                rideGainDb = aRideGain * rideGainDb + (1 - aRideGain) * rideTgt;
                maxLvl = std::max (maxLvl, grDb + std::max (0.0f, -rideGainDb));
                // make-up: keep the long-term loudness of what goes in (power, like the ear and a loudness meter)
                const float g0 = dbToGain (-grDb + rideGainDb);
                if (voice) { lvlInLong = aLong * lvlInLong + (1 - aLong) * lvl; lvlOutLong = aLong * lvlOutLong + (1 - aLong) * lvl * g0 * g0; }
                pkMakeup = std::clamp (powToDb (lvlInLong + 1e-12) - powToDb (lvlOutLong + 1e-12), 0.0f, 12.0f);
                const float gain = g0 * dbToGain (pkMakeup * std::min (1.0f, fade[4] * 4.0f));
                y[0] *= gain; y[1] *= gain;
            }

            // SCULPT
            for (int c = 0; c < 2; ++c) y[c] = airF[c].process (presF[c].process (boxF[c].process (chestF[c].process (y[c]))));

            // POLISH: soft, slightly uneven saturation that only bites on the loud parts (unity gain for quiet ones)
            if (heat > 0)
                for (int c = 0; c < 2; ++c)
                {
                    const float v = heatPre[c].process (y[c]);
                    float s = (std::tanh (drive * v + bias) - tb) / drive;
                    s = heatPost[c].process (s);
                    const float dc = s - dcX[c] + 0.9995f * dcY[c]; dcX[c] = s; dcY[c] = dc;   // DC blocker for the bias
                    y[c] += (dc - y[c]) * std::min (1.0f, heat * 6.0f);
                }

            for (int c = 0; c < 2; ++c)
            {
                float wet = y[c] * (1 - deltaFade) + removed[c] * deltaFade;
                wet = wet * (1 - listenFade) + band[c] * listenFade;
                const float solo = std::max (deltaFade, listenFade);
                const float mixAmt = solo > 0 ? std::max (smoothed.mix, solo) : smoothed.mix;
                float out = (wet * mixAmt + dry[c] * (1 - mixAmt)) * outG;
                if (! std::isfinite (out)) out = 0;
                peakOut = std::max (peakOut, std::abs (out));
                if (c < numCh) d[c][i] = out;
            }
        }
        grPops.store (maxPop, std::memory_order_relaxed);
        grDeEss.store (maxEss, std::memory_order_relaxed);
        grLevel.store (maxLvl, std::memory_order_relaxed);
        inLevel.store (std::max (inLevel.load (std::memory_order_relaxed), peakIn), std::memory_order_relaxed);
        outLevel.store (std::max (outLevel.load (std::memory_order_relaxed), peakOut), std::memory_order_relaxed);
    }

    //==========================================================================
    void processFrame()
    {
        const int nb = N / 2 + 1;
        for (int c = 0; c < 2; ++c)
        {
            auto* s = spec[c].data();
            for (int j = 0; j < N; ++j) s[j] = { inFifo[c][(size_t) ((pos + j) % N)] * win[(size_t) j], 0.0f };
            fft.forward (s);
        }
        for (int k = 0; k < nb; ++k) pw[(size_t) k] = std::norm (spec[0][(size_t) k]) + std::norm (spec[1][(size_t) k]);

        // fine envelope: mean power over +-sharpness/2 octaves (removes the harmonic comb, keeps resonant bumps)
        if (std::abs (smoothed.tameSharp - lastSharp) > 1e-4f)
        {
            lastSharp = smoothed.tameSharp;
            const double oct = 1.0 / 3.0 * std::pow (0.25, (double) lastSharp);   // 1/3 oct (broad) .. 1/12 oct (surgical)
            // never narrower than +-160 Hz, so a voice's own harmonics are never mistaken for resonant bumps
            const int minHw = std::max (1, (int) std::ceil (160.0 / binHz (1)));
            for (int k = 0; k < nb; ++k)
            {
                fineHw[(size_t) k] = std::max (minHw, (int) std::lround ((double) k * (std::pow (2.0, oct * 0.5) - 1.0)));
                broadHw[(size_t) k] = std::max (fineHw[(size_t) k] * 3, std::max (3, (int) std::lround ((double) k * (std::pow (2.0, 0.75) - 1.0))));
            }
        }
        prefix[0] = 0; for (int k = 0; k < nb; ++k) prefix[(size_t) k + 1] = prefix[(size_t) k] + pw[(size_t) k];
        float frameMax = -200;
        for (int k = 0; k < nb; ++k)
        {
            const int a = std::max (0, k - fineHw[(size_t) k]), b = std::min (nb - 1, k + fineHw[(size_t) k]);
            fineDb[(size_t) k] = powToDb ((prefix[(size_t) b + 1] - prefix[(size_t) a]) / (double) (b - a + 1) + 1e-20);
            frameMax = std::max (frameMax, fineDb[(size_t) k]);
        }
        prefix[0] = 0; for (int k = 0; k < nb; ++k) prefix[(size_t) k + 1] = prefix[(size_t) k] + fineDb[(size_t) k];
        for (int k = 0; k < nb; ++k)
        {
            const int a = std::max (0, k - broadHw[(size_t) k]), b = std::min (nb - 1, k + broadHw[(size_t) k]);
            broadDb[(size_t) k] = (float) ((prefix[(size_t) b + 1] - prefix[(size_t) a]) / (double) (b - a + 1));
        }

        // MUD: how far the 180-550 Hz zone sits over the 1-4 kHz voice band in this frame (a full, boxy voice or a
        // small room piles up down there). Fast to cut, slow to let go.
        float mudCutDb = 0;
        {
            double mp = 0, mw = 0, rp = 0; int rn = 0;
            for (int k = 1; k < nb; ++k)
            {
                const float f = binHz (k);
                if (mudW[(size_t) k] > 0) { mp += pw[(size_t) k] * mudW[(size_t) k]; mw += mudW[(size_t) k]; }
                if (f >= 1000 && f <= 4000) { rp += pw[(size_t) k]; ++rn; }
            }
            const bool sound = frameMax > -100.0f;
            const float rel = (mw > 0 && rn > 0 && sound) ? powToDb (mp / mw + 1e-20) - powToDb (rp / rn + 1e-20) : 0.0f;
            // a clear voice usually sits ~10-15 dB per bin hotter at 300 Hz than at 1-4 kHz (natural tilt)
            if (sound) mudRel += (rel - mudRel) * 0.02f;   // ~0.5 s: a build-up, not one vowel
            const float amt = smoothed.mud * fade[2];
            const float tgt = sound ? std::min (9.0f * amt, std::max (0.0f, mudRel - (17.0f - 5.0f * amt)) * amt * 2.5f) : mudSmooth;
            mudSmooth = tgt > mudSmooth ? 0.5f * mudSmooth + 0.5f * tgt : 0.92f * mudSmooth + 0.08f * tgt;
            mudCutDb = mudSmooth;
        }

        // gain per bin: cut the excess of the fine envelope over the broad one, only where it flares
        const float depth = smoothed.tameDepth * fade[2];
        // a voice's own formants stand a few dB proud of the broad shape; only what flares well past that is cut
        const float thr = 6.0f - 3.0f * depth;
        const float maxCut = 3.0f + 12.0f * depth;
        const float frameRate = (float) sr / (float) hop;
        const float aAtt = std::exp (-1.0f / (0.004f * frameRate)), aRel = std::exp (-1.0f / (0.12f * frameRate));
        double resSum = 0, resW = 0, grSum = 0, grW = 0;
        for (int k = 1; k < nb; ++k)
        {
            const float excess = fineDb[(size_t) k] - broadDb[(size_t) k];
            const float audible = std::clamp ((fineDb[(size_t) k] - (frameMax - 60.0f)) / 12.0f, 0.0f, 1.0f);
            const float w = focus[(size_t) k] * audible * (1.0f - 0.6f * screamFade * upperW[(size_t) k]);
            const float over = std::max (0.0f, excess - thr);
            resSum += over * focus[(size_t) k] * audible; resW += focus[(size_t) k] * audible;
            float tgt = -std::min (maxCut, over * (0.4f + 0.8f * depth)) * w * std::min (1.0f, depth * 2.5f);
            tgt -= mudCutDb * mudW[(size_t) k];
            float& g = gainDb[(size_t) k];
            g = tgt < g ? aAtt * g + (1 - aAtt) * tgt : aRel * g + (1 - aRel) * tgt;
            const float pp = pw[(size_t) k];
            grSum += (double) -g * pp; grW += pp;
        }
        gainDb[0] = 0;
        if (oracleActive && resW > 0) resAcc += (resSum / resW - resAcc) * 0.01;

        for (int c = 0; c < 2; ++c)
        {
            auto* s = spec[c].data();
            for (int k = 0; k < nb; ++k)
            {
                const float g = dbToGain (gainDb[(size_t) k]);
                s[k] *= g;
                if (k > 0 && k < N / 2) s[N - k] = std::conj (s[k]);
            }
            fft.inverse (s);
            const float scale = 1.0f / ((float) N * 2.0f);   // sqrt-hann x sqrt-hann = hann, which sums to 2 at 75% overlap
            for (int j = 0; j < N; ++j) outAcc[c][(size_t) ((pos + j) % N)] += s[j].real() * win[(size_t) j] * scale;
        }
        grTame.store (grW > 0 ? (float) (grSum / grW) : 0.0f, std::memory_order_relaxed);

        // MIRROR display: smoothed input / output spectra and the cut curve
        const float aDisp = 0.7f;
        const float norm = 10.0f * std::log10 ((float) N * (float) N * 0.375f / 4.0f) - 18.0f;   // roughly dBFS per 1/6 octave
        for (int p = 0; p < kDisplayPoints; ++p)
        {
            const int k = dispBin[(size_t) p];
            const int hw = std::max (1, (int) std::lround ((double) k * 0.06));   // ~1/6 octave
            const int a = std::max (1, k - hw), b = std::min (nb - 1, k + hw);
            double s = 0, so = 0;
            for (int j = a; j <= b; ++j) { s += pw[(size_t) j]; so += pw[(size_t) j] * dbToGain (2.0f * gainDb[(size_t) j]); }
            const float inDb = powToDb (s / (b - a + 1) + 1e-20) - norm, outDb = powToDb (so / (b - a + 1) + 1e-20) - norm;
            smIn[(size_t) k] = aDisp * smIn[(size_t) k] + (1 - aDisp) * inDb;
            smOut[(size_t) k] = aDisp * smOut[(size_t) k] + (1 - aDisp) * outDb;
            dispIn[(size_t) p].store (smIn[(size_t) k], std::memory_order_relaxed);
            dispOut[(size_t) p].store (smOut[(size_t) k], std::memory_order_relaxed);
            dispCut[(size_t) p].store (gainDb[(size_t) k], std::memory_order_relaxed);
        }

        analyseSpectrum();
    }

    //==========================================================================
    // ORACLE: spectral side (raw mono input)
    void analyseSpectrum()
    {
        if (! oracleActive) return;
        const int nb = N / 2 + 1;
        auto* s = anaSpec.data();
        for (int j = 0; j < N; ++j) s[j] = { anaFifo[(size_t) ((pos + j) % N)] * hann[(size_t) j], 0.0f };
        fft.forward (s);
        ++activeSpecFrames;
        const double k = std::max (0.004, 1.0 / (double) activeSpecFrames);   // running mean, then ~6 s memory
        for (int b = 0; b < OracleFeatures::kBands; ++b)
        {
            const int a = std::max (1, (int) (bandLo (b) / sr * N)), e = std::min (nb - 1, (int) (bandHi (b) / sr * N));
            double sum = 0; for (int j = a; j < e; ++j) sum += std::norm (s[j]);
            bandPow[(size_t) b] += (sum - bandPow[(size_t) b]) * k;
            oracle.bandDb[(size_t) b].store (powToDb (bandPow[(size_t) b] + 1e-20) - 10.0f * std::log10 ((float) N * (float) N), std::memory_order_relaxed);
        }
        // where the S sounds live: the loudest 1/3-octave band from 4 to 11 kHz, in frames dominated by the top end
        {
            double hi = 0, all = 0;
            for (int j = 1; j < nb; ++j) { const double p = std::norm (s[j]); all += p; if (binHz (j) > 4000) hi += p; }
            if (all > 0 && hi > all * 0.4)
            {
                int best = 0; double bestP = -1;
                for (int i = 0; i < (int) sibPow.size(); ++i)
                {
                    const double f0 = 4000.0 * std::pow (2.0, i / 3.0), f1 = f0 * std::pow (2.0, 1.0 / 3.0);
                    const int a = (int) (f0 / sr * N), e = std::min (nb - 1, std::max (a + 1, (int) (f1 / sr * N)));
                    double sum = 0; for (int j = a; j < e; ++j) sum += std::norm (s[j]);
                    sum /= std::max (1, e - a);
                    sibPow[(size_t) i] += (sum - sibPow[(size_t) i]) * 0.1;
                    if (sibPow[(size_t) i] > bestP) { bestP = sibPow[(size_t) i]; best = i; }
                }
                oracle.sibPeakHz.store ((float) (4000.0 * std::pow (2.0, (best + 0.5) / 3.0)), std::memory_order_relaxed);
            }
        }
        oracle.resonance.store ((float) resAcc, std::memory_order_relaxed);
    }

    //==========================================================================
    // ORACLE: time side, 10 ms frames of the raw input
    void analyseSample (float l, float r, bool isStereo)
    {
        const float m = 0.5f * (l + r), sd = 0.5f * (l - r);
        fAcc.mid += (double) m * m; fAcc.side += (double) sd * sd;
        const float lo = oPopLp.process (m); fAcc.low += (double) lo * lo;
        const float sb = oSibHp[1].process (oSibHp[0].process (m)); fAcc.sib += (double) sb * sb;
        for (int h = 0; h < 6; ++h) { const float v = oHum[h].process (m); fAcc.hum += (double) v * v; }
        if (isStereo && std::abs (l - r) > 1e-6f) stereoSeen = true;
        const bool hot = std::abs (l) >= 0.998f || std::abs (r) >= 0.998f;
        clipRun = hot ? clipRun + 1 : 0;
        if (clipRun == 3) oracle.clips.fetch_add (1, std::memory_order_relaxed);
        // decimate to ~8 kHz for the pitch track
        decimAcc += oPitchLp[1].process (oPitchLp[0].process (m));
        if (++decimCount >= decim) { pitch.push (decimAcc / (float) decim); decimAcc = 0; decimCount = 0; }
        if (++fN >= frameLen) { endFrame(); fAcc = {}; fN = 0; }
    }

    void endFrame()
    {
        auto& o = oracle;
        const double ms = fAcc.mid / fN;
        const float db = powToDb (ms);
        runPeakDb = std::max (db, runPeakDb - 0.06f);   // falls 6 dB per second
        // phrase-end detection works on a 50 ms average, so a short plosive blast doesn't look like the end of a line
        msHist[(size_t) msPos] = ms; msPos = (msPos + 1) % 5;
        double avg5 = 0; for (auto v : msHist) avg5 += v;
        hist[(size_t) histPos] = powToDb (avg5 / 5.0); histPos = (histPos + 1) % (int) hist.size();
        auto ago = [this] (int f) { return hist[(size_t) ((histPos - 1 - f + 2 * (int) hist.size()) % (int) hist.size())]; };

        oracleActive = db > -60.0f && db > runPeakDb - 24.0f;
        const float playDb = powToDb (levelPowAcc + 1e-20);
        const float lowDb = powToDb (fAcc.low / fN), sibDb = powToDb (fAcc.sib / fN);
        if (oracleActive)
        {
            ++activeFrames;
            const double k = std::max (0.0025, 1.0 / (double) activeFrames);
            levelPowAcc += (ms - levelPowAcc) * k;
            midPowAcc += (fAcc.mid / fN - midPowAcc) * k; sidePowAcc += (fAcc.side / fN - sidePowAcc) * k;
            o.activeSeconds.store ((float) activeFrames * 0.01f, std::memory_order_relaxed);
            o.levelDb.store (powToDb (levelPowAcc), std::memory_order_relaxed);
            o.sideDb.store (powToDb (sidePowAcc + 1e-20) - powToDb (midPowAcc + 1e-20), std::memory_order_relaxed);
            o.stereo.store (stereoSeen, std::memory_order_relaxed);

            // S sounds: frames where the top (above 4.5 kHz) carries most of the energy
            const bool sib = sibDb > db - 3.0f;
            if (sib) { ++sibCount; sibDbAcc += ((db - playDb) - sibDbAcc) * std::max (0.03, 1.0 / (double) sibCount); }
            o.sibFrames.store ((float) sibCount / (float) activeFrames, std::memory_order_relaxed);
            o.sibDb.store ((float) sibDbAcc, std::memory_order_relaxed);

            // pitch: hard pitch correction holds each note dead steady, right on a semitone
            const float f0 = pitch.detect();
            if (f0 > 70.0f && f0 < 900.0f && ! sib)
            {
                const float cents = 1200.0f * std::log2 (f0 / 440.0f);
                ++voiced;
                if (std::abs (cents - prevCents) < 3.0f)
                {
                    ++locked;
                    const float dev = cents - 100.0f * std::round (cents / 100.0f);   // -50..50
                    gridC += std::cos (2.0f * kPi * dev / 100.0f); gridS += std::sin (2.0f * kPi * dev / 100.0f);
                }
                prevCents = cents;
                o.voicedFrames.store (voiced, std::memory_order_relaxed);
                o.lockedShare.store ((float) locked / (float) voiced, std::memory_order_relaxed);
                o.gridPull.store (locked > 0 ? (float) (std::sqrt (gridC * gridC + gridS * gridS) / locked) : 0.0f, std::memory_order_relaxed);
            }
            else prevCents = -1e9f;
        }
        else prevCents = -1e9f;

        // plosives: the lows (under 120 Hz) suddenly carry the frame, far louder than they were a moment ago
        if (popHold > 0) --popHold;
        else if (lowDb > db - 4.0f && lowDb > prevLowDb + 12.0f && db > playDb - 6.0f && activeFrames > 20)
        {
            o.pops.fetch_add (1, std::memory_order_relaxed);
            popHold = 25;
        }
        prevLowDb = std::max (lowDb, prevLowDb - 1.5f);

        // phrase ends: the level falls 12 dB below the loudest of the last 200 ms; then watch the next 450 ms.
        // A dry vocal in a dead room goes quiet at once; a live room leaves a short tail, printed reverb a long one,
        // an echo comes back; what is left and steady at the end is the floor (hiss, hum, the room's noise).
        if (watch < 0)
        {
            float before = -200; for (int f = 1; f < 20; ++f) before = std::max (before, ago (f));
            if (activeFrames > 20 && before > -55.0f && before > playDb - 10.0f && db < before - 12.0f)
            {
                watch = 0; watchRef = before; watchBumps = 0; watchPrev = db; watchMin = db; watch150 = 0;
                watchLo = 200; watchHi = -200; watchSum = 0; watchHum = 0;
            }
        }
        else
        {
            ++watch;
            // judged on 20 ms averages, so mains hum beating against the 10 ms frames doesn't look like echoes
            const float dbS = powToDb (0.5 * (ms + prevMs));
            const float rel = dbS - watchRef;
            if (rel > -6.0f) watch = -1;   // singing again: not a phrase end (or it was too short to judge)
            else
            {
                if (dbS > watchPrev + 3.0f && dbS > watchMin + 8.0f && watch > 6 && rel > -45.0f) ++watchBumps;   // an echo comes back
                watchPrev = dbS; watchMin = std::min (watchMin, dbS);
                if (watch == 15) watch150 = rel;                     // 150 ms after
                if (watch >= 30) { watchLo = std::min (watchLo, dbS); watchHi = std::max (watchHi, dbS); watchSum += ms; watchHum += fAcc.hum / fN; }
                if (watch == 45)                                     // 450 ms after
                {
                    o.stops.fetch_add (1, std::memory_order_relaxed);
#ifdef SIREN_DEBUG_STOPS
                    std::printf ("  stop ref %.1f t150 %.1f t450 %.1f bumps %d lo %.1f hi %.1f\n", watchRef, watch150, rel, watchBumps, watchLo, watchHi);
#endif
                    const int st = o.stops.load();
                    const double kk = 1.0 / std::min (st, 8);
                    t150Acc += (watch150 - t150Acc) * kk; t450Acc += (rel - t450Acc) * kk;
                    o.tail150.store ((float) t150Acc, std::memory_order_relaxed); o.tail450.store ((float) t450Acc, std::memory_order_relaxed);
                    if (watch150 > -32.0f) o.roomStops.fetch_add (1, std::memory_order_relaxed);
                    if (rel > -42.0f && watch150 - rel > 3.0f) o.wetStops.fetch_add (1, std::memory_order_relaxed);
                    if (watchBumps > 0) o.echoStops.fetch_add (1, std::memory_order_relaxed);
                    if (watchHi - watchLo < 4.0f)   // steady: the floor
                    {
                        const int g = o.gapFrames.fetch_add (1, std::memory_order_relaxed) + 1;
                        const double kg = std::max (0.1, 1.0 / g);
                        gapPowAcc += (watchSum / 16.0 - gapPowAcc) * kg;
                        humAcc += (std::min (1.0, watchHum / std::max (watchSum, 1e-20)) - humAcc) * kg;
                        o.gapDb.store (powToDb (gapPowAcc), std::memory_order_relaxed);
                        o.humShare.store ((float) humAcc, std::memory_order_relaxed);
                    }
                    watch = -1;
                }
            }
        }
        prevMs = ms;
    }

    //==========================================================================
    static constexpr int kStages = 7;   // low cut, pops, de-mud, de-ess, leveler, sculpt, polish
    double sr = 48000;
    int N = 2048, hop = 512, pos = 0, hopCount = 0;
    FFT fft;
    std::vector<float> win, hann;
    std::vector<float> inFifo[2], outAcc[2], preDelay[2], dryDelay[2], anaFifo;
    std::vector<std::complex<float>> spec[2], anaSpec;
    std::vector<float> pw, fineDb, broadDb, gainDb, focus, mudW, upperW, smIn, smOut;
    std::vector<double> prefix;
    std::vector<int> fineHw, broadHw;
    std::array<int, kDisplayPoints> dispBin {};
    float lastSharp = -1, mudSmooth = 0, mudRel = 12.0f;

    Params target, smoothed;
    bool first = true;
    float fade[kStages] {}, deltaFade = 0, listenFade = 0, screamFade = 0;

    Biquad hp[2][2], popLp[2], essHp[2], essShelf[2], chestF[2], boxF[2], presF[2], airF[2], heatPre[2], heatPost[2];
    Biquad popSc, popMid, essSc;
    float popEnv = 0, popMidEnv = 0, popLong = -6.0f, popGr = 0;
    float essEnv = 0, essFull = 0, essLong = -20.0f, essGr = 0, essShelfDb = 0;
    float pkEnv = 0, pkLong = 1e-4f, pkMakeup = 0, lvlInLong = 1e-6f, lvlOutLong = 1e-6f, rideEnv = 1e-4f, rideLong = 1e-4f, rideGainDb = 0;
    float dcX[2] {}, dcY[2] {};

    // oracle state
    struct FrameAcc { double mid = 0, side = 0, low = 0, sib = 0, hum = 0; } fAcc;
    int fN = 0, frameLen = 480, clipRun = 0, decim = 6, decimCount = 0;
    float decimAcc = 0;
    Biquad oPopLp, oSibHp[2], oPitchLp[2], oHum[6];
    Pitch pitch;
    bool oracleActive = false, stereoSeen = false;
    std::array<double, OracleFeatures::kBands> bandPow {};
    std::array<double, 4> sibPow {};
    long activeFrames = 0, activeSpecFrames = 0, sibCount = 0;
    double midPowAcc = 0, sidePowAcc = 0, levelPowAcc = 0, resAcc = 0, gapPowAcc = 0, humAcc = 0, t150Acc = -60, t450Acc = -60, sibDbAcc = 0;
    int voiced = 0, locked = 0;
    double gridC = 0, gridS = 0;
    float prevCents = -1e9f;
    float runPeakDb = -120, prevLowDb = -120;
    double prevMs = 0;
    int popHold = 0;
    std::array<float, 64> hist {};
    std::array<double, 5> msHist {};
    int histPos = 0, msPos = 0;
    int watch = -1, watchBumps = 0;
    float watchRef = 0, watchPrev = 0, watchMin = 0, watchLo = 0, watchHi = 0, watch150 = 0;
    double watchSum = 0, watchHum = 0;
};
} // namespace siren
