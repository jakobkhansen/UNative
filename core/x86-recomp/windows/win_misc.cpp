// win_misc.cpp -- the smaller DLLs a program imports, answered the way
// Windows answers on a machine without the device or service behind them:
// no CUDA device, no network, no controller, no Steam client (SteamAPI_Init
// fails, as it does on a PC where Steam is not running), an empty registry.
// GDI, the shell's folders, COM's start, timers and power information.

#include "win.h"

#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace { std::atomic<uint32_t> g_fake{0x00060000}; uint32_t fake() { return g_fake.fetch_add(4); } }

/* ── gdi32: drawing is Direct3D's; what is asked of GDI gets plain answers ── */

WINAPI_(gdi32, GetStockObject, 1) { return fake(); }
WINAPI_(gdi32, CreateFontIndirectW, 1) { return fake(); }
WINAPI_(gdi32, CreateCompatibleDC, 1) { return fake(); }
WINAPI_(gdi32, CreateCompatibleBitmap, 3) { return fake(); }
WINAPI_(gdi32, CreateDIBSection, 6) {
    // A BITMAPINFOHEADER's size: width * height * bits / 8, rows 4-byte aligned.
    int32_t w = (int32_t)LD32(a[1] + 4), h = (int32_t)LD32(a[1] + 8);
    uint32_t bits = LD16(a[1] + 14);
    uint32_t stride = ((uint32_t)(w < 0 ? -w : w) * bits / 8 + 3) & ~3u;
    uint32_t p = win_alloc(stride * (uint32_t)(h < 0 ? -h : h));
    if (a[3]) ST32(a[3], p);
    return fake();
}
WINAPI_(gdi32, DeleteDC, 1) { return 1; }
WINAPI_(gdi32, DeleteObject, 1) { return 1; }
WINAPI_(gdi32, SelectObject, 2) { return fake(); }
WINAPI_(gdi32, GetObjectW, 3) { return 0; }
WINAPI_(gdi32, SetBkColor, 2) { return 0xFFFFFF; }
WINAPI_(gdi32, SetTextColor, 2) { return 0; }
WINAPI_(gdi32, SetBkMode, 2) { return 2; }
WINAPI_(gdi32, SetStretchBltMode, 2) { return 1; }
WINAPI_(gdi32, TextOutW, 5) { return 1; }
WINAPI_(gdi32, StretchBlt, 11) { return 1; }
WINAPI_(gdi32, GetDIBits, 7) { return 0; }
WINAPI_(gdi32, GetPixel, 3) { return 0; }
WINAPI_(gdi32, SetPixel, 4) { return a[3]; }
WINAPI_(gdi32, GetTextExtentPoint32W, 4) { ST32(a[3], 8 * a[2]); ST32(a[3] + 4, 16); return 1; }
WINAPI_(gdi32, GetDeviceCaps, 2) {
    int w = 1280, h = 720;
    rt_window_size(&w, &h);
    switch (a[1]) {
    case 8: return (uint32_t)w;     // HORZRES
    case 10: return (uint32_t)h;    // VERTRES
    case 12: return 32;             // BITSPIXEL
    case 14: return 1;              // PLANES
    case 88: case 90: return 96;    // LOGPIXELSX, LOGPIXELSY
    case 116: return 60;            // VREFRESH
    default: return 0;
    }
}

/* ── advapi32: no registry values, random numbers, the user's name ───────── */

