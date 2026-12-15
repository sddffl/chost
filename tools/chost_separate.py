"""chost stem separation helper.

chost runs this script with a Python that has audio-separator installed, reads its stdout line by line
and turns every stem into a new track. The protocol, one line each:

    PROGRESS <0-100> <message>
    STEM <stem id>\t<label>\t<path>
    ERROR <message>
    DONE

Levels:
    basic   4 stems: vocals, drums, bass, other (Demucs htdemucs_ft)
    fine    6 stems: adds guitar and piano (Demucs htdemucs_6s)
    finest  fine, then the drums split into kick/snare/toms/hi-hat/ride/crash (MDX23C DrumSep)
            and the vocals into lead and backing vocals (Mel-Roformer karaoke)

    python chost_separate.py --check
    python chost_separate.py --input song.wav --out stems/ --level finest [--model-dir models/]
    python chost_separate.py --input song.wav --out stems/ --level finest --selftest
"""

import argparse
import math
import os
import re
import shutil
import sys
import traceback

import socket

def _detect_proxy():
    if not os.environ.get("HTTP_PROXY") and not os.environ.get("HTTPS_PROXY"):
        for port in (10808, 7890, 10809, 7897, 1080):
            try:
                s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                s.settimeout(0.15)
                s.connect(("127.0.0.1", port))
                s.close()
                proxy_url = f"http://127.0.0.1:{port}"
                os.environ["HTTP_PROXY"] = proxy_url
                os.environ["HTTPS_PROXY"] = proxy_url
                break
            except Exception:
                pass

_detect_proxy()


def _patch_download():
    try:
        from audio_separator.separator import Separator
        orig_download = Separator.download_file_if_not_exists

        def patched(self, url, output_path):
            if os.path.isfile(output_path):
                return
            try:
                return orig_download(self, url, output_path)
            except RuntimeError:
                # 404 / missing asset in upstream repo: let Separator's except RuntimeError fallback try the secondary repo
                raise
            except Exception as orig_err:
                if "github.com" in url:
                    for prefix in ("https://ghproxy.net/", "https://mirror.ghproxy.com/"):
                        try:
                            return orig_download(self, prefix + url, output_path)
                        except RuntimeError:
                            raise
                        except Exception:
                            pass
                raise orig_err

        Separator.download_file_if_not_exists = patched
    except Exception:
        pass

_patch_download()

LABELS = {
    "vocals": "人声",
    "drums": "鼓",
    "bass": "贝斯",
    "guitar": "吉他",
    "piano": "钢琴",
    "other": "其他",
    "kick": "底鼓",
    "snare": "军鼓",
    "toms": "通鼓",
    "hh": "踩镲",
    "ride": "叮叮镲",
    "crash": "吊镲",
    "lead": "主唱",
    "backing": "和声",
}

DEMUCS_4 = "htdemucs_ft.yaml"
DEMUCS_6 = "htdemucs_6s.yaml"
VOCAL_ROFORMER = "model_bs_roformer_ep_317_sdr_12.9755.ckpt"
DRUMSEP = "MDX23C-DrumSep-aufr33-jarredou.ckpt"
KARAOKE = "mel_band_roformer_karaoke_aufr33_viperx_sdr_10.1956.ckpt"
MODEL_SR = 44100


def say(*parts):
    print(*parts, flush=True)


def progress(pct, message):
    say("PROGRESS", int(pct), message)


def stem(stem_id, path):
    say("STEM " + stem_id + "\t" + LABELS.get(stem_id, stem_id) + "\t" + os.path.abspath(path))


def stem_name(path):
    # audio-separator names its files "<input>_(<Stem>)_<model>.wav" (use the last tag for chained passes)
    matches = re.findall(r"_\(([^)]+)\)", os.path.basename(path))
    return matches[-1].lower() if matches else os.path.splitext(os.path.basename(path))[0].lower()


def device_name():
    try:
        import torch

        if torch.cuda.is_available():
            return "cuda:" + torch.cuda.get_device_name(0)
        if getattr(torch.backends, "mps", None) and torch.backends.mps.is_available():
            return "mps"
    except Exception:
        pass
    return "cpu"


def check():
    try:
        from importlib.metadata import version

        import audio_separator  # noqa: F401

        say("OK", version("audio-separator"), device_name())
        return 0
    except Exception as e:
        say("ERROR", "audio-separator is not installed: " + str(e))
        return 1


