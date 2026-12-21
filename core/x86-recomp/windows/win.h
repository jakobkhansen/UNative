// win.h -- the Windows layer's internal interface: a 32-bit Windows program's
// process (its modules, memory, threads, handles), answered from the Win32
// API's documentation. Nothing here names a game.

#pragma once

#include "../src/rt.h"

#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#if !RECOMP_GUEST32
#error "the Windows layer is for 32-bit programs (their program.h defines RECOMP_GUEST32 1)"
#endif

/* ── calling convention ───────────────────────────────────────────────────
 * An API is entered as the program's call left it: the return address at
 * [esp], the arguments above it. stdcall pops its own arguments (cdecl does
 * not); the import's stub pops the return address after, and a function
 * reached through a pointer (GetProcAddress, a COM vtable) pops it itself. */

#define WARG(i) LD32(c->rsp + 4 + 4 * (i))

typedef uint32_t (*WinBody)(Ctx* c, const uint32_t* a);

template <int N, WinBody F, bool Callee, bool PopRet>
static void win_adapter(Ctx* c) {
    uint32_t a[N > 0 ? N : 1];
    for (int i = 0; i < N; i++) a[i] = WARG(i);
    c->rax = F(c, a);
    if (Callee) c->rsp += 4 * N;
    if (PopRet) c->rsp += 4;
}

/* Registers an API by "dll.dll!name": the form its imports call, and the one a
 * pointer to it calls. */
struct WinApi {
    WinApi(const char* name, RecompFn imported, RecompFn callable);
};
/* The callable form of an API, by "dll.dll!name" (or "dll.dll!#ordinal"). */
RecompFn win_callable(const char* name);
/* Every DLL the runtime answers something of (lower case). */
bool win_answers_dll(const std::string& dll);

#define WIN_API_(dll, name, key, n, callee)                                                       \
    static uint32_t w_##dll##_##name(Ctx* c, const uint32_t* a);                                  \
    static WinApi wa_##dll##_##name(key, &win_adapter<n, w_##dll##_##name, callee, false>,        \
                                    &win_adapter<n, w_##dll##_##name, callee, true>);             \
    static uint32_t w_##dll##_##name(Ctx* c, const uint32_t* a)

/* A stdcall API of [dll].dll with [n] arguments a[0..n-1]; returns eax. */
#define WINAPI_(dll, name, n) WIN_API_(dll, name, #dll ".dll!" #name, n, true)
/* A cdecl export (the C runtime's): the caller pops the arguments. */
#define CDECL_(dll, name, n) WIN_API_(dll, name, #dll ".dll!" #name, n, false)
/* An API imported by ordinal, also reachable by name through GetProcAddress. */
#define WINAPI_ORD(dll, ord, name, n)                                                             \
    static uint32_t w_##dll##_##name(Ctx* c, const uint32_t* a);                                  \
    static WinApi wo_##dll##_##name(#dll ".dll!#" #ord, &win_adapter<n, w_##dll##_##name, true, false>, \
                                    &win_adapter<n, w_##dll##_##name, true, true>);               \
    static WinApi wa_##dll##_##name(#dll ".dll!" #name, &win_adapter<n, w_##dll##_##name, true, false>, \
                                    &win_adapter<n, w_##dll##_##name, true, true>);               \
    static uint32_t w_##dll##_##name(Ctx* c, const uint32_t* a)

/* Calls guest code from the runtime: [n] arguments pushed right to left, the
 * stack restored after (stdcall or cdecl alike). Returns eax. */
uint32_t win_call(Ctx* c, uint32_t fn, int n, const uint32_t* args);
static inline uint32_t win_call0(Ctx* c, uint32_t fn) { return win_call(c, fn, 0, nullptr); }
static inline uint32_t win_call1(Ctx* c, uint32_t fn, uint32_t a) { return win_call(c, fn, 1, &a); }
static inline uint32_t win_call2(Ctx* c, uint32_t fn, uint32_t a, uint32_t b) { uint32_t v[2] = {a, b}; return win_call(c, fn, 2, v); }
static inline uint32_t win_call3(Ctx* c, uint32_t fn, uint32_t a, uint32_t b, uint32_t d) { uint32_t v[3] = {a, b, d}; return win_call(c, fn, 3, v); }
static inline uint32_t win_call4(Ctx* c, uint32_t fn, uint32_t a, uint32_t b, uint32_t d, uint32_t e) { uint32_t v[4] = {a, b, d, e}; return win_call(c, fn, 4, v); }

/* ── COM ──────────────────────────────────────────────────────────────────
 * An object the runtime hands out is words of the program's memory: its
 * vtable, its reference count, then its own state. A vtable is an array of
 * thunks, each a method that pops `this`, its arguments and the return
 * address (stdcall, as COM is on x86). */

