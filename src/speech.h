// Screen reader output through Prism (https://github.com/ethindp/prism).
//
// Prism finds the running screen reader (NVDA, ZDSR, JAWS, ...) and falls back to a Windows voice
// when there is none. All Prism calls happen on one worker thread: the game's own COM setup and
// teardown on the main thread cannot break it, and a slow screen reader never stalls a frame.
//
// On macOS Prism offers VoiceOver (screen reader) and AVSpeech (built-in speech engine). The mod
// can switch between them, pick a voice, and change the speech rate. The same controls work on
// Windows (screen reader <-> SAPI voice).
//
//   Core    the speaking logic, single-threaded, runs against a table of Prism functions
//   Worker  the queues and the thread around it
#pragma once

#ifdef __APPLE__
#include "mac/shim/windows.h"
#include <dlfcn.h>
#else
#include <windows.h>
#include <objbase.h>
#endif
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <vector>
#include "prism/prism.h"

namespace speech {

#define SPEECH_PRISM_FUNCTIONS(X) \
    X(init)                       \
    X(registry_count)             \
    X(registry_id)                \
    X(registry_id_at)             \
    X(registry_priority)          \
    X(registry_create)            \
    X(registry_create_best)       \
    X(backend_free)               \
    X(backend_name)               \
    X(backend_get_features)       \
    X(backend_initialize)         \
    X(backend_speak)              \
    X(backend_braille)            \
    X(backend_output)             \
    X(backend_stop)               \
    X(backend_set_volume)         \
    X(backend_get_volume)         \
    X(backend_set_rate)           \
    X(backend_get_rate)           \
    X(backend_set_pitch)          \
    X(backend_get_pitch)          \
    X(backend_count_voices)       \
    X(backend_get_voice_name)     \
    X(backend_get_voice_language) \
    X(backend_set_voice)          \
    X(backend_get_voice)          \
    X(error_string)

struct Api {
#define X(name) decltype(&prism_##name) name = nullptr;
    SPEECH_PRISM_FUNCTIONS(X)
#undef X