WINAPI_(advapi32, RegOpenKeyExW, 5) { return ERROR_FILE_NOT_FOUND; }
WINAPI_(advapi32, RegOpenKeyExA, 5) { return ERROR_FILE_NOT_FOUND; }
WINAPI_(advapi32, RegCreateKeyExW, 9) { if (a[7]) ST32(a[7], fake()); if (a[8]) ST32(a[8], 1); return ERROR_SUCCESS; }
WINAPI_(advapi32, RegCreateKeyExA, 9) { if (a[7]) ST32(a[7], fake()); if (a[8]) ST32(a[8], 1); return ERROR_SUCCESS; }
WINAPI_(advapi32, RegCloseKey, 1) { return ERROR_SUCCESS; }
WINAPI_(advapi32, RegQueryValueExW, 6) { return ERROR_FILE_NOT_FOUND; }
WINAPI_(advapi32, RegQueryValueExA, 6) { return ERROR_FILE_NOT_FOUND; }
WINAPI_(advapi32, RegSetValueExW, 6) { return ERROR_SUCCESS; }
WINAPI_(advapi32, RegSetValueExA, 6) { return ERROR_SUCCESS; }
WINAPI_(advapi32, RegDeleteValueW, 2) { return ERROR_FILE_NOT_FOUND; }
WINAPI_(advapi32, RegEnumValueW, 8) { return ERROR_NO_MORE_ITEMS; }
WINAPI_(advapi32, RegQueryInfoKeyW, 12) {
    for (int i = 1; i <= 10; i++) if (a[i + 1] && i >= 3) ST32(a[i + 1], 0);
    return ERROR_SUCCESS;
}
WINAPI_(advapi32, GetUserNameW, 2) {
    std::u16string n = u"Player";
    if (LD32(a[1]) < n.size() + 1) { ST32(a[1], (uint32_t)n.size() + 1); win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
    win_write16(a[0], LD32(a[1]), n);
    ST32(a[1], (uint32_t)n.size() + 1);
    return 1;
}
WINAPI_(advapi32, GetUserNameA, 2) {
    std::string n = "Player";
    if (LD32(a[1]) < n.size() + 1) { ST32(a[1], (uint32_t)n.size() + 1); return 0; }
    win_write8(a[0], LD32(a[1]), n);
    ST32(a[1], (uint32_t)n.size() + 1);
    return 1;
}
WINAPI_(advapi32, CryptAcquireContextA, 5) { ST32(a[0], fake()); return 1; }
WINAPI_(advapi32, CryptAcquireContextW, 5) { ST32(a[0], fake()); return 1; }
WINAPI_(advapi32, CryptReleaseContext, 2) { return 1; }
WINAPI_(advapi32, CryptGenRandom, 3) { arc4random_buf(G2H(a[2]), a[1]); return 1; }
WINAPI_(advapi32, SystemFunction036, 2) { arc4random_buf(G2H(a[0]), a[1]); return 1; }   // RtlGenRandom
WINAPI_(advapi32, CryptCreateHash, 5) { win_set_last_error(c, ERROR_NOT_SUPPORTED); return 0; }
WINAPI_(advapi32, CryptHashData, 4) { return 0; }
WINAPI_(advapi32, CryptGetHashParam, 5) { return 0; }
WINAPI_(advapi32, CryptDestroyHash, 1) { return 1; }
WINAPI_(advapi32, CryptImportKey, 6) { win_set_last_error(c, ERROR_NOT_SUPPORTED); return 0; }
WINAPI_(advapi32, CryptEncrypt, 7) { return 0; }
WINAPI_(advapi32, CryptDestroyKey, 1) { return 1; }

/* ── COM objects the runtime makes, and GUIDs ───────────────────────────── */

uint32_t win_com_vtable(const WinMethod* m, int n) {
    uint32_t vt = win_alloc(4 * (uint32_t)n);
    for (int i = 0; i < n; i++) ST32(vt + 4 * i, (uint32_t)rt_thunk(m[i].fn, m[i].name));
    return vt;
}
uint32_t win_com_object(uint32_t vtable, uint32_t size) {
    uint32_t p = win_alloc(size);
    memset(G2H(p), 0, size);
    ST32(p, vtable);
    ST32(p + 4, 1);
    return p;
}
uint32_t win_com_add_ref(Ctx*, const uint32_t* a) { uint32_t n = LD32(a[0] + 4) + 1; ST32(a[0] + 4, n); return n; }
uint32_t win_com_release(Ctx*, const uint32_t* a) { uint32_t n = LD32(a[0] + 4); if (n) n--; ST32(a[0] + 4, n); return n; }

std::string win_guid_text(uint32_t g) {
    char b[64];
    snprintf(b, sizeof b, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", LD32(g), LD16(g + 4), LD16(g + 6),
             LD8(g + 8), LD8(g + 9), LD8(g + 10), LD8(g + 11), LD8(g + 12), LD8(g + 13), LD8(g + 14), LD8(g + 15));
    return b;
}
bool win_guid_is(uint32_t g, const char* text) { return g && strcasecmp(win_guid_text(g).c_str(), text) == 0; }
void win_guid_write(uint32_t g, const char* text) {
    unsigned d1, d2, d3, b[8];
    sscanf(text, "{%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x}", &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &b[6], &b[7]);
    ST32(g, d1); ST16(g + 4, (uint16_t)d2); ST16(g + 6, (uint16_t)d3);
    for (int i = 0; i < 8; i++) ST8(g + 8 + i, (uint8_t)b[i]);
}

/* ── ole32 and oleaut32 ──────────────────────────────────────────────────── */

WINAPI_(ole32, CoInitialize, 1) { return 0; }
WINAPI_(ole32, CoInitializeEx, 2) { return 0; }
WINAPI_(ole32, CoUninitialize, 0) { return 0; }
WINAPI_(ole32, CoCreateGuid, 1) {
    arc4random_buf(G2H(a[0]), 16);
    ST8(a[0] + 7, (LD8(a[0] + 7) & 0x0F) | 0x40);
    ST8(a[0] + 8, (LD8(a[0] + 8) & 0x3F) | 0x80);
    return 0;
}
WINAPI_(ole32, StringFromGUID2, 3) {
    std::u16string s = win_utf16(win_guid_text(a[0]));
    return win_write16(a[1], a[2], s) ? (uint32_t)s.size() + 1 : 0;
}
WINAPI_(ole32, CoCreateInstance, 5) {
    rt_log("windows: CoCreateInstance(%s, interface %s): no such class here", win_guid_text(a[0]).c_str(), win_guid_text(a[3]).c_str());
    if (a[4]) ST32(a[4], 0);
    return 0x80040154u;   // REGDB_E_CLASSNOTREG
}
WINAPI_ORD(oleaut32, 2, SysAllocString, 1) {
    if (!a[0]) return 0;
    std::u16string s = win_read16(a[0]);
    uint32_t p = win_alloc(4 + 2 * (uint32_t)s.size() + 2);
    ST32(p, 2 * (uint32_t)s.size());
    win_write16(p + 4, (uint32_t)s.size() + 1, s);
    return p + 4;
}
WINAPI_ORD(oleaut32, 6, SysFreeString, 1) { if (a[0]) win_free(a[0] - 4); return 0; }

/* ── shell32: the user's folders ─────────────────────────────────────────── */

WINAPI_(shell32, SHGetFolderPathW, 5) {
    uint32_t csidl = a[1] & 0xFF;
    std::u16string profile = win_profile16(), p;
    switch (csidl) {
    case 0x05: p = profile + u"\\Documents"; break;                     // CSIDL_PERSONAL
    case 0x1A: p = profile + u"\\AppData\\Roaming"; break;              // CSIDL_APPDATA
    case 0x1C: p = profile + u"\\AppData\\Local"; break;                // CSIDL_LOCAL_APPDATA
    case 0x23: p = u"C:\\ProgramData"; break;                           // CSIDL_COMMON_APPDATA
    case 0x2E: p = u"C:\\Users\\Public\\Documents"; break;              // CSIDL_COMMON_DOCUMENTS
    case 0x10: case 0x00: p = profile + u"\\Desktop"; break;            // CSIDL_DESKTOPDIRECTORY
    case 0x28: p = profile; break;                                      // CSIDL_PROFILE
    case 0x26: case 0x2A: p = u"C:\\Program Files (x86)"; break;        // CSIDL_PROGRAM_FILES(X86)
    case 0x24: p = u"C:\\Windows"; break;
    case 0x25: case 0x29: p = u"C:\\Windows\\System32"; break;
    default:
        rt_log("windows: SHGetFolderPath(0x%x): no such folder here", csidl);
        return 0x80070002u;   // E_FAIL-ish: ERROR_FILE_NOT_FOUND as an HRESULT
    }
    mkdir(win_host_path(p).c_str(), 0700);
    win_write16(a[4], 260, p);
    return 0;
}
WINAPI_(shell32, ShellExecuteW, 6) {
    rt_log("windows: ShellExecute(%s, %s): not opened here", a[1] ? win_utf8(win_read16(a[1])).c_str() : "open",
           win_utf8(win_read16(a[2])).c_str());
    return 42;   // > 32: done, as far as the program can tell
}
WINAPI_(shell32, CommandLineToArgvW, 2) {
    std::u16string s = win_read16(a[0]);
    std::vector<std::u16string> args;
    std::u16string cur;
    bool quoted = false, any = false;
    for (size_t i = 0; i <= s.size(); i++) {
        char16_t ch = i < s.size() ? s[i] : u' ';
        if (ch == u'"') { quoted = !quoted; any = true; continue; }
        if ((ch == u' ' || ch == u'\t') && !quoted) {
            if (any || !cur.empty()) args.push_back(cur);
            cur.clear();
            any = false;
            continue;
        }
        cur += ch;
    }
    uint32_t size = 4 * ((uint32_t)args.size() + 1);
    for (auto& x : args) size += 2 * ((uint32_t)x.size() + 1);
    uint32_t block = win_alloc(size), str = block + 4 * ((uint32_t)args.size() + 1);
    for (size_t i = 0; i < args.size(); i++) {
        ST32(block + 4 * (uint32_t)i, str);
        win_write16(str, (uint32_t)args[i].size() + 1, args[i]);
        str += 2 * ((uint32_t)args[i].size() + 1);
    }
    ST32(block + 4 * (uint32_t)args.size(), 0);
    ST32(a[1], (uint32_t)args.size());
    return block;
}

/* ── winmm: timers (the wave device comes with sound) ────────────────────── */

WINAPI_(winmm, timeBeginPeriod, 1) { return 0; }
WINAPI_(winmm, timeEndPeriod, 1) { return 0; }
WINAPI_(winmm, timeGetTime, 0) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}
WINAPI_(winmm, waveOutOpen, 6) { return 6; }   // MMSYSERR_NODRIVER
WINAPI_(winmm, waveOutClose, 1) { return 0; }
WINAPI_(winmm, waveOutPrepareHeader, 3) { return 6; }
WINAPI_(winmm, waveOutUnprepareHeader, 3) { return 0; }
WINAPI_(winmm, waveOutWrite, 3) { return 6; }
WINAPI_(winmm, waveOutPause, 1) { return 0; }
WINAPI_(winmm, waveOutRestart, 1) { return 0; }
WINAPI_(winmm, waveOutReset, 1) { return 0; }
WINAPI_(winmm, waveOutSetVolume, 2) { return 0; }

