// Tests for speech.h against a scripted stand-in for prism.dll.
//
// Build: g++ -std=c++17 -O2 -o speech_tests.exe speech_tests.cpp -lole32
// Run:   ./speech_tests.exe
//        ./speech_tests.exe --live <full path of prism.dll>   speaks through the real screen reader
#include "speech.h"
#include <cstdio>
#include <vector>

static int g_checks = 0, g_failures = 0;
#define CHECK(cond) do { g_checks++; if (!(cond)) { \
    g_failures++; std::printf("  FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

// ---- fake Prism: a fixed list of backends, highest priority first ----
struct Fake {
    const char* name;
    int priority;
    uint64_t features;
    bool running;
    PrismError speakError = PRISM_OK;
    PrismError brailleError = PRISM_OK;
    int notReady = 0;      // this many speak calls fail while the reader is still starting
    PrismBackendId id = 0; // 0: position in the list + 1
};
static std::vector<Fake> g_fakes;
static std::vector<std::string> g_calls;   // "NVDA speak! text" (! = interrupt), "NVDA stop", ...
static int g_alive = 0;                    // backends created and not freed
static ULONGLONG g_time = 0;
static int g_waits = 0;
static bool g_zoomTextStarted = false;     // features asked of a ZoomText that is not running

struct Instance { size_t index; bool initialized; };
static Fake& Of(PrismBackend* b) { return g_fakes[reinterpret_cast<Instance*>(b)->index]; }
static PrismBackend* Make(size_t i, bool init) {
    g_alive++;
    return reinterpret_cast<PrismBackend*>(new Instance{i, init});
}

static size_t F_count(PrismContext*) noexcept { return g_fakes.size(); }
static PrismBackendId F_id_at(PrismContext*, size_t i) noexcept { return g_fakes[i].id ? g_fakes[i].id : i + 1; }
static size_t IndexOf(PrismBackendId id) {
    for (size_t i = 0; i < g_fakes.size(); i++) if (F_id_at(nullptr, i) == id) return i;
    return 0;
}
static int F_priority(PrismContext*, PrismBackendId id) noexcept { return g_fakes[IndexOf(id)].priority; }
static PrismBackend* F_create(PrismContext*, PrismBackendId id) noexcept { return Make(IndexOf(id), false); }
static PrismBackend* F_best(PrismContext*) noexcept {
    for (size_t i = 0; i < g_fakes.size(); i++)
        if (g_fakes[i].running) return Make(i, true);
    return nullptr;
}
static void F_free(PrismBackend* b) noexcept { g_alive--; delete reinterpret_cast<Instance*>(b); }
static const char* F_name(PrismBackend* b) noexcept { return Of(b).name; }
static uint64_t F_features(PrismBackend* b) noexcept {
    if (Of(b).id == PRISM_BACKEND_ZOOM_TEXT && !Of(b).running) g_zoomTextStarted = true;
    return Of(b).features | (Of(b).running ? (uint64_t)PRISM_BACKEND_IS_SUPPORTED_AT_RUNTIME : 0);
}
static PrismError F_init(PrismBackend* b) noexcept {
    if (!Of(b).running) return PRISM_ERROR_BACKEND_NOT_AVAILABLE;
    reinterpret_cast<Instance*>(b)->initialized = true;
    return PRISM_OK;
}
static PrismError Call(PrismBackend* b, const char* what, const char* text, PrismError err) {
    g_calls.push_back(std::string(Of(b).name) + " " + what + " " + text);
    if (!reinterpret_cast<Instance*>(b)->initialized) return PRISM_ERROR_NOT_INITIALIZED;
    return Of(b).running ? err : PRISM_ERROR_BACKEND_NOT_AVAILABLE;
}
static PrismError F_speak(PrismBackend* b, const char* t, bool i) noexcept {
    if (Of(b).notReady > 0) { Of(b).notReady--; return PRISM_ERROR_BACKEND_NOT_AVAILABLE; }
    return Call(b, i ? "speak!" : "speak", t, Of(b).speakError);
}
static PrismError F_output(PrismBackend* b, const char* t, bool i) noexcept { return Call(b, i ? "output!" : "output", t, Of(b).speakError); }
static PrismError F_braille(PrismBackend* b, const char* t) noexcept { return Call(b, "braille", t, Of(b).brailleError); }
static PrismError F_stop(PrismBackend* b) noexcept { return Call(b, "stop", "", PRISM_OK); }
static const char* F_error(PrismError) noexcept { return "fake error"; }

static speech::Api FakeApi() {
    speech::Api a;
    a.registry_count = F_count;       a.registry_id_at = F_id_at;
    a.registry_priority = F_priority; a.registry_create = F_create;
    a.registry_create_best = F_best;  a.backend_free = F_free;
    a.backend_name = F_name;          a.backend_get_features = F_features;
    a.backend_initialize = F_init;    a.backend_speak = F_speak;
    a.backend_braille = F_braille;    a.backend_output = F_output;
    a.backend_stop = F_stop;          a.error_string = F_error;
    return a;
}

static constexpr uint64_t kReader = PRISM_BACKEND_IS_SCREEN_READER | PRISM_BACKEND_SUPPORTS_SPEAK |
    PRISM_BACKEND_SUPPORTS_OUTPUT | PRISM_BACKEND_SUPPORTS_BRAILLE | PRISM_BACKEND_SUPPORTS_STOP;
static constexpr uint64_t kVoice = PRISM_BACKEND_IS_SPEECH_ENGINE | PRISM_BACKEND_SUPPORTS_SPEAK |
    PRISM_BACKEND_SUPPORTS_OUTPUT | PRISM_BACKEND_SUPPORTS_STOP;

static speech::Core Fresh(bool nvda, bool zdsr, bool voice) {
    g_fakes = {{"NVDA", 103, kReader, nvda}, {"ZDSR", 101, kReader, zdsr}, {"OneCore", 98, kVoice, voice}};
    g_calls.clear();
    g_alive = 0;
    g_time = 100000;
    g_waits = 0;
    g_zoomTextStarted = false;
    return speech::Core(FakeApi(), nullptr, speech::Log(), [] { return g_time; }, [](DWORD) { g_waits++; });
}
using Calls = std::vector<std::string>;

static void test_speaks_and_brailles() {
    auto core = Fresh(true, true, true);
    CHECK(core.Speak("one", true));
    CHECK(core.Speak("two", false));
    CHECK((g_calls == Calls{"NVDA speak! one", "NVDA braille one", "NVDA speak two", "NVDA braille two"}));
    CHECK(g_alive == 1);
}

// ZDSR without a braille display: every braille call fails, and speech must carry on untouched.
static void test_braille_error_does_not_disturb_speech() {
    auto core = Fresh(false, true, true);
    g_fakes[1].brailleError = PRISM_ERROR_INTERNAL;
    CHECK(core.Speak("one", true));
    CHECK(core.Speak("two", false));
    CHECK((g_calls == Calls{"ZDSR speak! one", "ZDSR braille one", "ZDSR speak two", "ZDSR braille two"}));
    CHECK(core.BackendName() == "ZDSR");
}

static void test_closed_reader_hands_the_message_over() {
    auto core = Fresh(true, false, true);
    CHECK(core.Speak("one", true));
    g_fakes[0].running = false;
    g_fakes[1].running = true;
    g_calls.clear();
    CHECK(core.Speak("two", true));
    CHECK((g_calls == Calls{"NVDA speak! two", "ZDSR speak! two", "ZDSR braille two"}));
    CHECK(g_waits == 0);   // a closed reader is not waited for
    CHECK(g_alive == 1);
}

static void test_reader_started_later_replaces_the_voice() {
    auto core = Fresh(false, false, true);
    CHECK(core.Speak("one", true));
    CHECK(core.BackendName() == "OneCore");
    g_fakes[0].running = g_fakes[1].running = true;
    g_time += speech::Core::kReaderProbeMs - 1;
    CHECK(core.Speak("two", true));
    CHECK(core.BackendName() == "OneCore");   // not looked for yet
    g_time += 1;
    g_calls.clear();
    CHECK(core.Speak("three", true));
    CHECK((g_calls == Calls{"OneCore stop ", "NVDA speak! three", "NVDA braille three"}));
    CHECK(g_alive == 1);
}

static void test_probe_without_a_reader_keeps_the_voice() {
    auto core = Fresh(false, false, true);
    CHECK(core.Speak("one", true));
    g_time += speech::Core::kReaderProbeMs;
    CHECK(core.Speak("two", false));
    CHECK((g_calls == Calls{"OneCore speak! one", "OneCore speak two"}));
    CHECK(g_alive == 1);
}

static void test_nothing_available_then_recovers() {
    auto core = Fresh(false, false, false);
    CHECK(!core.Speak("one", true));
    g_fakes[1].running = true;
    CHECK(core.Speak("two", true));
    CHECK(core.BackendName() == "ZDSR");
}

static void test_bad_message_keeps_the_backend() {
    auto core = Fresh(true, false, true);
    g_fakes[0].speakError = PRISM_ERROR_INVALID_UTF8;
    CHECK(!core.Speak("bad", true));
    CHECK(g_calls.size() == 1);
    CHECK(g_alive == 1);
}

static void test_failing_backend_is_retried_once() {
    auto core = Fresh(true, false, true);
    g_fakes[0].speakError = PRISM_ERROR_INTERNAL;
    CHECK(!core.Speak("one", true));
    CHECK(g_calls.size() == 2);
    CHECK(g_alive == 0);
}

static void test_reader_that_is_still_starting_gets_the_message() {
    auto core = Fresh(false, true, true);
    g_fakes[1].notReady = 3;
    CHECK(core.Speak("one", true));
    CHECK((g_calls == Calls{"ZDSR speak! one", "ZDSR braille one"}));
    CHECK(g_waits == 3);
    CHECK(g_alive == 1);
}

static void test_reader_that_never_gets_ready_does_not_hang() {
    auto core = Fresh(false, true, true);
    g_fakes[1].notReady = 1000;
    CHECK(!core.Speak("one", true));
    CHECK(g_waits == speech::Core::kNotReadyTries);
    CHECK(g_alive == 0);
}

static void test_probe_does_not_start_zoomtext() {
    auto core = Fresh(false, false, true);
    g_fakes.push_back({"ZoomText", 100, kReader, false});
    g_fakes.back().id = PRISM_BACKEND_ZOOM_TEXT;
    CHECK(core.Speak("one", true));
    g_time += speech::Core::kReaderProbeMs;
    CHECK(core.Speak("two", true));
    CHECK(!g_zoomTextStarted);
    CHECK(core.BackendName() == "OneCore");
    g_fakes.back().running = true;
    g_time += speech::Core::kReaderProbeMs;
    CHECK(core.Speak("three", true));
    CHECK(core.BackendName() == "ZoomText");
    CHECK(g_alive == 1);
}

static void test_output_only_backend() {
    auto core = Fresh(true, false, false);
    g_fakes[0].features = PRISM_BACKEND_IS_SCREEN_READER | PRISM_BACKEND_SUPPORTS_OUTPUT;
    CHECK(core.Speak("one", true));
    CHECK((g_calls == Calls{"NVDA output! one"}));
}

static void test_queue() {
    speech::Queue q;
    speech::Message m;
    q.Push({"a", false});
    q.Push({"b", true});    // makes "a" obsolete
    q.Push({"c", false});
    CHECK(q.Size() == 2);
    CHECK(q.Pop(m) && m.text == "b" && m.interrupt);
    CHECK(q.Pop(m) && m.text == "c" && !m.interrupt);
    CHECK(!q.Pop(m));

    q.Push({"first", true});
    for (size_t i = 0; i < speech::Queue::kMax; i++) q.Push({std::to_string(i), false});
    CHECK(q.Size() == speech::Queue::kMax);
    CHECK(q.Pop(m) && m.text == "0" && m.interrupt);   // the dropped cut-off is kept
    CHECK(q.Pop(m) && m.text == "1" && !m.interrupt);
}

static int Live(const char* dll) {
    std::string path(dll);
    speech::Log log;
    log.info = log.debug = [](const char* line) { std::printf("%s\n", line); std::fflush(stdout); };
    auto* worker = new speech::Worker();
    if (!worker->Start(std::wstring(path.begin(), path.end()), log)) return 1;
    worker->Say("Siralim Access, test mowy przez Prism. Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g\xc4\x99\xc5\x9bl\xc4\x85 ja\xc5\xba\xc5\x84.", true);
    worker->Say("To jest druga wiadomo\xc5\x9b\xc4\x87, dodana do kolejki.", false);
    Sleep(9000);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--live") return Live(argv[2]);
    std::printf("Speech suite\n");
    test_speaks_and_brailles();
    test_braille_error_does_not_disturb_speech();
    test_closed_reader_hands_the_message_over();
    test_reader_started_later_replaces_the_voice();
    test_probe_without_a_reader_keeps_the_voice();
    test_nothing_available_then_recovers();
    test_bad_message_keeps_the_backend();
    test_failing_backend_is_retried_once();
    test_reader_that_is_still_starting_gets_the_message();
    test_reader_that_never_gets_ready_does_not_hang();
    test_probe_does_not_start_zoomtext();
    test_output_only_backend();
    test_queue();
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
