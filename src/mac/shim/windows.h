// macOS platform layer for the Siralim Access mod.
//
// version_proxy.cpp was written for Windows. This header provides the small part of the Win32 API
// that the mod uses, so the game reading and speech logic compiles unchanged. Everything here is
// implemented in mac_platform.cpp.
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>

// ---- Win32 scalar types ----------------------------------------------------
typedef int BOOL;
typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef unsigned int DWORD;
typedef unsigned long long DWORD64;
typedef unsigned long ULONG;
typedef unsigned short USHORT;
typedef unsigned int UINT;
typedef long LONG;
typedef long LONG_PTR;
typedef void* PVOID;
typedef void* LPVOID;
typedef const void* LPCVOID;
typedef void* HANDLE;
typedef void* HMODULE;
typedef void* HINSTANCE;
typedef void* HWND;
typedef char* LPSTR;
typedef const char* LPCSTR;
typedef wchar_t* LPWSTR;
typedef const wchar_t* LPCWSTR;
typedef DWORD* LPDWORD;
typedef UINT* PUINT;
typedef wchar_t WCHAR;
typedef wchar_t* PWSTR;
typedef void* HINSTANCE_;

#ifndef MAX_PATH
#define MAX_PATH 1024
#endif

#define WINAPI
#define CALLBACK
#define NTAPI
#define __cdecl
#define __stdcall
#define WINAPI_
#define TRUE 1
#define FALSE 0
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)

// ---- Memory ----------------------------------------------------------------
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_WRITECOPY 0x08
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_EXECUTE_WRITECOPY 0x80
#define PAGE_GUARD 0x100
#define MEM_COMMIT 0x1000

typedef struct _MEMORY_BASIC_INFORMATION {
    PVOID BaseAddress;
    PVOID AllocationBase;
    DWORD AllocationProtect;
    size_t RegionSize;
    DWORD State;
    DWORD Protect;
    DWORD Type;
} MEMORY_BASIC_INFORMATION;

// ---- PE image headers (only the fields the mod reads) ----------------------
typedef struct _IMAGE_DOS_HEADER {
    WORD e_magic;
    WORD e_cblp;
    WORD e_cp;
    WORD e_crlc;
    WORD e_cparhdr;
    WORD e_minalloc;
    WORD e_maxalloc;
    WORD e_ss;
    WORD e_sp;
    WORD e_csum;
    WORD e_ip;
    WORD e_cs;
    WORD e_lfarlc;
    WORD e_ovno;
    WORD e_res[4];
    WORD e_oemid;
    WORD e_oeminfo;
    WORD e_res2[10];
    LONG e_lfanew;
} IMAGE_DOS_HEADER;

typedef struct _IMAGE_OPTIONAL_HEADER_PARTIAL {
    WORD Magic;
    BYTE MajorLinkerVersion;
    BYTE MinorLinkerVersion;
    DWORD SizeOfCode;
    DWORD SizeOfInitializedData;
    DWORD SizeOfUninitializedData;
    DWORD AddressOfEntryPoint;
    DWORD BaseOfCode;
    DWORD64 BaseOfData;
    DWORD64 ImageBase;
    DWORD SectionAlignment;
    DWORD FileAlignment;
    BYTE rest[4096];
    ULONG SizeOfImage;
} IMAGE_OPTIONAL_HEADER_PARTIAL;

typedef struct _IMAGE_FILE_HEADER {
    WORD Machine;
    WORD NumberOfSections;
    DWORD TimeDateStamp;
    DWORD PointerToSymbolTable;
    DWORD NumberOfSymbols;
    WORD SizeOfOptionalHeader;
    WORD Characteristics;
} IMAGE_FILE_HEADER;

typedef struct _IMAGE_NT_HEADERS {
    DWORD Signature;
    IMAGE_FILE_HEADER FileHeader;
    IMAGE_OPTIONAL_HEADER_PARTIAL OptionalHeader;
} IMAGE_NT_HEADERS;

