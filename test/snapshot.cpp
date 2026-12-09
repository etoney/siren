// Headless checks run in CI:
//  1) feeds a simulated sibilant, poppy, roomy vocal through the real plugin and renders the editor to gui.png
//     (THE VOICE and THE ORACLE showing what they found)
//  2) LEARN sets the chain from the singing
//  3) user-preset round trip: save -> list -> change -> reload -> delete
//  4) state save / restore
#include <juce_gui_basics/juce_gui_basics.h>
#include "../Source/PluginProcessor.h"
#include "../Source/PluginEditor.h"
#include "voice_sim.h"

static bool writePng (const juce::Image& img, const juce::File& f)
{
    f.deleteFile();
    if (auto os = f.createOutputStream()) return juce::PNGImageFormat().writeImageToStream (img, *os);
    return false;
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    const juce::File dir (argc > 1 ? juce::File (juce::String (argv[1])).getParentDirectory() : juce::File::getCurrentWorkingDirectory());
    int failures = 0;
    auto check = [&] (bool ok, const char* what) { std::printf ("[%s] %s\n", ok ? "PASS" : "FAIL", what); if (! ok) ++failures; };
    {
        SirenProcessor proc;
        const double sr = 48000;
        proc.setPlayConfigDetails (2, 2, sr, 512);
        proc.prepareToPlay (sr, 512);
        check (proc.getLatencySamples() == 2048, "reports 2048 samples of latency at 48 kHz");
        check (proc.getProgramName (proc.getCurrentProgram()) == "Default", "opens on Default");
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
        auto* ke = dynamic_cast<SirenEditor*> (ed.get());

        auto feed = [&] (const sim::Voice& a, float seconds)
        {
            std::vector<float> R; auto L = sim::render (a, (float) sr, seconds, &R);
            juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
            for (size_t i = 0; i + 512 <= L.size(); i += 512)
            {
                buf.copyFrom (0, 0, L.data() + i, 512); buf.copyFrom (1, 0, R.data() + i, 512);
                proc.processBlock (buf, midi);
            }
        };
        // 1) a sibilant, poppy vocal in a roomy space
        sim::Voice a; a.sibilanceDb = 8; a.popsDb = 0; a.room = 0.8f; a.ringDb = 10;
        feed (a, 10.0f);
        ke->refreshForSnapshot();
        check (writePng (ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f), dir.getChildFile ("gui.png")), "main snapshot");
        {
            const auto r = siren::readOracle (proc.engine.oracle);
            bool room = false, ess = false, pops = false;
            for (auto& c : r.checks)
            {
                if (juce::String (c.name) == "ROOM") room = c.lamp != siren::Lamp::Ok;
                if (juce::String (c.name) == "ESSES") ess = c.lamp != siren::Lamp::Ok;
                if (juce::String (c.name) == "POPS") pops = c.lamp == siren::Lamp::Warn;
            }
            check (room, "the Oracle hears the room");
            check (ess, "the Oracle hears the esses");
            check (pops, "the Oracle hears the pops");
        }
        // 2) LEARN on a singer right on the mic
        {
            const float lc0 = proc.apvts.getRawParameterValue ("lowCut")->load();
            proc.startLearn();
            sim::Voice b; b.proximityDb = 14; b.popsDb = -3;
            feed (b, 0.1f);                       // the reset happens on the audio thread
            check (proc.isLearning(), "LEARN is listening");
            feed (b, 12.0f);
            check (proc.pollLearn(), "LEARN finishes after a few seconds of singing");
            check (proc.apvts.getRawParameterValue ("lowCut")->load() > lc0 + 20, "LEARN raised LOW CUT for a singer too close to the mic");
            check (proc.getCurrentPresetName() == "Auto-Set", "preset name shows Auto-Set");
            ke->refreshForSnapshot();
            check (writePng (ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f), dir.getChildFile ("gui_learned.png")), "learned snapshot");
        }
        // 2b) SCREAM mode and DELTA on screen
        {
            proc.setCurrentProgram (4);
            check (proc.apvts.getRawParameterValue ("scream")->load() > 0.5f, "the Scream preset turns SCREAM mode on");
            proc.apvts.getParameter ("delta")->setValueNotifyingHost (1.0f);
            sim::Voice sc; sc.scream = true;
            feed (sc, 4.0f);
            ke->refreshForSnapshot();
            check (writePng (ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f), dir.getChildFile ("gui_scream_delta.png")), "scream + delta snapshot");
            proc.apvts.getParameter ("delta")->setValueNotifyingHost (0.0f);
        }
        // 3) user presets
        {
            const juce::String name = "Siren CI Test Preset";
            proc.apvts.getParameter ("ride")->setValueNotifyingHost (0.9f);
            check (proc.saveUserPreset (name), "save user preset");
            check (SirenProcessor::fileForPresetName (name).existsAsFile(), "preset file exists");
            proc.setCurrentProgram (0);
            check (proc.apvts.getRawParameterValue ("ride")->load() < 0.5f, "factory preset resets ride");
            check (proc.loadUserPreset (SirenProcessor::fileForPresetName (name)), "load user preset");
            check (proc.apvts.getRawParameterValue ("ride")->load() > 0.85f, "user preset restored ride");
            SirenProcessor::fileForPresetName (name).deleteFile();
        }
        // 4) every factory preset loads; state round trip
        for (int i = 0; i < proc.getNumPrograms(); ++i) proc.setCurrentProgram (i);
        proc.setCurrentProgram (1);
        juce::MemoryBlock mb; proc.getStateInformation (mb);
        SirenProcessor other; other.setStateInformation (mb.getData(), (int) mb.getSize());
        check (other.apvts.getRawParameterValue ("lowCut")->load() == proc.apvts.getRawParameterValue ("lowCut")->load()
               && other.getCurrentPresetName() == "Lead", "state round trip");
        ed.reset();
    }
    std::printf ("%s\n", failures == 0 ? "ALL PASSED" : "FAILED");
    return failures == 0 ? 0 : 1;
}
