// Director: Sentinel-inspired macro director, section energy curves, and semantic actions.
//
// Evaluates smoothly across real-time playback (MainWindow::tick) and offline rendering
// (chost-render) without destructively overwriting the user's base faders, sends, or plugin knobs.

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace chost {

using Uid = uint64_t;
struct Marker;
struct Track;

enum class MacroId : int {
    Energy = 0,
    Density,
    Bright,
    Space,
    Tension,
    Drive,
    Morph,
    Weight,
    Count = 8
};

constexpr int kMacroCount = static_cast<int>(MacroId::Count);

enum class EnergyShape : int {
    Hold = 0,
    Hit,
    Stairs,
    Arc,
    Late,
    Dip,
    Cut,
    Count = 7
};

enum class DirectorScale : int {
    Written = 0,
    Major,
    Minor,
    Pentatonic,
    Phrygian,
    Locrian,
    Count = 6
};

enum class BindingTarget : int {
    TrackVolume = 0,
    SendLevel = 1,
    PluginParam = 2
};

struct MacroRange {
    float start = 50.0f;
    float end = 50.0f;

    bool operator==(const MacroRange& o) const { return start == o.start && end == o.end; }
    bool operator!=(const MacroRange& o) const { return !(*this == o); }
};

struct DirectorTrackOverride {
    Uid track = 0;
    bool muted = false;
    float gainDb = 0.0f;

    bool operator==(const DirectorTrackOverride& o) const
    {
        return track == o.track && muted == o.muted && gainDb == o.gainDb;
    }
    bool operator!=(const DirectorTrackOverride& o) const { return !(*this == o); }
};

struct DirectorSection {
    double startSeconds = 0.0;
    std::string name;
    EnergyShape energyShape = EnergyShape::Hold;
    DirectorScale scaleMode = DirectorScale::Written;
    std::array<MacroRange, kMacroCount> macros;
    std::string directive;
    std::vector<DirectorTrackOverride> trackOverrides;

    DirectorSection();

    bool operator==(const DirectorSection& o) const;
    bool operator!=(const DirectorSection& o) const { return !(*this == o); }
};

struct MacroBinding {
    MacroId macro = MacroId::Energy;
    BindingTarget target = BindingTarget::TrackVolume;
    Uid track = 0;
    Uid targetUid = 0; // bus uid for SendLevel; plugin uid for PluginParam; 0 for TrackVolume
    uint32_t paramIndex = 0;
    std::string paramName;
    float minValue = -6.0f; // TrackVolume/SendLevel: dB offset at macro=0; PluginParam: param value at macro=0
    float maxValue = 2.0f;  // TrackVolume/SendLevel: dB offset at macro=100; PluginParam: param value at macro=100
    float baseValue = 0.0f; // PluginParam baseline captured before modulation
    bool inverted = false;

    bool operator==(const MacroBinding& o) const;
    bool operator!=(const MacroBinding& o) const { return !(*this == o); }
};

struct DirectorState {
    bool enabled = false;
    bool followPlayhead = true;
    int holdSection = 0;
    std::vector<DirectorSection> sections;
    std::vector<MacroBinding> bindings;

    bool operator==(const DirectorState& o) const;
    bool operator!=(const DirectorState& o) const { return !(*this == o); }
};

struct DirectorEval {
    int sectionIndex = -1;
    double sectionProgress = 0.0;
    std::array<float, kMacroCount> macros{};
    float energy = 50.0f;
};

const char* macroName(MacroId id);
bool parseMacro(const std::string& text, MacroId& out);

const char* shapeName(EnergyShape shape);
bool parseShape(const std::string& text, EnergyShape& out);

const char* scaleName(DirectorScale scale);
bool parseDirectorScale(const std::string& text, DirectorScale& out);

const char* targetName(BindingTarget target);
bool parseBindingTarget(const std::string& text, BindingTarget& out);

float evaluateEnergyShape(EnergyShape shape, float t, float startVal, float endVal);
DirectorEval evaluateDirectorState(const DirectorState& state, double seconds, double songDuration);

void syncDirectorSections(DirectorState& state, const std::vector<Marker>& markers);
bool applyDirectorAction(DirectorState& state, int sectionIndex, const std::string& action, bool wholeSong,
                         const std::vector<Track>& tracks);

} // namespace chost
