"""chost AI pitch correction (修音) for a solo voice or instrument.

chost runs this script with the Python of its AI environment and reads stdout line by line:

    PROGRESS <0-100> <message>
    KEY <tonic> <major|minor>                                  with --key auto: the key the melody is in
    NOTE <start s>\t<end s>\t<sung pitch>\t<corrected pitch>    pitches as MIDI numbers, 60.5 = C4 + 50 cents
    CURVE <hop s>\t<pitch,pitch,...>                           what was sung, 0 where nothing is pitched
    TUNED <hop s>\t<pitch,pitch,...>                           the same after the correction
    SUMMARY <notes>\t<notes moved>\t<average cents off before>\t<after>
    WARN notsolo                                               it doesn't sound like one voice alone
    ERROR <message>
    DONE <output file>

    python chost_tune.py --input vocals.wav --output tuned.wav [--key "A minor" | --key auto] [--scale smart|strict|chromatic]
                         [--strength 0-1] [--drift 0-1] [--speed <ms>] [--hard]

How it works, like Melodyne's note-based correction rather than a plain auto-tune:
  1. the pitch of every 10 ms (probabilistic YIN), cut into notes where the singer moves to another pitch
  2. each note's centre goes to the nearest note of the key: a note sung clearly off the key but in tune
     (a passing note, a blue note) stays, only the ambiguous ones are pulled into the key
  3. the note is shifted as a whole, so vibrato, scoops and the singer's expression stay; --drift also
     straightens some of the slow wandering inside a note (below 2 Hz, so a vibrato is never touched, and
     less of it in a note that has one: it is the singer's expression, not a mistake). From one note's
     correction to the next it glides on an S-curve over --speed ms (35 by default), never a step
  4. consonants, "s" sounds and breaths (noise, not a pitch) are found by their spectrum and left exactly
     as they are, and a vowel that pitch tracking loses for a moment keeps its note's correction instead
     of dropping out of it and back (what made tuned singing stutter)
  5. the shift itself is pitch-synchronous overlap-add (TD-PSOLA): one grain per vocal cord pulse, the
     grains closer together or further apart. The vowels keep their colour (no chipmunk), and wherever
     nothing moves the output is the input, sample for sample.
--hard is the Auto-Tune effect: every moment straight onto the key's notes, no glide.
Writes a 24-bit WAV with the input's rate and channels. Requires numpy, scipy, soundfile and librosa.
"""

import argparse
import json
import sys
import traceback

import numpy as np

NAMES = ["C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"]
ALIASES = {"Db": 1, "D#": 3, "Gb": 6, "G#": 8, "A#": 10, "Cb": 11, "Fb": 4, "E#": 5, "B#": 0}
MAJOR = [0, 2, 4, 5, 7, 9, 11]
MINOR = [0, 2, 3, 5, 7, 8, 10, 11] # natural minor and the raised 7th singers use over the dominant
OFF_KEY_COST = {"smart": 0.25, "strict": 10.0, "chromatic": 0.0} # semitones a note may be off before the key wins
ANALYSIS_SR = 16000
HOP = 160 # 10 ms


def progress(pct, message):
    print("PROGRESS", int(pct), message, flush=True)


def parse_key(text):
    """'A minor' -> the pitch classes of its scale, None when no key is given."""
    if not text:
        return None
    parts = text.replace("-", " ").split()
    name = parts[0][:1].upper() + parts[0][1:]
    tonic = NAMES.index(name) if name in NAMES else ALIASES.get(name)
    if tonic is None:
        raise RuntimeError("unknown key: " + text)
    mode = parts[1].lower() if len(parts) > 1 else "major"
    return sorted({(tonic + d) % 12 for d in (MINOR if mode.startswith("min") else MAJOR)})


def melody_key(pitch, notes):
    """The key a melody is in: how long each pitch class sounds against the Krumhansl-Kessler profiles."""
    from chost_analyze import MAJOR, MINOR

    weight = np.zeros(12)
    for s, e in notes:
        weight[int(round(note_centre(pitch[s:e]))) % 12] += e - s
    best = (-2.0, 0, "major")
    for mode, profile in (("major", MAJOR), ("minor", MINOR)):
        for tonic in range(12):
            r = np.corrcoef(weight, np.roll(profile, tonic))[0, 1]
            if np.isfinite(r) and r > best[0]:
                best = (r, tonic, mode)
    return "%s %s" % (NAMES[best[1]], best[2])


def nearest_note(pitch, scale, off_key_cost):
    """The note a pitch belongs to: the closest one, off-key notes costing off_key_cost semitones extra."""
    base = int(np.floor(pitch))
    best, best_cost = base, 1e9
    for note in range(base - 1, base + 3):
        cost = abs(pitch - note) + (0.0 if scale is None or note % 12 in scale else off_key_cost)
        if cost < best_cost:
            best, best_cost = note, cost
    return float(best)


# ---------------------------------------------------------------------------------------------------------------------
# what was sung