template <int N, WinBody F>
static void win_com_method(Ctx* c) { win_adapter<N, F, true, true>(c); }
struct WinMethod { RecompFn fn; const char* name; };
/* A vtable of [n] methods (their names are for crash reports). */
uint32_t win_com_vtable(const WinMethod* m, int n);
/* A new object of [size] bytes: [vtable], one reference, the rest zero. */
uint32_t win_com_object(uint32_t vtable, uint32_t size = 16);
uint32_t win_com_add_ref(Ctx* c, const uint32_t* a);
uint32_t win_com_release(Ctx* c, const uint32_t* a);
/* A COM class the runtime makes, for CoCreateInstance: by its CLSID as text,
 * a function that makes an object and returns its interface [iid] in [out]
 * (an HRESULT). */
typedef uint32_t (*WinComMaker)(Ctx* c, uint32_t iid, uint32_t out);
struct WinComClass {
    WinComClass(const char* clsid, WinComMaker make);
};
/* A GUID in the program's memory as text ("{6F1D2B60-D5A0-...}"); whether
 * it is the one given as text; writes one given as text. */
std::string win_guid_text(uint32_t g);
bool win_guid_is(uint32_t g, const char* text);
void win_guid_write(uint32_t g, const char* text);

/* ── memory ──────────────────────────────────────────────────────────────── */

/* Reserves the program's 4 GB at RECOMP_GUEST_BASE; true when it could. */
bool win_mem_init();
/* VirtualAlloc's work: [addr] 0 for anywhere (bottom-up, or top-down). */
uint32_t win_vreserve(uint32_t addr, uint32_t size, bool top_down = false);
bool win_vcommit(uint32_t addr, uint32_t size);
bool win_vdecommit(uint32_t addr, uint32_t size);
bool win_vrelease(uint32_t base);
/* Reserves and commits: memory the runtime itself keeps in the program's
 * address space (TEBs, stacks, structures it hands out). Zeroed. */
uint32_t win_valloc(uint32_t size);
/* Marks a reservation as a module's image (VirtualQuery reports MEM_IMAGE). */
void win_mark_image(uint32_t base);
/* The process heap's malloc, for the runtime's own guest-visible blocks. */
uint32_t win_alloc(uint32_t size);
void win_free(uint32_t p);
uint32_t win_process_heap();

/* ── handles ─────────────────────────────────────────────────────────────── */

enum class WinKind { File, Find, Event, Mutex, Semaphore, Thread, Mapping, Process, Other };

struct WinObject {
    WinKind kind;
    std::atomic<int> refs{1};
    explicit WinObject(WinKind k) : kind(k) {}
    virtual ~WinObject() {}
};

uint32_t win_handle_new(WinObject* o);
/* The object behind a handle, with a reference the caller releases. */
WinObject* win_handle_get(uint32_t h);
void win_object_release(WinObject* o);
bool win_handle_close(uint32_t h);
uint32_t win_handle_dup(uint32_t h);

/* Pseudo-handles. */
constexpr uint32_t kCurrentProcess = 0xFFFFFFFFu;
constexpr uint32_t kCurrentThread = 0xFFFFFFFEu;

/* ── waiting ─────────────────────────────────────────────────────────────── */

/* A thread blocked in win_wait: the objects it waits on wake it. */
struct WinWaiter {
    std::condition_variable cv;
};

/* Something a thread can wait on; its state is guarded by win_wait_lock. */
struct WinWaitable : WinObject {
    using WinObject::WinObject;
    virtual bool signaled(uint32_t tid) = 0;
    virtual void acquire(uint32_t tid) {}   // what a satisfied wait does (auto-reset, count, ownership)
    std::vector<WinWaiter*> waiters;        // the threads blocked on it now
};
extern std::mutex win_wait_lock;
/* After a change that may satisfy a wait on [w], with win_wait_lock held:
 * wakes the threads waiting on [w], and only them. */
void win_wake(WinWaitable* w);
/* SetEvent, for the runtime's own completions (an overlapped read's event). */
void win_event_set(uint32_t h);
/* WaitForMultipleObjects: WAIT_OBJECT_0 + i, WAIT_TIMEOUT, or WAIT_FAILED. */
uint32_t win_wait(Ctx* c, int n, const uint32_t* handles, bool all, uint32_t ms);

/* ── threads ─────────────────────────────────────────────────────────────── */