// ---- Error and module ------------------------------------------------------
#define ERROR_NO_DATA 232
#define ERROR_PIPE_NOT_CONNECTED 233
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 0x00000004
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 0x00000002
#define GET_MODULE_HANDLE_EX_FLAG_PIN 0x00000001

DWORD GetLastError(void);
DWORD GetModuleFileNameA(HMODULE module, char* name, DWORD size);
DWORD GetModuleFileNameW(HMODULE module, wchar_t* name, DWORD size);
HMODULE GetModuleHandleA(LPCSTR name);
HMODULE GetModuleHandleW(LPCWSTR name);
BOOL GetModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* module);
BOOL GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* module);
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
DWORD GetSystemDirectoryA(char* buf, DWORD size);
HMODULE LoadLibraryA(LPCSTR name);
HMODULE LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags);
BOOL FreeLibrary(HMODULE module);
void* GetProcAddress(HMODULE module, LPCSTR name);
#define LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR 0x00000100
#define LOAD_LIBRARY_SEARCH_DEFAULT_DIRS 0x00001000

// ---- Memory protection / query --------------------------------------------
BOOL VirtualProtect(LPVOID addr, size_t size, DWORD newProtect, DWORD* oldProtect);
size_t VirtualQuery(LPCVOID addr, MEMORY_BASIC_INFORMATION* info, size_t len);
BOOL FlushInstructionCache(HANDLE process, LPCVOID addr, size_t size);
HANDLE GetCurrentProcess(void);

// ---- Threads ---------------------------------------------------------------
typedef DWORD (*LPTHREAD_START_ROUTINE)(LPVOID);
HANDLE CreateThread(void* attrs, size_t stack, LPTHREAD_START_ROUTINE start, LPVOID param, DWORD flags, DWORD* id);
BOOL CloseHandle(HANDLE h);
DWORD WaitForSingleObject(HANDLE h, DWORD ms);
BOOL DisableThreadLibraryCalls(HMODULE module);
void Sleep(DWORD ms);
typedef unsigned long long ULONGLONG;
ULONGLONG GetTickCount64(void);
DWORD GetTickCount(void);
DWORD GetCurrentThreadId(void);

// ---- Keyboard -------------------------------------------------------------
typedef short SHORT;

// ---- Text conversion ------------------------------------------------------
int MultiByteToWideChar(UINT cp, DWORD flags, const char* src, int srcLen, wchar_t* dst, int dstLen);
int WideCharToMultiByte(UINT cp, DWORD flags, const wchar_t* src, int srcLen, char* dst, int dstLen, const char* def, BOOL* used);
#define CP_UTF8 65001

// ---- Named pipes (macOS: unused, the mod speaks through Prism directly) ---
#define PIPE_ACCESS_DUPLEX 0x00000003
#define PIPE_TYPE_BYTE 0x00000000
#define PIPE_READMODE_BYTE 0x00000000
#define PIPE_WAIT 0x00000000
HANDLE CreateNamedPipeA(LPCSTR name, DWORD openMode, DWORD pipeMode, DWORD maxInstances, DWORD outSize, DWORD inSize, DWORD timeout, void* security);
BOOL ConnectNamedPipe(HANDLE pipe, void* overlapped);
BOOL DisconnectNamedPipe(HANDLE pipe);
BOOL WriteFile(HANDLE h, LPCVOID buf, DWORD len, DWORD* written, void* overlapped);

