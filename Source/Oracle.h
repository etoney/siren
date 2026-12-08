// THE ORACLE: turns the engine's measurements of the raw vocal into advice for the recording, and LEARN turns
// them into Siren settings. No JUCE, so the offline tests can check it.
//
// It only hears the sound, so it can't see the mic or the room: each finding says what it heard and the usual
// fix to make next time you record. Thresholds were set on simulated vocals (test/voice_sim.h) and are meant to
// be tuned on real recordings.
#pragma once
#include "SirenEngine.h"
#include <string>
#include <vector>

namespace siren
{
enum class Lamp { Unknown, Ok, Caution, Warn };

struct Check
{
    const char* name = "";  // lamp label
    Lamp lamp = Lamp::Unknown;
    std::string heard;     // what it heard (shown when not Ok)
    std::string fix;       // what to do when recording
};

struct Reading
{
    float low = 0, box = 0, dull = 0, sheen = 0;   // band balance metrics (dB)
    float distance = 5;                            // 0 (right on the mic) .. 10 (across the room), 5 is ideal
    bool enough = false;                           // heard enough singing for the tone checks
    float seconds = 0;
    std::vector<Check> checks;                     // LEVEL ROOM NOISE HUM DISTANCE ESSES POPS PRINTED
};

inline double dbPow (float db) { return std::pow (10.0, db / 10.0); }
inline float powDb (double p) { return (float) (10.0 * std::log10 (std::max (p, 1e-30))); }

inline Reading readOracle (const OracleFeatures& o)
{
    Reading r;
    r.checks.reserve (8);   // the checks below hold references into this vector
    float b[OracleFeatures::kBands];
    for (int i = 0; i < OracleFeatures::kBands; ++i) b[i] = o.bandDb[(size_t) i].load (std::memory_order_relaxed);
    auto avg = [&] (std::initializer_list<int> idx) { double s = 0; for (int i : idx) s += dbPow (b[i]); return powDb (s / (double) idx.size()); };
    r.low   = avg ({ 1, 2 }) - avg ({ 3, 4 });   // 125 + 250 Hz vs 500 Hz + 1 kHz: proximity boom (or a thin, distant mic)
    r.box   = avg ({ 2, 3 }) - avg ({ 4, 5 });   // 250 + 500 Hz vs 1 + 2 kHz: boxy, closed-in
    r.dull  = avg ({ 5, 6 }) - avg ({ 3, 4 });   // 2 + 4 kHz vs 500 Hz + 1 kHz: presence
    r.sheen = avg ({ 7, 8 }) - avg ({ 5, 6 });   // 8 + 16 kHz vs 2 + 4 kHz: air
    r.seconds = o.activeSeconds.load();
    r.enough = r.seconds >= 3.0f;
    const float level = o.levelDb.load();
    const int stops = o.stops.load();
    const float t150 = o.tail150.load(), t450 = o.tail450.load();
    const bool roomy = stops >= 2 && t150 > -54.0f && t150 - t450 > 6.0f;   // a decaying tail, not a steady floor
    r.distance = std::clamp (5.0f - (r.low + 1.0f) * 0.6f + (roomy ? std::clamp ((t150 + 60.0f) / 4.0f, 0.0f, 3.0f) : 0.0f)
                             - 0.6f * (float) std::min (o.pops.load(), 3), 0.0f, 10.0f);

    auto check = [&] (const char* name) -> Check& { Check c; c.name = name; r.checks.push_back (c); return r.checks.back(); };
    auto set = [] (Check& c, Lamp l, const char* heard, const char* fix) { c.lamp = l; if (l != Lamp::Ok) { c.heard = heard; c.fix = fix; } };

    // LEVEL
    auto& lvl = check ("LEVEL");
    if (o.clips.load() > 0)
    {
        lvl.lamp = Lamp::Warn;
        lvl.heard = "Clipping in the recording (" + std::to_string (o.clips.load()) + "x). Nothing can undo that.";
        lvl.fix = "Record again with the preamp gain lower: aim for peaks around -10 dBFS, so loud lines have room.";
    }
    else if (r.enough)
    {
        if (level < -42.0f) set (lvl, Lamp::Warn, "Recorded very quietly: noise comes up with it.", "Raise the preamp gain until the loudest lines peak around -10 dBFS.");
        else if (level < -34.0f) set (lvl, Lamp::Caution, "Recorded on the quiet side.", "A little more preamp gain: peaks around -10 dBFS.");
        else lvl.lamp = Lamp::Ok;
    }

    // PRINTED: effects or tuning already on the take (judged first: it changes how the room and floor read)
    auto& printed = check ("PRINTED");
    bool printedFx = false;
    {
        const int wet = o.wetStops.load(), echo = o.echoStops.load();
        const bool wide = o.stereo.load() && r.enough && o.sideDb.load() > -20.0f;
        const bool tails = stops >= 2 && wet * 2 >= stops;
        const bool echoes = stops >= 2 && echo * 2 >= stops;
        const int voiced = o.voicedFrames.load();
        const float lockedShare = o.lockedShare.load(), grid = o.gridPull.load();
        const bool hardTune = voiced >= 300 && lockedShare > 0.7f && grid > 0.9f;
        const bool someTune = voiced >= 300 && lockedShare > 0.6f && grid > 0.85f;
        printedFx = wide || tails || echoes;
        if (printedFx)
        {
            printed.lamp = Lamp::Warn;
            printed.heard = wide ? "Stereo effects printed on the vocal (reverb, delay or doubler)."
                          : echoes ? "Delay printed on the vocal: the lines come back after you stop."
                                   : "Reverb printed on the vocal: long tails after every line.";
            printed.fix = "Record the vocal dry and mono, and add reverb and delay on sends in the mix, where you can change them later.";
        }
        else if (hardTune || someTune)
        {
            printed.lamp = hardTune ? Lamp::Warn : Lamp::Caution;
            printed.heard = hardTune ? "Hard pitch correction is printed: notes snap dead-straight onto the scale."
                                     : "Sounds pitch-corrected (or very straight): notes sit dead still on the scale.";
            printed.fix = "Record without the tuner on the input and tune in the mix, so you can still pick how hard it bites.";
        }
        else if (voiced >= 300 || stops >= 2) printed.lamp = Lamp::Ok;
    }

    // ROOM: the room's sound after each line (a tail that dies away), and boxiness
    auto& room = check ("ROOM");
    if (printedFx) room.lamp = Lamp::Unknown;   // can't hear the room under printed reverb
    else if (stops >= 2)
    {
        if (roomy && t150 > -45.0f) set (room, Lamp::Warn, "A lot of room sound: the lines ring on after you stop.",
                                         "Sing closer to the mic, hang blankets or duvets around and behind you, or use a reflection filter.");
        else if (roomy) set (room, Lamp::Caution, "Some room sound after each line.",
                             "Sing a little closer, and put something soft behind you (a duvet or a coat rack of coats works).");
        else room.lamp = Lamp::Ok;
    }
    else if (r.enough) room.heard = "Leave a short gap between lines so the Oracle can hear the room.";
    if (r.enough && room.lamp == Lamp::Ok && r.box > 12.5f && r.low < 1.5f)
        set (room, Lamp::Caution, "Boxy low mids (250-500 Hz), like a small room or closet.",
            "Move out of corners and away from walls, or try a different mic. DE-MUD's MUD takes the rest.");

    // NOISE and HUM: the floor between lines
    auto& noise = check ("NOISE");
    auto& hum = check ("HUM");
    if (o.gapFrames.load() > 0)
    {
        const float gap = o.gapDb.load(), rel = gap - level, share = o.humShare.load();
        const bool isHum = share >= 0.5f;
        const Lamp floorLamp = (gap > -60.0f && rel > -40.0f) ? Lamp::Warn : (gap > -68.0f && rel > -48.0f) ? Lamp::Caution : Lamp::Ok;
        if (printedFx && floorLamp != Lamp::Ok) { noise.lamp = hum.lamp = Lamp::Unknown; }   // that "floor" may be the reverb
        else
        {
            noise.lamp = isHum ? Lamp::Ok : floorLamp;
            hum.lamp = isHum ? floorLamp : Lamp::Ok;
            if (noise.lamp != Lamp::Ok) { noise.heard = "Hiss or background noise between lines."; noise.fix = "Turn off fans and air-con, move away from computers, and keep the preamp gain sensible (not maxed)."; }
            if (hum.lamp != Lamp::Ok) { hum.heard = "Mains hum (50 / 60 Hz buzz) between lines."; hum.fix = "Check the mic cable, keep it away from power cables and dimmers, and plug the interface into the same power strip as the computer."; }
        }
    }
    else if (r.enough) noise.heard = "Leave a short gap between lines so the Oracle can hear the floor.";

    // DISTANCE
    auto& dist = check ("DISTANCE");
    if (r.enough)
    {
        const int pops = o.pops.load();
        // a deep voice has plenty of low end too, so "too close" needs the pops that come with it to go red
        if (r.low > 1.5f && pops >= 2)
            set (dist, Lamp::Warn, "Too close to the mic: boomy low end (proximity effect) and pops.", "Back off to about a hand's width (10-15 cm) from the mic, with a pop filter in between.");
        else if (r.low > 4.5f)
            set (dist, Lamp::Caution, "A lot of low end: maybe close to the mic (fine if it's just a deep voice).", "Try backing off a few centimetres. LOW CUT takes the rest.");
        else if (r.low < -5.0f && roomy)
            set (dist, Lamp::Warn, "Too far from the mic: thin, with the room creeping in.", "Move in to about a hand's width (10-15 cm) from the mic.");
        else dist.lamp = Lamp::Ok;
    }

    // ESSES
    auto& ess = check ("ESSES");
    if (r.enough && o.sibFrames.load() > 0.01f && level > -42.0f)
    {
        const float s = o.sibDb.load();
        if (printedFx) ess.lamp = Lamp::Unknown;
        else if (s > -5.0f) set (ess, Lamp::Warn, "Piercing S and T sounds.", "Angle the mic slightly off your mouth (aim it at your chin or the corner of your lips), or try a darker mic.");
        else if (s > -7.0f) set (ess, Lamp::Caution, "S sounds on the bright side.", "Angle the mic a little off your mouth. DE-ESS takes the rest.");
        else ess.lamp = Lamp::Ok;
    }

    // POPS
    auto& pops = check ("POPS");
    if (r.enough)
    {
        const int n = o.pops.load();
        if (n >= 3) { pops.lamp = Lamp::Warn; pops.heard = "Plosive pops on P and B sounds (" + std::to_string (n) + "x)."; pops.fix = "Use a pop filter, and sing slightly past the mic rather than straight into it."; }
        else if (n >= 1) { pops.lamp = Lamp::Caution; pops.heard = "A plosive pop or two."; pops.fix = "A pop filter fixes it. POPS cleans up the odd one."; }
        else pops.lamp = Lamp::Ok;
    }

    // lamp order on the panel
    const char* order[] = { "LEVEL", "ROOM", "NOISE", "HUM", "DISTANCE", "ESSES", "POPS", "PRINTED" };
    std::vector<Check> sorted;
    for (auto* n : order) for (auto& c : r.checks) if (std::string (c.name) == n) sorted.push_back (c);
    r.checks = sorted;
    return r;
}

// LEARN: Siren settings from what the Oracle heard. Levels, the leveler and switches are left alone.
inline Params learnSettings (const OracleFeatures& o, Params p)
{
    const auto r = readOracle (o);
    const int pops = o.pops.load();
    p.lowCut    = std::clamp (90.0f + (r.low + 1.0f) * 9.0f + (float) std::min (pops, 4) * 5.0f, 70.0f, 160.0f);
    p.pops      = std::clamp (0.35f + 0.12f * (float) pops, 0.35f, 0.85f);
    p.mud       = std::clamp (0.3f + (r.box - 9.0f) * 0.06f, 0.15f, 0.8f);
    p.tameDepth = std::clamp (0.35f + o.resonance.load() * 0.15f, 0.3f, 0.7f);
    const float s = o.sibDb.load();
    p.deEss     = o.sibFrames.load() > 0.01f ? std::clamp (0.4f + (s + 9.0f) * 0.06f, 0.25f, 0.85f) : 0.35f;
    p.deEssFreq = std::clamp (o.sibPeakHz.load() * 0.75f, 4000.0f, 9000.0f);
    p.chest     = r.low > 1.5f ? -1.5f : (r.low < -4.0f ? 1.5f : 0.0f);
    p.box       = std::clamp ((r.box - 10.0f) * 0.6f, 0.0f, 4.0f);
    p.presence  = r.dull < -10.0f ? 2.0f : (r.dull > -3.0f ? -1.0f : 0.5f);
    p.air       = s > -6.0f ? 0.0f : (r.sheen < -16.0f ? 2.0f : 1.0f);
    p.lowCutOn = p.popOn = p.tameOn = p.deEssOn = p.levelOn = p.sculptOn = true;
    p.delta = false; p.listen = false;
    return p;
}
} // namespace siren