/* ── power, fault reports, network adapters ──────────────────────────────── */

WINAPI_(powrprof, CallNtPowerInformation, 5) {
    if (a[0] == 11 && a[3]) {   // ProcessorInformation: one PROCESSOR_POWER_INFORMATION per processor
        uint32_t n = a[4] / 24;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t p = a[3] + 24 * i;
            ST32(p, i); ST32(p + 4, 2000); ST32(p + 8, 2000); ST32(p + 12, 2000); ST32(p + 16, 0); ST32(p + 20, 0);
        }
        return 0;
    }
    if (a[3]) memset(G2H(a[3]), 0, a[4]);
    return 0;
}
WINAPI_(faultrep, ReportFault, 2) { return 0; }
WINAPI_(iphlpapi, GetAdaptersInfo, 2) { return 232; }   // ERROR_NO_DATA

/* ── dbghelp: no symbols, no stack walks, no dumps ───────────────────────── */

WINAPI_(dbghelp, SymInitialize, 3) { return 1; }
WINAPI_(dbghelp, SymSetOptions, 1) { return a[0]; }
WINAPI_(dbghelp, SymGetOptions, 0) { return 0; }
WINAPI_(dbghelp, SymSetSearchPath, 2) { return 1; }
WINAPI_(dbghelp, SymLoadModule64, 7) { return a[4]; }
WINAPI_(dbghelp, StackWalk64, 9) { return 0; }
WINAPI_(dbghelp, SymFunctionTableAccess64, 3) { return 0; }
WINAPI_(dbghelp, SymGetModuleBase64, 3) { c->rdx = 0; return 0; }
WINAPI_(dbghelp, SymGetModuleInfo64, 4) { return 0; }
WINAPI_(dbghelp, SymGetSymFromAddr64, 5) { return 0; }
WINAPI_(dbghelp, SymGetLineFromAddr64, 5) { return 0; }
WINAPI_(dbghelp, MiniDumpWriteDump, 7) { return 0; }

