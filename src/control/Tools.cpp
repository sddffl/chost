#include "Tools.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace control {

// Tracks, inserts and parameters are numbered from 0 as get_project lists them. Volumes are in dB.
static const char* const kTools = R"json([
{
  "name": "get_project",
  "description": "The project open in chost: its file, whether it has unsaved changes, tempo, key, master volume, the transport (playing, position, length) and every track with its index, kind (audio or instrument), name, role, file, volume, mute, solo, instrument and insert effects. Call this first: everything else refers to tracks and inserts by these indices, which change when tracks are added or removed.",
  "inputSchema": {"type": "object", "properties": {}}
},
{
  "name": "new_project",
  "description": "Closes the project and starts an empty one. Refuses while there are unsaved changes, unless discard_unsaved is true (ask the user first).",
  "inputSchema": {"type": "object", "properties": {
    "discard_unsaved": {"type": "boolean", "description": "Throw away unsaved changes."}
  }}
},
{
  "name": "open_project",
  "description": "Opens a .chost project file. Refuses while there are unsaved changes, unless discard_unsaved is true (ask the user first).",
  "inputSchema": {"type": "object", "properties": {
    "path": {"type": "string", "description": "Full path of the .chost file."},
    "discard_unsaved": {"type": "boolean"}
  }, "required": ["path"]}
},
{
  "name": "save_project",
  "description": "Saves the project, to its own file or to path. The version it overwrites is kept in <project>_备份 next to it.",
  "inputSchema": {"type": "object", "properties": {
    "path": {"type": "string", "description": "Full path of a .chost file to save to; needed when the project was never saved."}
  }}
},
{
  "name": "add_track",
  "description": "Adds a track. With a file: an audio file (wav, flac, mp3, ogg, ...) makes an audio track; a MIDI file (.mid) makes an instrument track with an instrument fitting its part. Without a file: an empty audio track, or an instrument track with the default instrument. Returns the new track's index.",
  "inputSchema": {"type": "object", "properties": {
    "file": {"type": "string", "description": "Full path of an audio or MIDI file."},
    "kind": {"type": "string", "enum": ["audio", "instrument"], "description": "Without a file: which kind of empty track."},
    "name": {"type": "string"}
  }}
},
{
  "name": "remove_track",
  "description": "Removes a track (undo brings it back with its plugins and settings).",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0}
  }, "required": ["track"]}
},
{
  "name": "set_track",
  "description": "Changes a track: name, fader volume, pan, mute, solo, its role (the part it plays, used by ai_mix_balance), or the audio or MIDI file it plays. Only the given fields change.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "name": {"type": "string"},
    "volume_db": {"type": "number", "maximum": 2, "description": "Fader in dB: 0 is unity, at most +2, -60 or lower is silence."},
    "muted": {"type": "boolean"},
    "solo": {"type": "boolean"},
    "pan": {"type": "number", "minimum": -1, "maximum": 1, "description": "-1 hard left, 0 centre, 1 hard right."},
    "role": {"type": "string", "enum": ["lead", "vocals", "backing", "drums", "kick", "snare", "toms", "hh", "ride", "crash", "bass", "guitar", "piano", "keys", "strings", "pad", "chords", "other"]},
    "file": {"type": "string", "description": "Replace the track's audio file (audio tracks) or MIDI file (instrument tracks)."}
  }, "required": ["track"]}
},
{
  "name": "set_master",
  "description": "Sets the master (Stereo Out) fader.",
  "inputSchema": {"type": "object", "properties": {
    "volume_db": {"type": "number", "maximum": 2}
  }, "required": ["volume_db"]}
},
{
  "name": "set_song",
  "description": "Sets the song's tempo (the grid, bars and beats, the tempo of new MIDI parts) and key (used by pitch correction and arrangement).",
  "inputSchema": {"type": "object", "properties": {
    "tempo": {"type": "number", "minimum": 20, "maximum": 400, "description": "Beats per minute."},
    "key": {"type": "string", "description": "e.g. \"A minor\", \"F# major\"; empty for unknown."}
  }}
},
{
  "name": "find_plugins",
  "description": "Searches the plugins installed on this computer (VST3, VST2, LV2, ... as chost scanned them) by name, maker or category. Use the spec or the name it returns with add_insert or set_instrument.",
  "inputSchema": {"type": "object", "properties": {
    "query": {"type": "string", "description": "Words to find in name, maker, format or category, e.g. \"compressor\", \"FabFilter\", \"reverb\". Empty lists everything."},
    "type": {"type": "string", "enum": ["effect", "instrument", "any"], "description": "Default any."},
    "limit": {"type": "integer", "minimum": 1, "maximum": 500, "description": "Default 40."}
  }}
},
{
  "name": "add_insert",
  "description": "Adds an insert effect at the end of a track's chain. Returns its insert index and its parameters.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "plugin": {"type": "string", "description": "A spec from find_plugins (e.g. \"vst3:C:/Program Files/Common Files/VST3/Pro-Q 3.vst3\") or a plugin name."}
  }, "required": ["track", "plugin"]}
},
{
  "name": "remove_insert",
  "description": "Removes an insert effect from a track.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "insert": {"type": "integer", "minimum": 0}
  }, "required": ["track", "insert"]}
},
{
  "name": "set_insert",
  "description": "Bypasses or enables an insert effect, or moves it up or down the chain.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "insert": {"type": "integer", "minimum": 0},
    "active": {"type": "boolean", "description": "false bypasses it."},
    "move": {"type": "integer", "description": "-1 one place earlier in the chain, 1 one place later."}
  }, "required": ["track", "insert"]}
},
{
  "name": "set_instrument",
  "description": "Loads (or replaces) the instrument of an instrument track, e.g. Kontakt, a synth, or an SF2/SFZ sound bank.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "plugin": {"type": "string", "description": "A spec from find_plugins or an instrument's name."}
  }, "required": ["track", "plugin"]}
},
{
  "name": "apply_instruments",
  "description": "Gives every instrument (MIDI) track the instrument and sound the user picked for its kind of part in chost's instrument settings (their own Kontakt, a piano library, ...), falling back to chost's built-in General MIDI sounds.",
  "inputSchema": {"type": "object", "properties": {}}
},
{
  "name": "suggest_chords",
  "description": "Chord help for writing a song: the chords of the song's key (or the key given) with their roman numerals, and how well each would follow the given chord (score 0 to 1, best first). Without after: the chords songs usually start on.",
  "inputSchema": {"type": "object", "properties": {
    "key": {"type": "string", "description": "e.g. \"A minor\"; default the song's key."},
    "after": {"type": "string", "description": "The chord before, e.g. \"G7\"."},
    "sevenths": {"type": "boolean", "description": "Seventh chords instead of triads."}
  }}
},
{
  "name": "add_chord_track",
  "description": "Writes a chord progression as a MIDI part played on a piano (or the instrument the user set for piano parts) and adds it as an instrument track, from the start of the song or from a bar. Chord symbols as C, Am, F#m7, Bb, Gsus4, C/E; \"|\" separates bars, chords in one bar share it. To have drums, bass and more play the chords, use ai_arrange with chords instead.",
  "inputSchema": {"type": "object", "properties": {
    "chords": {"type": "string", "description": "e.g. \"Am F | C G\" or \"C G Am F\" (a bar each)."},
    "pattern": {"type": "string", "enum": ["block", "arpeggio", "rhythm"], "description": "Held chords, broken in eighths, or a pop piano rhythm. Default block."},
    "start_bar": {"type": "integer", "minimum": 1, "description": "The bar it starts in, default 1."},
    "name": {"type": "string", "description": "The track's name, default 和弦."}
  }, "required": ["chords"]}
},
{
  "name": "fit_notes_to_scale",
  "description": "Moves the notes of a MIDI track that are outside a scale to the nearest note of it, as the piano roll's 修正到调内 does: for wrong notes audio to MIDI left, or a part written in the wrong key. The track's file is kept; the result goes to a copy the track then plays. Undoable.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "scale": {"type": "string", "description": "e.g. \"A minor\", \"A harmonic minor\", \"D dorian\", \"C major pentatonic\", \"E blues\"; default the song's key (major or natural minor)."}
  }, "required": ["track"]}
},
{
  "name": "export_score",
  "description": "Writes MIDI tracks as sheet music: a PDF (A4, to print or send) or MusicXML (for MuseScore, Sibelius, Finale, Dorico). Notes are quantized to sixteenths (or eighths), beats played as triplets are written as triplets, one voice per staff; wide parts like piano get a grand staff. Drum tracks are written on a percussion staff (kick, snare, toms, hi-hat and cymbals where drum notation puts them, cymbals as x noteheads). The user can also do this in File > 出谱.",
  "inputSchema": {"type": "object", "properties": {
    "path": {"type": "string", "description": "Absolute path ending in .pdf or .musicxml."},
    "tracks": {"type": "array", "items": {"type": "integer"}, "description": "MIDI tracks, top to bottom; default every MIDI track."},
    "title": {"type": "string", "description": "Default the project's name."},
    "key": {"type": "string", "description": "The key signature, e.g. \"A minor\"; default the song's key, else guessed from the notes."},
    "staff": {"type": "string", "enum": ["auto", "treble", "bass", "grand"], "description": "Default auto."},
    "shortest": {"type": "string", "enum": ["sixteenth", "eighth"], "description": "The grid notes snap to; eighth reads more easily for transcribed parts. Default sixteenth."},
    "time_signature": {"type": "string", "enum": ["4/4", "3/4", "2/4", "6/8", "12/8", "9/8", "3/8"], "description": "Default 4/4."},
    "triplets": {"type": "boolean", "description": "Write beats played in triplets as triplets. Default true."}
  }, "required": ["path"]}
},
{
  "name": "edit_clip",
  "description": "Edits the clip of a track (audio or MIDI) over a range of the song, as the track menu's 片段 actions do: move it later or earlier, silence the range (MIDI: delete its notes), keep only the range, fade in or out over it, change its gain (MIDI: velocities), or normalize its peak. Leave start and end out for the whole clip. The original file is kept; the track plays an edited copy. Undoable.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "action": {"type": "string", "enum": ["move", "silence", "keep", "fade_in", "fade_out", "gain", "normalize"]},
    "start": {"type": "number", "minimum": 0, "description": "Seconds in the song; default 0."},
    "end": {"type": "number", "minimum": 0, "description": "Seconds in the song; default the clip's end."},
    "seconds": {"type": "number", "description": "move: how far, later (> 0) or earlier (< 0)."},
    "beats": {"type": "number", "description": "move: how far in beats at the song's tempo, instead of seconds."},
    "db": {"type": "number", "description": "gain: the change in dB; normalize: the peak to bring the range to (default -1)."}
  }, "required": ["track", "action"]}
},
{
  "name": "add_marker",
  "description": "Adds a marker on the timeline, e.g. where the chorus starts, so the song's parts can be found and jumped to (Alt+Left/Right). Give seconds, or bar (1 is the song's start) at the song's tempo in 4/4. Returns the markers.",
  "inputSchema": {"type": "object", "properties": {
    "seconds": {"type": "number", "minimum": 0},
    "bar": {"type": "number", "minimum": 1},
    "name": {"type": "string", "description": "e.g. 主歌, 副歌, 间奏; default 标记 N."}
  }}
},
{
  "name": "edit_marker",
  "description": "Renames, moves or removes a marker; index is from get_project's markers.",
  "inputSchema": {"type": "object", "properties": {
    "index": {"type": "integer", "minimum": 0},
    "name": {"type": "string"},
    "seconds": {"type": "number", "minimum": 0},
    "remove": {"type": "boolean"}
  }, "required": ["index"]}
},
{
  "name": "add_bus",
  "description": "Adds a group or an effect bus. A group (a folder in the arrangement) takes the given tracks' faders in, so they can be turned up and down, muted or processed together (drums, backing vocals). A reverb or delay bus gets the user's best reverb or delay plugin (fully wet) and a send from each given track, so several tracks share one room. Returns the new bus's index. Undoable.",
  "inputSchema": {"type": "object", "properties": {
    "kind": {"type": "string", "enum": ["group", "reverb", "delay"]},
    "tracks": {"type": "array", "items": {"type": "integer"}, "description": "Tracks to put in the group, or to send to the effect."},
    "name": {"type": "string", "description": "Default 编组, 混响 or 延迟."}
  }, "required": ["kind"]}
},
{
  "name": "set_output",
  "description": "Where a track's fader goes: a group (bus index from get_project) or, with bus -1, Stereo Out.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "bus": {"type": "integer", "minimum": -1}
  }, "required": ["track", "bus"]}
},
{
  "name": "set_send",
  "description": "Sends a copy of a track's sound, after its fader, to a bus (a reverb or delay bus), or changes how much; remove: true takes the send away. A track has at most 2 sends.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "bus": {"type": "integer", "minimum": 0},
    "level_db": {"type": "number", "maximum": 2, "description": "Default -10."},
    "remove": {"type": "boolean"}
  }, "required": ["track", "bus"]}
},
{
  "name": "set_metronome",
  "description": "Turns the metronome on or off and sets its volume. It clicks on every beat at the song's tempo, the first beat of each bar higher; it is heard only while playing in chost and is never in an export.",
  "inputSchema": {"type": "object", "properties": {
    "on": {"type": "boolean"},
    "volume_db": {"type": "number", "maximum": 0, "description": "Default -10."}
  }, "required": ["on"]}
},
{
  "name": "get_parameters",
  "description": "The parameters of a plugin: an insert of a track, or its instrument. Each has its index, name, unit, range, default and current value; outputs (meters) are marked.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "insert": {"type": "integer", "minimum": 0, "description": "Which insert; leave out with instrument true."},
    "instrument": {"type": "boolean", "description": "The track's instrument instead of an insert."},
    "query": {"type": "string", "description": "Only parameters whose name contains this."}
  }, "required": ["track"]}
},
{
  "name": "set_parameters",
  "description": "Sets parameters of a plugin (an insert, or the instrument), in the plugin's own units and range as get_parameters reports them. Returns the values the plugin took.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "insert": {"type": "integer", "minimum": 0},
    "instrument": {"type": "boolean"},
    "values": {"type": "object", "description": "Parameter name (or index) to value, e.g. {\"Threshold\": -18, \"Ratio\": 4}.", "additionalProperties": {"type": "number"}}
  }, "required": ["track", "values"]}
},
{
  "name": "show_plugin",
  "description": "Opens (or closes) a plugin's own window on the user's screen, for them to look at or tweak.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "insert": {"type": "integer", "minimum": 0},
    "instrument": {"type": "boolean"},
    "show": {"type": "boolean", "description": "Default true."}
  }, "required": ["track"]}
},
{
  "name": "transport",
  "description": "Plays, pauses, stops (and goes back to the start) or moves the play position.",
  "inputSchema": {"type": "object", "properties": {
    "action": {"type": "string", "enum": ["play", "pause", "stop", "seek"]},
    "seconds": {"type": "number", "minimum": 0, "description": "For seek: where to."}
  }, "required": ["action"]}
},
{
  "name": "get_levels",
  "description": "The meters right now: peak level in dBFS of every track and of the master. Only moves while playing; take several readings for a picture of a passage.",
  "inputSchema": {"type": "object", "properties": {}}
},
{
  "name": "undo",
  "description": "Undoes the last change(s), as Edit > Undo does.",
  "inputSchema": {"type": "object", "properties": {
    "steps": {"type": "integer", "minimum": 1, "description": "Default 1."}
  }}
},
{
  "name": "redo",
  "description": "Redoes what was undone.",
  "inputSchema": {"type": "object", "properties": {
    "steps": {"type": "integer", "minimum": 1}
  }}
},
{
  "name": "get_history",
  "description": "The undo history: every step's name, and which one the project is at now.",
  "inputSchema": {"type": "object", "properties": {}}
},
{
  "name": "ai_analyze",
  "description": "AI: finds the tempo and key of an audio track and sets them for the song. Runs in the background: see get_jobs / wait_for_jobs.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0, "description": "Default: the first audio track."}
  }}
},
{
  "name": "ai_remaster",
  "description": "AI Autonomous Master Pipeline: analyzes tempo/key, separates 14 stems on GPU, transcribes accompaniment to MIDI, tunes vocals and backing vocals with Melodyne/Nectar, balances and masters to streaming loudness standard (-14 LUFS, -1 dB TP), and exports the master WAV directly to Desktop. Runs in background: see wait_for_jobs.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0, "description": "The audio track to remaster. Defaults to the selected or first audio track."}
  }}
},
{
  "name": "ai_separate_stems",
  "description": "AI stem separation of an audio track (a song): vocals, drums, bass, guitar, piano and the rest, the drums split further into kick, snare, toms and cymbals, each on a track of its own. Takes minutes; runs in the background: see wait_for_jobs.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0}
  }, "required": ["track"]}
},
{
  "name": "ai_transcribe",
  "description": "AI audio to MIDI: turns audio tracks (best on separated stems) into instrument tracks with MIDI notes. Runs in the background: see wait_for_jobs.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0, "description": "One track; leave out for every audio track."}
  }}
},
{
  "name": "ai_tune",
  "description": "AI pitch correction of a vocal (or other solo) track, in the song's key, keeping vibrato and slides. The tuned take replaces the track's sound; the original stays and undo goes back to it. Runs in the background: see wait_for_jobs.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0}
  }, "required": ["track"]}
},
{
  "name": "ai_f0_analyze",
  "description": "Analyzes a vocal track's F0 pitch contour and syllable/note segments without modifying the audio. Runs in the background: follow with wait_for_jobs, then call get_f0_notes to inspect exact note timestamps and MIDI pitches before sculpting xiqang/vocal glides with ai_f0_edit.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0}
  }, "required": ["track"]}
},
{
  "name": "get_f0_notes",
  "description": "Returns the detected vocal notes (start, end, sung_midi, corrected_midi) and detected key from the most recent ai_f0_analyze, ai_tune, or ai_f0_edit run.",
  "inputSchema": {"type": "object", "properties": {}}
},
{
  "name": "ai_f0_edit",
  "description": "Applies custom F0 pitch curve edits and Chinese xiqang vocal glides to a vocal track via TD-PSOLA while keeping consonants, breaths and natural vocal timbre intact. Supports exact hand-drawn points [{t, midi}], relative semitone offsets [{t, semitones}], and expressive glide presets [{start, end, style, depth}] where style is jiangnan_scoop, falsetto_flick, trailing_dip, or opera_vibrato. Runs in the background: see wait_for_jobs.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0},
    "auto_tune_first": {"type": "boolean", "description": "If true, runs scale pitch correction before applying the custom F0 curve. Default false (preserves the singer's original intonation except where edited)."},
    "points": {"type": "array", "items": {"type": "object", "properties": {"t": {"type": "number", "minimum": 0}, "midi": {"type": "number"}}, "required": ["t", "midi"]}, "description": "Absolute target F0 curve points in seconds and MIDI pitch."},
    "offsets": {"type": "array", "items": {"type": "object", "properties": {"t": {"type": "number", "minimum": 0}, "semitones": {"type": "number"}}, "required": ["t", "semitones"]}, "description": "Relative semitone offset control points over time."},
    "glides": {"type": "array", "items": {"type": "object", "properties": {
      "start": {"type": "number", "minimum": 0},
      "end": {"type": "number", "minimum": 0},
      "style": {"type": "string", "enum": ["jiangnan_scoop", "falsetto_flick", "trailing_dip", "opera_vibrato"]},
      "depth": {"type": "number", "description": "Glide peak depth in semitones (e.g. 1.5 to 3.0 for subtle Jiangnan xiqang scoop)."}
    }, "required": ["start", "end"]}, "description": "Expressive per-syllable xiqang/vocal glide presets."}
  }, "required": ["track"]}
},
{
  "name": "ai_arrange",
  "description": "AI auto-arrangement: drums, bass, chords and more as new instrument tracks, following the chords heard in a track or the chords given. Runs in the background: see wait_for_jobs.",
  "inputSchema": {"type": "object", "properties": {
    "track": {"type": "integer", "minimum": 0, "description": "The track to follow (audio or MIDI)."},
    "chords": {"type": "string", "description": "Chords to play instead, one per bar, e.g. \"C G Am F\"."}
  }}
},
{
  "name": "ai_mix_balance",
  "description": "AI auto mix balance: renders every playing (unmuted) audio and MIDI track on its own, measures its loudness (LUFS) and sets the track faders (and pans, see pan) to a common pop balance: vocals in front, drums and bass close behind, guitars, keys, strings and pads further back, by each track's role (set_track role, or guessed from its name). Then checks the whole mix keeps 3 dB of headroom. One undo step. A starting point to refine by ear. Runs in the background: see wait_for_jobs; afterwards get_project shows the new volumes.",
  "inputSchema": {"type": "object", "properties": {
    "vocals": {"type": "string", "enum": ["forward", "normal", "blend"], "description": "forward: vocals well above the band (pop, ballads); blend: vocals sit in the band (rock, electronic). Default normal."},
    "pan": {"type": "boolean", "description": "Also pan the tracks by their roles: vocals, kick, snare, bass in the centre, doubled guitars and backing vocals to both sides, a lone guitar and the keys on opposite sides. Default true."}
  }}
},
{
  "name": "ai_master",
  "description": "AI mastering of the whole mix: loudness, EQ balance and limiting. The master lands on a track of its own for an A/B comparison. Runs in the background: see wait_for_jobs.",
  "inputSchema": {"type": "object", "properties": {}}
},
{
  "name": "export_mix",
  "description": "Exports the mix as a WAV file, rendered offline (faster than real time), into the project's export folder. Runs in the background: see wait_for_jobs; its message says where the file is.",
  "inputSchema": {"type": "object", "properties": {}}
},
{
  "name": "get_jobs",
  "description": "The AI jobs and exports started in this chost: which are running, their progress and their latest message (the result or the error when done).",
  "inputSchema": {"type": "object", "properties": {}}
},
{
  "name": "wait_for_jobs",
  "description": "Waits until no AI job or export is running any more (or the timeout passes) and returns get_jobs. Call again if one is still running.",
  "inputSchema": {"type": "object", "properties": {
    "timeout_seconds": {"type": "number", "minimum": 1, "maximum": 110, "description": "Default 50."}
  }}
},
{
  "name": "get_director",
  "description": "Returns the Kernel Director state: enabled, follow_playhead, hold_section, current_section, current_energy, all sections (with energy_shape, scale_mode, directive, macros, track_overrides), and all cross-track macro bindings.",
  "inputSchema": {"type": "object", "properties": {}}
},
{
  "name": "set_director_mode",
  "description": "Turns Kernel Director on or bypassed, switches follow_playhead / hold_section, or jumps the playhead to a section.",
  "inputSchema": {"type": "object", "properties": {
    "enabled": {"type": "boolean"},
    "follow_playhead": {"type": "boolean"},
    "hold_section": {"type": "integer", "minimum": 0},
    "jump_section": {"type": "integer", "minimum": 0}
  }}
},
{
  "name": "set_section_macros",
  "description": "Sets macro ranges (0..100, either a number or {start, end}), energy_shape, scale_mode, name or directive on a section (or all_sections). Syncs from markers if sections are empty. Undoable.",
  "inputSchema": {"type": "object", "properties": {
    "section": {"type": "integer", "minimum": 0, "description": "Section index from get_director; default 0."},
    "all_sections": {"type": "boolean", "description": "Apply to every section."},
    "name": {"type": "string"},
    "energy_shape": {"type": "string", "enum": ["hold", "hit", "stairs", "arc", "late", "dip", "cut"]},
    "scale_mode": {"type": "string", "enum": ["written", "major", "minor", "pentatonic", "phrygian", "locrian"]},
    "directive": {"type": "string", "description": "Director note for this section."},
    "macros": {"type": "object", "description": "Map of macro name (energy, density, bright, space, tension, drive, morph, weight) to number or {start, end}."}
  }}
},
{
  "name": "apply_section_action",
  "description": "Applies one of the 12 Kernel semantic actions (+energy, -energy, harder, softer, darker, brighter, denser, sparser, build, break, fill, strip) to a section or the whole song. Undoable.",
  "inputSchema": {"type": "object", "properties": {
    "action": {"type": "string", "enum": ["+energy", "-energy", "harder", "softer", "darker", "brighter", "denser", "sparser", "build", "break", "fill", "strip"]},
    "section": {"type": "integer", "minimum": 0, "description": "Default 0."},
    "scope": {"type": "string", "enum": ["section", "song"], "description": "Default section."}
  }, "required": ["action"]}
},
{
  "name": "bind_macro",
  "description": "Manages Kernel cross-track macro bindings: auto_bind: true scans tracks/sends/plugins automatically; remove_index or clear_all removes bindings; or specify macro, target (track_volume, send_level, plugin_param), track, bus/insert/instrument, param, min, max, inverted to add one. Undoable.",
  "inputSchema": {"type": "object", "properties": {
    "auto_bind": {"type": "boolean"},
    "remove_index": {"type": "integer", "minimum": 0},
    "clear_all": {"type": "boolean"},
    "macro": {"type": "string", "enum": ["energy", "density", "bright", "space", "tension", "drive", "morph", "weight"]},
    "target": {"type": "string", "enum": ["track_volume", "send_level", "plugin_param"]},
    "track": {"type": "integer", "minimum": 0},
    "bus": {"type": "integer", "minimum": 0},
    "insert": {"type": "integer", "minimum": 0},
    "instrument": {"type": "boolean"},
    "param": {"description": "Parameter name or index for plugin_param."},
    "min": {"type": "number"},
    "max": {"type": "number"},
    "inverted": {"type": "boolean"}
  }}
},
{
  "name": "set_section_tracks",
  "description": "Sets per-section track mute or gain_db overrides (used by the Kernel Director without altering base faders). Undoable.",
  "inputSchema": {"type": "object", "properties": {
    "section": {"type": "integer", "minimum": 0},
    "overrides": {"type": "array", "items": {"type": "object", "properties": {
      "track": {"type": "integer", "minimum": 0},
      "muted": {"type": "boolean"},
      "gain_db": {"type": "number", "minimum": -60, "maximum": 12},
      "clear": {"type": "boolean"}
    }, "required": ["track"]}}
  }, "required": ["section", "overrides"]}
}
])json";

QJsonArray tools()
{
    static const QJsonArray list = QJsonDocument::fromJson(kTools).array();
    return list;
}

QString serverName()
{
    // a name of the user's own: chost of another user on the same computer is not theirs to control
    QString user = qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER"));
    user.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")), QStringLiteral("_"));
    return QStringLiteral("chost-control-") + (user.isEmpty() ? QStringLiteral("user") : user);
}

QString instructions()
{
    return QStringLiteral(
        "chost is the user's music production app (a plugin host and mixer with AI tools) running on their computer. "
        "Start with get_project to see the tracks; tracks, inserts and parameters are numbered from 0. "
        "Every change shows up in the chost window at once and can be undone (undo, or Ctrl+Z in chost). "
        "AI jobs (ai_*) and export_mix run in the background: follow them with wait_for_jobs. "
        "Saving, opening another project and starting a new one only happen when asked to; never discard unsaved work "
        "without the user's go-ahead. Files are full paths on the user's computer. "
        "The Kernel Director tools (get_director, set_director_mode, set_section_macros, apply_section_action, bind_macro, "
        "set_section_tracks) control section energy shapes, cross-track macro modulation, and semantic arrangement actions.");
}

int protocolVersion()
{
    return 1;
}

} // namespace control
