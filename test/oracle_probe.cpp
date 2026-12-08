// Prints the Oracle's raw measurements for a set of simulated vocals (for tuning the thresholds).
#include "voice_sim.h"
#include "../Source/Oracle.h"
#include <cstdio>
#include <string>

int main (int argc, char** argv)
{
    const float sr = 48000;
    struct Case { const char* name; sim::Voice v; };
    std::vector<Case> cases;
    auto add = [&] (const char* n, auto f) { sim::Voice v; f (v); cases.push_back ({ n, v }); };
    add ("clean", [] (auto&) {});
    add ("high voice", [] (auto& v) { v.baseHz = 330; });
    add ("autotune", [] (auto& v) { v.autotune = true; });
    add ("straight tone", [] (auto& v) { v.vibratoCents = 5; });
    add ("sibilant", [] (auto& v) { v.sibilanceDb = 9; });
    add ("pops", [] (auto& v) { v.popsDb = 0; });
    add ("too close", [] (auto& v) { v.proximityDb = 10; });
    add ("distant", [] (auto& v) { v.distant = true; });
    add ("boxy", [] (auto& v) { v.boxDb = 9; });
    add ("room", [] (auto& v) { v.room = 0.8f; });
    add ("deep voice", [] (auto& v) { v.baseHz = 110; });
    add ("too close+", [] (auto& v) { v.proximityDb = 14; v.popsDb = -3; });
    add ("reverb", [] (auto& v) { v.reverb = 0.2f; });
    add ("stereo verb", [] (auto& v) { v.reverb = 0.2f; v.stereoFx = true; });
    add ("echo", [] (auto& v) { v.echo = 0.3f; });
    add ("hiss", [] (auto& v) { v.noiseDb = -50; });
    add ("hum", [] (auto& v) { v.humDb = -55; });
    add ("quiet", [] (auto& v) { v.outDb = -40; });
    add ("clipping", [] (auto& v) { v.clip = true; });
    add ("scream", [] (auto& v) { v.scream = true; });
    for (auto& c : cases)
    {
        if (argc > 1 && std::string (argv[1]) != c.name) continue;
        std::vector<float> R;
        auto L = sim::render (c.v, sr, 14.0f, &R);
        siren::Engine e; e.prepare (sr, 512);
        siren::Params p; e.setParams (p);
        double grSum[4] {}; int cnt = 0;
        for (size_t i = 0; i + 512 <= L.size(); i += 512)
        {
            float* ch[2] = { L.data() + i, R.data() + i };
            e.process (ch, 2, 512);
            grSum[0] += e.grPops.load(); grSum[1] += e.grTame.load(); grSum[2] += e.grDeEss.load(); grSum[3] += e.grLevel.load(); ++cnt;
        }
        auto& o = e.oracle;
        std::printf ("%-13s act %4.1fs lvl %6.1f side %6.1f stops %d room %d wet %d echo %d t150 %5.1f t450 %5.1f clips %d gaps %d gapDb %6.1f hum %.2f pops %d sib %.3f sibDb %5.1f sibHz %.0f voiced %d locked %.2f grid %.2f res %.2f\n   bands:",
                     c.name, o.activeSeconds.load(), o.levelDb.load(), o.sideDb.load(), o.stops.load(), o.roomStops.load(), o.wetStops.load(),
                     o.echoStops.load(), o.tail150.load(), o.tail450.load(), o.clips.load(), o.gapFrames.load(), o.gapDb.load(), o.humShare.load(), o.pops.load(),
                     o.sibFrames.load(), o.sibDb.load(), o.sibPeakHz.load(), o.voicedFrames.load(), o.lockedShare.load(), o.gridPull.load(), o.resonance.load());
        const float ref = o.bandDb[4].load();
        for (int b = 0; b < siren::OracleFeatures::kBands; ++b) std::printf (" %s:%+5.1f", siren::bandName (b), o.bandDb[(size_t) b].load() - ref);
        std::printf ("\n   avg GR pops %.1f demud %.1f deess %.1f level %.1f\n", grSum[0] / cnt, grSum[1] / cnt, grSum[2] / cnt, grSum[3] / cnt);
#ifndef PROBE_NO_ORACLE
        auto r = siren::readOracle (o);
        std::printf ("   low %.1f dist %.1f |", r.low, r.distance);
        for (auto& ck : r.checks) std::printf (" %s:%c", ck.name, "?o!X"[(int) ck.lamp]);
        std::printf ("\n");
#endif
    }
}
