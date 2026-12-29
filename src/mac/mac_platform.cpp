// macOS implementations for the Win32 subset used by version_proxy.cpp, plus the runner bridge:
// frame hook, GML builtins, GML script calls, keyboard state and the audio beacon.

#include <dlfcn.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <libkern/OSCacheControl.h>
#include <sys/mman.h>
#include <CoreGraphics/CoreGraphics.h>
#include <AudioToolbox/AudioToolbox.h>

#include <string>
#include <vector>
#include <atomic>
#include <mutex>

#include "windows.h"

// Carried into this file by the build (-DSIRALIM_MAC_PLATFORM).
struct RValueMac {
    union { int i32; long long i64; double val; void* ptr; };
    unsigned int flags;
    unsigned int kind;
} __attribute__((packed));

// ============================================================
// Basic Win32 shims
// ============================================================

static thread_local DWORD g_lastError = 0;

DWORD GetLastError(void) { return g_lastError; }
void SetLastErrorMac(DWORD e) { g_lastError = e; }

DWORD GetModuleFileNameA(HMODULE, char* name, DWORD size) {
    char path[4096];
    uint32_t n = sizeof path;
    if (_NSGetExecutablePath(path, &n) != 0) return 0;
    char real[4096];
    if (!realpath(path, real)) return 0;
    snprintf(name, size, "%s", real);
    return (DWORD)strlen(name);
}

DWORD GetModuleFileNameW(HMODULE, wchar_t* name, DWORD size) {
    char path[4096];
    GetModuleFileNameA(nullptr, path, sizeof path);
    size_t i = 0;
    for (; path[i] && i + 1 < size; i++) name[i] = (wchar_t)(unsigned char)path[i];
    name[i] = 0;
    return (DWORD)i;
}

HMODULE GetModuleHandleA(LPCSTR) { return (HMODULE)dlopen(nullptr, RTLD_NOW); }
HMODULE GetModuleHandleW(LPCWSTR) { return GetModuleHandleA(nullptr); }

BOOL GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* module);
BOOL GetModuleHandleExA(DWORD, LPCSTR, HMODULE* module) {
    if (module) *module = GetModuleHandleA(nullptr);
    return TRUE;
}

BOOL GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* module) {
    (void)flags; (void)name;
    if (module) *module = GetModuleHandleA(nullptr);
    return TRUE;
}

DWORD GetSystemDirectoryA(char* buf, DWORD size) {
    snprintf(buf, size, "/usr/lib");
    return (DWORD)strlen(buf);
}

HMODULE LoadLibraryA(LPCSTR name) { return (HMODULE)dlopen(name, RTLD_NOW | RTLD_LOCAL); }
HMODULE LoadLibraryExW(LPCWSTR name, HANDLE, DWORD) {
    char path[4096];
    size_t i = 0;
    for (; name[i] && i + 1 < sizeof path; i++) path[i] = (char)name[i];
    path[i] = 0;
    return LoadLibraryA(path);
}
BOOL FreeLibrary(HMODULE module) { return TRUE; }
void* GetProcAddress(HMODULE module, LPCSTR name) { return dlsym(module, name); }

BOOL VirtualProtect(LPVOID addr, size_t size, DWORD newProtect, DWORD* oldProtect) {
    vm_address_t page = (vm_address_t)addr & ~(vm_address_t)0xFFF;
    vm_size_t len = ((vm_address_t)addr + size) - page;
    vm_prot_t prot = VM_PROT_READ;
    if (newProtect & PAGE_EXECUTE) prot |= VM_PROT_EXECUTE;
    if (newProtect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_WRITECOPY)) prot |= VM_PROT_WRITE;
    if (oldProtect) *oldProtect = PAGE_EXECUTE_READWRITE;
    return vm_protect(mach_task_self(), page, len, FALSE, prot) == KERN_SUCCESS;
}

size_t VirtualQuery(LPCVOID addr, MEMORY_BASIC_INFORMATION* info, size_t len) {
    if (!info || len < sizeof *info) return 0;
    vm_address_t region = (vm_address_t)addr;
    vm_size_t regionSize = 0;
    vm_region_basic_info_data_64_t basic;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    kern_return_t kr = vm_region_64(mach_task_self(), &region, &regionSize, VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&basic, &count, &object);
    if (kr != KERN_SUCCESS) return 0;
    info->BaseAddress = (PVOID)region;
    info->AllocationBase = (PVOID)region;
    info->RegionSize = regionSize;
    info->State = MEM_COMMIT;
    info->Protect = 0;
    if (basic.protection & VM_PROT_READ) info->Protect |= PAGE_READONLY;
    if (basic.protection & VM_PROT_WRITE) info->Protect |= PAGE_READWRITE;
    if (basic.protection & VM_PROT_EXECUTE) info->Protect |= PAGE_EXECUTE_READ;
    return sizeof *info;
}

