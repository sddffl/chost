#include "Session.h"

#include "MidiFile.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace chost {

static const char* const kGainLabel = "audiogain_s"; // carla's internal stereo gain

Session::Session(HostEngine& host)
    : fHost(host)
{
}

bool Session::init()
{
    fTracks.clear();
    fUids.clear();
    fParkedTracks.clear();
    fParkedPlugins.clear();
    fTempo = 120.0;
    fHost.setTempo(fTempo);
    fKey.clear();
    fMarkers.clear();
    fDirector = DirectorState{};
    fLastDirectorEval = DirectorEval{};
    resetDirectorModulation(false);
    fClick = fClickInstrument = fClickGain = -1;
    fReady = false;
    fError.clear();
    if (!fHost.isRunning())
    {
        fError = "the audio engine is not running";
        return false;
    }
    if (!addFader("Stereo Out", fMaster))
        return false;
    fMasterVolume = 1.0f;
    fReady = true;
    reroute();
    return true;
}

bool Session::addFader(const std::string& name, uint& id)
{
    if (!fHost.addInternalPlugin(kGainLabel, name))
    {
        fError = fHost.lastError();
        return false;
    }
    id = fHost.pluginCount() - 1;
    registerAdded();
    return true;
}

void Session::registerAdded(bool atFront)
{
    // anything added behind the session's back gets a uid too, so the list stays parallel to carla's
    while (fUids.size() + 1 < fHost.pluginCount())
        fUids.push_back(fNextUid++);
    if (atFront)
        fUids.insert(fUids.begin(), fNextUid++);
    else
        fUids.push_back(fNextUid++);
}

Uid Session::uidOf(int id) const
{
    return id >= 0 && id < static_cast<int>(fUids.size()) ? fUids[static_cast<size_t>(id)] : 0;
}

int Session::idOf(Uid uid) const
{
    if (uid == 0)
        return -1;
    const auto it = std::find(fUids.begin(), fUids.end(), uid);
    return it == fUids.end() ? -1 : static_cast<int>(it - fUids.begin());
}

// carla renumbers every plugin after a removed one, the model follows
void Session::removePlugin(uint id)
{
    fHost.removePlugin(id);
    if (id < fUids.size())
        fUids.erase(fUids.begin() + id);
    auto shift = [id](uint& other) {
        if (other > id)
            --other;
    };
    auto shiftTrack = [&](Track& t) {
        for (int* optional : {&t.source, &t.instrument})
            if (*optional > static_cast<int>(id))
                --*optional;
        shift(t.fader);
        for (uint& insert : t.inserts)
            shift(insert);
        for (Send& send : t.sends)
            shift(send.gain);
    };
    shift(fMaster);
    for (int* click : {&fClick, &fClickInstrument, &fClickGain})
        if (*click > static_cast<int>(id))
            --*click;
    for (Track& t : fTracks)
        shiftTrack(t);
    for (Track& t : fParkedTracks)
        shiftTrack(t);
    for (uint& parked : fParkedPlugins)
        shift(parked);
}

int Session::addTrack(const std::string& name, TrackKind kind)
{
    if (!fReady)
        return -1;
    Track t;
    t.kind = kind;
    t.name = name;
    t.uid = fNextUid++;
    if (!addFader(name, t.fader))
        return -1;
    fTracks.push_back(t);
    reroute();
    return static_cast<int>(fTracks.size()) - 1;
}

int Session::duplicateTrack(int track, const std::string& name)
{
    if (!fReady || !valid(track) || fTracks[track].kind != TrackKind::Audio)
    {
        fError = "only an audio track can be duplicated";
        return -1;
    }
    const Track source = fTracks[track];
    Track t;
    t.kind = TrackKind::Audio;
    t.name = name;
    t.uid = fNextUid++;
    std::vector<uint> added; // every plugin made here, to take back on failure
    auto fail = [&](const std::string& why) {
        fError = why;
        std::sort(added.rbegin(), added.rend());
        for (uint id : added)
            removePlugin(id);
        reroute();
        return -1;
    };
    if (!addFader(name, t.fader))
        return fail(fError);
    added.push_back(t.fader);
    for (uint insert : source.inserts)
    {
        // a copy that sounds different would make the cut audible: all of them or nothing
        if (!fHost.clonePlugin(insert))
            return fail("could not copy the insert " + fHost.slot(insert).name + ": " + fHost.lastError());
        registerAdded();
        const uint id = fHost.pluginCount() - 1;
        added.push_back(id);
        fHost.setActive(id, fHost.slot(insert).active);
        t.inserts.push_back(id);
    }
    t.volume = source.volume;
    t.pan = source.pan;
    t.muted = source.muted;
    t.solo = source.solo;
    t.colour = source.colour;
    t.role = source.role;
    t.output = source.output;
    for (const Send& send : source.sends)
    {
        if (!addSendGain(t, send.bus, send.level))
            return fail(fError);
        added.push_back(t.sends.back().gain);
    }
    fTracks.insert(fTracks.begin() + track + 1, t);
    reroute();
    return track + 1;
}

bool Session::setTrackFile(int track, const std::string& path)
{
    if (!valid(track))
        return false;
    const bool ok = setPlayer(track, path);
    reroute();
    return ok;
}

bool Session::setPlayer(int track, const std::string& path)
{
    if (fTracks[track].source >= 0)
    {
        removePlugin(static_cast<uint>(fTracks[track].source));
        fTracks[track].source = -1;
        fTracks[track].file.clear();
    }
    if (path.empty())
        return true;
    const bool midi = fTracks[track].kind == TrackKind::Instrument;
    if (!(midi ? fHost.loadMidiFile(path) : fHost.loadAudioFile(path)))
    {
        fError = fHost.lastError();
        return false;
    }
    uint id = fHost.pluginCount() - 1;
    if (!isRouted() && !midi)
    {
        // the rack moved the player to the front, everything else moved down one
        id = 0;
        auto shift = [](Track& t) {
            for (int* optional : {&t.source, &t.instrument})
                if (*optional >= 0)
                    ++*optional;
            ++t.fader;
            for (uint& insert : t.inserts)
                ++insert;
            for (Send& send : t.sends)
                ++send.gain;
        };
        ++fMaster;
        for (Track& t : fTracks)
            shift(t);
        for (Track& t : fParkedTracks)
            shift(t);
        for (uint& parked : fParkedPlugins)
            ++parked;
        registerAdded(true);
    }
    else
        registerAdded();
    // the player follows the timeline once instead of looping
    if (const int loop = fHost.findParameter(id, "Loop Mode"); loop >= 0)
        fHost.setParameter(id, static_cast<uint32_t>(loop), 0.0f);

    fTracks[track].source = static_cast<int>(id);
    fTracks[track].file = path;
    matchProgram(track);
    return true;
}

// A sound font (or any instrument with MIDI programs) plays the instrument the MIDI file asks for, the
// General MIDI program of its first program change; plugins without programs, like most samplers, keep theirs.
void Session::matchProgram(int track)
{
    const Track& t = fTracks[track];
    if (t.kind != TrackKind::Instrument || t.instrument < 0 || t.file.empty())
        return;
    const std::vector<HostEngine::MidiProgram> programs = fHost.midiPrograms(static_cast<uint>(t.instrument));
    if (programs.empty())
        return;
    MidiClip clip;
    std::string error;
    if (!readMidiFile(t.file, clip, error) || clip.drums || clip.program < 0)
        return; // drums play on channel 10, which General MIDI synths keep for the drum kit
    for (size_t i = 0; i < programs.size(); ++i)
        if (programs[i].bank == 0 && programs[i].program == static_cast<uint32_t>(clip.program))
        {
            fHost.setMidiProgram(static_cast<uint>(t.instrument), static_cast<uint32_t>(i));
            return;
        }
}