/* ── CUDA: no device ─────────────────────────────────────────────────────
 * Code built with CUDA registers its kernels when its DLL starts, then asks
 * for a device and falls back to the processor when there is none. */

namespace { constexpr uint32_t cudaErrorNoDevice = 38; }
CDECL_(cudart32_30_9, __cudaRegisterFatBinary, 1) { return win_alloc(16); }
CDECL_(cudart32_30_9, __cudaUnregisterFatBinary, 1) { return 0; }
CDECL_(cudart32_30_9, __cudaRegisterFunction, 10) { return 0; }
CDECL_(cudart32_30_9, __cudaRegisterVar, 8) { return 0; }
CDECL_(cudart32_30_9, __cudaRegisterTexture, 7) { return 0; }
CDECL_(cudart32_30_9, __cudaRegisterShared, 2) { return 0; }
CDECL_(cudart32_30_9, cudaGetErrorString, 1) {
    static uint32_t s = 0;
    if (!s) s = win_strdup8("no CUDA-capable device is detected");
    return s;
}
#define CUDA_NO_DEVICE(name, n) CDECL_(cudart32_30_9, name, n) { return cudaErrorNoDevice; }
CUDA_NO_DEVICE(cudaGetLastError, 0)
CUDA_NO_DEVICE(cudaGetDeviceProperties, 2)
CUDA_NO_DEVICE(cudaMalloc, 2)
CUDA_NO_DEVICE(cudaMallocHost, 2)
CUDA_NO_DEVICE(cudaFree, 1)
CUDA_NO_DEVICE(cudaFreeHost, 1)
CUDA_NO_DEVICE(cudaMemcpy, 4)
CUDA_NO_DEVICE(cudaMemcpyAsync, 5)
CUDA_NO_DEVICE(cudaMemcpyToSymbolAsync, 6)
CUDA_NO_DEVICE(cudaMemset, 3)
CUDA_NO_DEVICE(cudaConfigureCall, 8)
CUDA_NO_DEVICE(cudaSetupArgument, 3)
CUDA_NO_DEVICE(cudaLaunch, 1)
CUDA_NO_DEVICE(cudaThreadSynchronize, 0)
CUDA_NO_DEVICE(cudaStreamCreate, 1)
CUDA_NO_DEVICE(cudaStreamDestroy, 1)
CUDA_NO_DEVICE(cudaEventCreate, 1)
CUDA_NO_DEVICE(cudaEventRecord, 2)
CUDA_NO_DEVICE(cudaEventQuery, 1)
CUDA_NO_DEVICE(cudaEventSynchronize, 1)
CUDA_NO_DEVICE(cudaEventElapsedTime, 3)
CUDA_NO_DEVICE(cudaBindTexture, 5)
CUDA_NO_DEVICE(cudaUnbindTexture, 1)
CDECL_(cudart32_30_9, cudaCreateChannelDesc, 6) {
    // Returned in memory the caller passed first: a struct of five ints.
    uint32_t p = a[0];
    ST32(p, a[1]); ST32(p + 4, a[2]); ST32(p + 8, a[3]); ST32(p + 12, a[4]); ST32(p + 16, a[5]);
    return p;
}