BOOL FlushInstructionCache(HANDLE, LPCVOID addr, size_t size) {
    sys_icache_invalidate((void*)addr, size);
    return TRUE;
}
HANDLE GetCurrentProcess(void) { return (HANDLE)mach_task_self(); }

// Threads
struct ThreadStart { LPTHREAD_START_ROUTINE fn; LPVOID param; };
static void* ThreadTrampoline(void* p) {
    ThreadStart* t = (ThreadStart*)p;
    t->fn(t->param);
    delete t;
    return nullptr;
}

HANDLE CreateThread(void*, size_t, LPTHREAD_START_ROUTINE start, LPVOID param, DWORD, DWORD* id) {
    pthread_t thread;
    ThreadStart* t = new ThreadStart{start, param};
    if (pthread_create(&thread, nullptr, ThreadTrampoline, t) != 0) { delete t; return nullptr; }
    pthread_detach(thread);
    if (id) *id = 0;
    return (HANDLE)thread;
}
BOOL CloseHandle(HANDLE) { return TRUE; }
DWORD WaitForSingleObject(HANDLE, DWORD ms) { if (ms) usleep(ms * 1000); return 0; }
BOOL DisableThreadLibraryCalls(HMODULE) { return TRUE; }
void Sleep(DWORD ms) { usleep(ms * 1000); }
ULONGLONG GetTickCount64(void) { return (ULONGLONG)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ULL); }
DWORD GetTickCount(void) { return (DWORD)GetTickCount64(); }
DWORD GetCurrentThreadId(void) { return (DWORD)(uintptr_t)pthread_self(); }
DWORD GetCurrentProcessId(void) { return (DWORD)getpid(); }
HWND GetForegroundWindow(void) { return nullptr; }
BOOL IsWindow(HWND) { return FALSE; }
DWORD GetWindowThreadProcessId(HWND, DWORD* pid) { if (pid) *pid = 0; return 0; }
LONG_PTR SetWindowLongPtrA(HWND, int, LONG_PTR) { return 0; }
LRESULT CallWindowProcA(WNDPROC, HWND, UINT, WPARAM, LPARAM) { return 0; }
HWND FindWindowA(LPCSTR, LPCSTR) { return nullptr; }
LRESULT CallWindowProcW(WNDPROC, HWND, UINT, WPARAM, LPARAM) { return 0; }
LRESULT DefWindowProcW(HWND, UINT, WPARAM, LPARAM) { return 0; }
SHORT GetKeyState(int vk) { return GetAsyncKeyState(vk); }
LONG_PTR SetWindowLongPtrW(HWND, int, LONG_PTR) { return 0; }

int MultiByteToWideChar(UINT, DWORD, const char* src, int srcLen, wchar_t* dst, int dstLen) {
    int n = 0;
    if (srcLen < 0) srcLen = (int)strlen(src) + 1;
    for (int i = 0; i < srcLen; i++, n++) {
        if (dst && n < dstLen) dst[n] = (wchar_t)(unsigned char)src[i];
    }
    return n;
}
int WideCharToMultiByte(UINT, DWORD, const wchar_t* src, int srcLen, char* dst, int dstLen, const char*, BOOL*) {
    int n = 0;
    if (srcLen < 0) srcLen = (int)wcslen(src) + 1;
    for (int i = 0; i < srcLen; i++, n++) {
        if (dst && n < dstLen) dst[n] = (char)src[i];
    }
    return n;
}

// Named pipes: the macOS build speaks directly, these are never used.
HANDLE CreateNamedPipeA(LPCSTR, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, void*) { return INVALID_HANDLE_VALUE; }
BOOL ConnectNamedPipe(HANDLE, void*) { return FALSE; }
BOOL DisconnectNamedPipe(HANDLE) { return FALSE; }
BOOL WriteFile(HANDLE, LPCVOID, DWORD, DWORD* written, void*) { if (written) *written = 0; return FALSE; }

// ============================================================
// Keyboard: Windows virtual keys from macOS key codes
// ============================================================