bool Session::reloadMidiFile(int track, const std::string& path)
{
    if (!valid(track) || fTracks[track].kind != TrackKind::Instrument || fTracks[track].source < 0)
        return setTrackFile(track, path);
    fHost.setPlayerFile(static_cast<uint>(fTracks[track].source), path);
    fTracks[track].file = path;
    return true;
}

bool Session::setInstrument(int track, const std::string& spec)
{
    if (!valid(track) || fTracks[track].kind != TrackKind::Instrument)
        return false;
    if (fTracks[track].instrument >= 0)
    {
        if (fKeepRemoved)
            park(static_cast<uint>(fTracks[track].instrument));
        else
            removePlugin(static_cast<uint>(fTracks[track].instrument));
        fTracks[track].instrument = -1;
    }
    if (!fHost.addPlugin(spec))
    {
        fError = fHost.lastError();
        reroute();
        return false;
    }
    registerAdded();
    fTracks[track].instrument = static_cast<int>(fHost.pluginCount() - 1);
    fTracks[track].instrumentSpec = spec;
    matchProgram(track);
    reroute();
    return true;
}

void Session::setRole(int track, const std::string& role)
{
    if (valid(track))
        fTracks[track].role = role;
}

void Session::setColour(int track, uint32_t colour)
{
    if (valid(track))
        fTracks[track].colour = colour;
}

bool Session::removeTrack(int track)
{
    if (!valid(track))
        return false;
    if (fTracks[track].kind == TrackKind::Bus)
        dropSends(fTracks[track].uid);
    if (fKeepRemoved)
    {
        parkTrack(track);
        reroute();
        return true;
    }
    // remove from the highest id down so the remaining ids stay valid while we go
    std::vector<uint> ids = fTracks[track].inserts;
    ids.push_back(fTracks[track].fader);
    for (const Send& send : fTracks[track].sends)
        ids.push_back(send.gain);
    for (int optional : {fTracks[track].source, fTracks[track].instrument})
        if (optional >= 0)
            ids.push_back(static_cast<uint>(optional));
    std::sort(ids.rbegin(), ids.rend());
    fTracks.erase(fTracks.begin() + track);
    for (uint id : ids)
        removePlugin(id);
    reroute();
    return true;
}

void Session::renameTrack(int track, const std::string& name)
{
    if (valid(track))
        fTracks[track].name = name;
}

bool Session::moveTrack(int from, int to)
{
    if (!valid(from) || !valid(to))
        return false;
    const Track t = fTracks[from];
    fTracks.erase(fTracks.begin() + from);
    fTracks.insert(fTracks.begin() + to, t);
    return true;
}

int Session::trackOf(Uid uid) const
{
    for (size_t i = 0; i < fTracks.size(); ++i)
        if (uid != 0 && fTracks[i].uid == uid)
            return static_cast<int>(i);
    return -1;
}

bool Session::isBus(Uid uid) const
{
    const int i = trackOf(uid);
    return i >= 0 && fTracks[static_cast<size_t>(i)].kind == TrackKind::Bus;
}

bool Session::feeds(Uid from, Uid to) const
{
    if (from == to)
        return true;
    const int i = trackOf(from);
    if (i < 0)
        return false;
    const Track& t = fTracks[static_cast<size_t>(i)];
    if (t.output != 0 && feeds(t.output, to))
        return true;
    return std::any_of(t.sends.begin(), t.sends.end(), [&](const Send& send) { return feeds(send.bus, to); });
}

bool Session::setOutput(int track, Uid bus)
{
    if (!valid(track))
        return false;
    if (bus != 0 && (!isBus(bus) || feeds(bus, fTracks[track].uid)))
    {
        fError = isBus(bus) ? "a bus can't feed itself" : "not a bus";
        return false;
    }
    fTracks[track].output = bus;
    reroute();
    return true;
}

bool Session::addSendGain(Track& t, Uid bus, float level)
{
    Send send;
    send.bus = bus;
    send.level = level;
    if (!addFader(t.name + " send", send.gain))
        return false;
    t.sends.push_back(send);
    return true;
}

bool Session::setSend(int track, Uid bus, float level)
{
    if (!valid(track))
        return false;
    level = std::clamp(level, 0.0f, 1.27f);
    for (Send& send : fTracks[track].sends)
        if (send.bus == bus)
        {
            send.level = level;
            applyGains();
            return true;
        }
    if (!isBus(bus) || feeds(bus, fTracks[track].uid))
    {
        fError = isBus(bus) ? "a bus can't feed itself" : "not a bus";
        return false;
    }
    if (!addSendGain(fTracks[track], bus, level))
        return false;
    reroute();
    return true;
}

bool Session::removeSend(int track, Uid bus)
{
    if (!valid(track))
        return false;
    std::vector<Send>& sends = fTracks[track].sends;
    const auto it = std::find_if(sends.begin(), sends.end(), [bus](const Send& send) { return send.bus == bus; });
    if (it == sends.end())
        return false;
    const uint gain = it->gain;
    sends.erase(it);
    removePlugin(gain); // a send has no state of its own: undo makes a new one
    reroute();
    return true;
}

void Session::dropSends(Uid bus)
{
    std::vector<uint> gains;
    for (Track& t : fTracks)
    {
        if (t.output == bus)
            t.output = 0;
        for (size_t i = 0; i < t.sends.size();)
            if (t.sends[i].bus == bus)
            {
                gains.push_back(t.sends[i].gain);
                t.sends.erase(t.sends.begin() + static_cast<long>(i));
            }
            else
                ++i;
    }
    std::sort(gains.rbegin(), gains.rend());
    for (uint gain : gains)
        removePlugin(gain);
}

void Session::setFolded(int track, bool folded)
{
    if (valid(track))
        fTracks[track].folded = folded;
}

uint Session::inputOf(const Track& bus) const
{
    for (uint insert : bus.inserts)
        if (fHost.slot(insert).active)
            return insert;
    return bus.fader;
}

bool Session::addInsert(int track, const std::string& spec)
{
    if (!valid(track))
        return false;
    if (!fHost.addPlugin(spec))
    {
        fError = fHost.lastError();
        return false;
    }
    registerAdded();
    fTracks[track].inserts.push_back(fHost.pluginCount() - 1);
    reroute();
    return true;
}

bool Session::removeInsert(int track, int index)
{
    if (!valid(track) || index < 0 || index >= static_cast<int>(fTracks[track].inserts.size()))
        return false;
    const uint id = fTracks[track].inserts[index];
    fTracks[track].inserts.erase(fTracks[track].inserts.begin() + index);
    if (fKeepRemoved)
        park(id);
    else
        removePlugin(id);
    reroute();
    return true;
}

