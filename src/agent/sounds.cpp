#include "agent/sounds.h"

#include <windows.h>

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <xaudio2.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "common/language.h"
#include "script/files.h"

#pragma comment(lib, "mfuuid.lib")

namespace lens::sounds {
namespace {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

constexpr std::size_t kMostAtOnce = 64;                  // the oldest makes room for a new one
constexpr std::size_t kLongest = 128 * 1024 * 1024;      // of one file after reading: 12 minutes in stereo
constexpr std::size_t kKept = 48 * 1024 * 1024;          // of files that nothing plays right now
constexpr float kHighestPitch = 4;

struct Samples {
    WAVEFORMATEX format{};
    std::vector<std::uint8_t> bytes;
};

struct Kept {
    fs::file_time_type time{};
    std::uintmax_t size = 0;
    std::shared_ptr<const Samples> samples;
    std::uint64_t used = 0;
};

struct Playing : Sound {
    std::shared_ptr<const Samples> samples;
    IXAudio2SourceVoice* voice = nullptr;
    std::optional<Point> seen;
    bool nowhere = false;  // nobody can tell where it is
    bool running = false;
    bool heard = false;
    double nearest = HUGE_VAL;
};

struct Engine final : IXAudio2EngineCallback {
    ComPtr<IXAudio2> audio;
    IXAudio2MasteringVoice* master = nullptr;
    std::atomic<bool> broken{false};
    void STDMETHODCALLTYPE OnProcessingPassStart() override {}
    void STDMETHODCALLTYPE OnProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnCriticalError(HRESULT) override { broken = true; }
    ~Engine() {
        if (master) master->DestroyVoice();
        if (audio) audio->UnregisterForCallbacks(this);
    }
};

// These are looked up when a script plays something, so that the agent also loads into a Windows without them.
template <class F> F* system_function(const wchar_t* library, const char* name) {
    const HMODULE m = LoadLibraryExW(library, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return m ? reinterpret_cast<F*>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}

struct State {
    std::mutex mutex;
    std::condition_variable wake;
    std::map<int, Playing> all;
    int last = 0;
    std::deque<fs::path> to_read;
    std::map<fs::path, Kept> kept;
    std::uint64_t uses = 0;
    std::unique_ptr<Engine> engine;
    std::vector<std::string> messages;
    std::thread reader;
    bool ending = false;
};
// Never destroyed: when a game ends, its threads are gone before the destructors run.
State& state() {
    static State& s = *new State;
    return s;
}
std::atomic<std::size_t> g_count{0};

std::string code(HRESULT r) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08X", static_cast<unsigned>(r));
    return text;
}

std::unique_ptr<Engine> make_engine(std::string& error) {
    auto e = std::make_unique<Engine>();
    const auto create = system_function<HRESULT WINAPI(IXAudio2**, UINT32, XAUDIO2_PROCESSOR)>(L"xaudio2_9.dll", "XAudio2Create");
    HRESULT r = create ? create(&e->audio, 0, XAUDIO2_DEFAULT_PROCESSOR) : E_NOTIMPL;
    if (SUCCEEDED(r)) r = e->audio->RegisterForCallbacks(e.get());
    if (SUCCEEDED(r)) r = e->audio->CreateMasteringVoice(&e->master, 2);
    if (SUCCEEDED(r)) return e;
    error = tr("Windows cannot play sounds right now; is there a speaker? ", "Windows 现在无法播放声音，是否接了扬声器？") + code(r);
    return nullptr;
}

std::shared_ptr<const Samples> read(const fs::path& file, std::string& error) {
    static const auto create_type = system_function<HRESULT WINAPI(IMFMediaType**)>(L"mfplat.dll", "MFCreateMediaType");
    static const auto open = system_function<HRESULT WINAPI(LPCWSTR, IMFAttributes*, IMFSourceReader**)>(L"mfreadwrite.dll", "MFCreateSourceReaderFromURL");
    if (!create_type || !open) {
        error = tr("This Windows comes without Media Foundation, which reads sounds", "这个 Windows 没有读取声音所需的 Media Foundation");
        return nullptr;
    }
    constexpr DWORD kSound = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> own, wanted, given;
    UINT32 channels = 0, rate = 0;
    HRESULT r = open(fs::path(file).make_preferred().c_str(), nullptr, &reader);
    if (SUCCEEDED(r)) r = reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    if (SUCCEEDED(r)) r = reader->SetStreamSelection(kSound, TRUE);
    if (SUCCEEDED(r)) r = reader->GetNativeMediaType(kSound, 0, &own);
    if (SUCCEEDED(r)) r = own->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
    if (SUCCEEDED(r)) r = own->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    if (SUCCEEDED(r)) r = create_type(&wanted);
    if (SUCCEEDED(r)) {
        channels = std::clamp<UINT32>(channels, 1, 2);
        rate = std::clamp<UINT32>(rate, XAUDIO2_MIN_SAMPLE_RATE, XAUDIO2_MAX_SAMPLE_RATE);
        wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        wanted->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        wanted->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        wanted->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
        wanted->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
        wanted->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, channels * 2);
        wanted->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, channels * 2 * rate);
        wanted->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        r = reader->SetCurrentMediaType(kSound, nullptr, wanted.Get());
    }
    // Some formats, such as MP3 at a low rate, tell their real rate only now.
    if (SUCCEEDED(r)) r = reader->GetCurrentMediaType(kSound, &given);
    if (SUCCEEDED(r)) channels = MFGetAttributeUINT32(given.Get(), MF_MT_AUDIO_NUM_CHANNELS, channels), rate = MFGetAttributeUINT32(given.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    auto out = std::make_shared<Samples>();
    while (SUCCEEDED(r)) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        ComPtr<IMFMediaBuffer> buffer;
        r = reader->ReadSample(kSound, 0, nullptr, &flags, nullptr, &sample);
        if (FAILED(r) || flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        BYTE* data = nullptr;
        DWORD size = 0;
        r = sample->ConvertToContiguousBuffer(&buffer);
        if (SUCCEEDED(r)) r = buffer->Lock(&data, nullptr, &size);
        if (FAILED(r)) break;
        if (out->bytes.size() + size <= kLongest) out->bytes.insert(out->bytes.end(), data, data + size);
        else error = tr("The sound is too long; 10 minutes are possible", "声音太长，最多约 10 分钟");
        buffer->Unlock();
        if (!error.empty()) return nullptr;
    }
    const auto block = static_cast<WORD>(channels * 2);
    if (SUCCEEDED(r)) out->bytes.resize(out->bytes.size() / block * block);
    if (FAILED(r) || out->bytes.empty()) {
        error = r == MF_E_UNSUPPORTED_BYTESTREAM_TYPE || r == MF_E_TOPO_CODEC_NOT_FOUND || r == MF_E_INVALIDSTREAMNUMBER || r == MF_E_INVALIDMEDIATYPE
                    ? tr("Windows does not know this kind of sound; WAV, MP3, M4A and FLAC work", "Windows 不认识这种声音，可以用 WAV、MP3、M4A 和 FLAC")
                    : tr("The sound cannot be read: ", "无法读取声音：") + code(FAILED(r) ? r : MF_E_INVALID_FORMAT);
        return nullptr;
    }
    out->bytes.shrink_to_fit();
    out->format = {WAVE_FORMAT_PCM, static_cast<WORD>(channels), rate, rate * block, block, 16, 0};
    return out;
}

// ---- with the lock held ----

void silence(Playing& p) {
    if (p.voice) p.voice->DestroyVoice();
    p.voice = nullptr;
}
std::map<int, Playing>::iterator forget(State& s, std::map<int, Playing>::iterator it, std::vector<Playing>& gone) {
    silence(it->second);
    gone.push_back(std::move(it->second));  // its objects are let go of after the lock
    it = s.all.erase(it);
    g_count = s.all.size();
    return it;
}
void say(State& s, const Playing& p, const std::string& text) { s.messages.push_back("[" + p.script + "] " + script::utf8(p.file.filename()) + ": " + text); }

// Brings the voice in line with what is wanted, and makes it first if everything for it is there.
void apply(State& s, Playing& p) {
    if (!p.samples || !s.engine || (p.placed() && !p.seen && !p.nowhere)) return;
    const WAVEFORMATEX& f = p.samples->format;
    if (!p.voice) {
        XAUDIO2_BUFFER b{};
        b.Flags = XAUDIO2_END_OF_STREAM;
        b.AudioBytes = static_cast<UINT32>(p.samples->bytes.size());
        b.pAudioData = p.samples->bytes.data();
        if (p.loop) b.LoopCount = XAUDIO2_LOOP_INFINITE;
        if (FAILED(s.engine->audio->CreateSourceVoice(&p.voice, &f, 0, kHighestPitch))) p.voice = nullptr;
        else if (FAILED(p.voice->SubmitSourceBuffer(&b))) silence(p);
        if (!p.voice) return;
    }
    std::array<double, 2> ears{1, 1};
    if (p.seen) {
        ears = loudness(*p.seen, p.close, p.reach);
        p.nearest = std::min(p.nearest, std::hypot((*p.seen)[0], (*p.seen)[1], (*p.seen)[2]));
    }
    p.heard |= ears[0] + ears[1] > 0;
    float levels[4]{};  // for each ear, how much of every channel
    for (std::size_t ear = 0; ear < 2; ++ear)
        for (std::size_t c = 0; c < f.nChannels; ++c)
            levels[ear * f.nChannels + c] = static_cast<float>(p.volume * ears[ear] * (f.nChannels == 1 ? 1.0 : p.seen ? 0.5 : c == ear ? 1.0 : 0.0));
    p.voice->SetOutputMatrix(nullptr, f.nChannels, 2, levels);
    p.voice->SetFrequencyRatio(static_cast<float>(p.pitch));
    if (p.running == !p.paused) return;
    p.running = !p.paused;
    if (p.running) p.voice->Start();
    else p.voice->Stop();
}

bool ended(const Playing& p) {
    if (!p.voice) return false;
    XAUDIO2_VOICE_STATE now{};
    p.voice->GetState(&now, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    return now.BuffersQueued == 0;
}

void tidy(State& s, std::vector<Playing>& gone) {
    const bool broken = s.engine && s.engine->broken;
    for (auto it = s.all.begin(); it != s.all.end();) {
        Playing& p = it->second;
        if (!(broken && p.voice) && !ended(p)) {
            ++it;
            continue;
        }
        if (!broken && p.seen && !p.heard) {
            char text[256];
            std::snprintf(text, sizeof(text), tr("too far away to be heard: at a distance of %.0f, but it only carries %.0f. Give a larger `far`, or the player as `ear`", "离得太远，听不到：距离 %.0f，而声音只传到 %.0f。请把 far 调大，或用 ear 指定玩家"), p.nearest, p.reach);
            const std::string line = "[" + p.script + "] " + script::utf8(p.file.filename()) + ": " + text;
            if (std::find(s.messages.begin(), s.messages.end(), line) == s.messages.end()) s.messages.push_back(line);
        }
        it = forget(s, it, gone);
    }
    if (broken) s.engine.reset();  // the next sound makes a new one
}

void make_room(State& s) {
    std::size_t idle = 0;
    for (const auto& [file, k] : s.kept)
        if (k.samples.use_count() == 1) idle += k.samples->bytes.size();
    while (idle > kKept) {
        auto oldest = s.kept.end();
        for (auto it = s.kept.begin(); it != s.kept.end(); ++it)
            if (it->second.samples.use_count() == 1 && (oldest == s.kept.end() || it->second.used < oldest->second.used)) oldest = it;
        if (oldest == s.kept.end()) break;
        idle -= oldest->second.samples->bytes.size();
        s.kept.erase(oldest);
    }
}

// ---- the thread that reads files ----

void work(State& s) {
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    const auto start = system_function<HRESULT WINAPI(ULONG, DWORD)>(L"mfplat.dll", "MFStartup");
    const auto end = system_function<HRESULT WINAPI()>(L"mfplat.dll", "MFShutdown");
    const bool media = start && SUCCEEDED(start(MF_VERSION, MFSTARTUP_LITE));
    std::unique_lock lock(s.mutex);
    while (true) {
        s.wake.wait(lock, [&] { return s.ending || !s.to_read.empty(); });
        if (s.ending) break;
        const fs::path file = std::move(s.to_read.front());
        s.to_read.pop_front();
        const auto waits = [&](const Playing& p) { return !p.samples && p.file == file; };
        if (std::none_of(s.all.begin(), s.all.end(), [&](const auto& p) { return waits(p.second); })) continue;
        const bool engine = s.engine != nullptr;
        Kept fresh;
        if (const auto it = s.kept.find(file); it != s.kept.end()) fresh = it->second;
        lock.unlock();
        std::string error;
        std::unique_ptr<Engine> made = engine ? nullptr : make_engine(error);
        if (error.empty()) {
            std::error_code failed;
            const auto time = fs::last_write_time(file, failed);
            const auto size = failed ? 0 : fs::file_size(file, failed);
            try {
                if (!fresh.samples || failed || fresh.time != time || fresh.size != size) fresh = {time, size, read(file, error), 0};
            } catch (const std::exception&) {
                fresh = {};
                error = tr("There is not enough memory for this sound", "内存不够，放不下这个声音");
            }
        }
        lock.lock();
        if (made) s.engine = std::move(made);
        if (fresh.samples) {
            fresh.used = ++s.uses;
            s.kept[file] = fresh;
        }
        std::vector<Playing> gone;
        bool told = false;
        for (auto it = s.all.begin(); it != s.all.end();) {
            Playing& p = it->second;
            if (!waits(p)) {
                ++it;
            } else if (fresh.samples) {
                p.samples = fresh.samples;
                apply(s, p);
                ++it;
            } else {
                if (!std::exchange(told, true)) say(s, p, error);
                it = forget(s, it, gone);
            }
        }
        fresh.samples.reset();
        make_room(s);
        lock.unlock();
        gone.clear();
        lock.lock();
    }
    lock.unlock();
    if (media) end();
    if (com) CoUninitialize();
}

}  // namespace

std::array<double, 2> loudness(const Point& seen, double close, double reach) {
    const double distance = std::hypot(seen[0], seen[1], seen[2]);
    if (distance >= reach) return {0, 0};
    // Half as loud at twice the distance, and on top of that evenly down to nothing.
    const double loud = distance <= close ? 1 : close / distance * (reach - distance) / (reach - close);
    // Within `close` the side matters less and less, so that nothing jumps from ear to ear when it passes through the head.
    const double side = 0.8 * seen[0] / std::max({distance, close, 1e-9});
    const double turn = (side + 1) * 3.14159265358979323846 / 4;
    return {loud * std::min(1.0, std::sqrt(2.0) * std::cos(turn)), loud * std::min(1.0, std::sqrt(2.0) * std::sin(turn))};
}

int add(Sound sound) {
    State& s = state();
    std::vector<Playing> gone;
    std::lock_guard lock(s.mutex);
    if (s.ending) return 0;
    tidy(s, gone);
    if (s.all.size() >= kMostAtOnce) {
        const auto once = std::find_if(s.all.begin(), s.all.end(), [](const auto& p) { return !p.second.loop; });
        forget(s, once == s.all.end() ? s.all.begin() : once, gone);
    }
    if (!s.reader.joinable()) s.reader = std::thread([&s] { work(s); });
    Playing p;
    static_cast<Sound&>(p) = std::move(sound);
    if (std::find(s.to_read.begin(), s.to_read.end(), p.file) == s.to_read.end()) s.to_read.push_back(p.file);
    s.all.emplace(++s.last, std::move(p));
    g_count = s.all.size();
    s.wake.notify_all();
    return s.last;
}

bool change(int id, const void* owner, const Change& c) {
    State& s = state();
    std::vector<Playing> gone;
    std::lock_guard lock(s.mutex);
    tidy(s, gone);
    const auto it = s.all.find(id);
    if (it == s.all.end() || it->second.owner != owner) return false;
    Playing& p = it->second;
    if (c.volume) p.volume = *c.volume;
    if (c.pitch) p.pitch = *c.pitch;
    if (c.paused) p.paused = *c.paused;
    if (c.at) p.at = c.at, p.on = nullptr;
    apply(s, p);
    return true;
}

bool playing(int id, const void* owner) {
    State& s = state();
    std::vector<Playing> gone;
    std::lock_guard lock(s.mutex);
    tidy(s, gone);
    const auto it = s.all.find(id);
    return it != s.all.end() && it->second.owner == owner;
}

template <class Is> static void stop_if(Is is) {
    State& s = state();
    std::vector<Playing> gone;
    std::lock_guard lock(s.mutex);
    for (auto it = s.all.begin(); it != s.all.end();) it = is(it->first, it->second) ? forget(s, it, gone) : std::next(it);
}
void stop(int id, const void* owner) {
    stop_if([&](int other, const Playing& p) { return other == id && p.owner == owner; });
}
void stop_all(const void* owner) {
    stop_if([&](int, const Playing& p) { return p.owner == owner; });
}

bool any() { return g_count > 0; }
void update() {
    State& s = state();
    std::vector<Playing> gone;
    std::lock_guard lock(s.mutex);
    tidy(s, gone);
}
std::vector<std::string> take_messages() {
    State& s = state();
    std::lock_guard lock(s.mutex);
    return std::exchange(s.messages, {});
}

std::vector<Placed> placed() {
    State& s = state();
    std::vector<Placed> out;
    std::lock_guard lock(s.mutex);
    for (const auto& [id, p] : s.all)
        if (p.placed()) out.push_back({id, p.at, p.on, p.ear});
    return out;
}
void place(int id, const std::optional<Point>& seen) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    const auto it = s.all.find(id);
    if (it == s.all.end()) return;
    if (seen) it->second.seen = seen;
    else it->second.nowhere = true;
    apply(s, it->second);
}
void lost(int id) {
    State& s = state();
    std::vector<Playing> gone;
    std::lock_guard lock(s.mutex);
    const auto it = s.all.find(id);
    if (it == s.all.end()) return;
    if (it->second.loop || !it->second.seen) forget(s, it, gone);
    else gone.push_back({}), std::swap(gone.back().on, it->second.on);  // no longer placed(), but still seen where it was
}

void shutdown() {
    State& s = state();
    std::vector<Playing> gone;
    {
        std::lock_guard lock(s.mutex);
        s.ending = true;
        for (auto it = s.all.begin(); it != s.all.end();) it = forget(s, it, gone);
    }
    s.wake.notify_all();
    if (s.reader.joinable()) s.reader.join();
    std::lock_guard lock(s.mutex);
    s.engine.reset();
    s.kept.clear();
}

}  // namespace lens::sounds