// macOS virtual key codes (ANSI) mapped to Windows virtual key codes.
static int MacKeyToVk(CGKeyCode key) {
    switch (key) {
        case 0: return VK_A; case 1: return VK_S; case 2: return VK_D; case 3: return VK_F;
        case 4: return VK_H; case 5: return VK_G; case 6: return VK_Z; case 7: return VK_X;
        case 8: return VK_C; case 9: return VK_V; case 11: return VK_B; case 12: return VK_Q;
        case 13: return VK_W; case 14: return VK_E; case 15: return VK_R; case 16: return VK_Y;
        case 17: return VK_T; case 18: return VK_1; case 19: return VK_2; case 20: return VK_3;
        case 21: return VK_4; case 22: return VK_6; case 23: return VK_5; case 25: return VK_9;
        case 26: return VK_7; case 28: return VK_8; case 29: return VK_0; case 31: return VK_O; case 32: return VK_U;
        case 34: return VK_I; case 35: return VK_P; case 37: return VK_L; case 38: return VK_J;
        case 40: return VK_K; case 45: return VK_N; case 46: return VK_M; case 27: return VK_OEM_MINUS;
        case 24: return VK_OEM_PLUS; case 33: return VK_OEM_4; case 30: return VK_OEM_6;
        case 39: return VK_OEM_7; case 41: return VK_OEM_1; case 42: return VK_OEM_5;
        case 43: return VK_OEM_COMMA; case 44: return VK_OEM_2; case 47: return VK_OEM_PERIOD;
        case 50: return VK_OEM_3; case 36: return VK_RETURN; case 48: return VK_TAB;
        case 49: return VK_SPACE; case 51: return VK_BACK; case 53: return VK_ESCAPE; case 117: return VK_DELETE;
        case 115: return VK_HOME; case 119: return VK_END; case 116: return VK_PRIOR; case 121: return VK_NEXT;
        case 123: return VK_LEFT; case 124: return VK_RIGHT; case 125: return VK_DOWN; case 126: return VK_UP;
        case 122: return VK_F1; case 120: return VK_F2; case 99: return VK_F3; case 118: return VK_F4;
        case 96: return VK_F5; case 97: return VK_F6; case 98: return VK_F7; case 100: return VK_F8;
        case 101: return VK_F9; case 109: return VK_F10; case 103: return VK_F11; case 111: return VK_F12;
        case 56: return VK_LSHIFT; case 60: return VK_RSHIFT;
        case 59: return VK_LCONTROL; case 62: return VK_RCONTROL;
        case 58: return VK_LMENU; case 61: return VK_RMENU;
        case 55: return VK_LWIN; case 54: return VK_RWIN;
        case 57: return VK_CAPITAL; case 71: return VK_DECIMAL;
        case 83: return VK_NUMPAD1; case 84: return VK_NUMPAD2; case 85: return VK_NUMPAD3;
        case 86: return VK_NUMPAD4; case 87: return VK_NUMPAD5; case 88: return VK_NUMPAD6;
        case 89: return VK_NUMPAD7; case 91: return VK_NUMPAD8; case 92: return VK_NUMPAD9;
        case 82: return VK_NUMPAD0; case 65: return VK_DECIMAL; case 67: return VK_MULTIPLY;
        case 69: return VK_ADD; case 75: return VK_DIVIDE; case 78: return VK_SUBTRACT;
        default: return 0;
    }
}

SHORT GetAsyncKeyState(int vk) {
    static unsigned char own[256];
    static int vkToKey[256];
    static bool mapReady = false;
    if (!mapReady) {
        for (int key = 127; key >= 0; key--) {
            int mapped = MacKeyToVk((CGKeyCode)key);
            if (mapped >= 0 && mapped < 256) vkToKey[mapped] = key + 1;
        }
        mapReady = true;
    }
    CGEventSourceStateID src = kCGEventSourceStateCombinedSessionState;
    // The game's own window is focused, so the global state is also the game's state.
    // Windows reports both key sides for the generic modifier keys (VK_SHIFT, VK_CONTROL,
    // VK_MENU). The physical map only has VK_L.../VK_R..., so check both sides here.
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) {
        int left = 0, right = 0;
        if (vk == VK_SHIFT)   { left = 56; right = 60; }
        if (vk == VK_CONTROL) { left = 59; right = 62; }
        if (vk == VK_MENU)    { left = 58; right = 61; }
        if (CGEventSourceKeyState(src, (CGKeyCode)left) || CGEventSourceKeyState(src, (CGKeyCode)right))
            return (SHORT)0x8000;
        return 0;
    }
    if (vk >= 0 && vk < 256 && vkToKey[vk] > 0) {
        if (CGEventSourceKeyState(src, (CGKeyCode)(vkToKey[vk] - 1))) return (SHORT)0x8000;
    }
    return (SHORT)(own[vk & 0xFF] ? 0x8000 : 0);
}

