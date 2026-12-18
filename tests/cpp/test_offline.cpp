// chost-test-offline: chost-render's offline engine.
//   chost-test-offline
//       the session tempo in an export: carla's tempo-synced LFO (sawtooth, 1 beat) must repeat every
//       60 / BPM seconds of rendered audio
//   chost-test-offline make-project <dir> <tracks>
//       saves <dir>/heavy.chost for tests/check_render.py: <dir>/t00.wav ... as tracks, each with two
//       inserts and a send to a bus with an insert. Made offline, because building a big project quickly
//       in the live engine crashes carla 2.5 too often to test with (docs/AUDIT.md, finding #20).

#include "check.h"
#include "core/AudioConvert.h"
#include "core/HostEngine.h"
#include "core/Session.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

static int makeProject(const std::string& dir, int count)
{
    const std::string gain = "lv2:http://kxstudio.sf.net/carla/plugins/audiogain_s";
    chost::HostEngine host;
    if (!host.startOffline(48000, 256))
    {
        std::printf("no offline engine: %s\n", host.lastError().c_str());
        return 1;
    }
    chost::Session s(host);
    s.init();
    const int bus = s.addTrack("Reverb", chost::TrackKind::Bus);
    bool ok = bus >= 0 && s.addInsert(bus, gain);
    for (int k = 0; k < count && ok; ++k)
    {
        char file[32];
        std::snprintf(file, sizeof file, "/t%02d.wav", k);
        const int t = s.addTrack("track");
        ok = t >= 0 && s.setTrackFile(t, dir + file) && s.addInsert(t, gain) && s.addInsert(t, gain) &&
             s.setSend(t, s.tracks()[static_cast<size_t>(bus)].uid, 0.2f);
    }
    ok = ok && s.save(dir + "/heavy.chost");
    std::printf(ok ? "PROJECT %s/heavy.chost\n" : "ERROR %s\n", ok ? dir.c_str() : s.lastError().c_str());
    host.stop();
    return ok ? 0 : 1;
}

int main(int argc, char** argv)
{
    if (argc == 4 && std::strcmp(argv[1], "make-project") == 0)
        return makeProject(argv[2], std::atoi(argv[3]));

    chost::HostEngine host;
    if (!host.startOffline(48000, 256))
    {
        std::printf("  FAIL  no offline engine: %s\n", host.lastError().c_str());
        return 1;
    }
    chost::Session s(host);
    s.init();
    host.addInternalPlugin("lfo", "lfo");
    const uint lfo = host.pluginCount() - 1;
    host.setParameter(lfo, 0, 2.0f); // sawtooth
    const uint32_t out = static_cast<uint32_t>(host.findParameter(lfo, "LFO Out"));
    std::printf("the session tempo reaches tempo-synced plugins (offline)\n");
    std::vector<float> l(256), r(256);
    uint64_t frame = 0;
    for (double bpm : {90.0, 120.0, 150.0})
    {
        s.setTempo(bpm);
        std::vector<double> drops;
        float last = 0;
        for (int b = 0; b < 4 * 48000 / 256; ++b, frame += 256)
        {
            host.renderBlock(l.data(), r.data(), 256);
            const float v = host.parameterValue(lfo, out);
            if (v < last - 0.5f)
                drops.push_back(frame / 48000.0);
            last = v;
        }
        const double period = drops.size() < 3 ? 0.0 : (drops.back() - drops[1]) / static_cast<double>(drops.size() - 2);
        const double want = 60.0 / bpm;
        CHECK(std::fabs(period - want) < 0.03 * want, "session at %.0f BPM: the plugin hears %.1f BPM", bpm, period > 0 ? 60.0 / period : 0.0);
    }
    host.stop();

    // Kernel Director offline consistency + .chost persistence
    std::printf("Kernel Director modulation in offline render & .chost round-trip\n");
    {
        namespace fs = std::filesystem;
        const fs::path tmpDir = fs::temp_directory_path() / "chost-director-offline";
        fs::remove_all(tmpDir);
        fs::create_directories(tmpDir);
        const fs::path wavPath = tmpDir / "tone.wav";
        const fs::path sessionPath = tmpDir / "dir.chost";

        const uint32_t rate = 48000;
        const size_t totalFrames = rate; // 1.0 s
        std::vector<float> stereo(totalFrames * 2);
        for (size_t i = 0; i < totalFrames; ++i)
            stereo[2 * i] = stereo[2 * i + 1] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * i / rate));
        std::string err;
        chost::writeWavFile(wavPath.u8string(), stereo, 2, rate, err);

        {
            chost::HostEngine saveHost;
            if (saveHost.startOffline(rate, 256))
            {
                chost::Session ss(saveHost);
                ss.init();
                const int tr = ss.addTrack("Lead");
                if (tr >= 0)
                    ss.setTrackFile(tr, wavPath.u8string());
                chost::DirectorState ds;
                ds.enabled = true;
                ds.followPlayhead = true;
                chost::syncDirectorSections(ds, {{0.0, "Quiet"}, {0.5, "Loud"}});
                ds.sections[0].macros[static_cast<size_t>(chost::MacroId::Energy)] = {0.0f, 0.0f};
                ds.sections[1].macros[static_cast<size_t>(chost::MacroId::Energy)] = {100.0f, 100.0f};
                chost::MacroBinding b;
                b.macro = chost::MacroId::Energy;
                b.target = chost::BindingTarget::TrackVolume;
                b.track = ss.tracks()[0].uid;
                b.minValue = -18.0f;
                b.maxValue = 0.0f;
                ds.bindings.push_back(b);
                ss.setDirector(ds);
                ss.save(sessionPath.u8string());
                saveHost.stop();
            }
        }

        chost::HostEngine renderHost;
        if (renderHost.startOffline(rate, 256))
        {
            chost::Session rs(renderHost);
            const bool loaded = rs.load(sessionPath.u8string());
            CHECK(loaded && rs.director().enabled && rs.director().sections.size() == 2 && rs.director().bindings.size() == 1,
                  "director state & bindings loaded from .chost");
            std::vector<float> rl(256), rr(256);
            double sumSqFirst = 0.0, sumSqSecond = 0.0;
            size_t countFirst = 0, countSecond = 0;
            for (size_t done = 0; done < rate; done += 256)
            {
                const double sec = static_cast<double>(done) / rate;
                rs.evaluateDirector(sec, 1.0);
                renderHost.renderBlock(rl.data(), rr.data(), 256);
                if (sec >= 0.1 && sec < 0.45)
                {
                    for (float v : rl) { sumSqFirst += v * v; ++countFirst; }
                }
                else if (sec >= 0.6 && sec < 0.95)
                {
                    for (float v : rl) { sumSqSecond += v * v; ++countSecond; }
                }
            }
            const double rms1 = countFirst ? std::sqrt(sumSqFirst / countFirst) : 0.0;
            const double rms2 = countSecond ? std::sqrt(sumSqSecond / countSecond) : 0.0;
            const double diffDb = (rms1 > 1e-6 && rms2 > 1e-6) ? 20.0 * std::log10(rms2 / rms1) : 0.0;
            CHECK(diffDb > 12.0, "offline director energy modulation makes second half %.1f dB louder", diffDb);
            renderHost.stop();
        }
        fs::remove_all(tmpDir);
    }

    return check::failures();
}