def _resample_audio(data, orig_sr, target_sr, target_frames=None):
    """Polyphase FIR resamples (frames, channels) audio cleanly and aligns exact frame count."""
    import numpy as np
    from scipy.signal import resample_poly

    out = np.asarray(data, dtype=np.float64)
    if out.ndim == 1:
        out = out[:, None]
    if int(orig_sr) != int(target_sr):
        g = math.gcd(int(orig_sr), int(target_sr))
        out = resample_poly(out, int(target_sr) // g, int(orig_sr) // g, axis=0)
    if target_frames is not None:
        if len(out) > target_frames:
            out = out[:target_frames]
        elif len(out) < target_frames:
            pad = np.zeros((target_frames - len(out), out.shape[1]), dtype=np.float64)
            out = np.concatenate([out, pad], axis=0)
    peak = float(np.max(np.abs(out))) if len(out) else 0.0
    if peak > 0.999:
        out = out * (0.999 / peak)
    return out.astype(np.float32)


class Runner:
    def __init__(self, out_dir, model_dir, base, target_sr=44100, target_frames=None):
        from audio_separator.separator import Separator

        env_model_dir = os.environ.get("AUDIO_SEPARATOR_MODEL_DIR")
        if env_model_dir:
            os.makedirs(env_model_dir, exist_ok=True)
        self.out_dir = out_dir
        self.base = base
        self.target_sr = int(target_sr)
        self.target_frames = target_frames
        # Neural stems are trained at 44100 Hz; keeping Separator at MODEL_SR prevents filterbank mis-clocking
        self.separator = Separator(
            output_dir=out_dir,
            model_file_dir=model_dir,
            output_format="WAV",
            sample_rate=MODEL_SR,
            use_soundfile=True,
            mdxc_params={
                "segment_size": 256,
                "override_model_segment_size": False,
                "batch_size": 1,
                "overlap": 8,
                "pitch_shift": 0,
            },
            demucs_params={
                "segment_size": "Default",
                "shifts": 2,
                "overlap": 0.25,
                "segments_enabled": True,
            },
        )
        self.loaded = None

    def run(self, model, path):
        """Separates path with model, returns {stem name: file path}."""
        if self.loaded != model:
            self.separator.load_model(model_filename=model)
            self.loaded = model
        files = self.separator.separate(path)
        result = {}
        for f in files:
            full = f if os.path.isabs(f) else os.path.join(self.out_dir, f)
            result[stem_name(full)] = full
        return result

    def keep(self, stem_id, path):
        """Moves a stem to a plain ASCII name, restores original sample rate if needed, and reports it."""
        import soundfile as sf

        target = os.path.join(self.out_dir, self.base + "_" + stem_id + ".wav")
        if os.path.abspath(path) != os.path.abspath(target):
            if os.path.exists(target):
                os.remove(target)
            shutil.move(path, target)

        info = sf.info(target)
        cur_sr = int(info.samplerate)
        cur_frames = int(info.frames)
        if cur_sr != self.target_sr or (self.target_frames is not None and cur_frames != self.target_frames):
            data, cur_sr = sf.read(target, dtype="float32", always_2d=True)
            data = _resample_audio(data, cur_sr, self.target_sr, self.target_frames)
            sf.write(target, data, self.target_sr, subtype="PCM_24")

        stem(stem_id, target)
        return target


def _safe_remove(path):
    try:
        if path and os.path.exists(path):
            os.remove(path)
    except OSError:
        pass


def _consolidate_coherent_lead(v_data, l_data, b_data, sr):
    """Move in-phase correlated lead leakage out of backing into lead while keeping L + B exact."""
    import numpy as np

    L = np.asarray(l_data, dtype=np.float64)
    B = np.asarray(b_data, dtype=np.float64)
    V = np.asarray(v_data, dtype=np.float64)
    step = max(1, int(round(0.010 * sr)))
    win = max(step * 2, int(round(0.025 * sr)))
    if len(L) < win + step * 4 or len(B) != len(L) or len(V) != len(L):
        return l_data, b_data
    nb = (len(L) - win) // step + 1
    alphas = np.zeros(nb, dtype=np.float64)
    for k in range(nb):
        s = k * step
        Lw, Bw, Vw = L[s : s + win], B[s : s + win], V[s : s + win]
        eL = float(np.sum(Lw * Lw))
        eB = float(np.sum(Bw * Bw))
        eV = float(np.sum(Vw * Vw))
        if eL > 0.12 * eV and eL > 1e-8 and eB > 1e-9:
            dot = float(np.sum(Lw * Bw))
            corr = dot / np.sqrt(eL * eB)
            if corr > 0.30:
                gate = min(1.0, (corr - 0.30) / 0.25)
                alphas[k] = gate * float(np.clip(dot / eL, 0.0, 1.50))
    if not np.any(alphas > 1e-4):
        return l_data, b_data
    kern = np.hanning(7)[1:-1]
    kern /= np.sum(kern)
    alphas_sm = np.convolve(np.pad(alphas, (2, 2), mode="edge"), kern, mode="valid")
    centres = np.arange(nb, dtype=np.float64) * step + win * 0.5
    alpha_s = np.interp(np.arange(len(L), dtype=np.float64), centres, alphas_sm)[:, None]
    l_clean = (L + alpha_s * L).astype(np.float32)
    b_clean = (B - alpha_s * L).astype(np.float32)
    return l_clean, b_clean


def separate(args):
    import numpy as np
    import soundfile as sf

    os.makedirs(args.out, exist_ok=True)
    base = re.sub(r"[^A-Za-z0-9_-]+", "_", os.path.splitext(os.path.basename(args.input))[0]).strip("_") or "song"
    model_dir = args.model_dir or os.path.join(os.path.expanduser("~"), ".chost", "models")
    os.makedirs(model_dir, exist_ok=True)

    try:
        info = sf.info(args.input)
        input_sr = int(info.samplerate)
        orig_frames = int(info.frames)
    except Exception:
        input_sr = MODEL_SR
        orig_frames = None

    progress(2, "loading the separation model (the first run downloads it)")
    runner = Runner(args.out, model_dir, base, target_sr=input_sr, target_frames=orig_frames)

    temp_44k = None
    work_input = args.input
    if input_sr != MODEL_SR:
        temp_44k = os.path.join(args.out, base + "__input_44k.wav")
        _safe_remove(temp_44k)
        raw_in, _ = sf.read(args.input, dtype="float32", always_2d=True)
        in_44k = _resample_audio(raw_in, input_sr, MODEL_SR)
        sf.write(temp_44k, in_44k, MODEL_SR, subtype="FLOAT")
        work_input = temp_44k

    try:
        if args.level == "basic":
            progress(5, "separating instruments")
            main = runner.run(DEMUCS_4, work_input)
            for name, path in main.items():
                runner.keep(name, path)
            progress(100, "done")
            return

        # Use high-SDR BS-RoFormer first at native 44.1 kHz model clock
        progress(5, "extracting studio-grade vocal stem (BS-RoFormer)")
        roformer_vocals = None
        instrumental = None
        try:
            roformer_out = runner.run(VOCAL_ROFORMER, work_input)
            roformer_vocals = roformer_out.get("vocals")
            for k, v in roformer_out.items():
                if k in ("instrumental", "no_vocals"):
                    instrumental = v
                    break
        except Exception as e:
            say("WARN", f"BS-RoFormer unavailable ({e}), falling back to Demucs vocals")

        progress(22, "separating instruments")
        if roformer_vocals and instrumental:
            inst_tmp = os.path.join(args.out, base + "__inst_tmp.wav")
            _safe_remove(inst_tmp)
            shutil.move(instrumental, inst_tmp)
            instrumental = inst_tmp
            main = runner.run(DEMUCS_6, instrumental)
            _safe_remove(main.pop("vocals", None))
            _safe_remove(instrumental)
            main["vocals"] = roformer_vocals
        else:
            _safe_remove(roformer_vocals)
            _safe_remove(instrumental)
            main = runner.run(DEMUCS_6, work_input)
            if args.level == "finest":
                ft = runner.run(DEMUCS_4, work_input)
                if "vocals" in ft:
                    _safe_remove(main.get("vocals"))
                    main["vocals"] = ft["vocals"]
                for k, v in ft.items():
                    if k != "vocals":
                        _safe_remove(v)

        if args.level != "finest":
            for name, path in main.items():
                runner.keep(name, path)
            progress(100, "done")
            return

        progress(50, "splitting the drums into kick, snare, toms and cymbals")
        for name, path in main.items():
            if name not in ("drums", "vocals"):
                runner.keep(name, path)

        # Keep chained sub-separations in native 44.1 kHz domain before resampling outputs to input_sr
        drums_44k = main.get("drums")
        if drums_44k:
            drum_parts = runner.run(DRUMSEP, drums_44k)
            runner.keep("drums", drums_44k)
            for name, path in drum_parts.items():
                runner.keep(name, path)

        progress(80, "splitting lead and backing vocals")
        vocals_44k = main.get("vocals")
        if vocals_44k:
            k_out = runner.run(KARAOKE, vocals_44k)
            lead_raw = k_out.get("vocals")
            backing_raw = None
            for k, v in k_out.items():
                if k != "vocals":
                    backing_raw = v
                    break

            # Solo-vocal backing noise gate + orthogonal coherent lead bleed consolidation
            if lead_raw and backing_raw and os.path.exists(backing_raw):
                v_data, v_sr = sf.read(vocals_44k, dtype="float32", always_2d=True)
                b_data, _ = sf.read(backing_raw, dtype="float32", always_2d=True)
                rms_v = float(np.sqrt(np.mean(v_data ** 2)))
                rms_b = float(np.sqrt(np.mean(b_data ** 2)))
                if rms_b < 0.055 * max(rms_v, 1e-9):
                    shutil.copy2(vocals_44k, lead_raw)
                    sf.write(backing_raw, np.zeros_like(v_data), v_sr, subtype="PCM_24")
                else:
                    l_data, _ = sf.read(lead_raw, dtype="float32", always_2d=True)
                    l_clean, b_clean = _consolidate_coherent_lead(v_data, l_data, b_data, v_sr)
                    sf.write(lead_raw, l_clean, v_sr, subtype="FLOAT")
                    sf.write(backing_raw, b_clean, v_sr, subtype="FLOAT")

            runner.keep("vocals", vocals_44k)
            if lead_raw:
                runner.keep("lead", lead_raw)
            if backing_raw:
                runner.keep("backing", backing_raw)
        progress(100, "done")
    finally:
        _safe_remove(temp_44k)


def selftest(args):
    """Writes fake stems to test chost without the models: scaled copies of the input, or the files
    <id>.wav from the folder in CHOST_SELFTEST_STEMS when that is set."""
    import time
    import wave

    os.makedirs(args.out, exist_ok=True)
    names = ["vocals", "drums", "bass", "other"]
    if args.level != "basic":
        names[3:3] = ["guitar", "piano"]
    if args.level == "finest":
        names += ["kick", "snare", "toms", "hh", "ride", "crash", "lead", "backing"]
    with wave.open(args.input, "rb") as src:
        params = src.getparams()
        frames = src.readframes(params.nframes)
    if params.sampwidth != 2:
        raise RuntimeError("selftest needs a 16-bit wav")
    import array

    samples = array.array("h", frames)
    prepared = os.environ.get("CHOST_SELFTEST_STEMS")
    for i, name in enumerate(names):
        progress(100 * i / len(names), "fake " + name)
        if prepared and os.path.exists(os.path.join(prepared, name + ".wav")):
            path = os.path.join(args.out, "selftest_" + name + ".wav")
            shutil.copy(os.path.join(prepared, name + ".wav"), path)
            stem(name, path)
            time.sleep(0.05)
            continue
        gain = 1.0 / (i + 1)
        out = array.array("h", (int(s * gain) for s in samples))
        path = os.path.join(args.out, "selftest_" + name + ".wav")
        with wave.open(path, "wb") as dst:
            dst.setparams(params)
            dst.writeframes(out.tobytes())
        stem(name, path)
        time.sleep(0.05)
    progress(100, "done")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--input")
    parser.add_argument("--out")
    parser.add_argument("--level", choices=["basic", "fine", "finest"], default="finest")
    parser.add_argument("--model-dir")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()

    # stems and labels are UTF-8 whatever the console's code page is
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")

    if args.check:
        if args.selftest:
            say("OK selftest cpu")
            return 0
        return check()
    if not args.input or not args.out:
        parser.error("--input and --out are required")
    try:
        (selftest if args.selftest else separate)(args)
        say("DONE")
        return 0
    except Exception as e:
        traceback.print_exc()
        say("ERROR", str(e) or e.__class__.__name__)
        return 1


if __name__ == "__main__":
    sys.exit(main())