/* ── networking: down ──────────────────────────────────────────────────── */

namespace {
constexpr uint32_t WSAENETDOWN = 10050, WSAHOST_NOT_FOUND = 11001, SOCKET_ERROR = 0xFFFFFFFFu;
thread_local uint32_t t_wsa_error;
uint32_t wsa_startup(uint32_t data) {
    if (data) {
        memset(G2H(data), 0, 400);
        ST16(data, 0x0202); ST16(data + 2, 0x0202);
        win_write8(data + 4, 257, "WinSock 2.0");
        win_write8(data + 261, 129, "Running");
    }
    return 0;
}
uint32_t net_down() { t_wsa_error = WSAENETDOWN; return SOCKET_ERROR; }
}
#define NET(dll, ord, name, n) WINAPI_ORD(dll, ord, name, n) { return net_down(); }
NET(ws2_32, 1, accept, 3)
NET(ws2_32, 2, bind, 3)
NET(ws2_32, 3, closesocket, 1)
NET(ws2_32, 4, connect, 3)
NET(ws2_32, 5, getpeername, 3)
NET(ws2_32, 6, getsockname, 3)
NET(ws2_32, 7, getsockopt, 5)
NET(ws2_32, 10, ioctlsocket, 3)
NET(ws2_32, 13, listen, 2)
NET(ws2_32, 16, recv, 4)
NET(ws2_32, 17, recvfrom, 6)
NET(ws2_32, 18, select, 5)
NET(ws2_32, 19, send, 4)
NET(ws2_32, 20, sendto, 6)
NET(ws2_32, 21, setsockopt, 5)
NET(ws2_32, 23, socket, 3)
WINAPI_ORD(ws2_32, 8, htonl, 1) { return __builtin_bswap32(a[0]); }
WINAPI_ORD(ws2_32, 14, ntohl, 1) { return __builtin_bswap32(a[0]); }
WINAPI_ORD(ws2_32, 9, htons, 1) { return __builtin_bswap16((uint16_t)a[0]); }
WINAPI_ORD(ws2_32, 15, ntohs, 1) { return __builtin_bswap16((uint16_t)a[0]); }
WINAPI_ORD(ws2_32, 57, gethostname, 2) { win_write8(a[0], a[1], "unative"); return 0; }
WINAPI_ORD(ws2_32, 111, WSAGetLastError, 0) { return t_wsa_error; }
WINAPI_ORD(ws2_32, 112, WSASetLastError, 1) { t_wsa_error = a[0]; return 0; }
WINAPI_ORD(ws2_32, 115, WSAStartup, 2) { return wsa_startup(a[1]); }
WINAPI_ORD(ws2_32, 116, WSACleanup, 0) { return 0; }
WINAPI_ORD(ws2_32, 151, __WSAFDIsSet, 2) { return 0; }
WINAPI_(ws2_32, getaddrinfo, 4) { return WSAHOST_NOT_FOUND; }
WINAPI_(ws2_32, freeaddrinfo, 1) { return 0; }
WINAPI_(ws2_32, inet_pton, 3) { return 0; }
WINAPI_(ws2_32, WSACreateEvent, 0) { return fake(); }
WINAPI_(ws2_32, WSACloseEvent, 1) { return 1; }
WINAPI_(ws2_32, WSASetEvent, 1) { return 1; }
WINAPI_(ws2_32, WSAResetEvent, 1) { return 1; }
WINAPI_(ws2_32, WSAEventSelect, 3) { return net_down(); }
WINAPI_(ws2_32, WSAEnumNetworkEvents, 3) { return net_down(); }
WINAPI_(ws2_32, WSAIoctl, 9) { return net_down(); }
WINAPI_(ws2_32, WSAWaitForMultipleEvents, 5) { return 0x102; }   // WSA_WAIT_TIMEOUT
NET(wsock32, 1, accept, 3)
NET(wsock32, 2, bind, 3)
NET(wsock32, 3, closesocket, 1)
NET(wsock32, 4, connect, 3)
NET(wsock32, 6, getsockname, 3)
NET(wsock32, 7, getsockopt, 5)
NET(wsock32, 10, ioctlsocket, 3)
NET(wsock32, 13, listen, 2)
NET(wsock32, 16, recv, 4)
NET(wsock32, 17, recvfrom, 6)
NET(wsock32, 18, select, 5)
NET(wsock32, 19, send, 4)
NET(wsock32, 20, sendto, 6)
NET(wsock32, 21, setsockopt, 5)
NET(wsock32, 23, socket, 3)
WINAPI_ORD(wsock32, 8, htonl, 1) { return __builtin_bswap32(a[0]); }
WINAPI_ORD(wsock32, 14, ntohl, 1) { return __builtin_bswap32(a[0]); }
WINAPI_ORD(wsock32, 9, htons, 1) { return __builtin_bswap16((uint16_t)a[0]); }
WINAPI_ORD(wsock32, 15, ntohs, 1) { return __builtin_bswap16((uint16_t)a[0]); }
WINAPI_ORD(wsock32, 12, inet_ntoa, 1) {
    static uint32_t buf = 0;
    if (!buf) buf = win_alloc(16);
    char s[16];
    snprintf(s, sizeof s, "%u.%u.%u.%u", a[0] & 0xFF, (a[0] >> 8) & 0xFF, (a[0] >> 16) & 0xFF, a[0] >> 24);
    win_write8(buf, 16, s);
    return buf;
}
WINAPI_ORD(wsock32, 51, gethostbyaddr, 3) { t_wsa_error = WSAHOST_NOT_FOUND; return 0; }
WINAPI_ORD(wsock32, 52, gethostbyname, 1) { t_wsa_error = WSAHOST_NOT_FOUND; return 0; }
WINAPI_ORD(wsock32, 57, gethostname, 2) { win_write8(a[0], a[1], "unative"); return 0; }
WINAPI_ORD(wsock32, 111, WSAGetLastError, 0) { return t_wsa_error; }
WINAPI_ORD(wsock32, 115, WSAStartup, 2) { return wsa_startup(a[1]); }
WINAPI_ORD(wsock32, 116, WSACleanup, 0) { return 0; }
WINAPI_ORD(wsock32, 11, inet_addr, 1) {
    unsigned b[4];
    if (sscanf(win_read8(a[0]).c_str(), "%u.%u.%u.%u", &b[0], &b[1], &b[2], &b[3]) != 4) return 0xFFFFFFFFu;
    return b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24);
}