    // Fills the table from prism.dll. On failure `error` says what went wrong.
    bool Load(const std::wstring& path, std::string& error) {
#ifdef __APPLE__
        std::string utf8;
        for (wchar_t c : path) utf8.push_back((char)c);
        HMODULE dll = (HMODULE)dlopen(utf8.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!dll) {
            const char* why = dlerror();
            error = "could not load libprism.dylib: " + std::string(why ? why : "");
            return false;
        }
#else
        HMODULE dll = LoadLibraryExW(path.c_str(), NULL,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!dll) {
            error = "could not load prism.dll (error " + std::to_string(GetLastError()) + ")";
            return false;
        }
#endif
#define X(name)                                                                             \
        name = reinterpret_cast<decltype(name)>(                                            \
            reinterpret_cast<void*>(GetProcAddress(dll, "prism_" #name)));                  \
        if (!name) { error = "prism.dll has no prism_" #name; return false; }
        SPEECH_PRISM_FUNCTIONS(X)
#undef X
        return true;
    }
};

struct Log {
    void (*info)(const char* line) = nullptr;
    void (*debug)(const char* line) = nullptr;
    void Info(const std::string& s) const { if (info) info(s.c_str()); }
    void Debug(const std::string& s) const { if (debug) debug(s.c_str()); }
};

// Which backend the user asked for.
enum EnginePref {
    ENGINE_AUTO = 0,    // best available (running screen reader first, then a speech engine)
    ENGINE_VOICE = 1,   // built-in speech engine: AVSpeech on macOS, SAPI on Windows
    ENGINE_READER = 2,  // best running screen reader: VoiceOver on macOS, NVDA/JAWS/... on Windows
};

// Result of a voice operation.
enum VoiceResult {
    VOICE_OK = 0,
    VOICE_UNSUPPORTED,  // this backend has no voice selection (e.g. VoiceOver)
    VOICE_FAILED,
};

struct VoiceInfo {
    int index = 0;
    int count = 0;
    std::string name;
    std::string language;
};

class Core {
public:
    // How often to look for a screen reader while a Windows voice is standing in for one.
    static constexpr ULONGLONG kReaderProbeMs = 3000;
    // How often, and how many times, to repeat a message to a reader that is still starting up.
    static constexpr DWORD kNotReadyWaitMs = 200;
    static constexpr int kNotReadyTries = 10;
    // Speech rate range accepted by Prism (0.0 - 1.0, 0.5 is the normal rate).
    static constexpr float kMinRate = 0.05f;
    static constexpr float kMaxRate = 1.0f;
    static constexpr float kDefaultRate = 0.5f;

    Core(const Api& api, PrismContext* ctx, const Log& log,
         ULONGLONG (*now)() = &DefaultNow, void (*wait)(DWORD ms) = &DefaultWait)
        : api_(api), ctx_(ctx), log_(log), now_(now), wait_(wait) {}

    // Picks a backend ahead of the first message.
    bool Select() {
        if (backend_) return true;
        PrismBackend* best = api_.registry_create_best(ctx_);   // already initialized by Prism
        if (!best) {
            log_.Info("Speech: no screen reader or voice is available");
            return false;
        }
        PrismBackendId id = PRISM_BACKEND_INVALID;
        const char* n = api_.backend_name(best);
        if (n && api_.registry_id) id = api_.registry_id(ctx_, n);
        Adopt(best, id);
        return true;
    }

    // Speaks valid UTF-8 text. When the screen reader has been closed, the message goes to the next
    // best backend. One that is running but not ready yet (ZDSR while its independent channel
    // starts) gets the message again a moment later.
    bool Speak(const std::string& text, bool interrupt) {
        LookForReader();
        int notReady = 0;
        bool replaced = false;
        for (;;) {
            if (!Select()) return false;
            const PrismError err = Say(text, interrupt);
            if (err == PRISM_OK) {
                log_.Debug("SPEAK " + name_ + " OK: \"" + text + "\"");
                Braille(text);
                return true;
            }
            if (notReady == 0) log_.Info("Speech: " + name_ + " failed: " + ErrorText(err));
            if (err == PRISM_ERROR_INVALID_UTF8 || err == PRISM_ERROR_INVALID_PARAM)
                return false;   // the message is at fault, not the backend
            if (err == PRISM_ERROR_BACKEND_NOT_AVAILABLE && notReady < kNotReadyTries &&
                (api_.backend_get_features(backend_) & PRISM_BACKEND_IS_SUPPORTED_AT_RUNTIME)) {
                notReady++;
                wait_(kNotReadyWaitMs);
                continue;
            }
            Drop();
            if (replaced) return false;
            replaced = true;
        }
    }

    // Switches to the backend the preference asks for. Keeps the current backend when the
    // requested one is not available. Returns true when the switch happened.
    bool SetEngine(int pref) {
        if (pref == ENGINE_AUTO) {
            Drop();
            preferred_ = ENGINE_AUTO;
            return Select();
        }
        PrismBackend* best = nullptr;
        PrismBackendId bestId = PRISM_BACKEND_INVALID;
        int bestPrio = -1;
        const size_t count = api_.registry_count(ctx_);
        for (size_t i = 0; i < count; i++) {
            const PrismBackendId id = api_.registry_id_at(ctx_, i);
            if (pref == ENGINE_VOICE) {
                if (!IsVoiceEngineId(id)) continue;
            }
            PrismBackend* b = api_.registry_create(ctx_, id);
            if (!b) continue;
            const uint64_t f = api_.backend_get_features(b);
            if (pref == ENGINE_READER) {
                if (!(f & PRISM_BACKEND_IS_SCREEN_READER) || !(f & PRISM_BACKEND_IS_SUPPORTED_AT_RUNTIME) ||
                    (f & PRISM_BACKEND_REQUIRES_EXPLICIT_SELECTION)) {
                    api_.backend_free(b);
                    continue;
                }
            }
            if (!Initialize(b)) {
                api_.backend_free(b);
                continue;
            }
            const int prio = api_.registry_priority(ctx_, id);
            if (prio > bestPrio) {
                if (best) api_.backend_free(best);
                best = b;
                bestId = id;
                bestPrio = prio;
            } else {
                api_.backend_free(b);
            }
        }
        if (!best) return false;
        if (backend_) api_.backend_stop(backend_);
        Drop();
        preferred_ = pref;
        Adopt(best, bestId);
        return true;
    }

    // Moves the current voice up or down the backend's voice list (wraps around).
    VoiceResult StepVoice(int dir, VoiceInfo& info) {
        if (!backend_) return VOICE_FAILED;
        if (!(features_ & PRISM_BACKEND_SUPPORTS_COUNT_VOICES) ||
            !(features_ & PRISM_BACKEND_SUPPORTS_SET_VOICE) ||
            !(features_ & PRISM_BACKEND_SUPPORTS_GET_VOICE_NAME))
            return VOICE_UNSUPPORTED;
        size_t count = 0;
        if (api_.backend_count_voices(backend_, &count) != PRISM_OK || count == 0)
            return VOICE_UNSUPPORTED;
        size_t cur = 0;
        if (api_.backend_get_voice(backend_, &cur) != PRISM_OK) cur = 0;
        long next = (long)cur + dir;
        if (next < 0) next = (long)count - 1;
        if (next >= (long)count) next = 0;
        if (api_.backend_set_voice(backend_, (size_t)next) != PRISM_OK) return VOICE_FAILED;
        const char* nm = nullptr;
        const char* lg = nullptr;
        api_.backend_get_voice_name(backend_, (size_t)next, &nm);
        api_.backend_get_voice_language(backend_, (size_t)next, &lg);
        info.index = (int)next;
        info.count = (int)count;
        info.name = nm ? nm : "";
        info.language = lg ? lg : "";
        settings_.voiceName = info.name;
        settings_.voiceLang = info.language;
        log_.Info("Speech: voice " + info.name + " (" + info.language + "), " +
                  std::to_string(info.index + 1) + " of " + std::to_string(info.count));
        return VOICE_OK;
    }

    // Reports the current voice without changing it.
    VoiceResult QueryVoice(VoiceInfo& info) {
        if (!backend_) return VOICE_FAILED;
        if (!(features_ & PRISM_BACKEND_SUPPORTS_COUNT_VOICES) ||
            !(features_ & PRISM_BACKEND_SUPPORTS_GET_VOICE_NAME))
            return VOICE_UNSUPPORTED;
        size_t count = 0;
        if (api_.backend_count_voices(backend_, &count) != PRISM_OK || count == 0)
            return VOICE_UNSUPPORTED;
        size_t cur = 0;
        if (api_.backend_get_voice(backend_, &cur) != PRISM_OK) cur = 0;
        if (cur >= count) cur = 0;
        const char* nm = nullptr;
        const char* lg = nullptr;
        api_.backend_get_voice_name(backend_, cur, &nm);
        api_.backend_get_voice_language(backend_, cur, &lg);
        info.index = (int)cur;
        info.count = (int)count;
        info.name = nm ? nm : "";
        info.language = lg ? lg : "";
        return VOICE_OK;
    }

    // Changes the speech rate by `delta` (0.0 - 1.0 scale). Returns false when unsupported.
    bool StepRate(float delta, float& outRate) {
        if (!backend_ || !(features_ & PRISM_BACKEND_SUPPORTS_SET_RATE)) return false;
        float r = kDefaultRate;
        if (api_.backend_get_rate(backend_, &r) != PRISM_OK) r = kDefaultRate;
        r += delta;
        if (r < kMinRate) r = kMinRate;
        if (r > kMaxRate) r = kMaxRate;
        if (api_.backend_set_rate(backend_, r) != PRISM_OK) return false;
        float got = r;
        if (api_.backend_get_rate(backend_, &got) == PRISM_OK) r = got;
        settings_.rate = r;
        outRate = r;
        log_.Info("Speech: rate " + std::to_string((int)(r * 100.0f + 0.5f)) + "%");
        return true;
    }

    // Remembers rate/voice and applies them whenever a backend is adopted.
    void SetSettings(float rate, const std::string& voiceName, const std::string& voiceLang) {
        settings_.rate = rate;
        settings_.voiceName = voiceName;
        settings_.voiceLang = voiceLang;
        ApplySettings();
    }

    const std::string& BackendName() const { return name_; }
    bool IsReader() const { return (features_ & PRISM_BACKEND_IS_SCREEN_READER) != 0; }
    int Preferred() const { return preferred_; }

    // Stops the current speech and drops everything the backend still has queued.
    void Stop() {
        if (!backend_) return;
        const PrismError err = api_.backend_stop(backend_);
        if (err != PRISM_OK) log_.Debug("Speech: stop failed: " + ErrorText(err));
    }

    bool SupportsRate() const { return (features_ & PRISM_BACKEND_SUPPORTS_SET_RATE) != 0; }
    bool SupportsVoices() const {
        return (features_ & PRISM_BACKEND_SUPPORTS_COUNT_VOICES) &&
               (features_ & PRISM_BACKEND_SUPPORTS_GET_VOICE_NAME);
    }

    static bool IsVoiceEngineId(PrismBackendId id) {
#if defined(__APPLE__)
        (void)id;
        return id == PRISM_BACKEND_AV_SPEECH;
#else
        return id == PRISM_BACKEND_SAPI;
#endif
    }

private:
    struct Settings {
        float rate = -1.0f;   // < 0 = leave the backend's default rate
        std::string voiceName;
        std::string voiceLang;
    };

    // Prism's output() speaks and then brailles, and reports a braille error as its own. ZDSR's
    // braille call fails whenever no display is connected, so with output() every spoken message
    // would look like a failure. Speech alone decides whether the backend works.
    PrismError Say(const std::string& text, bool interrupt) {
        if (!(features_ & PRISM_BACKEND_SUPPORTS_SPEAK) && (features_ & PRISM_BACKEND_SUPPORTS_OUTPUT))
            return api_.backend_output(backend_, text.c_str(), interrupt);
        return api_.backend_speak(backend_, text.c_str(), interrupt);
    }

    void Braille(const std::string& text) {
        if (!(features_ & PRISM_BACKEND_SUPPORTS_SPEAK) || !(features_ & PRISM_BACKEND_SUPPORTS_BRAILLE))
            return;
        const PrismError err = api_.backend_braille(backend_, text.c_str());
        if (err != PRISM_OK && !brailleReported_) {
            brailleReported_ = true;
            log_.Info("Speech: " + name_ + " braille is unavailable: " + ErrorText(err));
        }
    }

    // Re-applies the remembered rate and voice to the current backend when it supports them.
    void ApplySettings() {
        if (!backend_) return;
        if (settings_.rate >= 0 && (features_ & PRISM_BACKEND_SUPPORTS_SET_RATE)) {
            api_.backend_set_rate(backend_, settings_.rate);
        }
        if (!settings_.voiceName.empty() &&
            (features_ & PRISM_BACKEND_SUPPORTS_COUNT_VOICES) &&
            (features_ & PRISM_BACKEND_SUPPORTS_SET_VOICE) &&
            (features_ & PRISM_BACKEND_SUPPORTS_GET_VOICE_NAME)) {
            size_t count = 0;
            if (api_.backend_count_voices(backend_, &count) == PRISM_OK) {
                for (size_t i = 0; i < count; i++) {
                    const char* nm = nullptr;
                    const char* lg = nullptr;
                    if (api_.backend_get_voice_name(backend_, i, &nm) != PRISM_OK || !nm) continue;
                    if (settings_.voiceName != nm) continue;
                    if (!settings_.voiceLang.empty() &&
                        api_.backend_get_voice_language(backend_, i, &lg) == PRISM_OK &&
                        lg && settings_.voiceLang != lg)
                        continue;
                    api_.backend_set_voice(backend_, i);
                    break;
                }
            }
        }
    }

    // While a Windows voice is speaking, switch as soon as a screen reader has been started.
    void LookForReader() {
        if (!backend_ || preferred_ != ENGINE_AUTO ||
            (features_ & PRISM_BACKEND_IS_SCREEN_READER)) return;
        const ULONGLONG now = Now();
        if (now - lastProbe_ < kReaderProbeMs) return;
        lastProbe_ = now;

        PrismBackend* found = nullptr;
        PrismBackendId foundId = PRISM_BACKEND_INVALID;
        int foundPriority = 0;
        const size_t count = api_.registry_count(ctx_);
        for (size_t i = 0; i < count; i++) {
            const PrismBackendId id = api_.registry_id_at(ctx_, i);
            const int priority = api_.registry_priority(ctx_, id);
            if (found && priority <= foundPriority) continue;
            PrismBackend* candidate = api_.registry_create(ctx_, id);
            if (!candidate) continue;
            if (IsRunningReader(id, candidate)) {
                if (found) api_.backend_free(found);
                found = candidate;
                foundId = id;
                foundPriority = priority;
            } else {
                api_.backend_free(candidate);
            }
        }
        if (!found) return;
        const PrismError err = api_.backend_stop(backend_);   // the voice must not talk over the reader
        if (err != PRISM_OK) log_.Debug("Speech: could not stop " + name_ + ": " + ErrorText(err));
        Drop();
        Adopt(found, foundId);
    }

    bool IsRunningReader(PrismBackendId id, PrismBackend* b) {
        // Asking the ZoomText backend for its features can make COM start ZoomText. Initializing it
        // only succeeds when ZoomText is already running, so that has to come first.
        if (id == PRISM_BACKEND_ZOOM_TEXT && !Initialize(b)) return false;
        const uint64_t f = api_.backend_get_features(b);
        if (!(f & PRISM_BACKEND_IS_SCREEN_READER) || !(f & PRISM_BACKEND_IS_SUPPORTED_AT_RUNTIME) ||
            (f & PRISM_BACKEND_REQUIRES_EXPLICIT_SELECTION))
            return false;
        return Initialize(b);
    }

    bool Initialize(PrismBackend* b) {
        const PrismError err = api_.backend_initialize(b);
        return err == PRISM_OK || err == PRISM_ERROR_ALREADY_INITIALIZED;
    }

    void Adopt(PrismBackend* b, PrismBackendId id = PRISM_BACKEND_INVALID) {
        backend_ = b;
        id_ = id;
        const char* n = api_.backend_name(b);
        name_ = n ? n : "(unnamed)";
        features_ = api_.backend_get_features(b);
        brailleReported_ = false;
        lastProbe_ = Now();
        log_.Info("Speech: using " + name_);
        ApplySettings();
    }

    void Drop() {
        if (backend_) api_.backend_free(backend_);
        backend_ = nullptr;
        id_ = PRISM_BACKEND_INVALID;
        features_ = 0;
    }

    std::string ErrorText(PrismError err) const {
        const char* s = api_.error_string(err);
        return s ? s : "error " + std::to_string((int)err);
    }
    ULONGLONG Now() const { return now_(); }
    static ULONGLONG DefaultNow() { return GetTickCount64(); }
    static void DefaultWait(DWORD ms) { Sleep(ms); }

    Api api_;
    PrismContext* ctx_;
    Log log_;
    ULONGLONG (*now_)();
    void (*wait_)(DWORD ms);
    PrismBackend* backend_ = nullptr;
    PrismBackendId id_ = PRISM_BACKEND_INVALID;
    uint64_t features_ = 0;
    std::string name_;
    bool brailleReported_ = false;
    ULONGLONG lastProbe_ = 0;
    int preferred_ = ENGINE_AUTO;
    Settings settings_;
};

struct Message {
    std::string text;
    bool interrupt = false;
};

// Messages waiting for the worker. An interrupting message makes everything before it obsolete.
class Queue {
public:
    static constexpr size_t kMax = 64;

    void Push(Message m) {
        if (m.interrupt) items_.clear();
        else if (items_.size() >= kMax) {
            // Drop the oldest message, but keep the cut-off it asked for.
            const bool interrupt = items_.front().interrupt;
            items_.pop_front();
            items_.front().interrupt |= interrupt;
        }
        items_.push_back(std::move(m));
    }
    bool Pop(Message& out) {
        if (items_.empty()) return false;
        out = std::move(items_.front());
        items_.pop_front();
        return true;
    }
    bool Empty() const { return items_.empty(); }
    size_t Size() const { return items_.size(); }

private:
    std::deque<Message> items_;
};

// A control request for the worker (engine switch, voice step, rate step, settings).
struct Task {
    enum Type { SetSettings, SetEngine, StepVoice, StepRate, Interrupt } type = SetSettings;
    int intArg = 0;
    float floatArg = 0;
    std::string text;    // voice name
    std::string text2;   // voice language
};

// Something that happened on the worker thread; the main thread announces it.
struct Event {
    enum Kind {
        EngineChanged,      // name = new backend name
        NoEngine,           // requested speech engine is not available
        NoReader,           // no screen reader is running
        VoiceChanged,       // info = current voice
        NoVoice,            // backend has no voice selection
        VoiceFailed,        // voice could not be changed
        RateChanged,        // value = percent (0..100)
        NoRate,             // backend has no rate control
        RateFailed,         // rate could not be changed
    };
    Kind kind = EngineChanged;
    std::string name;        // EngineChanged: backend name; VoiceChanged: voice name
    std::string voiceName;   // EngineChanged: current voice name ("" when the backend has no voices)
    std::string language;    // voice language
    int index = 0;           // voice index (0-based)
    int count = 0;           // voice count (0 = backend has no voice selection)
    int value = 0;           // rate percent
    bool reader = false;     // EngineChanged: backend is a screen reader
};

// Create with `new` and never delete: at process exit Windows has already ended the thread, so
// there is nothing left to join, and a destructor could only wait on a lock nobody will release.
class Worker {
public:
    bool Start(const std::wstring& prismPath, const Log& log) {
        path_ = prismPath;
        log_ = log;
        HANDLE thread = CreateThread(NULL, 0, &Worker::Main, this, 0, NULL);
        if (!thread) return false;
        CloseHandle(thread);
        return true;
    }

    void Say(std::string text, bool interrupt) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_.Push({std::move(text), interrupt});
        }
        changed_.notify_one();
    }

    // Switches the backend: ENGINE_AUTO, ENGINE_VOICE or ENGINE_READER.
    void SetEngine(int pref) {
        Task t;
        t.type = Task::SetEngine;
        t.intArg = pref;
        PushTask(t);
    }
    void StepVoice(int dir) {
        Task t;
        t.type = Task::StepVoice;
        t.intArg = dir;
        PushTask(t);
    }
    void StepRate(float delta) {
        Task t;
        t.type = Task::StepRate;
        t.floatArg = delta;
        PushTask(t);
    }
    void SetSettings(float rate, const std::string& voiceName, const std::string& voiceLang) {
        Task t;
        t.type = Task::SetSettings;
        t.floatArg = rate;
        t.text = voiceName;
        t.text2 = voiceLang;
        PushTask(t);
    }
    // Stops the current speech and drops all queued text. New text queued afterwards speaks
    // normally. Called when the user presses a key.
    void Interrupt() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_ = Queue();
        }
        Task t;
        t.type = Task::Interrupt;
        PushTask(t);
    }