bool Session::moveInsert(int track, int index, int delta)
{
    if (!valid(track))
        return false;
    std::vector<uint>& inserts = fTracks[track].inserts;
    const int target = index + delta;
    if (index < 0 || target < 0 || index >= static_cast<int>(inserts.size()) || target >= static_cast<int>(inserts.size()))
        return false;
    // order lives in the wiring, the plugins themselves don't move
    std::swap(inserts[index], inserts[target]);
    reroute();
    return true;
}

void Session::setVolume(int track, float volume)
{
    if (!valid(track))
        return;
    fTracks[track].volume = volume;
    applyGains();
}

void Session::setPan(int track, float pan)
{
    if (!valid(track))
        return;
    fTracks[track].pan = std::clamp(pan, -1.0f, 1.0f);
    applyGains();
}

void Session::setMuted(int track, bool muted)
{
    if (!valid(track))
        return;
    fTracks[track].muted = muted;
    applyGains();
}

void Session::setSolo(int track, bool solo)
{
    if (!valid(track))
        return;
    fTracks[track].solo = solo;
    applyGains();
}

void Session::setMasterVolume(float volume)
{
    fMasterVolume = volume;
    applyGains();
}

void Session::applyGains()
{
    const bool anySolo = std::any_of(fTracks.begin(), fTracks.end(), [](const Track& t) { return t.solo; });
    // a soloed bus solos what feeds it (a group its tracks, an effect the tracks sending to it), as in
    // Cubase; buses themselves stay open, so a soloed track keeps its reverb
    std::vector<Uid> soloedBuses;
    for (const Track& t : fTracks)
        if (t.solo && t.kind == TrackKind::Bus)
            soloedBuses.push_back(t.uid);
    auto soloed = [&](const Track& t) {
        return t.solo || std::any_of(soloedBuses.begin(), soloedBuses.end(), [&](Uid bus) { return feeds(t.uid, bus); });
    };
    for (const Track& t : fTracks)
    {
        const bool dirMuted = fDirector.enabled && fTrackMuteMod.count(t.uid) ? fTrackMuteMod.at(t.uid) : false;
        const bool silent = t.muted || dirMuted || (anySolo && t.kind != TrackKind::Bus && !soloed(t));
        const float gainDb = fDirector.enabled && fTrackGainModDb.count(t.uid) ? fTrackGainModDb.at(t.uid) : 0.0f;
        const float gainScale = std::pow(10.0f, gainDb / 20.0f);
        const float effVolume = std::clamp(t.volume * gainScale, 0.0f, 1.27f);
        // Carla's stereo balance moves the far side over rather than dropping it; the gain keeps the power
        // of a centred (mono) part about the same wherever it's panned
        fHost.setVolume(t.fader, silent ? 0.0f : effVolume / std::sqrt(1.0f + t.pan * t.pan));
        fHost.setPan(t.fader, t.pan);
        for (const Send& send : t.sends)
        {
            const float sendDb = (fDirector.enabled && fSendGainModDb.count({t.uid, send.bus}))
                                     ? fSendGainModDb.at({t.uid, send.bus})
                                     : 0.0f;
            const float effSend = std::clamp(send.level * std::pow(10.0f, sendDb / 20.0f), 0.0f, 1.27f);
            fHost.setVolume(send.gain, effSend); // after the fader: a silent track sends nothing
        }
    }
    if (fReady)
        fHost.setVolume(fMaster, fMasterVolume);
    if (fClickGain >= 0)
        fHost.setVolume(static_cast<uint>(fClickGain), fClickOn ? fClickVolume : 0.0f);
}

bool Session::setClick(const std::string& midiPath, const std::string& instrumentSpec)
{
    if (!fReady || !isRouted())
    {
        fError = "the metronome needs an audio driver that mixes tracks";
        return false;
    }
    if (fClick >= 0)
    {
        fHost.setPlayerFile(static_cast<uint>(fClick), midiPath);
        return true;
    }
    if (!fHost.loadMidiFile(midiPath))
    {
        fError = fHost.lastError();
        return false;
    }
    registerAdded();
    const int player = static_cast<int>(fHost.pluginCount() - 1);
    if (!fHost.addPlugin(instrumentSpec))
    {
        fError = fHost.lastError();
        removePlugin(static_cast<uint>(player));
        return false;
    }
    registerAdded();
    const int instrument = static_cast<int>(fHost.pluginCount() - 1);
    uint gain = 0;
    if (!addFader("Metronome", gain))
    {
        removePlugin(static_cast<uint>(instrument));
        removePlugin(static_cast<uint>(player));
        return false;
    }
    fClick = player;
    fClickInstrument = instrument;
    fClickGain = static_cast<int>(gain);
    setClickOn(fClickOn);
    reroute();
    return true;
}

void Session::setClickOn(bool on)
{
    fClickOn = on;
    for (int id : {fClick, fClickInstrument})
        if (id >= 0)
            fHost.setActive(static_cast<uint>(id), on); // off: no work for the processor
    applyGains();
}

void Session::setClickVolume(float volume)
{
    fClickVolume = volume;
    applyGains();
}

void Session::reroute()
{
    if (fRoutingHeld > 0)
    {
        fRerouteWanted = true;
        return;
    }
    fRerouteWanted = false;
    if (!fReady || !isRouted())
    {
        applyGains();
        return;
    }
    fHost.refreshPatchbay();
    fHost.disconnectAll();

    for (const Track& t : fTracks)
    {
        std::vector<uint> chain;
        if (t.kind == TrackKind::Instrument)
        {
            // the MIDI player drives the instrument, the instrument's sound starts the audio chain
            if (t.instrument >= 0)
            {
                if (t.source >= 0)
                    fHost.connectMidi(static_cast<uint>(t.source), static_cast<uint>(t.instrument));
                chain.push_back(static_cast<uint>(t.instrument));
            }
        }
        else if (t.source >= 0)
        {
            chain.push_back(static_cast<uint>(t.source));
        }
        // a bypassed insert is wired around: carla doesn't process an inactive plugin at all
        for (uint insert : t.inserts)
            if (fHost.slot(insert).active)
                chain.push_back(insert);
        chain.push_back(t.fader);
        const int out = trackOf(t.output);
        chain.push_back(out >= 0 ? inputOf(fTracks[static_cast<size_t>(out)]) : fMaster);
        for (size_t i = 0; i + 1 < chain.size(); ++i)
            fHost.connect(chain[i], chain[i + 1]);
        for (const Send& send : t.sends)
        {
            const int bus = trackOf(send.bus);
            if (bus < 0)
                continue;
            fHost.connect(t.fader, send.gain);
            fHost.connect(send.gain, inputOf(fTracks[static_cast<size_t>(bus)]));
        }
    }
    fHost.connectToOutput(fMaster);
    if (fClick >= 0 && fClickInstrument >= 0 && fClickGain >= 0)
    {
        fHost.connectMidi(static_cast<uint>(fClick), static_cast<uint>(fClickInstrument));
        fHost.connect(static_cast<uint>(fClickInstrument), static_cast<uint>(fClickGain));
        fHost.connectToOutput(static_cast<uint>(fClickGain));
    }
    applyGains();
}

