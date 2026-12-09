// Offline checks (no JUCE): the chain is transparent with every stage off, safe and level-sane with them on, each
// stage does its job on a simulated vocal (and leaves a clean one alone), DELTA and LISTEN play what they should,
// and the Oracle flags each simulated recording problem.
#include "voice_sim.h"
#include "../Source/Oracle.h"
#include <cstdio>
#include <string>

static int failures = 0;
static void check (bool ok, const std::string& what) { std::printf ("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str()); if (! ok) ++failures; }

static double rms (const std::vector<float>& v, size_t from = 0)
{
    double s = 0; for (size_t i = from; i < v.size(); ++i) s += (double) v[i] * v[i];
    return std::sqrt (s / (double) std::max<size_t> (1, v.size() - from));
}

static void runEngine (siren::Engine& e, std::vector<float>& L, std::vector<float>& R, int block = 512, int numCh = 2)
{
    for (size_t i = 0; i < L.size(); i += (size_t) block)
    {
        const int n = (int) std::min<size_t> ((size_t) block, L.size() - i);
        float* ch[2] = { L.data() + i, R.data() + i };
        e.process (ch, numCh, n);
    }
}

static double bandEnergy (const std::vector<float>& x, float sr, float f, size_t from, double q = 4.0)
{
    siren::Biquad bp; bp.bandpass (sr, f, q);
    double s = 0; for (size_t i = 0; i < x.size(); ++i) { const float y = bp.process (x[i]); if (i >= from) s += (double) y * y; }
    return s;
}
static double lowEnergy (const std::vector<float>& x, float sr, size_t from)
{
    siren::Biquad lp1, lp2; lp1.lowpass (sr, 120, 0.7); lp2.lowpass (sr, 120, 0.7);
    double s = 0; for (size_t i = 0; i < x.size(); ++i) { const float y = lp2.process (lp1.process (x[i])); if (i >= from) s += (double) y * y; }
    return s;
}
static double dbRatio (double a, double b) { return 10 * std::log10 ((a + 1e-30) / (b + 1e-30)); }

// only the named stages on (every other stage off), default settings otherwise
static siren::Params only (std::initializer_list<const char*> on)
{
    siren::Params p; p.lowCutOn = p.popOn = p.tameOn = p.deEssOn = p.levelOn = p.sculptOn = p.polishOn = false;
    for (auto* s : on)
    {
        const std::string n (s);
        if (n == "lowcut") p.lowCutOn = true;
        if (n == "pops") p.popOn = true;
        if (n == "demud") p.tameOn = true;
        if (n == "deess") p.deEssOn = true;
        if (n == "level") p.levelOn = true;
        if (n == "sculpt") p.sculptOn = true;
        if (n == "polish") p.polishOn = true;
    }
    return p;
}

static std::vector<float> process (const sim::Voice& v, const siren::Params& p, float sr, float seconds, std::vector<float>* dryOut = nullptr)
{
    std::vector<float> R; auto L = sim::render (v, sr, seconds, &R);
    if (dryOut) *dryOut = L;
    siren::Engine e; e.prepare (sr, 512); e.setParams (p);
    runEngine (e, L, R);
    // undo the latency so the result lines up with the input
    const int lat = e.latency();
    std::vector<float> out (L.size(), 0.0f);
    for (size_t i = 0; i + (size_t) lat < L.size(); ++i) out[i] = L[i + (size_t) lat];
    return out;
}

int main()
{
    for (float sr : { 44100.0f, 48000.0f, 96000.0f })
    {
        sim::Voice v; std::vector<float> R;
        auto L = sim::render (v, sr, 6.0f, &R);
        const auto inL = L;
        // 1) every stage off: a pure delay of exactly latency() samples
        {
            siren::Engine e; e.prepare (sr, 512); e.setParams (only ({}));
            auto l = L, r = R; runEngine (e, l, r, 333);
            const int lat = e.latency();
            double err = 0, sig = 0;
            for (size_t i = (size_t) sr; i < l.size(); ++i) { const double d = l[i] - inL[i - (size_t) lat]; err += d * d; sig += (double) inL[i - (size_t) lat] * inL[i - (size_t) lat]; }
            const double nullDb = 10 * std::log10 (err / sig + 1e-30);
            check (nullDb < -60, "sr " + std::to_string ((int) sr) + ": all stages off nulls against the input delayed by " + std::to_string (lat) + " samples (" + std::to_string ((int) nullDb) + " dB)");
        }
        // 2) defaults (and SCREAM): finite, level within a few dB
        for (bool scream : { false, true })
        {
            siren::Engine e; e.prepare (sr, 512); siren::Params p; p.scream = scream; e.setParams (p);
            auto l = L, r = R; runEngine (e, l, r);
            bool finite = true; for (auto x : l) finite = finite && std::isfinite (x);
            const double dB = 20 * std::log10 (rms (l, (size_t) sr) / rms (inL, (size_t) sr));
            const std::string tag = "sr " + std::to_string ((int) sr) + (scream ? " SCREAM" : "") + ": ";
            check (finite, tag + "defaults produce finite audio");
            check (std::abs (dB) < 3.0, tag + "defaults keep the level (" + std::to_string (dB) + " dB)");
        }
    }

    const float sr = 48000;
    const size_t from = (size_t) sr;
    // 3) DE-MUD ducks a ringing 3.1 kHz peak more than its neighbours, and barely touches a clean voice
    {
        sim::Voice ringy; ringy.ringDb = 14;
        auto pOn = only ({ "demud" }); pOn.tameDepth = 0.7f; pOn.tameSharp = 0.8f; pOn.mud = 0;
        auto pOff = only ({});
        const auto off = process (ringy, pOff, sr, 8), on = process (ringy, pOn, sr, 8);
        const double cutPeak = dbRatio (bandEnergy (on, sr, 3100, from, 20), bandEnergy (off, sr, 3100, from, 20));
        const double cutNear = dbRatio (bandEnergy (on, sr, 1500, from), bandEnergy (off, sr, 1500, from));
        std::printf ("   de-mud: 3.1 kHz ring %.1f dB, 1.5 kHz %.1f dB\n", cutPeak, cutNear);
        check (cutPeak < -4.0 && cutPeak < cutNear - 3.0, "DE-MUD ducks the ringing peak, not its neighbours");
        sim::Voice clean;
        const auto cOff = process (clean, pOff, sr, 8), cOn = process (clean, pOn, sr, 8);
        const double change = dbRatio (bandEnergy (cOn, sr, 2500, from, 1), bandEnergy (cOff, sr, 2500, from, 1));
        std::printf ("   de-mud on a clean voice: %.1f dB at 1.5-4 kHz\n", change);
        check (change > -2.5, "DE-MUD leaves a clean voice's formants mostly alone");
    }
    // 4) MUD cuts the 350 Hz build-up of a boxy voice more than a clean one
    {
        auto pOn = only ({ "demud" }); pOn.tameDepth = 0; pOn.mud = 0.7f;
        auto cut = [&] (sim::Voice v)
        {
            const auto off = process (v, only ({}), sr, 8), on = process (v, pOn, sr, 8);
            return dbRatio (bandEnergy (on, sr, 350, from, 2), bandEnergy (off, sr, 350, from, 2));
        };
        sim::Voice clean, boxy; boxy.boxDb = 9;
        const double c = cut (clean), b = cut (boxy);
        std::printf ("   mud: 350 Hz %.1f dB on a clean voice, %.1f dB on a boxy one\n", c, b);
        check (b < c - 1.2 && b < -2.5, "MUD cuts the boxy voice harder");
    }
    // 5) DE-ESS turns the S sounds down, not the vowels; SCREAM keeps more of a scream's sizzle
    {
        sim::Voice sib; sib.sibilanceDb = 9;
        auto pOn = only ({ "deess" }); pOn.deEss = 0.6f;
        const auto off = process (sib, only ({}), sr, 8), on = process (sib, pOn, sr, 8);
        // the loudest 20 ms of the 5-11 kHz band (the S peaks), and the vowels' 700 Hz band over the whole take
        auto sPeak = [&] (const std::vector<float>& x)
        {
            siren::Biquad h1, h2, l1; h1.highpass (sr, 5000, 0.7); h2.highpass (sr, 5000, 0.7); l1.lowpass (sr, 11000, 0.7);
            const size_t w = (size_t) (0.02f * sr); double best = 0, acc = 0; size_t k = 0;
            for (size_t i = 0; i < x.size(); ++i) { const float y = l1.process (h2.process (h1.process (x[i]))); if (i >= from) { acc += (double) y * y; if (++k == w) { best = std::max (best, acc); acc = 0; k = 0; } } }
            return best;
        };
        const double sCut = dbRatio (sPeak (on), sPeak (off));
        const double vCut = dbRatio (bandEnergy (on, sr, 700, from, 1.5), bandEnergy (off, sr, 700, from, 1.5));
        std::printf ("   de-ess: loudest S %.1f dB, 700 Hz %.1f dB\n", sCut, vCut);
        check (sCut < -6.0 && vCut > -0.5, "DE-ESS cuts the esses and leaves the vowels");
        sim::Voice scr; scr.scream = true;
        auto pScream = pOn; pScream.scream = true;
        const auto sOff = process (scr, only ({}), sr, 8), sNorm = process (scr, pOn, sr, 8), sScr = process (scr, pScream, sr, 8);
        const double normCut = dbRatio (bandEnergy (sNorm, sr, 7000, from, 1), bandEnergy (sOff, sr, 7000, from, 1));
        const double scrCut = dbRatio (bandEnergy (sScr, sr, 7000, from, 1), bandEnergy (sOff, sr, 7000, from, 1));
        std::printf ("   scream sizzle at 7 kHz: %.1f dB normal, %.1f dB in SCREAM mode\n", normCut, scrCut);
        check (scrCut > normCut + 1.0, "SCREAM keeps more of the grit");
    }
    // 6) POPS ducks the low thump of plosives, and leaves a pop-free voice's lows alone
    {
        auto pOn = only ({ "pops" }); pOn.pops = 0.7f;
        sim::Voice popVoice; popVoice.popsDb = 0;
        const auto off = process (popVoice, only ({}), sr, 8), on = process (popVoice, pOn, sr, 8);
        const double popCut = dbRatio (lowEnergy (on, sr, from), lowEnergy (off, sr, from));
        sim::Voice deep; deep.baseHz = 110;
        const auto dOff = process (deep, only ({}), sr, 8), dOn = process (deep, pOn, sr, 8);
        const double voiceCut = dbRatio (lowEnergy (dOn, sr, from), lowEnergy (dOff, sr, from));
        std::printf ("   pops: lows %.1f dB on a poppy take, %.1f dB on a deep, pop-free voice\n", popCut, voiceCut);
        check (popCut < -4.0, "POPS ducks plosive thumps");
        check (voiceCut > -1.5, "POPS leaves a deep voice's lows alone");
    }
    // 7) LEVELER evens out loud and quiet phrases
    {
        sim::Voice swing; swing.phraseSwingDb = 10;
        auto pOn = only ({ "level" }); pOn.peaks = 0.5f; pOn.ride = 0.7f;
        std::vector<float> dry;
        const auto off = process (swing, only ({}), sr, 16, &dry), on = process (swing, pOn, sr, 16);
        auto phraseSpread = [&] (const std::vector<float>& x)
        {
            const float phraseLen = 6 * 0.36f + 0.7f;
            double loud = 0, quiet = 0;
            for (int ph = 2; ph < 5; ++ph)
            {
                const size_t a = (size_t) ((ph * phraseLen + 0.3f) * sr), b = (size_t) ((ph * phraseLen + 1.9f) * sr);
                double s = 0; for (size_t i = a; i < b; ++i) s += (double) x[i] * x[i];
                (ph % 2 == 0 ? loud : quiet) += s;
            }
            return dbRatio (loud / 2, quiet);
        };
        const double before = phraseSpread (off), after = phraseSpread (on);
        std::printf ("   leveler: loud vs quiet phrases %.1f dB before, %.1f dB after\n", before, after);
        check (after < before - 3.0, "LEVELER evens out the phrases");
    }
    // 8) DELTA is quieter than the full signal (not silent); LISTEN plays the top band only
    {
        sim::Voice v; v.sibilanceDb = 6; v.popsDb = -6;
        siren::Params pd; pd.delta = true;
        std::vector<float> dry;
        const auto d = process (v, pd, sr, 6, &dry);
        const double rel = 20 * std::log10 (rms (d, from) / rms (dry, from));
        std::printf ("   delta level %.1f dB\n", rel);
        check (rel < -6.0 && rel > -60.0, "DELTA plays only what is removed (quieter, not silent)");
        siren::Params pl; pl.listen = true;
        const auto li = process (v, pl, sr, 6);
        const double tilt = dbRatio (bandEnergy (li, sr, 8000, from, 1), bandEnergy (li, sr, 600, from, 1)) - dbRatio (bandEnergy (dry, sr, 8000, from, 1), bandEnergy (dry, sr, 600, from, 1));
        std::printf ("   listen: top band %.1f dB louder than the vowels, relative to the dry voice\n", tilt);
        check (tilt > 15.0, "LISTEN plays the de-esser's band");
    }
    // 9) mono buses work
    {
        sim::Voice v; std::vector<float> R;
        auto L = sim::render (v, sr, 3.0f, &R);
        siren::Engine e; e.prepare (sr, 256); e.setParams ({});
        auto l = L; runEngine (e, l, l, 256, 1);
        bool finite = true; for (auto x : l) finite = finite && std::isfinite (x);
        check (finite && rms (l) > 1e-4, "mono in / mono out");
    }

    // 10) the Oracle on simulated recordings
    struct Case { const char* name; sim::Voice v; std::vector<const char*> warn; std::vector<const char*> calm; };
    std::vector<Case> cases;
    auto add = [&] (const char* n, auto f, std::vector<const char*> w, std::vector<const char*> calm) { sim::Voice v; f (v); cases.push_back ({ n, v, w, calm }); };
    const std::vector<const char*> all { "LEVEL", "ROOM", "NOISE", "HUM", "DISTANCE", "ESSES", "POPS", "PRINTED" };
    add ("a clean, dry vocal", [] (auto&) {}, {}, all);
    add ("a higher voice", [] (auto& v) { v.baseHz = 330; }, {}, all);
    add ("a deep voice", [] (auto& v) { v.baseHz = 110; }, {}, { "LEVEL", "ROOM", "NOISE", "HUM", "ESSES", "POPS", "PRINTED" });
    add ("a screamed vocal", [] (auto& v) { v.scream = true; }, {}, { "ROOM", "NOISE", "HUM", "POPS", "PRINTED" });
    add ("hard pitch correction", [] (auto& v) { v.autotune = true; }, { "PRINTED" }, { "ROOM", "NOISE", "HUM", "POPS" });
    add ("piercing esses", [] (auto& v) { v.sibilanceDb = 9; }, { "ESSES" }, { "ROOM", "POPS", "PRINTED" });
    add ("plosive pops", [] (auto& v) { v.popsDb = 0; }, { "POPS" }, { "ROOM", "ESSES", "PRINTED" });
    add ("singing too close", [] (auto& v) { v.proximityDb = 14; v.popsDb = -3; }, { "DISTANCE" }, { "ROOM", "ESSES", "PRINTED" });
    add ("singing too far away", [] (auto& v) { v.distant = true; }, { "DISTANCE" }, { "POPS", "PRINTED" });
    add ("a roomy recording", [] (auto& v) { v.room = 0.8f; }, { "ROOM" }, { "POPS", "ESSES", "PRINTED" });
    add ("reverb printed", [] (auto& v) { v.reverb = 0.2f; }, { "PRINTED" }, { "DISTANCE", "POPS" });
    add ("stereo reverb printed", [] (auto& v) { v.reverb = 0.2f; v.stereoFx = true; }, { "PRINTED" }, { "POPS" });
    add ("delay printed", [] (auto& v) { v.echo = 0.3f; }, { "PRINTED" }, { "POPS" });
    add ("hiss", [] (auto& v) { v.noiseDb = -50; }, { "NOISE" }, { "HUM", "ROOM", "PRINTED" });
    add ("mains hum", [] (auto& v) { v.humDb = -55; }, { "HUM" }, { "NOISE", "ROOM", "PRINTED" });
    add ("recorded too quietly", [] (auto& v) { v.outDb = -40; }, { "LEVEL" }, { "ROOM", "PRINTED" });
    add ("clipped recording", [] (auto& v) { v.clip = true; }, { "LEVEL" }, { "ROOM", "PRINTED" });
    for (auto& c : cases)
    {
        std::vector<float> R;
        auto L = sim::render (c.v, sr, 14.0f, &R);
        siren::Engine e; e.prepare (sr, 512); e.setParams ({});
        runEngine (e, L, R);
        const auto r = siren::readOracle (e.oracle);
        std::string lamps;
        for (auto& ck : r.checks) lamps += std::string (" ") + ck.name + ":" + "?o!X"[(int) ck.lamp];
        auto lampOf = [&] (const char* n) { for (auto& ck : r.checks) if (std::string (ck.name) == n) return ck.lamp; return siren::Lamp::Unknown; };
        bool ok = r.enough;
        for (auto* w : c.warn) ok = ok && lampOf (w) == siren::Lamp::Warn;
        for (auto* q : c.calm)
        {
            bool isWarn = false; for (auto* w : c.warn) isWarn = isWarn || std::string (w) == q;
            if (! isWarn) ok = ok && lampOf (q) != siren::Lamp::Warn && lampOf (q) != siren::Lamp::Caution;
        }
        check (ok, std::string ("Oracle on ") + c.name + ":" + lamps);
    }
    // 11) LEARN moves the chain the right way
    {
        auto learnFor = [&] (sim::Voice v) { std::vector<float> R; auto L = sim::render (v, sr, 12.0f, &R); siren::Engine e; e.prepare (sr, 512); e.setParams ({}); runEngine (e, L, R); return siren::learnSettings (e.oracle, {}); };
        sim::Voice base, close, sib, boxy; close.proximityDb = 14; close.popsDb = -3; sib.sibilanceDb = 9; boxy.boxDb = 9;
        const auto b = learnFor (base), cl = learnFor (close), s = learnFor (sib), bx = learnFor (boxy);
        std::printf ("   learn: low cut %.0f / %.0f Hz, de-ess %.2f / %.2f, mud %.2f / %.2f\n", b.lowCut, cl.lowCut, b.deEss, s.deEss, b.mud, bx.mud);
        check (cl.lowCut > b.lowCut + 15 && cl.pops > b.pops, "LEARN raises LOW CUT and POPS for a singer too close to the mic");
        check (s.deEss > b.deEss + 0.1f, "LEARN de-esses harder for piercing esses");
        check (bx.mud > b.mud + 0.1f, "LEARN cuts more MUD on a boxy recording");
    }
    std::printf ("%s (%d failure%s)\n", failures == 0 ? "ALL PASSED" : "FAILED", failures, failures == 1 ? "" : "s");
    return failures == 0 ? 0 : 1;
}