// True once for each new key press (any key, including modifiers). Used to interrupt speech:
// a key press stops the current announcement and drops the text still queued.
bool MacAnyKeyJustPressed(void) {
    static bool prev[128] = {};
    static bool first = true;
    CGEventSourceStateID src = kCGEventSourceStateCombinedSessionState;
    bool pressed = false;
    for (int key = 0; key < 128; key++) {
        bool down = CGEventSourceKeyState(src, (CGKeyCode)key);
        if (down && !prev[key] && !first) pressed = true;
        prev[key] = down;
    }
    first = false;
    return pressed;
}

// ============================================================
// GameMaker runner
// ============================================================

typedef void (*MacScriptPerform)(int, void*, void*, int, RValueMac*, RValueMac*);
typedef int (*MacScriptFindId)(const char*);

static MacScriptPerform g_perform = nullptr;
static MacScriptFindId g_findId = nullptr;

// Script call results go through the runner's own Script_Perform, so every GML script the Windows
// mod calls through a native pointer works here through its name.
struct MacScriptRef {
    int id = 0;
    MacScriptRef& operator=(int newId) { id = newId; return *this; }
    explicit operator bool() const { return id > 0; }
    RValueMac* operator()(void* self, void* other, RValueMac& result, int argc, RValueMac** argv) {
        result.i64 = 0; result.flags = 0; result.kind = 0;
        if (id > 0 && g_perform) g_perform(id, self, other, argc, &result, (RValueMac*)argv);
        return &result;
    }
};

static int ScriptId(const char* name) {
    if (!g_findId) { g_findId = (MacScriptFindId)dlsym(RTLD_DEFAULT, "_Z14Script_Find_IdPKc"); }
    if (!g_findId) return 0;
    const int id = g_findId(name);
    return id;
}

// Builtin GML functions are exported by the runner as F_<Name>(RValue&, CInstance*, CInstance*, int, RValue*).
// The C++ mangled name is predictable: _Z<len>F_<Name>R6RValueP9CInstanceS2_iPS_
static void* Builtin(const char* name) {
    char sym[256];
    const std::string fname = std::string("F_") + name;
    snprintf(sym, sizeof sym, "_Z%zu%sR6RValueP9CInstanceS2_iPS_", fname.size(), fname.c_str());
    return dlsym(RTLD_DEFAULT, sym);
}

// ============================================================
// Frame hook (arm64)
// ============================================================

static void* g_hookPage = nullptr;
static void* g_hookTarget = nullptr;

static uint32_t Ldr(uint32_t from, uint32_t literal) {
    return 0x58000000u | (((((int)literal - (int)from) >> 2) & 0x7FFFF) << 5) | 16;
}