// ---- Virtual key codes (the game's own key numbers are Windows VK codes) --
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_PAUSE 0x13
#define VK_CAPITAL 0x14
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_0 0x30
#define VK_1 0x31
#define VK_2 0x32
#define VK_3 0x33
#define VK_4 0x34
#define VK_5 0x35
#define VK_6 0x36
#define VK_7 0x37
#define VK_8 0x38
#define VK_9 0x39
#define VK_A 0x41
#define VK_B 0x42
#define VK_C 0x43
#define VK_D 0x44
#define VK_E 0x45
#define VK_F 0x46
#define VK_G 0x47
#define VK_H 0x48
#define VK_I 0x49
#define VK_J 0x4A
#define VK_K 0x4B
#define VK_L 0x4C
#define VK_M 0x4D
#define VK_N 0x4E
#define VK_O 0x4F
#define VK_P 0x50
#define VK_Q 0x51
#define VK_R 0x52
#define VK_S 0x53
#define VK_T 0x54
#define VK_U 0x55
#define VK_V 0x56
#define VK_W 0x57
#define VK_X 0x58
#define VK_Y 0x59
#define VK_Z 0x5A
#define VK_NUMPAD0 0x60
#define VK_NUMPAD1 0x61
#define VK_NUMPAD2 0x62
#define VK_NUMPAD3 0x63
#define VK_NUMPAD4 0x64
#define VK_NUMPAD5 0x65
#define VK_NUMPAD6 0x66
#define VK_NUMPAD7 0x67
#define VK_NUMPAD8 0x68
#define VK_NUMPAD9 0x69
#define VK_MULTIPLY 0x6A
#define VK_ADD 0x6B
#define VK_SUBTRACT 0x6D
#define VK_DECIMAL 0x6E
#define VK_DIVIDE 0x6F
#define VK_F1 0x70
#define VK_F2 0x71
#define VK_F3 0x72
#define VK_F4 0x73
#define VK_F5 0x74
#define VK_F6 0x75
#define VK_F7 0x76
#define VK_F8 0x77
#define VK_F9 0x78
#define VK_F10 0x79
#define VK_F11 0x7A
#define VK_F12 0x7B
#define VK_F13 0x7C
#define VK_F14 0x7D
#define VK_F15 0x7E
#define VK_F16 0x7F
#define VK_F17 0x80
#define VK_F18 0x81
#define VK_F19 0x82
#define VK_F20 0x83
#define VK_F21 0x84
#define VK_F22 0x85
#define VK_F23 0x86
#define VK_F24 0x87
#define VK_OEM_1 0xBA
#define VK_OEM_PLUS 0xBB
#define VK_OEM_COMMA 0xBC
#define VK_OEM_MINUS 0xBD
#define VK_OEM_PERIOD 0xBE
#define VK_OEM_2 0xBF
#define VK_OEM_3 0xC0
#define VK_OEM_4 0xDB
#define VK_OEM_5 0xDC
#define VK_OEM_6 0xDD
#define VK_OEM_7 0xDE
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU 0xA4
#define VK_RMENU 0xA5
#define VK_LWIN 0x5B
#define VK_RWIN 0x5C
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12

SHORT GetAsyncKeyState(int vk);

#include <sys/stat.h>

// ---- Window messages (macOS: no game window handle to subclass) -----------
typedef intptr_t LRESULT;
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
typedef LRESULT (*WNDPROC)(HWND, UINT, WPARAM, LPARAM);
#define GWLP_WNDPROC (-4)
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_SYSKEYDOWN 0x0104
#define WM_SYSKEYUP 0x0105
#define WM_CHAR 0x0102
DWORD GetCurrentProcessId(void);
HWND GetForegroundWindow(void);
BOOL IsWindow(HWND h);
DWORD GetWindowThreadProcessId(HWND h, DWORD* pid);
LONG_PTR SetWindowLongPtrA(HWND h, int index, LONG_PTR value);
LRESULT CallWindowProcA(WNDPROC prev, HWND h, UINT msg, WPARAM wp, LPARAM lp);
HWND FindWindowA(LPCSTR cls, LPCSTR title);
#define WM_NCDESTROY 0x0082
#define WM_SYSCHAR 0x0106
LONG_PTR SetWindowLongPtrW(HWND h, int index, LONG_PTR value);
LRESULT CallWindowProcW(WNDPROC prev, HWND h, UINT msg, WPARAM wp, LPARAM lp);
LRESULT DefWindowProcW(HWND h, UINT msg, WPARAM wp, LPARAM lp);
SHORT GetKeyState(int vk);
bool MacAnyKeyJustPressed(void);