def track_pitch(mono, sr):
    """Pitch in MIDI numbers per 10 ms frame (NaN where nothing is pitched), and how sure pYIN was of it."""
    import librosa

    y = librosa.resample(mono, orig_sr=sr, target_sr=ANALYSIS_SR) if sr != ANALYSIS_SR else mono
    frames = 1 + len(y) // HOP
    pitch = np.full(frames, np.nan)
    sure = []
    chunk, pad = 20 * ANALYSIS_SR, ANALYSIS_SR // 2 # 20 s at a time, with half a second of context each side
    for start in range(0, len(y), chunk):
        a, b = max(0, start - pad), min(len(y), start + chunk + pad)
        f0, voiced, probability = librosa.pyin(y[a:b], fmin=65.0, fmax=1100.0, sr=ANALYSIS_SR, frame_length=1024, hop_length=HOP)
        f0 = np.where(voiced, f0, np.nan)
        sure.extend(probability[voiced])
        first = (start - a) // HOP
        count = min(chunk // HOP, frames - start // HOP)
        part = f0[first:first + count]
        pitch[start // HOP:start // HOP + len(part)] = 69.0 + 12.0 * np.log2(part / 440.0)
        progress(5 + 45 * min(1.0, (start + chunk) / len(y)), "listening to the pitch")
    # a lone frame or two is a glitch, not a note
    voiced = np.isfinite(pitch)
    runs = np.flatnonzero(np.diff(np.concatenate([[0], voiced.astype(int), [0]])))
    for s, e in zip(runs[::2], runs[1::2]):
        if e - s < 4:
            pitch[s:e] = np.nan
        else:
            # remove isolated 1-2 frame octave jump spikes that cause audible stuttering
            from scipy.ndimage import median_filter
            seg = pitch[s:e].copy()
            filtered = median_filter(seg, size=5, mode="nearest")
            octave_err = np.abs(seg - filtered) > 8.0
            seg[octave_err] = filtered[octave_err]
            pitch[s:e] = seg
    return pitch, float(np.mean(sure)) if sure else 0.0


def find_notes(pitch):
    """(start, end) frame ranges of the notes: a note ends where the voice stops or settles on another pitch."""
    from scipy.ndimage import median_filter

    notes = []
    voiced = np.isfinite(pitch)
    runs = np.flatnonzero(np.diff(np.concatenate([[0], voiced.astype(int), [0]])))
    for s, e in zip(runs[::2], runs[1::2]):
        smooth = median_filter(pitch[s:e], size=5, mode="nearest")
        start, away = 0, 0
        for k in range(len(smooth)):
            # the note so far, its last 300 ms: wide enough to ride out a vibrato
            ref = np.median(smooth[max(start, k - 30):k]) if k > start else smooth[k]
            away = away + 1 if abs(smooth[k] - ref) > 0.8 else 0
            if away >= 6: # 60 ms somewhere else: a new note began where it left
                split = k - away + 1
                if split - start >= 3:
                    notes.append((s + start, s + split))
                    start = split
                away = 0
        notes.append((s + start, e))
    return notes


def note_centre(pitch):
    """The pitch a note is heard at: its middle, the scoop into it and the fall off it left out."""
    n = len(pitch)
    middle = pitch[int(n * 0.2):max(int(n * 0.2) + 1, int(n * 0.85))]
    return float(np.median(middle))


def smooth(values, frames):
    """Centred moving average over a number of frames (Hann-weighted)."""
    if frames < 2:
        return values.copy()
    w = np.hanning(frames + 2)[1:-1]
    w /= w.sum()
    padded = np.pad(values, (frames, frames), mode="edge")
    return np.convolve(padded, w, mode="same")[frames:-frames]


def noise_frames(mono, sr, frames, hop_s):
    """Frames that are noise rather than a voice's pitch: "s", "sh", "f", "t" and the like (most of their
    energy above 4 kHz), breaths (quiet and noise-like) and other noise (a flat spectrum). pYIN now and
    then hears a pitch in them; moving their "pitch" would only smear them."""
    win = max(64, int(0.02 * sr) // 2 * 2)
    half = win // 2
    padded = np.pad(mono.astype(np.float64), (half, half + win))
    starts = np.minimum(np.round(np.arange(frames) * hop_s * sr).astype(np.int64), len(mono))
    f = np.fft.rfftfreq(win, 1.0 / sr)
    high = f >= 4000.0
    voice = (f >= 100.0) & (f <= min(8000.0, sr / 2.0))
    hann = np.hanning(win)
    hf = np.zeros(frames)
    flat = np.zeros(frames)
    level = np.zeros(frames)
    for a in range(0, frames, 2048):
        idx = starts[a:a + 2048]
        block = padded[idx[:, None] + np.arange(win)[None, :]]
        level[a:a + len(idx)] = 10.0 * np.log10(np.mean(block ** 2, axis=1) + 1e-20)
        power = np.abs(np.fft.rfft(block * hann, axis=1)) ** 2 + 1e-20
        hf[a:a + len(idx)] = power[:, high].sum(axis=1) / power.sum(axis=1) if high.any() else 0.0
        band = power[:, voice]
        flat[a:a + len(idx)] = np.exp(np.mean(np.log(band), axis=1)) / np.mean(band, axis=1)
    loud = np.percentile(level, 95)
    sibilant = hf > 0.45
    breath = (flat > 0.25) & (level < loud - 24.0)
    noisy = flat > 0.5
    bleed = level < loud - 38.0
    return sibilant | breath | noisy | bleed


def bridge_dropouts(pitch, noise, longest=6):
    """Fills short holes in the pitch where pYIN lost a vowel for a moment (up to longest frames, voiced on
    both sides, no noise in it) by joining the two sides: the note goes on through it, its correction too."""
    pitch = pitch.copy()
    voiced = np.isfinite(pitch)
    runs = np.flatnonzero(np.diff(np.concatenate([[1], voiced.astype(int), [1]])))
    for s, e in zip(runs[::2], runs[1::2]): # unvoiced runs [s, e)
        if s == 0 or e >= len(pitch) or e - s > longest or noise[s:e].any():
            continue
        if abs(pitch[e] - pitch[s - 1]) > 1.0: # a jump to another note is a new note, not a hole
            continue
        pitch[s:e] = np.interp(np.arange(s, e), [s - 1, e], [pitch[s - 1], pitch[e]])
    return pitch


def lowpass(values, cutoff, rate=100.0):
    """Zero-phase low pass of a pitch curve (frames at rate per second)."""
    from scipy.signal import butter, sosfiltfilt

    if len(values) < 16:
        return np.full_like(values, np.median(values))
    return sosfiltfilt(butter(2, cutoff, fs=rate, output="sos"), values, padlen=min(len(values) - 1, 30))


def vibrato_depth(values, rate=100.0):
    """How wide a note's vibrato (4-8 Hz) swings, in semitones (RMS times 2*sqrt(2): peak to peak for a sine)."""
    from scipy.signal import butter, sosfiltfilt

    if len(values) < 30:
        return 0.0
    band = sosfiltfilt(butter(2, [4.0, 8.0], "bandpass", fs=rate, output="sos"), values - np.mean(values), padlen=min(len(values) - 1, 30))
    inner = band[len(band) // 10:len(band) - len(band) // 10] if len(band) > 20 else band
    return float(np.sqrt(np.mean(inner ** 2)) * 2.0 * np.sqrt(2.0))


def note_drift(pitch, sung, drift):
    """The part of a note's wandering --drift straightens: below 2 Hz, so vibrato (4-8 Hz) passes untouched;
    in a note with a clear vibrato only half as much, and never more than a third of a semitone either way,
    so the singer's drifts into and around a note keep their shape; the scoop into it and the fall off it are
    left alone. Faded in and out over the note's first and last 50 ms."""
    if drift <= 0.0:
        return np.zeros(len(pitch))
    # the scoop into the note and the fall off it are expression too: held at the note's middle, so the
    # low pass doesn't spread them over the note (the same parts note_centre leaves out)
    n = len(pitch)
    a, b = int(n * 0.2), max(int(n * 0.2) + 1, int(n * 0.85))
    held = pitch.copy()
    held[:a] = pitch[a]
    held[b:] = pitch[b - 1]
    wander = lowpass(held, 2.0) - sung
    amount = drift * (0.5 if vibrato_depth(pitch) > 0.15 else 1.0)
    straighten = -np.clip(amount * wander, -0.33, 0.33)
    fade = np.minimum(1.0, np.minimum(np.arange(len(pitch)) + 1, np.arange(len(pitch))[::-1] + 1) / 5.0)
    return straighten * fade


def s_curve(times, steps, transition_ms):
    """A curve that starts at steps[0][1] and at every (time, value) of steps glides to that value on a
    logistic S-curve, 2 % to 98 % of the way over transition_ms around the time."""
    out = np.full(len(times), float(steps[0][1]) if steps else 0.0)
    if len(steps) < 2 or len(times) == 0:
        return out
    tau = max(transition_ms, 1e-3) / 1000.0 / (2.0 * np.log(49.0))
    reach = 8.0 * tau # beyond this the curve is within 0.04 % of where it goes
    for (_, before), (at, after) in zip(steps[:-1], steps[1:]):
        delta = after - before
        if delta == 0.0:
            continue
        lo, hi = np.searchsorted(times, [at - reach, at + reach])
        x = (times[lo:hi] - at) / tau
        out[lo:hi] += delta / (1.0 + np.exp(-x))
        out[hi:] += delta
    return out


def correction_at(times, plan, hop_s, transition_ms):
    """The shift in semitones at times (seconds): each note's move, gliding on an S-curve from one note to
    the next (in the middle of the gap between them, or where one note turns into the next), plus the
    note's own straightening of its drift."""
    notes, drift_frames = plan
    if not notes:
        return np.zeros(len(times))
    steps = [(0.0, notes[0][3])]
    for (s0, e0, _, m0), (s1, e1, _, m1) in zip(notes[:-1], notes[1:]):
        steps.append(((e0 + s1) / 2.0 * hop_s, m1))
    shift = s_curve(times, steps, transition_ms)
    frame_times = np.arange(len(drift_frames)) * hop_s
    return shift + np.interp(times, frame_times, drift_frames)


def edge_envelope(times, voiced_at, transition_ms):
    """1 inside the singing, 0 where the input passes through untouched (consonants, breaths, silence),
    the correction fading in on an S-curve over the first transition_ms of the voice and out over its last:
    where it starts and stops there is nothing for the correction to jump from or to."""
    if len(voiced_at) == 0:
        return np.zeros(0)
    edges = np.flatnonzero(np.diff(voiced_at.astype(np.int8)))
    half = transition_ms / 2000.0
    steps = [(0.0, 1.0 if voiced_at[0] else 0.0)]
    for i in edges:
        on = bool(voiced_at[i + 1])
        steps.append((times[i + 1] + (half if on else -half), 1.0 if on else 0.0))
    return np.clip(s_curve_edges(times, steps, transition_ms), 0.0, 1.0)


def s_curve_edges(times, steps, transition_ms):
    """Like s_curve, but each step is an edge of a voiced stretch: on (+1) or off (-1), so stretches that
    overlap after shifting their edges inwards add up instead of jumping."""
    out = np.full(len(times), float(steps[0][1]))
    tau = max(transition_ms, 1e-3) / 1000.0 / (2.0 * np.log(49.0))
    reach = 8.0 * tau
    for at, value in steps[1:]:
        delta = 1.0 if value > 0.5 else -1.0
        lo, hi = np.searchsorted(times, [at - reach, at + reach])
        out[lo:hi] += delta / (1.0 + np.exp(-(times[lo:hi] - at) / tau))
        out[hi:] += delta
    return out


def plan_correction(pitch, scale, off_key_cost, strength, drift, speed_ms, hard):
    """Semitones to move each frame by, and the notes as (start, end, sung, corrected) in frames."""
    n = len(pitch)
    voiced = np.isfinite(pitch)
    shift = np.zeros(n)
    notes = []
    if hard:
        # every moment of every note straight onto the note: scoops, vibrato and wandering all go
        for s, e in find_notes(pitch):
            sung = note_centre(pitch[s:e])
            target = nearest_note(sung, scale, off_key_cost)
            shift[s:e] = target - pitch[s:e]
            notes.append((s, e, sung, target))
        speed_frames = 1
    else:
        # each note moved as a whole, an S-curve from one to the next (correction_at), the slow drift
        # inside a note partly straightened; frame by frame here for the curve chost shows
        moves, drifts = [], np.zeros(n)
        raw_notes = find_notes(pitch)
        med_pitch = None
        if strength < 0.95 and len(raw_notes) >= 5:
            centres = np.array([note_centre(pitch[s:e]) for s, e in raw_notes], dtype=np.float64)
            weights = np.array([max(1, e - s) for s, e in raw_notes], dtype=np.float64)
            order = np.argsort(centres)
            med_idx = min(len(order) - 1, int(np.searchsorted(np.cumsum(weights[order]), 0.5 * np.sum(weights))))
            med_pitch = float(centres[order[med_idx]])

        for s, e in raw_notes:
            sung = note_centre(pitch[s:e])
            target = nearest_note(sung, scale, off_key_cost)
            err = target - sung
            if strength < 0.95:
                is_micro = (e - s) < 8
                is_sibilant_spike = med_pitch is not None and (e - s) < 25 and sung > med_pitch + 15.0
                if is_micro or is_sibilant_spike:
                    move = 0.0
                    drifts[s:e] = 0.0
                else:
                    abs_c = abs(err) * 100.0
                    if abs_c <= 10.0:
                        eff = 0.0
                    elif abs_c < 22.0:
                        u = (abs_c - 10.0) / 12.0
                        eff = strength * (u * u * (3.0 - 2.0 * u))
                    else:
                        eff = strength
                    move = err * eff
                    if abs(move) < 1e-4 and (e - s) < 20:
                        drifts[s:e] = 0.0
                    else:
                        drifts[s:e] = note_drift(pitch[s:e], sung, drift) if drift > 1e-4 else 0.0
            else:
                move = err * strength
                drifts[s:e] = note_drift(pitch[s:e], sung, drift) if drift > 1e-4 else 0.0
            moves.append((s, e, sung, move))
            notes.append((s, e, sung, sung + move))
        hop_s = HOP / ANALYSIS_SR
        plan = (moves, drifts)
        shift = correction_at(np.arange(n) * hop_s, plan, hop_s, speed_ms)
        shift[~voiced] = 0.0
        return shift, notes, plan
    # in the gaps the shift glides from one note's to the next, so the smoothing has nothing to jump over
    idx = np.flatnonzero(voiced)
    if len(idx):
        shift = np.interp(np.arange(n), idx, shift[idx])
        shift = smooth(shift, speed_frames)
    shift[~voiced] = 0.0 # nothing pitched there: left exactly as it is
    return shift, notes, None


def apply_custom_curve(pitch, shift, hop_s, spec):
    """Apply hand-drawn F0 curve targets, relative semitone offsets, or xiqang glide presets.

    spec is a dict with optional keys:
      - points:  [{"t": sec, "midi": float}, ...]  absolute target F0 (overrides auto-tune where drawn)
      - offsets: [{"t": sec, "semitones": float}, ...]  additive semitone deltas interpolated in time
      - glides:  [{"start": sec, "end": sec, "style": "jiangnan_scoop"|"falsetto_flick"|"trailing_dip"|"opera_vibrato", "depth": semitones}, ...]
    Unvoiced frames always keep shift == 0 so consonants and breaths stay untouched.
    """
    n = len(pitch)
    out = shift.copy()
    voiced = np.isfinite(pitch)
    if not isinstance(spec, dict) or n == 0:
        return out

    times = np.arange(n) * hop_s

    # 1. Absolute hand-drawn MIDI pitch points (from PitchView brush or MCP)
    raw_pts = spec.get("points") or []
    pts = []
    for p in raw_pts:
        if isinstance(p, dict) and "t" in p and "midi" in p:
            t, m = float(p["t"]), float(p["midi"])
            if np.isfinite(t) and np.isfinite(m) and m > 12.0:
                pts.append((t, m))
    if pts:
        pts.sort(key=lambda x: x[0])
        # Group into contiguous strokes (gap > 0.12s starts a new stroke)
        strokes = [[pts[0]]]
        for pt in pts[1:]:
            if pt[0] - strokes[-1][-1][0] > 0.12:
                strokes.append([pt])
            else:
                strokes[-1].append(pt)
        for stroke in strokes:
            ts = np.array([p[0] for p in stroke], dtype=np.float64)
            ms = np.array([p[1] for p in stroke], dtype=np.float64)
            t0, t1 = ts[0], ts[-1]
            lo = max(0, int(np.floor(t0 / hop_s)))
            hi = min(n, int(np.ceil(t1 / hop_s)) + 1)
            if hi <= lo:
                continue
            seg_t = times[lo:hi]
            target_m = np.interp(seg_t, ts, ms) if len(ts) > 1 else np.full(len(seg_t), ms[0])
            # Blend smoothly at stroke edges (up to 3 frames = 30 ms)
            w = np.ones(len(seg_t), dtype=np.float64)
            fade = min(3, len(seg_t) // 2)
            if fade > 0:
                ramp = 0.5 - 0.5 * np.cos(np.pi * (np.arange(fade) + 0.5) / fade)
                w[:fade] = ramp
                w[-fade:] = ramp[::-1]
            for k, idx in enumerate(range(lo, hi)):
                if voiced[idx]:
                    desired_shift = target_m[k] - pitch[idx]
                    out[idx] = out[idx] * (1.0 - w[k]) + desired_shift * w[k]

    # 2. Relative semitone offsets
    raw_offs = spec.get("offsets") or []
    offs = []
    for o in raw_offs:
        if isinstance(o, dict) and "t" in o and "semitones" in o:
            t, s = float(o["t"]), float(o["semitones"])
            if np.isfinite(t) and np.isfinite(s):
                offs.append((t, s))
    if offs:
        offs.sort(key=lambda x: x[0])
        ts = np.array([o[0] for o in offs], dtype=np.float64)
        ss = np.array([o[1] for o in offs], dtype=np.float64)
        lo = max(0, int(np.floor(ts[0] / hop_s)))
        hi = min(n, int(np.ceil(ts[-1] / hop_s)) + 1)
        if hi > lo:
            interp_off = np.interp(times[lo:hi], ts, ss)
            interp_off = smooth(interp_off, 3)
            out[lo:hi] += interp_off

    # 3. Expressive xiqang / vocal glide presets over [start, end]
    for g in spec.get("glides") or []:
        if not isinstance(g, dict):
            continue
        t0 = float(g.get("start", 0.0))
        t1 = float(g.get("end", 0.0))
        if t1 <= t0 + 0.02:
            continue
        style = str(g.get("style", "jiangnan_scoop")).lower()
        depth = float(g.get("depth", 2.0))
        lo = max(0, int(np.floor(t0 / hop_s)))
        hi = min(n, int(np.ceil(t1 / hop_s)) + 1)
        if hi <= lo:
            continue
        u = np.clip((times[lo:hi] - t0) / (t1 - t0), 0.0, 1.0)
        if style == "jiangnan_scoop":
            # Weak Jiangnan xiqang scoop: quick rise into upper ornament, lingering gentle fall with subtle vibrato
            fall = np.maximum(0.0, np.cos(0.5 * np.pi * np.maximum(0.0, u - 0.28) / 0.72)) ** 1.4
            env = np.where(u < 0.28, np.sin(0.5 * np.pi * u / 0.28), fall)
            vib = 0.12 * depth * np.sin(2.0 * np.pi * 5.2 * (times[lo:hi] - t0)) * np.clip((u - 0.35) / 0.3, 0.0, 1.0) * (1.0 - u)
            delta = depth * env + vib
        elif style == "falsetto_flick":
            # Crisp upper flick near the end of a syllable (戏腔甩尾/挑音)
            center = 0.72
            width = 0.16
            delta = depth * np.exp(-0.5 * ((u - center) / width) ** 2)
        elif style == "trailing_dip":
            # Soft downward sigh / trailing drop on the tail of a sustained syllable
            delta = -abs(depth) * (u ** 1.8) * np.sin(np.pi * np.minimum(1.0, u * 1.15))
        elif style == "opera_vibrato":
            # Delayed Chinese opera vibrato (5.5 Hz) swelling in after attack
            swell = np.sin(np.pi * u) * np.clip(u / 0.3, 0.0, 1.0)
            delta = 0.5 * depth * swell * np.sin(2.0 * np.pi * 5.5 * (times[lo:hi] - t0))
        else:
            delta = depth * np.sin(np.pi * u)
        out[lo:hi] += delta

    out[~voiced] = 0.0
    return out


# ---------------------------------------------------------------------------------------------------------------------
# moving it


def pitch_marks(mono, sr, period):
    """Analysis marks: one per pitch period aligned on consistent-polarity glottal pulses where voiced,
    every 5 ms elsewhere.

    period: samples per period at every sample, 0 where unvoiced."""
    from scipy.signal import butter, sosfiltfilt

    v_mask = period > 0
    if v_mask.any():
        hz_v = sr / np.maximum(period[v_mask], 1.0)
        f0_lo = max(50.0, min(float(np.percentile(hz_v, 5)) * 0.65, sr * 0.2))
        f0_hi = min(900.0, max(f0_lo + 60.0, float(np.percentile(hz_v, 92)) * 1.45), sr * 0.4)
        lowpassed = sosfiltfilt(butter(2, [f0_lo, f0_hi], btype="bandpass", fs=sr, output="sos"), mono)
        pos = float(np.percentile(lowpassed[v_mask], 98))
        neg = abs(float(np.percentile(lowpassed[v_mask], 2)))
        pol = 1.0 if pos >= 0.9 * neg else -1.0
    else:
        lowpassed = sosfiltfilt(butter(2, min(900.0, sr * 0.4), fs=sr, output="sos"), mono)
        pol = 1.0
    sig = pol * lowpassed

    step = max(1, int(sr * 0.005))
    marks = []
    t = 0
    n = len(mono)
    prev_voiced_mark = -1
    while t < n:
        p = period[t]
        if p > 0:
            lo, hi = max(0, int(round(t - 0.18 * p))), min(n, int(round(t + 0.18 * p)) + 1)
            if hi > lo:
                if prev_voiced_mark >= 0 and (t - prev_voiced_mark) < 1.8 * p and (hi - lo) >= 3:
                    # Combine single-polarity glottal pulse height with similarity to previous pulse
                    half_sim = max(2, min(int(0.18 * p), prev_voiced_mark, n - hi))
                    if prev_voiced_mark >= half_sim and lo >= half_sim and hi + half_sim <= n:
                        ref = lowpassed[prev_voiced_mark - half_sim : prev_voiced_mark + half_sim + 1]
                        ref_norm = float(np.sqrt(np.dot(ref, ref))) + 1e-12
                        scores = np.empty(hi - lo, dtype=np.float64)
                        sig_scale = float(np.max(np.abs(sig[lo:hi]))) + 1e-12
                        for idx_c, cand in enumerate(range(lo, hi)):
                            win_c = lowpassed[cand - half_sim : cand + half_sim + 1]
                            sim = float(np.dot(win_c, ref)) / (ref_norm * (float(np.sqrt(np.dot(win_c, win_c))) + 1e-12))
                            scores[idx_c] = (sig[cand] / sig_scale) + 0.65 * sim
                        peak = lo + int(np.argmax(scores))
                    else:
                        peak = lo + int(np.argmax(sig[lo:hi]))
                else:
                    peak = lo + int(np.argmax(sig[lo:hi]))
                if marks and peak <= marks[-1]:
                    peak = t
                if prev_voiced_mark >= 0 and (t - prev_voiced_mark) < 1.8 * p:
                    min_sep = prev_voiced_mark + int(0.70 * p)
                    if peak < min_sep:
                        peak = min(n - 1, max(t, min_sep))
                t = peak
            marks.append(t)
            prev_voiced_mark = t
            p_here = period[t] if period[t] > 0 else p
            t = max(t + 1, int(round(t + p_here)))
        else:
            marks.append(t)
            prev_voiced_mark = -1
            t += step
    return np.asarray(marks, dtype=np.int64)


def psola(audio, sr, marks, voiced_at, ratio_at):
    """Time-domain PSOLA processed strictly per contiguous voiced stretch so consonants/breaths stay
    bit-identical and pointer resets never collide across voiced/unvoiced boundaries.

    audio: (samples, channels) or (samples,). voiced_at, ratio_at: per sample."""
    was_1d = audio.ndim == 1
    if was_1d:
        audio_2d = audio[:, None]
    else:
        audio_2d = audio

    n, n_ch = audio_2d.shape
    out = audio_2d.copy()
    if len(marks) < 2 or n == 0:
        return out[:, 0] if was_1d else out

    left = np.diff(marks, prepend=marks[0] - (marks[1] - marks[0] if len(marks) > 1 else 1))
    right = np.diff(marks, append=marks[-1] + (marks[-1] - marks[-2] if len(marks) > 1 else 1))
    left = np.maximum(left, 1)
    right = np.maximum(right, 1)

    from scipy.signal import butter, sosfiltfilt

    use_split = sr >= 22050 and n > 32
    if use_split:
        lp_sos = butter(4, min(7500.0, sr * 0.43), btype="low", fs=sr, output="sos")
        low_2d = sosfiltfilt(lp_sos, audio_2d, axis=0)
        high_2d = audio_2d - low_2d

    active_at = voiced_at & (np.abs(ratio_at - 1.0) > 1.5e-4)
    # Bridge brief (< 25 ms) zero-crossings inside a contiguous voiced phrase so legato S-curves stay one run
    bridge_max = max(1, int(0.025 * sr))
    act_edges = np.flatnonzero(np.diff(np.concatenate([[1], active_at.astype(np.int8), [1]])))
    for gs, ge in zip(act_edges[::2], act_edges[1::2]):
        if gs > 0 and ge < n and (ge - gs) <= bridge_max and np.all(voiced_at[gs:ge]):
            active_at[gs:ge] = True

    mark_voiced = voiced_at[np.clip(marks, 0, n - 1)]
    runs = np.flatnonzero(np.diff(np.concatenate([[0], active_at.astype(np.int8), [0]])))
    for vs, ve in zip(runs[::2], runs[1::2]):
        if ve - vs < 16 or np.max(np.abs(ratio_at[vs:ve] - 1.0)) < 5e-4:
            continue

        max_st = 12.0 * float(np.max(np.abs(np.log2(np.clip(ratio_at[vs:ve], 0.5, 2.0)))))
        split_run = use_split and max_st <= 3.5
        src_2d = low_2d if split_run else audio_2d

        m_lo = max(0, int(np.searchsorted(marks, vs)) - 1)
        m_hi = min(len(marks), int(np.searchsorted(marks, ve)) + 1)
        if m_hi - m_lo < 2:
            continue

        c_list, a_list = [], []
        s = float(marks[m_lo])
        s_end = float(marks[m_hi - 1]) + float(right[m_hi - 1])
        i = m_lo
        while s <= s_end:
            while i + 1 < m_hi and abs(marks[i + 1] - s) <= abs(marks[i] - s):
                i += 1
            a = int(marks[i])
            r_idx = min(max(int(round(s)), vs), ve - 1)
            r = max(0.5, min(2.0, float(ratio_at[r_idx])))
            has_right = (i + 1 < len(marks)) and mark_voiced[i] and mark_voiced[i + 1]
            has_left = (i > 0) and mark_voiced[i] and mark_voiced[i - 1]
            if has_right and (s >= marks[i] or not has_left):
                T_loc = float(right[i])
            elif has_left:
                T_loc = float(left[i])
            else:
                T_loc = float(min(left[i], right[i]))
            c = int(round(s))
            if not c_list or c > c_list[-1]:
                c_list.append(c)
                a_list.append(a)
            s += max(2.0, T_loc / r)
        if len(c_list) < 2:
            continue

        pad_samp = int(sr * 0.05)
        buf_lo = max(0, min(vs, c_list[0]) - pad_samp)
        buf_hi = min(n, max(ve, c_list[-1]) + pad_samp)
        L = buf_hi - buf_lo
        if L <= 0:
            continue

        v_acc = np.zeros((L, n_ch), dtype=np.float64)
        w_acc = np.zeros(L, dtype=np.float64)

        for m_idx, (c, a) in enumerate(zip(c_list, a_list)):
            w_left = max(2, (c - c_list[m_idx - 1]) if m_idx > 0 else (c_list[1] - c_list[0]))
            w_right = max(2, (c_list[m_idx + 1] - c) if m_idx + 1 < len(c_list) else (c_list[-1] - c_list[-2]))
            k_min = max(-w_left + 1, -a, buf_lo - c)
            k_max = min(w_right, n - a, buf_hi - c)
            if k_max > k_min:
                k = np.arange(k_min, k_max, dtype=np.float64)
                w = np.where(
                    k < 0,
                    0.5 + 0.5 * np.cos(np.pi * k / float(w_left)),
                    0.5 + 0.5 * np.cos(np.pi * k / float(w_right)),
                )
                v_acc[(c + k_min - buf_lo) : (c + k_max - buf_lo)] += src_2d[(a + k_min) : (a + k_max)] * w[:, None]
                w_acc[(c + k_min - buf_lo) : (c + k_max - buf_lo)] += w

        s0 = vs - buf_lo
        s1 = ve - buf_lo
        if s1 <= s0 or s0 < 0 or s1 > L:
            continue
        v_slice = v_acc[s0:s1]
        w_slice = w_acc[s0:s1]

        covered = w_slice > 0.5
        if split_run:
            shifted_low = low_2d[vs:ve].astype(np.float64, copy=True)
            shifted_low[covered] = v_slice[covered] / w_slice[covered, None]
            shifted = shifted_low + high_2d[vs:ve]
        else:
            shifted = audio_2d[vs:ve].astype(np.float64, copy=True)
            shifted[covered] = v_slice[covered] / w_slice[covered, None]

        # Seamless inner-edge raised-cosine crossfade strictly inside [vs, ve)
        fade_len = min(int(0.010 * sr), (ve - vs) // 4)
        if fade_len >= 2:
            env = np.ones(ve - vs, dtype=np.float64)
            ramp = 0.5 - 0.5 * np.cos(np.pi * (np.arange(fade_len) + 0.5) / float(fade_len))
            env[:fade_len] = ramp
            env[-fade_len:] = ramp[::-1]
            blended = audio_2d[vs:ve] * (1.0 - env[:, None]) + shifted * env[:, None]
        else:
            blended = shifted

        if out.dtype.kind == "i":
            out[vs:ve] = np.round(blended).astype(out.dtype)
        else:
            out[vs:ve] = blended.astype(out.dtype)

    return out[:, 0] if was_1d else out


def encode(curve):
    return ",".join("0" if not np.isfinite(v) else "%.2f" % v for v in curve)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--input", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--key", default="", help='e.g. "A minor", or auto; without one every semitone is a note')
    parser.add_argument("--scale", choices=sorted(OFF_KEY_COST), default="smart")
    parser.add_argument("--strength", type=float, default=1.0, help="how far each note goes to its target, 0-1")
    parser.add_argument("--drift", type=float, default=0.3, help="how much of the wandering inside a note goes, 0-1")
    parser.add_argument("--speed", type=float, default=35.0, help="milliseconds of the S-curve from one note's correction to the next")
    parser.add_argument("--hard", action="store_true", help="the Auto-Tune effect")
    parser.add_argument("--curve-json", default="", help="JSON file with hand-drawn F0 points, relative offsets, or xiqang glide presets")
    parser.add_argument("--no-auto-tune", action="store_true", help="skip automatic scale pitch correction; apply only --curve-json edits")
    parser.add_argument("--analyze-only", action="store_true", help="analyze pitch and notes only without writing audio")
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")

    try:
        import soundfile as sf

        progress(2, "reading the audio")
        audio, sr = sf.read(args.input, dtype="float64", always_2d=True)
        if len(audio) < sr // 2 or np.max(np.abs(audio)) < 1e-4:
            raise RuntimeError("the audio is too short or silent")
        mono = audio.mean(axis=1)
        strength = float(np.clip(args.strength, 0.0, 1.0))
        drift = float(np.clip(args.drift, 0.0, 1.0))

        pitch, sure = track_pitch(mono, sr)
        hop_s = HOP / ANALYSIS_SR
        # consonants and breaths are left as they are; a vowel lost for a moment keeps its note
        noise = noise_frames(mono, sr, len(pitch), hop_s)
        pitch[noise] = np.nan
        pitch = bridge_dropouts(pitch, noise)
        if sure < 0.3:
            # a single voice is clear (0.8 and up); chords, drums and whole mixes leave pYIN guessing
            print("WARN notsolo", flush=True)
        if np.isfinite(pitch).sum() < 20:
            raise RuntimeError("no singing found (is this a vocal or solo instrument track?)")
        progress(55, "finding the notes")
        key = args.key
        if key == "auto":
            key = melody_key(pitch, find_notes(pitch))
            print("KEY", key, flush=True)
        scale = parse_key(key)
        off_key_cost = OFF_KEY_COST[args.scale] if scale is not None else 0.0
        if args.no_auto_tune:
            shift = np.zeros(len(pitch))
            notes = [(s, e, note_centre(pitch[s:e]), note_centre(pitch[s:e])) for s, e in find_notes(pitch)]
            plan = None
        else:
            shift, notes, plan = plan_correction(pitch, scale, off_key_cost, strength, drift, args.speed, args.hard)

        if args.curve_json:
            with open(args.curve_json, "r", encoding="utf-8") as fh:
                curve_spec = json.load(fh)
            shift = apply_custom_curve(pitch, shift, hop_s, curve_spec)
            plan = None

        voiced_frames = np.isfinite(pitch)
        if not args.analyze_only:
            progress(60, "moving the notes")
            times = np.arange(len(audio)) / sr
            frame_times = np.arange(len(pitch)) * hop_s
            hz = 440.0 * 2.0 ** ((np.nan_to_num(pitch, nan=-1000.0) - 69.0) / 12.0)
            # the frame each sample belongs to (pYIN frames are centred on their time)
            frame_of = np.minimum(np.round(times / hop_s).astype(np.int64), len(pitch) - 1)
            voiced_at = voiced_frames[frame_of]
            period = np.where(voiced_at, sr / np.maximum(hz[frame_of], 1.0), 0.0)
            # the S-curves at every sample, not just every 10 ms frame
            if plan is not None:
                semitones = correction_at(times, plan, hop_s, args.speed) * edge_envelope(times, voiced_at, args.speed)
            else:
                semitones = np.interp(times, frame_times, shift) * edge_envelope(times, voiced_at, args.speed)
            ratio_at = 2.0 ** (semitones / 12.0)
            marks = pitch_marks(mono, sr, period)
            progress(75, "moving the notes")
            tuned = psola(audio, sr, marks, voiced_at, ratio_at)
            peak = np.max(np.abs(tuned))
            if peak > 0.999: # the grains can add up a hair over the original's peaks
                tuned *= 0.999 / peak

            progress(92, "writing the result")
            sf.write(args.output, tuned, sr, subtype="PCM_24")

        before, after, moved = [], [], 0
        for s, e, sung, corrected in notes:
            target = nearest_note(sung, scale, off_key_cost)
            before.append(abs(sung - target) * 100.0)
            after.append(abs(corrected - target) * 100.0)
            moved += abs(corrected - sung) >= 0.05
            print("NOTE %.3f\t%.3f\t%.2f\t%.2f" % (s * hop_s, e * hop_s, sung, corrected))
        print("CURVE %.4f\t%s" % (hop_s, encode(pitch)), flush=True)
        print("TUNED %.4f\t%s" % (hop_s, encode(np.where(voiced_frames, pitch + shift, np.nan))), flush=True)
        print("SUMMARY %d\t%d\t%.0f\t%.0f" % (len(notes), moved, np.mean(before) if before else 0.0,
                                               np.mean(after) if after else 0.0), flush=True)
        progress(100, "done")
        print("DONE", args.output, flush=True)
        return 0
    except Exception as e:
        traceback.print_exc()
        print("ERROR", str(e) or e.__class__.__name__, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