// ---------------------------------------------------------------------------------------------------------------------
// files
//
//   chost-session 1
//   carla <file name of the .carxp, next to this file>
//   master <id> <volume>
//   tempo <bpm>
//   rate <Hz>                    the engine's, the rate the players' files were prepared at
//   key <tonic> <major|minor>    once known
//   marker <seconds> <name>      any number, in time order
//   track <source> <fader> <volume> <muted> <solo> <insert count> <inserts...>
//   name <track name>
//   file <audio or MIDI file path>
//   instrument <id>              only on instrument tracks, -1 without an instrument
//   role <stem id>               optional
//   pan <-1 .. 1>                optional, 0 when missing
//   bus                          a bus (group or effect return) instead of an audio track
//   output <track>               the bus the fader feeds, by its index in the file; else the master
//   send <track> <level> <id>    a send to a bus, its level and gain plugin
//   folded                       a bus whose tracks are hidden in the arrangement

void Session::setMarkers(std::vector<Marker> markers)
{
    for (Marker& m : markers)
        m.seconds = std::max(0.0, m.seconds);
    std::stable_sort(markers.begin(), markers.end(), [](const Marker& a, const Marker& b) { return a.seconds < b.seconds; });
    fMarkers = markers;
    if (!fDirector.sections.empty() || !fMarkers.empty())
        syncDirectorSections(fDirector, fMarkers);
}

void Session::setDirector(const DirectorState& state)
{
    const bool wasEnabled = fDirector.enabled;
    fDirector = state;
    if (!fDirector.enabled && (wasEnabled || fDirectorApplied))
        resetDirectorModulation(true);
}

void Session::syncDirectorFromMarkers()
{
    syncDirectorSections(fDirector, fMarkers);
}

void Session::resetDirectorModulation(bool restorePluginParams)
{
    if (restorePluginParams && fReady)
    {
        for (const MacroBinding& b : fDirector.bindings)
        {
            if (b.target != BindingTarget::PluginParam || b.targetUid == 0)
                continue;
            const int id = idOf(b.targetUid);
            if (id >= 0)
                fHost.setParameter(static_cast<uint>(id), b.paramIndex, b.baseValue);
        }
    }
    fTrackGainModDb.clear();
    fTrackMuteMod.clear();
    fSendGainModDb.clear();
    fAppliedPluginParams.clear();
    fDirectorApplied = false;
    if (restorePluginParams && fReady)
        applyGains();
}

int Session::autoBindDirectorMacros()
{
    auto lowerStr = [](std::string s) {
        for (char& ch : s)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    };
    auto containsAny = [&](const std::string& hay, std::initializer_list<const char*> needles) {
        for (const char* n : needles)
            if (hay.find(n) != std::string::npos)
                return true;
        return false;
    };
    auto hasBinding = [&](MacroId macro, BindingTarget target, Uid track, Uid targetUid, uint32_t paramIndex) {
        for (const MacroBinding& b : fDirector.bindings)
            if (b.macro == macro && b.target == target && b.track == track && b.targetUid == targetUid && b.paramIndex == paramIndex)
                return true;
        return false;
    };

    int added = 0;
    for (const Track& t : fTracks)
    {
        if (t.kind != TrackKind::Bus)
        {
            const std::string roleName = lowerStr(t.role + " " + t.name);
            const bool isVocal = containsAny(roleName, {"lead", "vocal", "vocals", "主唱", "人声"});
            const bool isLow = containsAny(roleName, {"bass", "kick", "drums", "drum", "贝斯", "底鼓", "鼓"});

            if (!hasBinding(MacroId::Energy, BindingTarget::TrackVolume, t.uid, 0, 0))
            {
                MacroBinding b;
                b.macro = MacroId::Energy;
                b.target = BindingTarget::TrackVolume;
                b.track = t.uid;
                b.minValue = isVocal ? -2.0f : -4.0f;
                b.maxValue = isVocal ? 1.0f : 2.0f;
                fDirector.bindings.push_back(b);
                ++added;
            }
            if (isLow && !hasBinding(MacroId::Weight, BindingTarget::TrackVolume, t.uid, 0, 0))
            {
                MacroBinding b;
                b.macro = MacroId::Weight;
                b.target = BindingTarget::TrackVolume;
                b.track = t.uid;
                b.minValue = -4.0f;
                b.maxValue = 3.0f;
                fDirector.bindings.push_back(b);
                ++added;
            }
        }

        for (const Send& send : t.sends)
        {
            if (!hasBinding(MacroId::Space, BindingTarget::SendLevel, t.uid, send.bus, 0))
            {
                MacroBinding b;
                b.macro = MacroId::Space;
                b.target = BindingTarget::SendLevel;
                b.track = t.uid;
                b.targetUid = send.bus;
                b.minValue = -14.0f;
                b.maxValue = 4.0f;
                fDirector.bindings.push_back(b);
                ++added;
            }
        }

        std::vector<uint> plugins = t.inserts;
        if (t.kind == TrackKind::Instrument && t.instrument >= 0)
            plugins.push_back(static_cast<uint>(t.instrument));

        for (uint id : plugins)
        {
            const RackSlot slot = fHost.slot(id);
            if (slot.label == kGainLabel)
                continue;
            const Uid pUid = uidOf(static_cast<int>(id));
            if (pUid == 0)
                continue;
            const std::string slotText = lowerStr(slot.name);
            const bool isFxVerb = containsAny(slotText, {"reverb", "verb", "delay", "echo", "pro-r", "valhalla", "混响", "延迟"});
            const std::vector<ParamInfo> params = fHost.parameters(id);

            bool boundSpace = false, boundBright = false, boundDrive = false, boundMorph = false;
            for (const ParamInfo& p : params)
            {
                if (p.isOutput || p.isBoolean || p.max <= p.min)
                    continue;
                const std::string pName = lowerStr(p.name);
                if (containsAny(pName, {"ceiling", "threshold", "input", "output", "bypass", "active", "enable"}))
                    continue;

                MacroId picked = MacroId::Energy;
                bool matched = false;
                if (!boundSpace && ((isFxVerb && containsAny(pName, {"mix", "wet", "decay", "space", "size", "time"}))
                                    || containsAny(pName, {"wet", "reverb", "space"})))
                {
                    picked = MacroId::Space;
                    matched = true;
                    boundSpace = true;
                }
                else if (!boundBright && containsAny(pName, {"bright", "air", "high", "cutoff", "presence", "shelf", "tone"}))
                {
                    picked = MacroId::Bright;
                    matched = true;
                    boundBright = true;
                }
                else if (!boundDrive && containsAny(pName, {"drive", "sat", "warm", "punch", "grit", "dist"}))
                {
                    picked = MacroId::Drive;
                    matched = true;
                    boundDrive = true;
                }
                else if (!boundMorph && containsAny(pName, {"morph", "mod", "rate", "depth", "resonance", "width", "feedback"}))
                {
                    picked = MacroId::Morph;
                    matched = true;
                    boundMorph = true;
                }

                if (matched && !hasBinding(picked, BindingTarget::PluginParam, t.uid, pUid, p.index))
                {
                    const float base = std::clamp(fHost.parameterValue(id, p.index), p.min, p.max);
                    const float low = std::clamp(p.min + (base - p.min) * 0.4f, p.min, p.max);
                    const float high = std::clamp(base + (p.max - base) * 0.6f, p.min, p.max);
                    if (high - low < 1e-4f)
                        continue;
                    MacroBinding b;
                    b.macro = picked;
                    b.target = BindingTarget::PluginParam;
                    b.track = t.uid;
                    b.targetUid = pUid;
                    b.paramIndex = p.index;
                    b.paramName = p.name;
                    b.minValue = low;
                    b.maxValue = high;
                    b.baseValue = base;
                    fDirector.bindings.push_back(b);
                    ++added;
                }
            }
        }
    }
    return added;
}

