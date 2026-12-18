#include "Director.h"

#include "Session.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace chost {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string lowerAscii(std::string s)
{
    for (char& ch : s)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

float clampMacro(float v)
{
    return std::clamp(v, 0.0f, 100.0f);
}

void shiftMacro(MacroRange& r, float delta)
{
    r.start = clampMacro(r.start + delta);
    r.end = clampMacro(r.end + delta);
}

void setMacroConst(MacroRange& r, float v)
{
    r.start = r.end = clampMacro(v);
}

DirectorTrackOverride& ensureOverride(DirectorSection& sec, Uid trackUid)
{
    for (DirectorTrackOverride& ov : sec.trackOverrides)
        if (ov.track == trackUid)
            return ov;
    sec.trackOverrides.push_back({trackUid, false, 0.0f});
    return sec.trackOverrides.back();
}

bool roleMatches(const Track& t, std::initializer_list<const char*> keywords)
{
    const std::string role = lowerAscii(t.role);
    const std::string name = lowerAscii(t.name);
    for (const char* kw : keywords)
    {
        if (role == kw || role.find(kw) != std::string::npos || name.find(kw) != std::string::npos)
            return true;
    }
    return false;
}

bool isSecondaryTrack(const Track& t)
{
    if (t.kind == TrackKind::Bus)
        return false;
    return roleMatches(t, {"pad", "strings", "backing", "guitar", "hh", "hihat", "hi-hat", "ride", "crash", "cymbal", "other"});
}

bool isDrumTrack(const Track& t)
{
    if (t.kind == TrackKind::Bus)
        return false;
    return roleMatches(t, {"drums", "drum", "kick", "snare", "toms", "tom", "hh", "hihat", "ride", "crash", "perc"});
}

bool isCoreTrack(const Track& t)
{
    if (t.kind == TrackKind::Bus)
        return true;
    return roleMatches(t, {"lead", "vocal", "vocals", "piano", "keys", "bass", "主唱", "人声", "钢琴", "贝斯"});
}

} // namespace

DirectorSection::DirectorSection()
{
    macros[static_cast<size_t>(MacroId::Energy)] = {70.0f, 70.0f};
    macros[static_cast<size_t>(MacroId::Density)] = {60.0f, 60.0f};
    macros[static_cast<size_t>(MacroId::Bright)] = {55.0f, 55.0f};
    macros[static_cast<size_t>(MacroId::Space)] = {40.0f, 40.0f};
    macros[static_cast<size_t>(MacroId::Tension)] = {20.0f, 20.0f};
    macros[static_cast<size_t>(MacroId::Drive)] = {35.0f, 35.0f};
    macros[static_cast<size_t>(MacroId::Morph)] = {30.0f, 30.0f};
    macros[static_cast<size_t>(MacroId::Weight)] = {60.0f, 60.0f};
}

bool DirectorSection::operator==(const DirectorSection& o) const
{
    return startSeconds == o.startSeconds && name == o.name && energyShape == o.energyShape && scaleMode == o.scaleMode
           && macros == o.macros && directive == o.directive && trackOverrides == o.trackOverrides;
}

bool MacroBinding::operator==(const MacroBinding& o) const
{
    return macro == o.macro && target == o.target && track == o.track && targetUid == o.targetUid
           && paramIndex == o.paramIndex && paramName == o.paramName && minValue == o.minValue
           && maxValue == o.maxValue && baseValue == o.baseValue && inverted == o.inverted;
}

bool DirectorState::operator==(const DirectorState& o) const
{
    return enabled == o.enabled && followPlayhead == o.followPlayhead && holdSection == o.holdSection
           && sections == o.sections && bindings == o.bindings;
}

const char* macroName(MacroId id)
{
    switch (id)
    {
    case MacroId::Energy: return "energy";
    case MacroId::Density: return "density";
    case MacroId::Bright: return "bright";
    case MacroId::Space: return "space";
    case MacroId::Tension: return "tension";
    case MacroId::Drive: return "drive";
    case MacroId::Morph: return "morph";
    case MacroId::Weight: return "weight";
    case MacroId::Count: break;
    }
    return "energy";
}