    // Takes one event for the main thread to announce. Returns false when there is none.
    bool PollEvent(Event& out) {
        std::lock_guard<std::mutex> lock(eventMx_);
        if (events_.empty()) return false;
        out = events_.front();
        events_.pop_front();
        return true;
    }

private:
    void PushTask(const Task& t) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (tasks_.size() < 64) tasks_.push_back(t);
        }
        changed_.notify_one();
    }
    void PushEvent(const Event& e) {
        std::lock_guard<std::mutex> lock(eventMx_);
        if (events_.size() < 64) events_.push_back(e);
    }

    static DWORD WINAPI Main(LPVOID self) {
        // The thread lives as long as the process, so its code must too.
        HMODULE pinned;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&Worker::Main), &pinned);
        static_cast<Worker*>(self)->Run();
        return 0;
    }

    void Handle(const Task& t, Core& core) {
        Event ev;
        switch (t.type) {
        case Task::SetSettings:
            core.SetSettings(t.floatArg, t.text, t.text2);
            break;
        case Task::SetEngine: {
            if (!core.SetEngine(t.intArg)) {
                ev.kind = (t.intArg == ENGINE_READER) ? Event::NoReader : Event::NoEngine;
                PushEvent(ev);
                break;
            }
            ev.kind = Event::EngineChanged;
            ev.name = core.BackendName();
            ev.reader = core.IsReader();
            VoiceInfo vi;
            if (core.QueryVoice(vi) == VOICE_OK) {
                ev.voiceName = vi.name;
                ev.language = vi.language;
                ev.index = vi.index;
                ev.count = vi.count;
            }
            PushEvent(ev);
            break;
        }
        case Task::StepVoice: {
            VoiceInfo vi;
            const VoiceResult vr = core.StepVoice(t.intArg, vi);
            if (vr == VOICE_OK) {
                ev.kind = Event::VoiceChanged;
                ev.name = vi.name;
                ev.language = vi.language;
                ev.index = vi.index;
                ev.count = vi.count;
            } else {
                ev.kind = (vr == VOICE_UNSUPPORTED) ? Event::NoVoice : Event::VoiceFailed;
            }
            PushEvent(ev);
            break;
        }
        case Task::Interrupt:
            core.Stop();
            break;
        case Task::StepRate: {
            float rate = 0;
            if (core.StepRate(t.floatArg, rate)) {
                ev.kind = Event::RateChanged;
                ev.value = (int)(rate * 100.0f + 0.5f);
            } else {
                ev.kind = core.SupportsRate() ? Event::RateFailed : Event::NoRate;
            }
            PushEvent(ev);
            break;
        }
        }
    }

    void Run() {
#ifndef __APPLE__
        (void)CoInitializeEx(NULL, COINIT_MULTITHREADED);
#endif
        Api api;
        std::string error;
        if (!api.Load(path_, error)) {
            log_.Info("Speech: " + error);
            return;
        }
        PrismContext* ctx = api.init(nullptr);
        if (!ctx) {
            log_.Info("Speech: prism_init failed");
            return;
        }
        Core core(api, ctx, log_);
        core.Select();
        {
            // Initial state for the main thread (backend name, voice list). Not announced.
            Event ev;
            ev.kind = Event::EngineChanged;
            ev.name = core.BackendName();
            ev.reader = core.IsReader();
            VoiceInfo vi;
            if (core.QueryVoice(vi) == VOICE_OK) {
                ev.voiceName = vi.name;
                ev.language = vi.language;
                ev.index = vi.index;
                ev.count = vi.count;
            }
            PushEvent(ev);
        }
        for (;;) {
            std::vector<Task> tasks;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                changed_.wait(lock, [this] { return !queue_.Empty() || !tasks_.empty(); });
                tasks.swap(tasks_);
            }
            for (const Task& t : tasks) Handle(t, core);
            for (;;) {
                Message m;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (!queue_.Pop(m)) break;
                }
                core.Speak(m.text, m.interrupt);
            }
        }
    }

    std::wstring path_;
    Log log_;
    std::mutex mutex_;
    std::condition_variable changed_;
    Queue queue_;
    std::vector<Task> tasks_;
    std::mutex eventMx_;
    std::deque<Event> events_;
};

}  // namespace speech