DirectorEval Session::evaluateDirector(double seconds, double songDuration)
{
    if (!fDirector.enabled)
    {
        if (fDirectorApplied)
            resetDirectorModulation(true);
        fLastDirectorEval = evaluateDirectorState(fDirector, seconds, songDuration);
        return fLastDirectorEval;
    }

    const DirectorEval eval = evaluateDirectorState(fDirector, seconds, songDuration);
    fLastDirectorEval = eval;

    std::map<Uid, float> nextTrackGain;
    std::map<Uid, bool> nextTrackMute;
    std::map<std::pair<Uid, Uid>, float> nextSendGain;

    if (eval.sectionIndex >= 0 && eval.sectionIndex < static_cast<int>(fDirector.sections.size()))
    {
        const DirectorSection& sec = fDirector.sections[static_cast<size_t>(eval.sectionIndex)];
        for (const DirectorTrackOverride& ov : sec.trackOverrides)
        {
            if (ov.muted)
                nextTrackMute[ov.track] = true;
            if (std::fabs(ov.gainDb) > 1e-5f)
                nextTrackGain[ov.track] += ov.gainDb;
        }
    }

    std::map<std::pair<uint, uint32_t>, float> nextPluginParams;
    for (const MacroBinding& b : fDirector.bindings)
    {
        float norm = std::clamp(eval.macros[static_cast<size_t>(b.macro)] / 100.0f, 0.0f, 1.0f);
        if (b.inverted)
            norm = 1.0f - norm;
        const float val = b.minValue + (b.maxValue - b.minValue) * norm;

        switch (b.target)
        {
        case BindingTarget::TrackVolume:
            nextTrackGain[b.track] += val;
            break;
        case BindingTarget::SendLevel:
            nextSendGain[{b.track, b.targetUid}] += val;
            break;
        case BindingTarget::PluginParam:
        {
            const int id = idOf(b.targetUid);
            if (id >= 0)
                nextPluginParams[{static_cast<uint>(id), b.paramIndex}] = val;
            break;
        }
        }
    }

    auto mapChanged = [](const auto& a, const auto& b) {
        if (a.size() != b.size())
            return true;
        for (const auto& [k, v] : a)
        {
            const auto it = b.find(k);
            if (it == b.end() || std::fabs(it->second - v) > 1e-4f)
                return true;
        }
        return false;
    };

    const bool gainsChanged = !fDirectorApplied || (nextTrackMute != fTrackMuteMod)
                              || mapChanged(nextTrackGain, fTrackGainModDb)
                              || mapChanged(nextSendGain, fSendGainModDb);

    fTrackGainModDb = std::move(nextTrackGain);
    fTrackMuteMod = std::move(nextTrackMute);
    fSendGainModDb = std::move(nextSendGain);

    if (gainsChanged && fReady)
        applyGains();

    if (fReady)
    {
        for (const auto& [key, val] : nextPluginParams)
        {
            const auto prev = fAppliedPluginParams.find(key);
            if (!fDirectorApplied || prev == fAppliedPluginParams.end() || std::fabs(prev->second - val) > 1e-4f)
            {
                fHost.setParameter(key.first, key.second, val);
                fAppliedPluginParams[key] = val;
            }
        }
    }

    fDirectorApplied = true;
    return eval;
}

void Session::setTempo(double bpm)
{
    fTempo = bpm >= 20.0 && bpm <= 400.0 ? bpm : 120.0;
    fHost.setTempo(fTempo); // tempo-synced plugins follow; a session's bars are 4/4
}

bool Session::save(const std::string& path)
{
    const fs::path sessionPath = fs::u8path(path);
    fs::path carlaPath = sessionPath;
    carlaPath.replace_extension(".carxp");

    if (!fHost.saveProject(carlaPath.u8string()))
    {
        fError = fHost.lastError();
        return false;
    }

    std::ofstream out(sessionPath);
    if (!out)
    {
        fError = "could not write " + path;
        return false;
    }
    out << "chost-session 1\n";
    out << "carla " << carlaPath.filename().u8string() << "\n";
    out << "master " << fMaster << " " << fMasterVolume << "\n";
    out << "tempo " << fTempo << "\n";
    out << "rate " << static_cast<long>(fHost.sampleRate()) << "\n";
    if (!fKey.empty())
        out << "key " << fKey << "\n";
    for (const Marker& m : fMarkers)
        out << "marker " << m.seconds << " " << m.name << "\n";
    for (const Track& t : fTracks)
    {
        out << "track " << t.source << " " << t.fader << " " << t.volume << " " << t.muted << " " << t.solo << " "
            << t.inserts.size();
        for (uint id : t.inserts)
            out << " " << id;
        out << "\nname " << t.name << "\nfile " << t.file << "\n";
        if (t.kind == TrackKind::Instrument)
            out << "instrument " << t.instrument << "\n";
        if (!t.role.empty())
            out << "role " << t.role << "\n";
        if (t.pan != 0.0f)
            out << "pan " << t.pan << "\n";
        if (!t.instrumentSpec.empty())
            out << "instrument-spec " << t.instrumentSpec << "\n";
        if (t.colour)
            out << "colour " << t.colour << "\n";
        if (t.kind == TrackKind::Bus)
            out << "bus\n";
        if (trackOf(t.output) >= 0)
            out << "output " << trackOf(t.output) << "\n";
        for (const Send& send : t.sends)
            if (trackOf(send.bus) >= 0)
                out << "send " << trackOf(send.bus) << " " << send.level << " " << send.gain << "\n";
        if (t.folded)
            out << "folded\n";
    }
    if (fDirector.enabled || !fDirector.followPlayhead || fDirector.holdSection != 0
        || !fDirector.sections.empty() || !fDirector.bindings.empty())
    {
        auto escapeNote = [](std::string s) {
            std::string outStr;
            outStr.reserve(s.size());
            for (char ch : s)
            {
                if (ch == '\\') outStr += "\\\\";
                else if (ch == '\n') outStr += "\\n";
                else if (ch == '\r') outStr += "\\r";
                else outStr += ch;
            }
            return outStr;
        };
        out << "director-state " << (fDirector.enabled ? 1 : 0) << " "
            << (fDirector.followPlayhead ? 1 : 0) << " " << fDirector.holdSection << "\n";
        for (const DirectorSection& sec : fDirector.sections)
        {
            out << "director-section " << sec.startSeconds << " "
                << static_cast<int>(sec.energyShape) << " "
                << static_cast<int>(sec.scaleMode);
            for (const MacroRange& r : sec.macros)
                out << " " << r.start << " " << r.end;
            out << "\n";
            out << "director-section-name " << sec.name << "\n";
            if (!sec.directive.empty())
                out << "director-section-note " << escapeNote(sec.directive) << "\n";
            for (const DirectorTrackOverride& ov : sec.trackOverrides)
            {
                const int idx = trackOf(ov.track);
                if (idx >= 0)
                    out << "director-section-track " << idx << " " << (ov.muted ? 1 : 0) << " " << ov.gainDb << "\n";
            }
        }
        for (const MacroBinding& b : fDirector.bindings)
        {
            const int tIdx = trackOf(b.track);
            if (tIdx < 0)
                continue;
            const Track& tr = fTracks[static_cast<size_t>(tIdx)];
            int subIdx = 0;
            bool ok = true;
            if (b.target == BindingTarget::SendLevel)
            {
                subIdx = trackOf(b.targetUid);
                ok = subIdx >= 0;
            }
            else if (b.target == BindingTarget::PluginParam)
            {
                const int pid = idOf(b.targetUid);
                if (pid < 0)
                {
                    ok = false;
                }
                else if (tr.kind == TrackKind::Instrument && tr.instrument == pid)
                {
                    subIdx = -1;
                }
                else
                {
                    const auto it = std::find(tr.inserts.begin(), tr.inserts.end(), static_cast<uint>(pid));
                    if (it == tr.inserts.end())
                        ok = false;
                    else
                        subIdx = static_cast<int>(it - tr.inserts.begin());
                }
            }
            if (!ok)
                continue;
            out << "director-binding " << static_cast<int>(b.macro) << " "
                << static_cast<int>(b.target) << " " << tIdx << " " << subIdx << " "
                << b.paramIndex << " " << b.minValue << " " << b.maxValue << " "
                << b.baseValue << " " << (b.inverted ? 1 : 0) << " " << b.paramName << "\n";
        }
    }
    return static_cast<bool>(out);
}

