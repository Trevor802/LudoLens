#include "agent/game_volume.h"

#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <windows.h>
#include <wrl/client.h>

#include <chrono>
#include <cmath>
#include <utility>
#include <vector>

namespace lens {
namespace {

using Microsoft::WRL::ComPtr;

struct Session {
    ComPtr<ISimpleAudioVolume> volume;
    bool active = false;  // something is playing
};

// Those of this process, on all devices: a game may have several, and may have moved from one device to another.
std::vector<Session> find_sessions() {
    std::vector<Session> found;
    ComPtr<IMMDeviceEnumerator> all;
    ComPtr<IMMDeviceCollection> devices;
    UINT count = 0;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all))) ||
        FAILED(all->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)) || FAILED(devices->GetCount(&count))) return found;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessions;
        int many = 0;
        if (FAILED(devices->Item(i, &device)) ||
            FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(manager.GetAddressOf()))) ||
            FAILED(manager->GetSessionEnumerator(&sessions)) || FAILED(sessions->GetCount(&many))) continue;
        for (int k = 0; k < many; ++k) {
            ComPtr<IAudioSessionControl> control;
            ComPtr<IAudioSessionControl2> more;
            Session s;
            DWORD pid = 0;
            AudioSessionState state = AudioSessionStateExpired;
            if (FAILED(sessions->GetSession(k, &control)) || FAILED(control.As(&more)) || FAILED(more->GetProcessId(&pid)) ||
                pid != GetCurrentProcessId() || FAILED(control->GetState(&state)) || state == AudioSessionStateExpired ||
                FAILED(control.As(&s.volume))) continue;
            s.active = state == AudioSessionStateActive;
            // The first one is the one that is shown.
            found.insert(s.active ? found.begin() : found.end(), std::move(s));
        }
    }
    return found;
}

GameVolume::State read(const std::vector<Session>& sessions) {
    for (const Session& s : sessions) {
        float level = 0;
        BOOL muted = FALSE;
        if (SUCCEEDED(s.volume->GetMasterVolume(&level)) && SUCCEEDED(s.volume->GetMute(&muted)))
            return {static_cast<int>(std::lround(level * 100)), muted != FALSE, true};
    }
    return {};
}

void write(const std::vector<Session>& sessions, const GameVolume::State& now) {
    for (const Session& s : sessions) {
        s.volume->SetMasterVolume(static_cast<float>(now.percent) / 100, nullptr);
        s.volume->SetMute(now.muted, nullptr);
    }
}

}  // namespace

GameVolume::~GameVolume() {
    {
        std::lock_guard lock(mutex_);
        ending_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::optional<GameVolume::State> GameVolume::look() {
    std::lock_guard lock(mutex_);
    const ULONGLONG now = GetTickCount64();
    const bool rested = now - looked_at_ > 500;
    looked_at_ = now;
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    else if (rested) wake_.notify_all();
    return state_;
}

void GameVolume::set(int percent, bool muted) {
    {
        std::lock_guard lock(mutex_);
        state_ = wanted_ = State{percent, muted, true};
    }
    wake_.notify_all();
}

void GameVolume::run() {
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    {
        std::vector<Session> sessions;
        ULONGLONG searched = 0;
        std::unique_lock lock(mutex_);
        while (!ending_) {
            // Nobody looks: nothing to do until somebody does.
            if (!wanted_ && GetTickCount64() - looked_at_ > 500) {
                sessions.clear();
                searched = 0;
                wake_.wait(lock, [this] { return ending_ || wanted_ || GetTickCount64() - looked_at_ <= 500; });
                continue;
            }
            const std::optional<State> wanted = std::exchange(wanted_, std::nullopt);
            lock.unlock();
            // Sessions come and go, for example when the user chooses another device.
            if (sessions.empty() || GetTickCount64() - searched > 1000) sessions = find_sessions(), searched = GetTickCount64();
            if (wanted) write(sessions, *wanted);
            const State now = read(sessions);
            lock.lock();
            if (!wanted_) state_ = now;  // else the user has moved it on meanwhile
            wake_.wait_for(lock, std::chrono::milliseconds(100), [this] { return ending_ || wanted_; });
        }
    }
    if (com) CoUninitialize();
}

}  // namespace lens