// Replaces the first four instructions of a function with a jump to a detour. The detour runs the
// callback, then the saved instructions, then continues in the rest of the function. MainLoop_Process
// is called once per frame on the main thread and never returns to its caller, so no return path is
// needed.
extern "C" bool MacInstallFrameHook(void* target, void (*onFrame)()) {
    if (g_hookPage || !target || !onFrame) return false;
    unsigned char* page = (unsigned char*)mmap(nullptr, 8192, PROT_READ | PROT_WRITE,
                                               MAP_PRIVATE | MAP_ANON, -1, 0);
    if (page == MAP_FAILED) return false;
    unsigned char* d = page + 4096;

    memcpy(page, target, 16);
    *(uint32_t*)(page + 16) = Ldr(16, 24);           // ldr x16, #8
    *(uint32_t*)(page + 20) = 0xD61F0200u;           // br x16
    *(void**)(page + 24) = (unsigned char*)target + 16;

    static const uint32_t stp[8] = {0xA9BF07E0u, 0xA9BF0FE2u, 0xA9BF17E4u, 0xA9BF1FE6u,
                                    0xA9BF27E8u, 0xA9BF2FEAu, 0xA9BF37ECu, 0xA9BF3FEEu};
    static const uint32_t ldp[8] = {0xA8C13FEEu, 0xA8C137ECu, 0xA8C12FEAu, 0xA8C127E8u,
                                    0xA8C11FE6u, 0xA8C117E4u, 0xA8C10FE2u, 0xA8C107E0u};
    uint32_t* w = (uint32_t*)d;
    w[0] = 0xA9BF7BFDu;   // stp x29, x30, [sp, #-16]!
    w[1] = 0x910003FDu;   // mov x29, sp
    for (int i = 0; i < 8; i++) w[2 + i] = stp[i];
    w[10] = Ldr(4096 + 40, 4096 + 96);                // ldr x16, callback
    w[11] = 0xD63F0200u;                              // blr x16
    for (int i = 0; i < 8; i++) w[12 + i] = ldp[i];
    w[20] = 0xA8C17BFDu;                              // ldp x29, x30, [sp], #16
    w[21] = Ldr(4096 + 84, 4096 + 104);               // ldr x16, trampoline
    w[22] = 0xD61F0200u;                              // br x16
    w[23] = 0xD503201Fu;
    *(void**)(d + 96) = (void*)onFrame;
    *(void**)(d + 104) = page;
    mprotect(page, 8192, PROT_READ | PROT_EXEC);
    sys_icache_invalidate(page, 8192);

    vm_address_t tpage = (vm_address_t)target & ~(vm_address_t)0xFFF;
    if (vm_protect(mach_task_self(), tpage, 4096, FALSE,
                   VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS) {
        return false;
    }
    unsigned char jump[16];
    *(uint32_t*)(jump + 0) = Ldr(0, 8);               // ldr x16, #8
    *(uint32_t*)(jump + 4) = 0xD61F0200u;             // br x16
    *(void**)(jump + 8) = d;
    memcpy(target, jump, 16);
    sys_icache_invalidate(target, 16);
    vm_protect(mach_task_self(), tpage, 4096, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    g_hookPage = page;
    g_hookTarget = target;
    return true;
}

extern "C" void* MacMainLoopProcess() {
    return dlsym(RTLD_DEFAULT, "_Z16MainLoop_Processv");
}

// ============================================================
// GML access for version_proxy.cpp
// ============================================================

// Returns the runtime id of a global GML script, or 0.
extern "C" int MacResolveScript(const char* name) {
    return ScriptId(name);
}

// Returns the address of a builtin GML function, or null.
extern "C" void* MacResolveBuiltin(const char* gmlName) {
    return Builtin(gmlName);
}

// ============================================================
// Audio beacon (CoreAudio output queue)
// ============================================================

static AudioQueueRef g_aq = nullptr;
static std::mutex g_aqMutex;

static void AQOutputCallback(void*, AudioQueueRef q, AudioQueueBufferRef buf) {
    // The beep is short; the buffer is no longer needed once it has played.
    AudioQueueFreeBuffer(q, buf);
}

extern "C" void MacBeaconPlay(const short* samples, int frames) {
    if (!samples || frames <= 0) return;
    std::lock_guard<std::mutex> lock(g_aqMutex);
    if (!g_aq) {
        AudioStreamBasicDescription fmt = {};
        fmt.mSampleRate = 44100;
        fmt.mFormatID = kAudioFormatLinearPCM;
        fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
        fmt.mBitsPerChannel = 16;
        fmt.mChannelsPerFrame = 2;
        fmt.mFramesPerPacket = 1;
        fmt.mBytesPerFrame = 4;
        fmt.mBytesPerPacket = 4;
        if (AudioQueueNewOutput(&fmt, AQOutputCallback, nullptr, nullptr, nullptr, 0, &g_aq) != noErr) {
            g_aq = nullptr;
            return;
        }
        AudioQueueSetParameter(g_aq, kAudioQueueParam_Volume, 1.0f);
        AudioQueueStart(g_aq, nullptr);
    }
    const UInt32 bytes = (UInt32)frames * 4;
    AudioQueueBufferRef buf = nullptr;
    if (AudioQueueAllocateBuffer(g_aq, bytes, &buf) != noErr) return;
    memcpy(buf->mAudioData, samples, bytes);
    buf->mAudioDataByteSize = bytes;
    if (AudioQueueEnqueueBuffer(g_aq, buf, 0, nullptr) != noErr) AudioQueueFreeBuffer(g_aq, buf);
}

extern "C" int MacResolveScriptByName(const char* name) { return ScriptId(name); }

extern "C" void MacCallScript(int id, void* self, void* other, RValueMac* result, int argc, void** argv) {
    if (g_perform && id > 0) g_perform(id, self, other, argc, result, (RValueMac*)argv);
}