bool parseMacro(const std::string& text, MacroId& out)
{
    const std::string s = lowerAscii(text);
    for (int i = 0; i < kMacroCount; ++i)
    {
        const auto m = static_cast<MacroId>(i);
        if (s == macroName(m))
        {
            out = m;
            return true;
        }
    }
    return false;
}

const char* shapeName(EnergyShape shape)
{
    switch (shape)
    {
    case EnergyShape::Hold: return "hold";
    case EnergyShape::Hit: return "hit";
    case EnergyShape::Stairs: return "stairs";
    case EnergyShape::Arc: return "arc";
    case EnergyShape::Late: return "late";
    case EnergyShape::Dip: return "dip";
    case EnergyShape::Cut: return "cut";
    case EnergyShape::Count: break;
    }
    return "hold";
}

bool parseShape(const std::string& text, EnergyShape& out)
{
    const std::string s = lowerAscii(text);
    for (int i = 0; i < static_cast<int>(EnergyShape::Count); ++i)
    {
        const auto sh = static_cast<EnergyShape>(i);
        if (s == shapeName(sh))
        {
            out = sh;
            return true;
        }
    }
    return false;
}

const char* scaleName(DirectorScale scale)
{
    switch (scale)
    {
    case DirectorScale::Written: return "written";
    case DirectorScale::Major: return "major";
    case DirectorScale::Minor: return "minor";
    case DirectorScale::Pentatonic: return "pentatonic";
    case DirectorScale::Phrygian: return "phrygian";
    case DirectorScale::Locrian: return "locrian";
    case DirectorScale::Count: break;
    }
    return "written";
}

bool parseDirectorScale(const std::string& text, DirectorScale& out)
{
    const std::string s = lowerAscii(text);
    for (int i = 0; i < static_cast<int>(DirectorScale::Count); ++i)
    {
        const auto sc = static_cast<DirectorScale>(i);
        if (s == scaleName(sc))
        {
            out = sc;
            return true;
        }
    }
    return false;
}

const char* targetName(BindingTarget target)
{
    switch (target)
    {
    case BindingTarget::TrackVolume: return "track_volume";
    case BindingTarget::SendLevel: return "send_level";
    case BindingTarget::PluginParam: return "plugin_param";
    }
    return "track_volume";
}

bool parseBindingTarget(const std::string& text, BindingTarget& out)
{
    const std::string s = lowerAscii(text);
    if (s == "track_volume")
    {
        out = BindingTarget::TrackVolume;
        return true;
    }
    if (s == "send_level")
    {
        out = BindingTarget::SendLevel;
        return true;
    }
    if (s == "plugin_param")
    {
        out = BindingTarget::PluginParam;
        return true;
    }
    return false;
}

float evaluateEnergyShape(EnergyShape shape, float t, float startVal, float endVal)
{
    t = std::clamp(t, 0.0f, 1.0f);
    startVal = clampMacro(startVal);
    endVal = clampMacro(endVal);
    const float lin = startVal + (endVal - startVal) * t;

    switch (shape)
    {
    case EnergyShape::Hold:
        return clampMacro(lin);
    case EnergyShape::Hit:
    {
        const float easeOut = startVal + (endVal - startVal) * (1.0f - std::exp(-4.0f * t));
        const float accent = 15.0f * std::exp(-6.0f * t);
        return clampMacro(easeOut + accent);
    }
    case EnergyShape::Stairs:
    {
        const float step = std::min(1.0f, std::floor(t * 4.0f) / 3.0f);
        return clampMacro(startVal + (endVal - startVal) * step);
    }
    case EnergyShape::Arc:
    {
        const float bell = 18.0f * 4.0f * t * (1.0f - t);
        return clampMacro(lin + bell);
    }
    case EnergyShape::Late:
    {
        const float q = t * t;
        return clampMacro(startVal + (endVal - startVal) * q);
    }
    case EnergyShape::Dip:
    {
        const float dip = 25.0f * static_cast<float>(std::sin(kPi * t));
        return clampMacro(lin - dip);
    }
    case EnergyShape::Cut:
    {
        if (t < 0.1f)
            return clampMacro(startVal);
        return clampMacro(std::min(startVal, endVal) * 0.45f);
    }
    case EnergyShape::Count:
        break;
    }
    return clampMacro(lin);
}

