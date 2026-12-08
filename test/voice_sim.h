// A crude "singer -> mic" generator for the offline tests: a glottal buzz with vibrato and drift through vowel
// formants, sung as syllables with S, T and P consonants, in phrases with gaps, then a "room and mic" stage with
// optional proximity boom, distance, a boxy room, short room reflections, long printed reverb, echo, stereo
// effects, hiss, mains hum, clipping, hard pitch correction and screaming. Not a real singer: it only has to land
// on the right side of each Oracle check and give the chain something voice-like to chew on.
#pragma once
#include "../Source/SirenEngine.h"
#include <random>
#include <vector>

namespace sim
{
struct Voice
{
    float baseHz = 196;        // around G3; 330 for a higher voice
    float vibratoCents = 35;   // natural vibrato depth
    bool autotune = false;     // hard pitch correction: dead on the note, instant jumps, no vibrato
    float sibilanceDb = 0;     // extra level on the S sounds
    float popsDb = -120;       // plosive blasts on P / B syllables (0 = a singer right on the mic, no pop filter)
    float proximityDb = 0;     // low-end boom from singing too close (shelf at 200 Hz)
    bool distant = false;      // far from the mic: thin, quieter direct sound and more room
    float boxDb = 0;           // a boxy little room / cheap mic around 350 Hz
    float ringDb = 0;          // a narrow ringing peak at 3.1 kHz (a harsh mic or a ringing room)
    float room = 0;            // short room reflections (~0.35 s)
    float reverb = 0;          // long printed reverb (~2 s)
    float echo = 0;            // printed delay (320 ms)
    bool stereoFx = false;     // reverb / echo / doubler decorrelated L/R
    float noiseDb = -120;      // hiss floor (dBFS)
    float humDb = -120;        // mains hum (60 Hz and harmonics, dBFS)
    float outDb = -8;          // peak-ish level
    bool clip = false;         // hard clip after +12 dB
    float phraseSwingDb = 0;   // alternate loud / quiet phrases by this much
    bool scream = false;       // distorted, noisy screaming
};

inline std::vector<float> render (const Voice& v, float sr, float seconds, std::vector<float>* right = nullptr, unsigned seed = 11)
{
    std::mt19937 rng (seed);
    std::normal_distribution<float> nd (0, 1);
    std::uniform_real_distribution<float> ud (0, 1);
    const int n = (int) (sr * seconds);
    std::vector<float> out ((size_t) n, 0.0f);

    // the song: syllables of 0.36 s, 6 per phrase, 0.7 s gaps
    const float syl = 0.36f, gap = 0.7f;
    const int melody[] = { 0, 2, 4, 5, 4, 2, 7, 5, 4, 2, 0, -1, 0, 3, 5, 7, 5, 3 };
    // vowel formants (F1..F4, Hz) and consonant per syllable: 0 none, 1 S, 2 T, 3 P
    const float vowels[5][4] = { { 730, 1090, 2440, 3400 }, { 530, 1840, 2480, 3500 }, { 270, 2290, 3010, 3700 },
                                 { 570, 840, 2410, 3300 }, { 300, 870, 2240, 3300 } };
    const int cons[] = { 1, 0, 3, 2, 0, 1, 3, 0, 1, 2, 0, 3, 1, 0, 2, 3, 0, 1 };

    siren::Biquad form[4], tilt1, tilt2, sibF[2], tF, popLp, sizzle;
    tilt1.lowShelf (sr, 300, 0); tilt2.lowpass (sr, 9000, 0.5);
    sibF[0].highpass (sr, 5000, 0.8); sibF[1].lowpass (sr, 11000, 0.7);
    tF.bandpass (sr, 4000, 0.8); popLp.lowpass (sr, 150, 0.7); sizzle.highpass (sr, 3500, 0.7);
    float phase = 0, drift = 0, vibPh = 0, popPh = 0, noteOffset = 0, glPrev = 0;
    const float phraseLen = 6 * syl + gap;
    int lastSyl = -1, vowel = 0;
    for (int i = 0; i < n; ++i)
    {
        const float t = (float) i / sr;
        const int phrase = (int) (t / phraseLen);
        const float tp = t - (float) phrase * phraseLen;
        const bool singing = tp < 6 * syl;
        const int sIdx = phrase * 6 + std::min (5, (int) (tp / syl));
        const float ts = tp - (float) std::min (5, (int) (tp / syl)) * syl;   // time in the syllable
        if (sIdx != lastSyl && singing)
        {
            lastSyl = sIdx; vowel = (int) (ud (rng) * 5) % 5;
            for (int f = 0; f < 4; ++f) form[f].bandpass (sr, vowels[vowel][f], f == 0 ? 2.5 : 4.0);
            noteOffset = v.autotune ? 0.0f : (ud (rng) - 0.5f) * 0.4f;   // a real singer lands a little off each note
        }
        const float phraseGain = siren::dbToGain ((phrase % 2 == 0 ? 0.5f : -0.5f) * v.phraseSwingDb);
        const int c = cons[sIdx % 18];
        const float consLen = c == 1 ? 0.09f : (c == 2 ? 0.025f : (c == 3 ? 0.04f : 0.0f));
        // pitch
        const int note = melody[sIdx % 18];
        float semis = (float) note + noteOffset;
        if (! v.autotune)
        {
            drift += (nd (rng) * 0.02f - drift * 0.002f);
            vibPh += 2 * siren::kPi * 5.5f / sr;
            const float vibOn = std::min (1.0f, std::max (0.0f, (ts - 0.12f) / 0.1f));
            semis += 0.01f * (v.vibratoCents * vibOn * std::sin (vibPh) + 12.0f * std::tanh (drift)) + 0.15f * std::exp (-ts / 0.04f) * (ts < 0.3f ? -1.0f : 0.0f);
        }
        const float f0 = v.baseHz * std::pow (2.0f, semis / 12.0f) * (v.scream ? 1.4f : 1.0f);
        phase += f0 / sr; if (phase >= 1) phase -= 1;
        // glottal buzz: a sharp-edged pulse, darkened by the spectral tilt
        // Rosenberg glottal pulse, differentiated (lip radiation): about -6 dB/oct, like a real voice
        const float gl = phase < 0.4f ? 0.5f * (1 - std::cos (siren::kPi * phase / 0.4f))
                       : (phase < 0.56f ? std::cos (siren::kPi * (phase - 0.4f) / 0.32f) : 0.0f);
        float g = (gl - glPrev) * sr / (f0 * 6.0f); glPrev = gl;
        if (v.scream) g = std::tanh (3.0f * g + 0.8f * nd (rng));   // grit
        float src = tilt2.process (tilt1.process (g)) + (v.scream ? 0.15f * nd (rng) : 0.0f);
        float vox = 0;
        const float fg[4] = { 1.0f, 0.8f, 0.5f, 0.35f };
        for (int f = 0; f < 4; ++f) vox += form[f].process (src) * fg[f];
        // syllable envelope (the vowel starts after the consonant)
        float env = 0;
        if (singing)
        {
            const float a = std::clamp ((ts - consLen) / 0.03f, 0.0f, 1.0f), r = std::clamp ((syl - ts) / 0.05f, 0.0f, 1.0f);
            env = a * r * (tp > 5 * syl ? std::clamp ((6 * syl - tp) / 0.12f, 0.0f, 1.0f) : 1.0f);
        }
        float x = vox * env * 2.0f;
        if (v.scream) x += sizzle.process (nd (rng)) * env * 0.25f;   // the hiss of a fry / false-cord scream
        if (singing && ts < consLen)
        {
            const float ce = std::sin (siren::kPi * ts / consLen);
            if (c == 1) x += sibF[1].process (sibF[0].process (nd (rng))) * ce * 0.45f * siren::dbToGain (v.sibilanceDb);
            if (c == 2) x += tF.process (nd (rng)) * ce * 0.5f;
            if (c == 3)
            {
                popPh += 2 * siren::kPi * 45.0f / sr;
                const float blast = (std::sin (popPh) + 0.6f * popLp.process (nd (rng)) * 4.0f) * std::exp (-ts / 0.025f);
                x += blast * siren::dbToGain (v.popsDb) * 1.2f;
            }
        }
        else if (c != 3) popPh = 0;
        out[(size_t) i] = x * phraseGain;
    }
    // mic and room colour
    siren::Biquad prox, box, thin1, thin2, ring;
    prox.lowShelf (sr, 200, v.proximityDb); box.peak (sr, 350, 1.4, v.boxDb); ring.peak (sr, 3100, 18, v.ringDb);
    thin1.highpass (sr, 260, 0.7); thin2.highpass (sr, 260, 0.7);
    for (auto& s : out)
    {
        s = ring.process (box.process (prox.process (s)));
        if (v.distant) s = thin2.process (thin1.process (s)) * 0.6f;
    }
    float pk = 1e-9f; for (auto s : out) pk = std::max (pk, std::abs (s));
    const float gn = siren::dbToGain (v.outDb) / pk;
    for (auto& s : out) s *= gn;

    std::vector<float> L = out, R = out;
    const float roomAmt = v.room + (v.distant ? 0.35f : 0.0f);
    auto space = [&] (std::vector<float>& ch, int salt)
    {
        auto combVerb = [&] (float amount, float fb, float scaleLen, int saltMul)
        {
            const int combs[] = { 1557, 1617, 1491, 1422, 1277, 1356, 1188, 1116 };
            std::vector<float> w ((size_t) n, 0.0f);
            for (int c = 0; c < 8; ++c)
            {
                const int d = std::max (8, (int) (combs[c] * scaleLen * sr / 44100.0f) + (v.stereoFx ? salt * saltMul : 0));
                std::vector<float> buf ((size_t) d, 0.0f); int p = 0; float lp = 0;
                for (int i = 0; i < n; ++i)
                {
                    const float y = buf[(size_t) p];
                    lp = 0.7f * y + 0.3f * lp;
                    buf[(size_t) p] = out[(size_t) i] + fb * lp;
                    p = (p + 1) % d;
                    w[(size_t) i] += y * 0.125f;
                }
            }
            for (int i = 0; i < n; ++i) ch[(size_t) i] += amount * w[(size_t) i];
        };
        if (roomAmt > 0) combVerb (roomAmt, 0.72f, 0.45f, 7);
        if (v.reverb > 0) combVerb (v.reverb, 0.93f, 1.0f, 23);
        if (v.echo > 0)
        {
            const int d = (int) (0.32f * sr) + (v.stereoFx ? salt * 307 : 0);
            std::vector<float> e ((size_t) n, 0.0f);
            for (int i = 0; i < n; ++i) e[(size_t) i] = (i >= d ? out[(size_t) (i - d)] + 0.4f * e[(size_t) (i - d)] : 0.0f);
            for (int i = 0; i < n; ++i) ch[(size_t) i] += v.echo * e[(size_t) i];
        }
    };
    space (L, 0); space (R, 1);
    const float hg = siren::dbToGain (v.humDb), ng = siren::dbToGain (v.noiseDb);
    siren::Biquad hissShape; hissShape.highShelf (sr, 3000, 6);
    for (int i = 0; i < n; ++i)
    {
        const float t = (float) i / sr;
        const float hum = hg * (std::sin (2 * siren::kPi * 60 * t) + 0.6f * std::sin (2 * siren::kPi * 120 * t + 1) + 0.4f * std::sin (2 * siren::kPi * 180 * t + 2));
        const float nz = ng * hissShape.process (nd (rng)) * 0.5f + hum;
        L[(size_t) i] += nz; R[(size_t) i] += nz;
        if (v.clip) { L[(size_t) i] = std::clamp (L[(size_t) i] * 4.0f, -1.0f, 1.0f); R[(size_t) i] = std::clamp (R[(size_t) i] * 4.0f, -1.0f, 1.0f); }
    }
    if (right) *right = R;
    return L;
}
} // namespace sim
