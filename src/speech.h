// Screen reader output through Prism (https://github.com/ethindp/prism).
//
// Prism finds the running screen reader (NVDA, ZDSR, JAWS, ...) and falls back to a Windows voice
// when there is none. All Prism calls happen on one worker thread: the game's own COM setup and
// teardown on the main thread cannot break it, and a slow screen reader never stalls a frame.
//
//   Core    the speaking logic, single-threaded, runs against a table of Prism functions
//   Worker  the queue and the thread around it
#pragma once

#include <windows.h>
#include <objbase.h>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include "prism/prism.h"

namespace speech {

#define SPEECH_PRISM_FUNCTIONS(X) \
    X(init)                       \
    X(registry_count)             \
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
    X(error_string)

struct Api {
#define X(name) decltype(&prism_##name) name = nullptr;
    SPEECH_PRISM_FUNCTIONS(X)
#undef X

    // Fills the table from prism.dll. On failure `error` says what went wrong.
    bool Load(const std::wstring& path, std::string& error) {
        HMODULE dll = LoadLibraryExW(path.c_str(), NULL,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!dll) {
            error = "could not load prism.dll (error " + std::to_string(GetLastError()) + ")";
            return false;
        }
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

class Core {
public:
    // How often to look for a screen reader while a Windows voice is standing in for one.
    static constexpr ULONGLONG kReaderProbeMs = 3000;
    // How often, and how many times, to repeat a message to a reader that is still starting up.
    static constexpr DWORD kNotReadyWaitMs = 200;
    static constexpr int kNotReadyTries = 10;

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
        Adopt(best);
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

    const std::string& BackendName() const { return name_; }

private:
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

    // While a Windows voice is speaking, switch as soon as a screen reader has been started.
    void LookForReader() {
        if (!backend_ || (features_ & PRISM_BACKEND_IS_SCREEN_READER)) return;
        const ULONGLONG now = Now();
        if (now - lastProbe_ < kReaderProbeMs) return;
        lastProbe_ = now;

        PrismBackend* found = nullptr;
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
                foundPriority = priority;
            } else {
                api_.backend_free(candidate);
            }
        }
        if (!found) return;
        const PrismError err = api_.backend_stop(backend_);   // the voice must not talk over the reader
        if (err != PRISM_OK) log_.Debug("Speech: could not stop " + name_ + ": " + ErrorText(err));
        Drop();
        Adopt(found);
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

    void Adopt(PrismBackend* b) {
        backend_ = b;
        const char* n = api_.backend_name(b);
        name_ = n ? n : "(unnamed)";
        features_ = api_.backend_get_features(b);
        brailleReported_ = false;
        lastProbe_ = Now();
        log_.Info("Speech: using " + name_);
    }

    void Drop() {
        api_.backend_free(backend_);
        backend_ = nullptr;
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
    uint64_t features_ = 0;
    std::string name_;
    bool brailleReported_ = false;
    ULONGLONG lastProbe_ = 0;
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

private:
    static DWORD WINAPI Main(LPVOID self) {
        // The thread lives as long as the process, so its code must too.
        HMODULE pinned;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&Worker::Main), &pinned);
        static_cast<Worker*>(self)->Run();
        return 0;
    }

    void Run() {
        (void)CoInitializeEx(NULL, COINIT_MULTITHREADED);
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
        for (;;) {
            Message m;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                changed_.wait(lock, [this] { return !queue_.Empty(); });
                queue_.Pop(m);
            }
            core.Speak(m.text, m.interrupt);
        }
    }

    std::wstring path_;
    Log log_;
    std::mutex mutex_;
    std::condition_variable changed_;
    Queue queue_;
};

}  // namespace speech