struct WinThread;
/* The calling thread's id (as GetCurrentThreadId). */
uint32_t win_tid(Ctx* c);
/* The main thread: its context, with a stack and a TEB, current on this host thread. */
Ctx* win_main_thread(uint32_t stack_size);
void win_set_last_error(Ctx* c, uint32_t e);
uint32_t win_last_error(Ctx* c);
uint32_t win_teb(Ctx* c);
extern uint32_t g_peb;
extern uint32_t g_win_stack_reserve;   // a new thread's stack when it asks for none: the program's own
/* Runs DllMain of every lifted module for a new or ending thread. */
void win_thread_attach(Ctx* c, bool attach);

/* ── modules ─────────────────────────────────────────────────────────────── */

struct WinModule {
    const RecompModule* desc;      // the lifted module (null for a DLL the runtime answers)
    std::string name;              // file name, lower case
    std::string guest_path;        // its path as the program sees it
    uint32_t base, size, entry;
    bool initialized, is_dll;
};
WinModule* win_module_by_handle(uint32_t h);
WinModule* win_module_by_name(const std::string& name);   // a file name or a path, any case
WinModule* win_exe();
uint32_t win_load_library(Ctx* c, const std::string& name);
uint32_t win_get_proc(Ctx* c, uint32_t module, const char* name, uint32_t ordinal);

/* ── strings ─────────────────────────────────────────────────────────────── */

std::u16string win_read16(uint32_t p, int max = -1);
std::string win_read8(uint32_t p, int max = -1);      // as stored (the ANSI code page)
std::string win_utf8(const std::u16string& s);
std::u16string win_utf16(const std::string& utf8);
std::u16string win_ansi_to16(const std::string& ansi);   // code page 1252
std::string win_16_to_ansi(const std::u16string& s);
std::string win_ansi_to_utf8(const std::string& ansi);
std::string win_utf8_to_ansi(const std::string& utf8);
/* Copies [s] and its terminator into a buffer of [cap] characters; returns
 * the length copied, or 0 when it does not fit. */
uint32_t win_write16(uint32_t p, uint32_t cap, const std::u16string& s);
uint32_t win_write8(uint32_t p, uint32_t cap, const std::string& s);
/* A guest-visible copy of a string, from the process heap (never freed by us). */
uint32_t win_strdup8(const std::string& s);
uint32_t win_strdup16(const std::u16string& s);
std::string win_lower(std::string s);

/* ── files ───────────────────────────────────────────────────────────────── */

/* Where a Windows path is on the host: the program's folder, the user's
 * profile and the rest of drive C: are host folders (see win_file.cpp). */
std::string win_host_path(const std::u16string& path, bool* exists = nullptr);
/* The program's view of its own folders. */
std::u16string win_exe_path16();
std::u16string win_profile16();          // C:\Users\<user>
std::u16string win_cwd16();
void win_files_init(const char* exe_host_path);

/* The screen the program sees (the host's, see rt_screen_size). */
void win_screen_size(int* w, int* h);

/* ── errors ──────────────────────────────────────────────────────────────── */

enum : uint32_t {
    ERROR_SUCCESS = 0, ERROR_INVALID_FUNCTION = 1, ERROR_FILE_NOT_FOUND = 2, ERROR_PATH_NOT_FOUND = 3,
    ERROR_ACCESS_DENIED = 5, ERROR_INVALID_HANDLE = 6, ERROR_NOT_ENOUGH_MEMORY = 8, ERROR_NO_MORE_FILES = 18,
    ERROR_NOT_SUPPORTED = 50, ERROR_FILE_EXISTS = 80, ERROR_INVALID_PARAMETER = 87, ERROR_CALL_NOT_IMPLEMENTED = 120,
    ERROR_INSUFFICIENT_BUFFER = 122, ERROR_MOD_NOT_FOUND = 126, ERROR_PROC_NOT_FOUND = 127, ERROR_DIR_NOT_EMPTY = 145,
    ERROR_ALREADY_EXISTS = 183, ERROR_ENVVAR_NOT_FOUND = 203, ERROR_MORE_DATA = 234, ERROR_NO_MORE_ITEMS = 259,
    ERROR_INVALID_ADDRESS = 487, ERROR_NOT_FOUND = 1168, ERROR_TIMEOUT = 1460, ERROR_RESOURCE_TYPE_NOT_FOUND = 1813,
    ERROR_RESOURCE_NAME_NOT_FOUND = 1814,
};

uint32_t win_errno_error(int e);

/* Writes a FILETIME (100 ns since 1601) for a Unix time in ns. */
uint64_t win_filetime_from_unix_ns(int64_t ns);
int64_t win_unix_ns_from_filetime(uint64_t ft);

/* Logs a call the runtime answers only partly or not at all, once per name. */
void win_note(const char* what);