DirectorEval evaluateDirectorState(const DirectorState& state, double seconds, double songDuration)
{
    DirectorEval out;
    if (state.sections.empty())
    {
        DirectorSection def;
        for (int i = 0; i < kMacroCount; ++i)
            out.macros[static_cast<size_t>(i)] = def.macros[static_cast<size_t>(i)].start;
        out.energy = out.macros[static_cast<size_t>(MacroId::Energy)];
        return out;
    }

    int idx = 0;
    if (!state.followPlayhead)
    {
        idx = std::clamp(state.holdSection, 0, static_cast<int>(state.sections.size()) - 1);
        out.sectionProgress = 0.5;
    }
    else
    {
        for (int i = 0; i < static_cast<int>(state.sections.size()); ++i)
        {
            if (state.sections[static_cast<size_t>(i)].startSeconds <= seconds + 1e-6)
                idx = i;
            else
                break;
        }
        const double start = state.sections[static_cast<size_t>(idx)].startSeconds;
        const double end = (idx + 1 < static_cast<int>(state.sections.size()))
                               ? state.sections[static_cast<size_t>(idx + 1)].startSeconds
                               : std::max(songDuration, start + 8.0);
        const double span = std::max(0.05, end - start);
        out.sectionProgress = std::clamp((seconds - start) / span, 0.0, 1.0);
    }

    out.sectionIndex = idx;
    const DirectorSection& sec = state.sections[static_cast<size_t>(idx)];
    const float t = static_cast<float>(out.sectionProgress);
    for (int i = 0; i < kMacroCount; ++i)
    {
        const MacroRange& r = sec.macros[static_cast<size_t>(i)];
        if (i == static_cast<int>(MacroId::Energy))
            out.macros[static_cast<size_t>(i)] = evaluateEnergyShape(sec.energyShape, t, r.start, r.end);
        else
            out.macros[static_cast<size_t>(i)] = clampMacro(r.start + (r.end - r.start) * t);
    }
    out.energy = out.macros[static_cast<size_t>(MacroId::Energy)];
    return out;
}

void syncDirectorSections(DirectorState& state, const std::vector<Marker>& markers)
{
    if (markers.empty())
    {
        if (state.sections.empty())
        {
            DirectorSection sec;
            sec.startSeconds = 0.0;
            sec.name = "全曲";
            state.sections.push_back(sec);
        }
        return;
    }

    std::vector<Marker> sorted = markers;
    std::stable_sort(sorted.begin(), sorted.end(), [](const Marker& a, const Marker& b) {
        return a.seconds < b.seconds;
    });

    const std::vector<DirectorSection> previous = state.sections;
    std::vector<bool> used(previous.size(), false);
    std::vector<DirectorSection> next;
    next.reserve(sorted.size());

    for (size_t i = 0; i < sorted.size(); ++i)
    {
        const Marker& m = sorted[i];
        int match = -1;
        for (size_t j = 0; j < previous.size(); ++j)
        {
            if (!used[j] && previous[j].name == m.name)
            {
                match = static_cast<int>(j);
                break;
            }
        }
        if (match < 0 && i < previous.size() && !used[i])
            match = static_cast<int>(i);

        DirectorSection sec = (match >= 0) ? previous[static_cast<size_t>(match)] : DirectorSection();
        if (match >= 0)
            used[static_cast<size_t>(match)] = true;
        sec.startSeconds = std::max(0.0, m.seconds);
        sec.name = m.name.empty() ? ("段落 " + std::to_string(i + 1)) : m.name;
        next.push_back(std::move(sec));
    }

    state.sections = std::move(next);
    if (state.holdSection >= static_cast<int>(state.sections.size()))
        state.holdSection = std::max(0, static_cast<int>(state.sections.size()) - 1);
}