bool Session::load(const std::string& path)
{
    std::ifstream in(fs::u8path(path));
    std::string line;
    if (!in || !std::getline(in, line) || line != "chost-session 1")
    {
        fError = "not a chost session: " + path;
        return false;
    }

    std::vector<Track> tracks;
    uint master = 0;
    float masterVolume = 1.0f;
    std::string carlaFile;
    double tempo = 120.0;
    std::string songKey;
    std::vector<Marker> markers;
    struct Links {
        int output = -1;
        std::vector<std::pair<int, Send>> sends; // to a track index
    };
    std::vector<Links> links;
    struct PendingOverride { int trackIdx = -1; bool muted = false; float gainDb = 0.0f; };
    struct PendingSection {
        DirectorSection sec;
        std::vector<PendingOverride> overrides;
    };
    struct PendingBinding {
        int macro = 0;
        int target = 0;
        int trackIdx = -1;
        int subIdx = 0;
        uint32_t paramIndex = 0;
        float minVal = 0.0f;
        float maxVal = 1.0f;
        float baseVal = 0.0f;
        int inverted = 0;
        std::string paramName;
    };
    DirectorState loadedDirector;
    bool hasDirectorData = false;
    std::vector<PendingSection> pendingSections;
    std::vector<PendingBinding> pendingBindings;
    auto unescapeNote = [](const std::string& s) {
        std::string res;
        res.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] == '\\' && i + 1 < s.size())
            {
                if (s[i + 1] == 'n') { res += '\n'; ++i; continue; }
                if (s[i + 1] == 'r') { res += '\r'; ++i; continue; }
                if (s[i + 1] == '\\') { res += '\\'; ++i; continue; }
            }
            res += s[i];
        }
        return res;
    };
    while (std::getline(in, line))
    {
        const auto space = line.find(' ');
        const std::string key = line.substr(0, space);
        const std::string rest = space == std::string::npos ? "" : line.substr(space + 1);
        std::istringstream fields(rest);

        if (key == "carla")
            carlaFile = rest;
        else if (key == "master")
            fields >> master >> masterVolume;
        else if (key == "tempo")
            fields >> tempo;
        else if (key == "key")
            songKey = rest;
        else if (key == "marker")
        {
            Marker m;
            fields >> m.seconds;
            std::getline(fields >> std::ws, m.name);
            markers.push_back(m);
        }
        else if (key == "track")
        {
            Track t;
            size_t count = 0;
            fields >> t.source >> t.fader >> t.volume >> t.muted >> t.solo >> count;
            t.inserts.resize(count);
            for (uint& id : t.inserts)
                fields >> id;
            tracks.push_back(t);
            links.emplace_back();
        }
        else if (key == "name" && !tracks.empty())
            tracks.back().name = rest;
        else if (key == "file" && !tracks.empty())
            tracks.back().file = rest;
        else if (key == "instrument" && !tracks.empty())
        {
            tracks.back().kind = TrackKind::Instrument;
            fields >> tracks.back().instrument;
        }
        else if (key == "role" && !tracks.empty())
            tracks.back().role = rest;
        else if (key == "pan" && !tracks.empty())
        {
            fields >> tracks.back().pan;
            tracks.back().pan = std::clamp(tracks.back().pan, -1.0f, 1.0f);
        }
        else if (key == "instrument-spec" && !tracks.empty())
            tracks.back().instrumentSpec = rest;
        else if (key == "colour" && !tracks.empty())
            fields >> tracks.back().colour;
        else if (key == "bus" && !tracks.empty())
            tracks.back().kind = TrackKind::Bus;
        else if (key == "output" && !tracks.empty())
            fields >> links.back().output;
        else if (key == "send" && !tracks.empty())
        {
            int to = -1;
            Send send;
            if (fields >> to >> send.level >> send.gain)
                links.back().sends.emplace_back(to, send);
        }
        else if (key == "folded" && !tracks.empty())
            tracks.back().folded = true;
        else if (key == "director-state")
        {
            int en = 0, fl = 1, hs = 0;
            if (fields >> en >> fl >> hs)
            {
                loadedDirector.enabled = en != 0;
                loadedDirector.followPlayhead = fl != 0;
                loadedDirector.holdSection = hs;
                hasDirectorData = true;
            }
        }
        else if (key == "director-section")
        {
            PendingSection ps;
            int sh = 0, sc = 0;
            if (fields >> ps.sec.startSeconds >> sh >> sc)
            {
                ps.sec.energyShape = static_cast<EnergyShape>(std::clamp(sh, 0, static_cast<int>(EnergyShape::Count) - 1));
                ps.sec.scaleMode = static_cast<DirectorScale>(std::clamp(sc, 0, static_cast<int>(DirectorScale::Count) - 1));
                for (int i = 0; i < kMacroCount; ++i)
                    fields >> ps.sec.macros[static_cast<size_t>(i)].start >> ps.sec.macros[static_cast<size_t>(i)].end;
                pendingSections.push_back(std::move(ps));
                hasDirectorData = true;
            }
        }
        else if (key == "director-section-name" && !pendingSections.empty())
            pendingSections.back().sec.name = rest;
        else if (key == "director-section-note" && !pendingSections.empty())
            pendingSections.back().sec.directive = unescapeNote(rest);
        else if (key == "director-section-track" && !pendingSections.empty())
        {
            PendingOverride po;
            int m = 0;
            if (fields >> po.trackIdx >> m >> po.gainDb)
            {
                po.muted = m != 0;
                pendingSections.back().overrides.push_back(po);
            }
        }
        else if (key == "director-binding")
        {
            PendingBinding pb;
            if (fields >> pb.macro >> pb.target >> pb.trackIdx >> pb.subIdx >> pb.paramIndex
                >> pb.minVal >> pb.maxVal >> pb.baseVal >> pb.inverted)
            {
                std::getline(fields >> std::ws, pb.paramName);
                pendingBindings.push_back(std::move(pb));
                hasDirectorData = true;
            }
        }
    }

    const fs::path carlaPath = fs::u8path(path).parent_path() / fs::u8path(carlaFile);
    fHost.removeAllPlugins();
    fClick = fClickInstrument = fClickGain = -1; // gone with the plugins: whoever wants it loads it again
    fReady = false;
    if (!fHost.loadProject(carlaPath.u8string()))
    {
        fError = fHost.lastError();
        fReady = false;
        return false;
    }

    fTracks = tracks;
    fMaster = master;
    fMasterVolume = masterVolume;
    setTempo(tempo);
    fKey = songKey;
    setMarkers(markers);
    fParkedTracks.clear();
    fParkedPlugins.clear();
    fUids.clear();
    while (fUids.size() < fHost.pluginCount())
        fUids.push_back(fNextUid++);
    for (Track& t : fTracks)
        t.uid = fNextUid++;
    const int pluginCount = static_cast<int>(fHost.pluginCount());
    auto busUid = [&](int index) -> Uid {
        return index >= 0 && index < static_cast<int>(fTracks.size()) && fTracks[static_cast<size_t>(index)].kind == TrackKind::Bus
                   ? fTracks[static_cast<size_t>(index)].uid
                   : 0;
    };
    for (size_t i = 0; i < fTracks.size(); ++i)
    {
        fTracks[i].output = busUid(links[i].output);
        for (auto& [to, send] : links[i].sends)
            if (busUid(to) != 0 && static_cast<int>(send.gain) < pluginCount)
            {
                send.bus = busUid(to);
                fTracks[i].sends.push_back(send);
            }
    }
    // plugins no track uses: set aside for undo when the session was saved, nothing to keep now
    std::vector<bool> used(fHost.pluginCount(), false);
    auto use = [&](int id) {
        if (id >= 0 && id < static_cast<int>(used.size()))
            used[static_cast<size_t>(id)] = true;
    };
    use(static_cast<int>(fMaster));
    for (const Track& t : fTracks)
    {
        use(t.source);
        use(t.instrument);
        use(static_cast<int>(t.fader));
        for (uint insert : t.inserts)
            use(static_cast<int>(insert));
        for (const Send& send : t.sends)
            use(static_cast<int>(send.gain));
    }
    for (int id = static_cast<int>(used.size()) - 1; id >= 0; --id)
        if (!used[static_cast<size_t>(id)])
            removePlugin(static_cast<uint>(id));

    fDirector = DirectorState{};
    resetDirectorModulation(false);
    if (hasDirectorData)
    {
        for (PendingSection& ps : pendingSections)
        {
            for (const PendingOverride& po : ps.overrides)
            {
                if (po.trackIdx >= 0 && po.trackIdx < static_cast<int>(fTracks.size()))
                    ps.sec.trackOverrides.push_back({fTracks[static_cast<size_t>(po.trackIdx)].uid, po.muted, po.gainDb});
            }
            loadedDirector.sections.push_back(std::move(ps.sec));
        }
        for (const PendingBinding& pb : pendingBindings)
        {
            if (pb.trackIdx < 0 || pb.trackIdx >= static_cast<int>(fTracks.size()))
                continue;
            const Track& tr = fTracks[static_cast<size_t>(pb.trackIdx)];
            MacroBinding b;
            b.macro = static_cast<MacroId>(std::clamp(pb.macro, 0, kMacroCount - 1));
            b.target = static_cast<BindingTarget>(std::clamp(pb.target, 0, 2));
            b.track = tr.uid;
            b.paramIndex = pb.paramIndex;
            b.paramName = pb.paramName;
            b.minValue = pb.minVal;
            b.maxValue = pb.maxVal;
            b.baseValue = pb.baseVal;
            b.inverted = pb.inverted != 0;
            bool ok = true;
            if (b.target == BindingTarget::SendLevel)
            {
                b.targetUid = busUid(pb.subIdx);
                ok = b.targetUid != 0;
            }
            else if (b.target == BindingTarget::PluginParam)
            {
                int pid = -1;
                if (pb.subIdx == -1 && tr.kind == TrackKind::Instrument)
                    pid = tr.instrument;
                else if (pb.subIdx >= 0 && pb.subIdx < static_cast<int>(tr.inserts.size()))
                    pid = static_cast<int>(tr.inserts[static_cast<size_t>(pb.subIdx)]);
                b.targetUid = uidOf(pid);
                ok = b.targetUid != 0;
            }
            if (ok)
                loadedDirector.bindings.push_back(std::move(b));
        }
        fDirector = std::move(loadedDirector);
        if (!fMarkers.empty() && fDirector.sections.empty())
            syncDirectorSections(fDirector, fMarkers);
    }
    else if (!fMarkers.empty())
    {
        syncDirectorSections(fDirector, fMarkers);
    }

    fReady = true;
    reroute();
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// undo