/* ── controllers: XInput (none connected yet; DirectInput is win_dinput.cpp) ── */

WINAPI_ORD(xinput1_3, 2, XInputGetState, 2) { return 1167; }   // ERROR_DEVICE_NOT_CONNECTED
WINAPI_ORD(xinput1_3, 3, XInputSetState, 2) { return 1167; }
WINAPI_ORD(xinput1_3, 4, XInputGetCapabilities, 3) { return 1167; }

/* ── Steamworks: no Steam client ──────────────────────────────────────────
 * SteamAPI_Init fails, as on a PC where Steam is not running; the program
 * then never asks for an interface (each would be null). */

CDECL_(steam_api, SteamAPI_Init, 0) { rt_log("windows: SteamAPI_Init: no Steam client here"); return 0; }
CDECL_(steam_api, SteamAPI_Shutdown, 0) { return 0; }
CDECL_(steam_api, SteamAPI_RunCallbacks, 0) { return 0; }
CDECL_(steam_api, SteamAPI_RegisterCallback, 2) { return 0; }
CDECL_(steam_api, SteamAPI_UnregisterCallback, 1) { return 0; }
CDECL_(steam_api, SteamAPI_RegisterCallResult, 3) { return 0; }
CDECL_(steam_api, SteamAPI_UnregisterCallResult, 3) { return 0; }
CDECL_(steam_api, SteamGameServer_Shutdown, 0) { return 0; }
#define STEAM_NULL(name) CDECL_(steam_api, name, 0) { return 0; }
STEAM_NULL(SteamApps)
STEAM_NULL(SteamFriends)
STEAM_NULL(SteamGameServer)
STEAM_NULL(SteamMatchmaking)
STEAM_NULL(SteamMatchmakingServers)
STEAM_NULL(SteamNetworking)
STEAM_NULL(SteamRemoteStorage)
STEAM_NULL(SteamUser)
STEAM_NULL(SteamUserStats)
STEAM_NULL(SteamUtils)
