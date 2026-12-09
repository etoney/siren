// Factory presets (shared by the plugin and the offline tests).
#pragma once
#include <utility>
#include <vector>

namespace siren
{
struct Preset { const char* name; std::vector<std::pair<const char*, float>> values; };

// { id, value } pairs applied over the defaults. Input and output levels are never changed by a preset.
inline const std::vector<Preset>& factoryPresets()
{
    static const std::vector<Preset> p {
        { "Default", {} },
        { "Lead", { { "lowCut", 100 }, { "mud", 0.45f }, { "tameDepth", 0.5f }, { "deEss", 0.5f }, { "peaks", 0.5f }, { "ride", 0.5f },
                    { "presence", 1.5f }, { "air", 2 }, { "heat", 0.2f } } },
        { "Backing", { { "lowCut", 140 }, { "mud", 0.5f }, { "deEss", 0.65f }, { "peaks", 0.6f }, { "ride", 0.6f },
                       { "chest", -2 }, { "box", 2 }, { "presence", -1 }, { "air", 1.5f }, { "heat", 0.1f } } },
        { "Rap", { { "lowCut", 90 }, { "pops", 0.7f }, { "deEss", 0.55f }, { "peaks", 0.7f }, { "ride", 0.6f },
                   { "chest", 1 }, { "box", 2 }, { "presence", 2 }, { "air", 1 }, { "heat", 0.25f } } },
        { "Scream", { { "scream", 1 }, { "lowCut", 120 }, { "mud", 0.3f }, { "tameDepth", 0.35f }, { "deEss", 0.4f }, { "peaks", 0.7f },
                      { "ride", 0.4f }, { "box", 3 }, { "presence", 2 }, { "heat", 0.45f } } },
        { "Ballad", { { "lowCut", 80 }, { "deEss", 0.4f }, { "peaks", 0.3f }, { "ride", 0.5f }, { "presence", 1 }, { "air", 2.5f }, { "heat", 0.1f } } },
        { "Intimate", { { "lowCut", 110 }, { "pops", 0.8f }, { "mud", 0.6f }, { "deEss", 0.6f }, { "peaks", 0.4f }, { "ride", 0.6f },
                        { "chest", -1.5f }, { "air", 1.5f } } },
        { "Gentle Touch", { { "tameDepth", 0.3f }, { "mud", 0.25f }, { "deEss", 0.3f }, { "peaks", 0.25f }, { "ride", 0.25f }, { "heat", 0.05f } } },
    };
    return p;
}
} // namespace siren