bool SessionState::TrackState::operator==(const TrackState& o) const
{
    return uid == o.uid && kind == o.kind && name == o.name && role == o.role && file == o.file && instrumentSpec == o.instrumentSpec
           && instrument == o.instrument && inserts == o.inserts && insertsActive == o.insertsActive && volume == o.volume && pan == o.pan
           && muted == o.muted && solo == o.solo && colour == o.colour && output == o.output && sends == o.sends;
}

bool SessionState::operator==(const SessionState& o) const
{
    return tracks == o.tracks && masterVolume == o.masterVolume && tempo == o.tempo && key == o.key && markers == o.markers
           && director == o.director;
}

SessionState Session::state() const
{
    SessionState s;
    s.masterVolume = fMasterVolume;
    s.tempo = fTempo;
    s.key = fKey;
    s.markers = fMarkers;
    s.director = fDirector;
    for (const Track& t : fTracks)
    {
        SessionState::TrackState ts;
        ts.uid = t.uid;
        ts.kind = t.kind;
        ts.name = t.name;
        ts.role = t.role;
        ts.file = t.file;
        ts.instrumentSpec = t.instrumentSpec;
        ts.instrument = uidOf(t.instrument);
        for (uint insert : t.inserts)
        {
            ts.inserts.push_back(uidOf(static_cast<int>(insert)));
            ts.insertsActive.push_back(fHost.slot(insert).active);
        }
        ts.volume = t.volume;
        ts.pan = t.pan;
        ts.muted = t.muted;
        ts.solo = t.solo;
        ts.colour = t.colour;
        ts.output = t.output;
        for (const Send& send : t.sends)
            ts.sends.push_back({send.bus, send.level});
        s.tracks.push_back(ts);
    }
    return s;
}

void Session::park(uint id)
{
    fHost.setActive(id, false); // silent and no load on the processor while set aside
    fParkedPlugins.push_back(id);
}

int Session::unpark(Uid uid)
{
    const int id = idOf(uid);
    const auto it = std::find(fParkedPlugins.begin(), fParkedPlugins.end(), static_cast<uint>(id));
    if (id < 0 || it == fParkedPlugins.end())
        return -1;
    fParkedPlugins.erase(it);
    fHost.setActive(static_cast<uint>(id), true);
    return id;
}

