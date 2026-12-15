#include "AudioConvert.h"

#define DR_WAV_IMPLEMENTATION
#define DR_FLAC_IMPLEMENTATION
#define DR_MP3_IMPLEMENTATION
#include "dr_flac.h"
#include "dr_mp3.h"
#include "dr_wav.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

namespace chost {

bool isPureAscii(const std::string& str)
{
    for (unsigned char c : str)
        if (c >= 0x80)
            return false;
    return true;
}

namespace {

struct Decoded {
    AudioFileInfo info;
    std::vector<float> samples; // interleaved
};

std::string lowerExtension(const std::string& path)
{
    std::string ext = fs::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

// dr_libs take char paths, which on Windows are in the ANSI code page; the _w variants take UTF-16
#ifdef _WIN32
#define CHOST_DR_PATH(p) fs::u8path(p).wstring().c_str()
#define CHOST_DR(fn) fn##_w
#else
#define CHOST_DR_PATH(p) (p).c_str()
#define CHOST_DR(fn) fn
#endif

bool decode(const std::string& path, Decoded& out, bool headerOnly)
{
    const std::string ext = lowerExtension(path);

    if (ext == ".wav" || ext == ".wave")
    {
        drwav wav;
        if (!CHOST_DR(drwav_init_file)(&wav, CHOST_DR_PATH(path), nullptr))
            return false;
        out.info = {wav.sampleRate, wav.channels, wav.totalPCMFrameCount};
        if (!headerOnly)
        {
            out.samples.resize(static_cast<size_t>(wav.totalPCMFrameCount) * wav.channels);
            out.info.frames = drwav_read_pcm_frames_f32(&wav, wav.totalPCMFrameCount, out.samples.data());
            out.samples.resize(static_cast<size_t>(out.info.frames) * wav.channels);
        }
        drwav_uninit(&wav);
        return true;
    }

    if (ext == ".flac")
    {
        drflac* flac = CHOST_DR(drflac_open_file)(CHOST_DR_PATH(path), nullptr);
        if (flac == nullptr)
            return false;
        out.info = {flac->sampleRate, flac->channels, flac->totalPCMFrameCount};
        if (!headerOnly)
        {
            out.samples.resize(static_cast<size_t>(flac->totalPCMFrameCount) * flac->channels);
            out.info.frames = drflac_read_pcm_frames_f32(flac, flac->totalPCMFrameCount, out.samples.data());
            out.samples.resize(static_cast<size_t>(out.info.frames) * flac->channels);
        }
        drflac_close(flac);
        return true;
    }

    if (ext == ".mp3")
    {
        drmp3 mp3;
        if (!CHOST_DR(drmp3_init_file)(&mp3, CHOST_DR_PATH(path), nullptr))
            return false;
        const drmp3_uint64 frames = drmp3_get_pcm_frame_count(&mp3);
        out.info = {mp3.sampleRate, mp3.channels, frames};
        if (!headerOnly)
        {
            out.samples.resize(static_cast<size_t>(frames) * mp3.channels);
            out.info.frames = drmp3_read_pcm_frames_f32(&mp3, frames, out.samples.data());
            out.samples.resize(static_cast<size_t>(out.info.frames) * mp3.channels);
        }
        drmp3_uninit(&mp3);
        return true;
    }

    return false;
}

double besselI0(double x)
{
    double sum = 1.0;
    double term = 1.0;
    const double x2 = 0.25 * x * x;
    for (int k = 1; k <= 12; ++k)
    {
        term *= x2 / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
    }
    return sum;
}

// 32-tap Kaiser-windowed sinc polyphase FIR resampler: eliminates linear-interpolation HF aliasing & roll-off
std::vector<float> resample(const std::vector<float>& in, uint32_t channels, uint32_t inRate, uint32_t outRate)
{
    if (inRate == outRate || in.empty() || channels == 0)
        return in;

    const double ratio = static_cast<double>(inRate) / outRate;
    const int64_t inFrames = static_cast<int64_t>(in.size() / channels);
    const int64_t outFrames = static_cast<int64_t>(std::floor(static_cast<double>(inFrames) / ratio));
    if (outFrames <= 0 || inFrames <= 0)
        return {};

    constexpr int kTaps = 32;
    constexpr int kHalf = kTaps / 2 - 1;
    constexpr int kPhases = 512;
    constexpr double kBeta = 8.5;
    constexpr double kPi = 3.14159265358979323846;

    const double cutoff = 0.46 * std::min(1.0, static_cast<double>(outRate) / static_cast<double>(inRate));
    const double i0Beta = besselI0(kBeta);
    std::vector<float> table(static_cast<size_t>(kPhases + 1) * kTaps);
    for (int p = 0; p <= kPhases; ++p)
    {
        const double frac = static_cast<double>(p) / static_cast<double>(kPhases);
        double sum = 0.0;
        double row[kTaps];
        for (int k = 0; k < kTaps; ++k)
        {
            const double x = static_cast<double>(k - kHalf) - frac;
            const double sinc = std::abs(x) < 1e-9 ? 2.0 * cutoff
                                                   : std::sin(2.0 * kPi * cutoff * x) / (kPi * x);
            const double u = (2.0 * (static_cast<double>(k) - frac) / static_cast<double>(kTaps - 1)) - 1.0;
            const double arg = std::max(0.0, 1.0 - u * u);
            const double win = besselI0(kBeta * std::sqrt(arg)) / i0Beta;
            row[k] = sinc * win;
            sum += row[k];
        }
        const double inv = sum != 0.0 ? 1.0 / sum : 1.0;
        float* dst = &table[static_cast<size_t>(p) * kTaps];
        for (int k = 0; k < kTaps; ++k)
            dst[k] = static_cast<float>(row[k] * inv);
    }

    std::vector<float> out(static_cast<size_t>(outFrames) * channels);

    for (int64_t n = 0; n < outFrames; ++n)
    {
        const double t = static_cast<double>(n) * ratio;
        const int64_t base = static_cast<int64_t>(std::floor(t));
        const double frac = t - static_cast<double>(base);
        const double pScaled = frac * static_cast<double>(kPhases);
        const int p0 = std::clamp(static_cast<int>(pScaled), 0, kPhases - 1);
        const float pf = static_cast<float>(pScaled - static_cast<double>(p0));
        const float* h0 = &table[static_cast<size_t>(p0) * kTaps];
        const float* h1 = &table[static_cast<size_t>(p0 + 1) * kTaps];

        if (channels == 2)
        {
            float accL = 0.0f;
            float accR = 0.0f;
            for (int k = 0; k < kTaps; ++k)
            {
                const int64_t idx = std::clamp<int64_t>(base - kHalf + k, 0, inFrames - 1);
                const float w = h0[k] + pf * (h1[k] - h0[k]);
                const size_t pos = static_cast<size_t>(idx) * 2;
                accL += in[pos] * w;
                accR += in[pos + 1] * w;
            }
            const size_t oPos = static_cast<size_t>(n) * 2;
            out[oPos] = accL;
            out[oPos + 1] = accR;
        }
        else
        {
            const size_t oPos = static_cast<size_t>(n) * channels;
            for (uint32_t c = 0; c < channels; ++c)
                out[oPos + c] = 0.0f;
            for (int k = 0; k < kTaps; ++k)
            {
                const int64_t idx = std::clamp<int64_t>(base - kHalf + k, 0, inFrames - 1);
                const float w = h0[k] + pf * (h1[k] - h0[k]);
                const size_t iPos = static_cast<size_t>(idx) * channels;
                for (uint32_t c = 0; c < channels; ++c)
                    out[oPos + c] += in[iPos + c] * w;
            }
        }
    }
    return out;
}

} // namespace

bool probeAudioFile(const std::string& path, AudioFileInfo& info)
{
    Decoded d;
    if (!decode(path, d, true))
        return false;
    info = d.info;
    return true;
}

bool computePeaks(const std::string& path, size_t buckets, std::vector<float>& peaks, AudioFileInfo& info)
{
    Decoded d;
    if (buckets == 0 || !decode(path, d, false) || d.info.channels == 0 || d.info.frames == 0)
        return false;
    info = d.info;

    peaks.assign(buckets, 0.0f);
    const uint32_t channels = d.info.channels;
    for (uint64_t frame = 0; frame < d.info.frames; ++frame)
    {
        const size_t bucket = static_cast<size_t>(frame * buckets / d.info.frames);
        float& peak = peaks[bucket];
        for (uint32_t c = 0; c < channels; ++c)
            peak = std::max(peak, std::fabs(d.samples[static_cast<size_t>(frame) * channels + c]));
    }
    return true;
}

bool readAudioFile(const std::string& path, std::vector<float>& samples, AudioFileInfo& info)
{
    Decoded d;
    if (!decode(path, d, false) || d.info.channels == 0)
        return false;
    samples = std::move(d.samples);
    info = d.info;
    return true;
}

bool writeWavFile(const std::string& path, const std::vector<float>& samples, uint32_t channels, uint32_t sampleRate, std::string& error)
{
    drwav_data_format format{};
    format.container = drwav_container_riff;
    format.format = DR_WAVE_FORMAT_IEEE_FLOAT;
    format.channels = channels;
    format.sampleRate = sampleRate;
    format.bitsPerSample = 32;
    drwav wav;
#ifdef _WIN32
    const bool opened = drwav_init_file_write_w(&wav, fs::u8path(path).wstring().c_str(), &format, nullptr);
#else
    const bool opened = drwav_init_file_write(&wav, path.c_str(), &format, nullptr);
#endif
    if (!opened)
    {
        error = "could not write " + path;
        return false;
    }
    const drwav_uint64 frames = samples.size() / channels;
    const drwav_uint64 written = drwav_write_pcm_frames(&wav, frames, samples.data());
    drwav_uninit(&wav);
    if (written != frames)
    {
        error = "could not write " + path;
        return false;
    }
    return true;
}

std::string prepareAudioFile(const std::string& path, uint32_t engineRate, const std::string& cacheDir, std::string& error)
{
    AudioFileInfo info;
    if (!probeAudioFile(path, info) || engineRate == 0)
    {
        error = "could not probe " + path;
        return {};
    }

    const bool ascii = isPureAscii(path);
    const std::string ext = lowerExtension(path);
    const bool isWav = (ext == ".wav" || ext == ".wave");

    // Carla on Windows can safely load a file directly ONLY if it is already a WAV,
    // matches the engine sample rate (avoiding 2.5 player buffer overflow crash),
    // and has a pure ASCII path (avoiding Carla ANSI filepath corruption).
    if (info.sampleRate == engineRate && ascii && isWav)
        return path;

    // The cache key (64-bit FNV-1a): the full path, when the file was last written, its size and the engine
    // rate. Two files with the same name in different folders (every song has a "vocals" stem), a file
    // rewritten in place (stems separated again, a re-export) and another engine rate each get a cached copy
    // of their own; a stale copy is never played.
    uint64_t hash = 14695981039346656037ULL;
    auto mix = [&hash](uint64_t value) {
        for (int i = 0; i < 8; ++i)
        {
            hash ^= (value >> (8 * i)) & 0xFFu;
            hash *= 1099511628211ULL;
        }
    };
    for (unsigned char c : path)
    {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    std::error_code ec;
    const auto lastWrite = fs::last_write_time(fs::u8path(path), ec);
    mix(ec ? 0 : static_cast<uint64_t>(lastWrite.time_since_epoch().count()));
    const auto size = fs::file_size(fs::u8path(path), ec);
    mix(ec ? 0 : static_cast<uint64_t>(size));
    mix(engineRate);

    fs::create_directories(fs::u8path(cacheDir), ec);

    // An ASCII name keeps its stem in front of the key, so Carla still shows a recognisable plugin name;
    // other names (Chinese, ...) are the key alone, as Carla 2.5 on Windows can't open them.
    char key[24];
    std::snprintf(key, sizeof(key), "%016llx", static_cast<unsigned long long>(hash));
    const fs::path outPath = fs::u8path(cacheDir) / (ascii ? fs::u8path(path).stem().string() + "." + key + ".wav"
                                                           : std::string("chost_") + key + ".wav");

    // Cache hit: avoid re-decoding
    if (fs::exists(outPath, ec))
        return outPath.u8string();

    Decoded d;
    if (!decode(path, d, false) || d.info.channels == 0)
    {
        error = "could not decode " + path;
        return {};
    }

    const std::vector<float>& converted = (d.info.sampleRate == engineRate)
        ? d.samples
        : resample(d.samples, d.info.channels, d.info.sampleRate, engineRate);

    drwav_data_format format{};
    format.container = drwav_container_riff;
    format.format = DR_WAVE_FORMAT_IEEE_FLOAT;
    format.channels = d.info.channels;
    format.sampleRate = engineRate;
    format.bitsPerSample = 32;

    // written under a name of its own and renamed when complete: a crash (or another chost) in the middle
    // of writing must not leave a half file that later looks like a cache hit
    const fs::path partPath = fs::u8path(outPath.u8string() + ".part" +
                                         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    drwav wav;
#ifdef _WIN32
    const bool opened = drwav_init_file_write_w(&wav, partPath.wstring().c_str(), &format, nullptr);
#else
    const bool opened = drwav_init_file_write(&wav, partPath.string().c_str(), &format, nullptr);
#endif
    if (!opened)
    {
        error = "could not write " + outPath.u8string();
        return {};
    }
    const drwav_uint64 frames = converted.size() / d.info.channels;
    const drwav_uint64 written = drwav_write_pcm_frames(&wav, frames, converted.data());
    drwav_uninit(&wav);

    if (written != frames)
    {
        fs::remove(partPath, ec);
        error = "could not write " + outPath.u8string();
        return {};
    }
    fs::rename(partPath, outPath, ec);
    if (ec)
    {
        // another chost finished the same copy first (Windows won't rename over it): use that one
        std::error_code ignored;
        fs::remove(partPath, ignored);
        if (!fs::exists(outPath, ignored))
        {
            error = "could not write " + outPath.u8string();
            return {};
        }
    }
    return outPath.u8string();
}

} // namespace chost