bool applyDirectorAction(DirectorState& state, int sectionIndex, const std::string& action, bool wholeSong,
                         const std::vector<Track>& tracks)
{
    if (state.sections.empty())
    {
        DirectorSection def;
        def.name = "全曲";
        state.sections.push_back(def);
    }

    const std::string act = lowerAscii(action);
    enum class Act {
        PlusEnergy, MinusEnergy, Harder, Softer, Darker, Brighter,
        Denser, Sparser, Build, Break, Fill, Strip
    };
    Act kind;
    if (act == "+energy") kind = Act::PlusEnergy;
    else if (act == "-energy") kind = Act::MinusEnergy;
    else if (act == "harder") kind = Act::Harder;
    else if (act == "softer") kind = Act::Softer;
    else if (act == "darker") kind = Act::Darker;
    else if (act == "brighter") kind = Act::Brighter;
    else if (act == "denser") kind = Act::Denser;
    else if (act == "sparser") kind = Act::Sparser;
    else if (act == "build") kind = Act::Build;
    else if (act == "break") kind = Act::Break;
    else if (act == "fill") kind = Act::Fill;
    else if (act == "strip") kind = Act::Strip;
    else return false;

    const int begin = wholeSong ? 0 : std::clamp(sectionIndex, 0, static_cast<int>(state.sections.size()) - 1);
    const int end = wholeSong ? static_cast<int>(state.sections.size()) : begin + 1;

    for (int i = begin; i < end; ++i)
    {
        DirectorSection& sec = state.sections[static_cast<size_t>(i)];
        auto& energy = sec.macros[static_cast<size_t>(MacroId::Energy)];
        auto& density = sec.macros[static_cast<size_t>(MacroId::Density)];
        auto& bright = sec.macros[static_cast<size_t>(MacroId::Bright)];
        auto& space = sec.macros[static_cast<size_t>(MacroId::Space)];
        auto& tension = sec.macros[static_cast<size_t>(MacroId::Tension)];
        auto& drive = sec.macros[static_cast<size_t>(MacroId::Drive)];
        auto& weight = sec.macros[static_cast<size_t>(MacroId::Weight)];

        switch (kind)
        {
        case Act::PlusEnergy:
            shiftMacro(energy, 12.0f);
            break;
        case Act::MinusEnergy:
            shiftMacro(energy, -12.0f);
            break;
        case Act::Harder:
            shiftMacro(drive, 15.0f);
            shiftMacro(weight, 10.0f);
            shiftMacro(energy, 8.0f);
            break;
        case Act::Softer:
            shiftMacro(drive, -15.0f);
            shiftMacro(weight, -10.0f);
            shiftMacro(energy, -8.0f);
            break;
        case Act::Darker:
            shiftMacro(bright, -18.0f);
            shiftMacro(space, 8.0f);
            break;
        case Act::Brighter:
            shiftMacro(bright, 18.0f);
            shiftMacro(space, -8.0f);
            break;
        case Act::Denser:
            shiftMacro(density, 20.0f);
            for (const Track& t : tracks)
                if (isSecondaryTrack(t))
                    ensureOverride(sec, t.uid).muted = false;
            break;
        case Act::Sparser:
            shiftMacro(density, -20.0f);
            for (const Track& t : tracks)
                if (isSecondaryTrack(t))
                    ensureOverride(sec, t.uid).muted = true;
            break;
        case Act::Build:
            sec.energyShape = EnergyShape::Stairs;
            tension = {25.0f, 85.0f};
            bright.end = clampMacro(bright.start + 15.0f);
            energy.end = clampMacro(energy.start + 20.0f);
            break;
        case Act::Break:
            sec.energyShape = EnergyShape::Dip;
            shiftMacro(space, 25.0f);
            shiftMacro(energy, -25.0f);
            for (const Track& t : tracks)
                if (isDrumTrack(t))
                    ensureOverride(sec, t.uid).muted = true;
            break;
        case Act::Strip:
            sec.energyShape = EnergyShape::Cut;
            setMacroConst(energy, 30.0f);
            setMacroConst(density, 25.0f);
            shiftMacro(space, 20.0f);
            for (const Track& t : tracks)
                if (!isCoreTrack(t))
                    ensureOverride(sec, t.uid).muted = true;
            break;
        case Act::Fill:
            sec.energyShape = EnergyShape::Late;
            tension = {40.0f, 95.0f};
            drive.end = clampMacro(drive.start + 20.0f);
            break;
        }
    }
    return true;
}

} // namespace chost