void Session::parkTrack(int track)
{
    Track t = fTracks[track];
    fTracks.erase(fTracks.begin() + track);
    for (int id : {t.source, t.instrument, static_cast<int>(t.fader)})
        if (id >= 0)
            fHost.setActive(static_cast<uint>(id), false);
    for (uint insert : t.inserts)
        fHost.setActive(insert, false);
    for (const Send& send : t.sends)
        fHost.setActive(send.gain, false);
    fParkedTracks.push_back(t);
}

void Session::restore(const SessionState& s)
{
    auto wanted = [&](Uid uid) {
        return std::any_of(s.tracks.begin(), s.tracks.end(), [uid](const SessionState::TrackState& ts) { return ts.uid == uid; });
    };
    for (int i = static_cast<int>(fTracks.size()) - 1; i >= 0; --i)
        if (!wanted(fTracks[static_cast<size_t>(i)].uid))
            parkTrack(i);

    // the tracks in the state's order, the ones set aside brought back
    std::vector<Track> ordered;
    for (const SessionState::TrackState& ts : s.tracks)
    {
        auto live = std::find_if(fTracks.begin(), fTracks.end(), [&](const Track& t) { return t.uid == ts.uid; });
        if (live != fTracks.end())
        {
            ordered.push_back(*live);
            continue;
        }
        auto parked = std::find_if(fParkedTracks.begin(), fParkedTracks.end(), [&](const Track& t) { return t.uid == ts.uid; });
        if (parked == fParkedTracks.end())
            continue; // gone for good: nothing to bring back
        for (int id : {parked->source, parked->instrument, static_cast<int>(parked->fader)})
            if (id >= 0)
                fHost.setActive(static_cast<uint>(id), true);
        for (const Send& send : parked->sends)
            fHost.setActive(send.gain, true);
        ordered.push_back(*parked);
        fParkedTracks.erase(parked);
    }
    fTracks = ordered;

    for (Track& t : fTracks)
    {
        const auto ts = std::find_if(s.tracks.begin(), s.tracks.end(), [&](const SessionState::TrackState& x) { return x.uid == t.uid; });
        t.name = ts->name;
        t.role = ts->role;
        t.volume = ts->volume;
        t.pan = ts->pan;
        t.muted = ts->muted;
        t.solo = ts->solo;
        t.colour = ts->colour;
        const int index = static_cast<int>(&t - fTracks.data());
        if (t.file != ts->file)
            setPlayer(index, ts->file); // an audio or MIDI file player has no state of its own: just load the file

        if (uidOf(t.instrument) != ts->instrument)
        {
            if (t.instrument >= 0)
                park(static_cast<uint>(t.instrument));
            t.instrument = ts->instrument ? unpark(ts->instrument) : -1;
        }
        t.instrumentSpec = ts->instrumentSpec;

        std::vector<uint> inserts;
        for (size_t i = 0; i < ts->inserts.size(); ++i)
        {
            int id = idOf(ts->inserts[i]);
            if (std::find(fParkedPlugins.begin(), fParkedPlugins.end(), static_cast<uint>(id)) != fParkedPlugins.end())
                id = unpark(ts->inserts[i]);
            if (id < 0)
                continue;
            fHost.setActive(static_cast<uint>(id), ts->insertsActive[i]);
            inserts.push_back(static_cast<uint>(id));
        }
        for (uint insert : t.inserts)
            if (std::find(inserts.begin(), inserts.end(), insert) == inserts.end())
                park(insert);
        t.inserts = inserts;
    }
    // outputs and sends: a send's gain plugin has no state, so the ones not wanted go and missing ones are made
    std::vector<uint> unwanted;
    for (Track& t : fTracks)
    {
        const auto ts = std::find_if(s.tracks.begin(), s.tracks.end(), [&](const SessionState::TrackState& x) { return x.uid == t.uid; });
        t.output = trackOf(ts->output) >= 0 ? ts->output : 0;
        for (size_t i = 0; i < t.sends.size();)
        {
            const auto want = std::find_if(ts->sends.begin(), ts->sends.end(), [&](const auto& x) { return x.bus == t.sends[i].bus; });
            if (want == ts->sends.end() || trackOf(want->bus) < 0)
            {
                unwanted.push_back(t.sends[i].gain);
                t.sends.erase(t.sends.begin() + static_cast<long>(i));
                continue;
            }
            t.sends[i].level = want->level;
            ++i;
        }
    }
    std::sort(unwanted.rbegin(), unwanted.rend());
    for (uint gain : unwanted)
        removePlugin(gain);
    for (Track& t : fTracks)
    {
        const auto ts = std::find_if(s.tracks.begin(), s.tracks.end(), [&](const SessionState::TrackState& x) { return x.uid == t.uid; });
        std::vector<Send> ordered;
        for (const auto& want : ts->sends)
        {
            if (trackOf(want.bus) < 0)
                continue;
            const auto have = std::find_if(t.sends.begin(), t.sends.end(), [&](const Send& x) { return x.bus == want.bus; });
            if (have != t.sends.end())
                ordered.push_back(*have);
            else if (Track probe; addSendGain(probe, want.bus, want.level))
                ordered.push_back(probe.sends.back());
        }
        t.sends = ordered;
    }
    fMasterVolume = s.masterVolume;
    setTempo(s.tempo);
    fKey = s.key;
    fMarkers = s.markers;
    if (fDirectorApplied)
        resetDirectorModulation(true);
    else
        resetDirectorModulation(false);
    fDirector = s.director;
    reroute();
}

void Session::dropUnused(const std::vector<const SessionState*>& keep)
{
    std::vector<Uid> used;
    for (const SessionState* s : keep)
    {
        for (const SessionState::TrackState& ts : s->tracks)
        {
            used.push_back(ts.uid);
            used.push_back(ts.instrument);
            used.insert(used.end(), ts.inserts.begin(), ts.inserts.end());
        }
        for (const MacroBinding& b : s->director.bindings)
        {
            if (b.track)
                used.push_back(b.track);
            if (b.targetUid)
                used.push_back(b.targetUid);
        }
    }
    auto isUsed = [&](Uid uid) { return std::find(used.begin(), used.end(), uid) != used.end(); };

    std::vector<uint> doomed;
    for (size_t i = 0; i < fParkedTracks.size();)
    {
        const Track& t = fParkedTracks[i];
        if (isUsed(t.uid))
        {
            ++i;
            continue;
        }
        doomed.push_back(t.fader);
        for (int optional : {t.source, t.instrument})
            if (optional >= 0)
                doomed.push_back(static_cast<uint>(optional));
        doomed.insert(doomed.end(), t.inserts.begin(), t.inserts.end());
        for (const Send& send : t.sends)
            doomed.push_back(send.gain);
        fParkedTracks.erase(fParkedTracks.begin() + static_cast<long>(i));
    }
    for (size_t i = 0; i < fParkedPlugins.size();)
        if (isUsed(uidOf(static_cast<int>(fParkedPlugins[i]))))
            ++i;
        else
        {
            doomed.push_back(fParkedPlugins[i]);
            fParkedPlugins.erase(fParkedPlugins.begin() + static_cast<long>(i));
        }
    if (doomed.empty())
        return;
    // from the highest id down, so the ones still to go keep their numbers
    std::sort(doomed.rbegin(), doomed.rend());
    for (uint id : doomed)
        removePlugin(id);
    reroute();
}

} // namespace chost
