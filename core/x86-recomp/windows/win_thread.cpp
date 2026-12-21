// win_thread.cpp -- threads, their TEBs and TLS, handles, waiting, and the
// synchronization objects: events, mutexes, semaphores, critical sections,
// interlocked operations and SLists.
//
// Every guest thread is a host thread with a Ctx, a stack in the program's
// address space and a TEB that fs points at (x86 layout: the SEH chain at
// 0x00, the stack bounds, Self at 0x18, the TLS slots at 0xE10).

#include "win.h"

#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>

namespace {

constexpr uint32_t STILL_ACTIVE = 259;
constexpr uint32_t WAIT_TIMEOUT = 0x102, WAIT_FAILED = 0xFFFFFFFFu, INFINITE = 0xFFFFFFFFu;
constexpr uint32_t kTebSize = 0x2000, kTlsSlots = 0xE10, kTlsExpansion = 0xF94, kMaxTls = 64 + 1024;

/* What ExitThread throws to leave the guest frames of the thread it ends. */
struct ExitThreadUnwind { uint32_t code; };

} // namespace

/* ── handles ─────────────────────────────────────────────────────────────── */

namespace {
std::mutex g_handles_lock;
std::vector<WinObject*> g_handles;   // handle 0x100 + 4 * i
std::map<std::u16string, WinObject*> g_named;
}

uint32_t win_handle_new(WinObject* o) {
    std::lock_guard<std::mutex> l(g_handles_lock);
    for (size_t i = 0; i < g_handles.size(); i++)
        if (!g_handles[i]) { g_handles[i] = o; return 0x100 + 4 * (uint32_t)i; }
    g_handles.push_back(o);
    return 0x100 + 4 * (uint32_t)(g_handles.size() - 1);
}

WinObject* win_handle_get(uint32_t h) {
    std::lock_guard<std::mutex> l(g_handles_lock);
    if (h < 0x100 || (h & 3)) return nullptr;
    size_t i = (h - 0x100) / 4;
    if (i >= g_handles.size() || !g_handles[i]) return nullptr;
    g_handles[i]->refs++;
    return g_handles[i];
}

void win_object_release(WinObject* o) {
    if (o && --o->refs == 0) delete o;
}

bool win_handle_close(uint32_t h) {
    WinObject* o;
    {
        std::lock_guard<std::mutex> l(g_handles_lock);
        if (h < 0x100 || (h & 3)) return false;
        size_t i = (h - 0x100) / 4;
        if (i >= g_handles.size() || !g_handles[i]) return false;
        o = g_handles[i];
        g_handles[i] = nullptr;
    }
    win_object_release(o);
    return true;
}

uint32_t win_handle_dup(uint32_t h) {
    WinObject* o = win_handle_get(h);
    return o ? win_handle_new(o) : 0;
}

/* ── threads ─────────────────────────────────────────────────────────────── */

struct WinThread : WinWaitable {
    RtThread rt;
    uint32_t tid = 0, teb = 0, start = 0, param = 0;
    uint32_t exit_code = STILL_ACTIVE;
    bool finished = false;
    int suspend = 0;
    std::mutex sus_lock;
    std::condition_variable sus_cv;
    WinThread() : WinWaitable(WinKind::Thread) {}
    bool signaled(uint32_t) override { return finished; }
};

uint32_t g_peb;
uint32_t g_win_stack_reserve = 0x100000;

namespace {

std::atomic<uint32_t> g_next_tid{0x1000};
std::mutex g_threads_lock;
std::vector<WinThread*> g_threads;
uint32_t g_tls_used[kMaxTls];
std::mutex g_tls_lock;

WinThread* thread_of(Ctx* c) { return (WinThread*)c->thread->tls_alloc; }

WinThread* new_thread(uint32_t stack_size) {
    WinThread* t = new WinThread();
    t->refs = 2;   // the thread itself, and its first handle (or the main thread's own)
    memset(&t->rt.ctx, 0, sizeof t->rt.ctx);
    stack_size = (stack_size + 0xFFFF) & ~0xFFFFu;
    if (stack_size < 0x40000) stack_size = 0x40000;
    uint32_t stack = win_valloc(stack_size);
    uint32_t teb = win_valloc(kTebSize);
    if (!stack || !teb) rt_fatal(nullptr, "windows: no memory for a thread's stack and TEB");
    t->rt.stack_lo = stack;
    t->rt.stack_hi = (uint64_t)stack + stack_size;
    t->rt.tls_alloc = t;   // the Windows layer's thread, from its Ctx
    t->teb = teb;
    t->tid = g_next_tid.fetch_add(4);
    ST32(teb + 0x00, 0xFFFFFFFFu);           // no SEH handler yet
    ST32(teb + 0x04, (uint32_t)t->rt.stack_hi);
    ST32(teb + 0x08, stack);
    ST32(teb + 0x18, teb);                   // Self
    ST32(teb + 0x20, (uint32_t)getpid());
    ST32(teb + 0x24, t->tid);
    ST32(teb + 0x30, g_peb);
    Ctx* c = &t->rt.ctx;
    c->thread = &t->rt;
    c->fs_base = teb;
    c->rsp = (t->rt.stack_hi - 16) & ~15ull;
    c->mxcsr = 0x1f80;
    c->fcw = 0x027f;   // what Windows gives a process: 53-bit precision, exceptions masked
    std::lock_guard<std::mutex> l(g_threads_lock);
    g_threads.push_back(t);
    return t;
}

void finish(WinThread* t, uint32_t code) {
    {
        std::lock_guard<std::mutex> l(win_wait_lock);
        t->exit_code = code;
        t->finished = true;
        win_wake(t);
    }
    {
        std::lock_guard<std::mutex> l(g_threads_lock);
        for (size_t i = 0; i < g_threads.size(); i++)
            if (g_threads[i] == t) { g_threads.erase(g_threads.begin() + i); break; }
    }
    // The stack and TEB stay: a handle to the thread may still be read.
    win_object_release(t);
}

void* thread_main(void* arg) {
    WinThread* t = (WinThread*)arg;
    Ctx* c = &t->rt.ctx;
    rt_set_current(c);
    {
        std::unique_lock<std::mutex> l(t->sus_lock);
        t->sus_cv.wait(l, [&] { return t->suspend <= 0; });
    }
    uint32_t code;
    try {
        win_thread_attach(c, true);
        code = win_call1(c, t->start, t->param);
        win_thread_attach(c, false);
    } catch (const ExitThreadUnwind& e) {
        code = e.code;
    } catch (const GuestUnwind& u) {
        rt_fatal(c, "a jump to 0x%llx, which is no function's start, and no function resumes there", (unsigned long long)u.target);
    }
    finish(t, code);
    return nullptr;
}

} // namespace

Ctx* win_main_thread(uint32_t stack_size) {
    WinThread* t = new_thread(stack_size);
    rt_set_current(&t->rt.ctx);
    return &t->rt.ctx;
}

uint32_t win_tid(Ctx* c) { return thread_of(c)->tid; }
uint32_t win_teb(Ctx* c) { return thread_of(c)->teb; }
void win_set_last_error(Ctx* c, uint32_t e) { ST32(win_teb(c) + 0x34, e); }
uint32_t win_last_error(Ctx* c) { return LD32(win_teb(c) + 0x34); }

uint32_t win_call(Ctx* c, uint32_t fn, int n, const uint32_t* args) {
    uint64_t sp = c->rsp;
    for (int i = n - 1; i >= 0; i--) { c->rsp -= 4; ST32(c->rsp, args[i]); }
    c->rsp -= 4;
    ST32(c->rsp, 0);   // the return address: the runtime, not guest code
    rt_call(c, fn);
    c->rsp = sp;
    return (uint32_t)c->rax;
}

WINAPI_(kernel32, CreateThread, 6) {
    uint32_t stack = a[1], start = a[2], param = a[3], flags = a[4], tid_out = a[5];
    if (!stack) stack = g_win_stack_reserve;
    WinThread* t = new_thread(stack);
    t->start = start;
    t->param = param;
    t->suspend = (flags & 4) ? 1 : 0;   // CREATE_SUSPENDED
    uint32_t h = win_handle_new(t);
    if (tid_out) ST32(tid_out, t->tid);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1 << 20);   // the host's own frames; the guest's are on its stack
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t pt;
    if (pthread_create(&pt, &attr, thread_main, t) != 0) rt_fatal(c, "windows: cannot start a thread");
    pthread_attr_destroy(&attr);
    return h;
}

WINAPI_(kernel32, ExitThread, 1) { throw ExitThreadUnwind{a[0]}; }

WINAPI_(kernel32, GetExitCodeThread, 2) {
    WinObject* o = win_handle_get(a[0]);
    if (!o || o->kind != WinKind::Thread) { win_object_release(o); win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    {
        std::lock_guard<std::mutex> l(win_wait_lock);
        ST32(a[1], ((WinThread*)o)->exit_code);
    }
    win_object_release(o);
    return 1;
}

WINAPI_(kernel32, TerminateThread, 2) {
    win_note("TerminateThread (the thread is left to run)");
    return 1;
}

static uint32_t change_suspend(Ctx* c, uint32_t h, int delta) {
    WinObject* o = h == kCurrentThread ? nullptr : win_handle_get(h);
    if (!o || o->kind != WinKind::Thread) { win_object_release(o); return 0xFFFFFFFFu; }
    WinThread* t = (WinThread*)o;
    int before;
    {
        std::lock_guard<std::mutex> l(t->sus_lock);
        before = t->suspend;
        if (delta < 0 && t->suspend > 0) t->suspend--;
        if (delta > 0) {
            t->suspend++;
            // A running thread cannot be stopped from outside here; only one
            // created suspended waits for its ResumeThread.
            if (t->start && before == 0) win_note("SuspendThread of a running thread (it keeps running)");
        }
    }
    t->sus_cv.notify_all();
    win_object_release(o);
    return (uint32_t)before;
}
WINAPI_(kernel32, ResumeThread, 1) { return change_suspend(c, a[0], -1); }
WINAPI_(kernel32, SuspendThread, 1) { return change_suspend(c, a[0], +1); }

WINAPI_(kernel32, GetCurrentThread, 0) { return kCurrentThread; }
WINAPI_(kernel32, GetCurrentThreadId, 0) { return win_tid(c); }
WINAPI_(kernel32, GetCurrentProcess, 0) { return kCurrentProcess; }
WINAPI_(kernel32, GetCurrentProcessId, 0) { return (uint32_t)getpid(); }
WINAPI_(kernel32, SetThreadPriority, 2) { return 1; }
WINAPI_(kernel32, GetThreadPriority, 1) { return 0; }
WINAPI_(kernel32, SetThreadAffinityMask, 2) { return 1; }
WINAPI_(kernel32, SetThreadIdealProcessor, 2) { return 0; }
WINAPI_(kernel32, SetProcessAffinityMask, 2) { return 1; }
WINAPI_(kernel32, GetProcessAffinityMask, 3) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    uint32_t mask = n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1;
    if (a[1]) ST32(a[1], mask);
    if (a[2]) ST32(a[2], mask);
    return 1;
}

WINAPI_(kernel32, Sleep, 1) {
    if (a[0] == 0) sched_yield();
    else usleep((useconds_t)a[0] * 1000);
    return 0;
}
WINAPI_(kernel32, SleepEx, 2) {
    if (a[0] == 0) sched_yield();
    else if (a[0] != INFINITE) usleep((useconds_t)a[0] * 1000);
    else for (;;) pause();
    return 0;
}
WINAPI_(kernel32, SwitchToThread, 0) { sched_yield(); return 1; }

/* ── TLS ─────────────────────────────────────────────────────────────────── */

static uint32_t tls_slot_addr(Ctx* c, uint32_t i) {
    uint32_t teb = win_teb(c);
    if (i < 64) return teb + kTlsSlots + 4 * i;
    uint32_t ext = LD32(teb + kTlsExpansion);
    if (!ext) {
        ext = win_alloc(4 * 1024);
        ST32(teb + kTlsExpansion, ext);
    }
    return ext + 4 * (i - 64);
}

WINAPI_(kernel32, TlsAlloc, 0) {
    std::lock_guard<std::mutex> l(g_tls_lock);
    for (uint32_t i = 0; i < kMaxTls; i++)
        if (!g_tls_used[i]) {
            g_tls_used[i] = 1;
            // A fresh slot reads as zero on every thread.
            std::lock_guard<std::mutex> t(g_threads_lock);
            for (WinThread* th : g_threads) {
                if (i < 64) ST32(th->teb + kTlsSlots + 4 * i, 0);
                else if (uint32_t ext = LD32(th->teb + kTlsExpansion)) ST32(ext + 4 * (i - 64), 0);
            }
            return i;
        }
    return 0xFFFFFFFFu;
}
WINAPI_(kernel32, TlsFree, 1) {
    std::lock_guard<std::mutex> l(g_tls_lock);
    if (a[0] >= kMaxTls || !g_tls_used[a[0]]) return 0;
    g_tls_used[a[0]] = 0;
    return 1;
}
WINAPI_(kernel32, TlsGetValue, 1) {
    if (a[0] >= kMaxTls) { win_set_last_error(c, ERROR_INVALID_PARAMETER); return 0; }
    win_set_last_error(c, ERROR_SUCCESS);   // callers tell a stored 0 from a failure by this
    return LD32(tls_slot_addr(c, a[0]));
}
WINAPI_(kernel32, TlsSetValue, 2) {
    if (a[0] >= kMaxTls) { win_set_last_error(c, ERROR_INVALID_PARAMETER); return 0; }
    ST32(tls_slot_addr(c, a[0]), a[1]);
    return 1;
}

/* ── waiting ─────────────────────────────────────────────────────────────
 * One lock guards every waitable's state; a blocked thread is listed on each
 * object it waits for, so a signal wakes the threads waiting on that object
 * and no others, and a signal nobody waits for wakes no one. */

std::mutex win_wait_lock;

void win_wake(WinWaitable* w) {
    for (WinWaiter* x : w->waiters) x->cv.notify_one();
}

uint32_t win_wait(Ctx* c, int n, const uint32_t* handles, bool all, uint32_t ms) {
    std::vector<WinWaitable*> objs;
    for (int i = 0; i < n; i++) {
        WinObject* o = win_handle_get(handles[i]);
        WinWaitable* w = dynamic_cast<WinWaitable*>(o);
        if (!w) {
            win_object_release(o);
            for (WinWaitable* x : objs) win_object_release(x);
            win_set_last_error(c, ERROR_INVALID_HANDLE);
            return WAIT_FAILED;
        }
        objs.push_back(w);
    }
    uint32_t tid = win_tid(c);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms == INFINITE ? 0 : ms);
    uint32_t result = WAIT_TIMEOUT;
    {
        std::unique_lock<std::mutex> l(win_wait_lock);
        WinWaiter me;
        bool listed = false;
        for (;;) {
            if (all) {
                bool every = true;
                for (WinWaitable* w : objs) every = every && w->signaled(tid);
                if (every) { for (WinWaitable* w : objs) w->acquire(tid); result = 0; break; }
            } else {
                int hit = -1;
                for (int i = 0; i < n && hit < 0; i++) if (objs[i]->signaled(tid)) hit = i;
                if (hit >= 0) { objs[hit]->acquire(tid); result = (uint32_t)hit; break; }
            }
            if (ms == 0) break;
            if (!listed) {
                for (WinWaitable* w : objs) w->waiters.push_back(&me);
                listed = true;
            }
            if (ms == INFINITE) me.cv.wait(l);
            else if (me.cv.wait_until(l, deadline) == std::cv_status::timeout && std::chrono::steady_clock::now() >= deadline) {
                ms = 0;   // one last look, then time out
            }
        }
        if (listed) {
            for (WinWaitable* w : objs) {
                auto it = std::find(w->waiters.begin(), w->waiters.end(), &me);
                if (it != w->waiters.end()) w->waiters.erase(it);
            }
        }
    }
    for (WinWaitable* w : objs) win_object_release(w);
    return result;
}

WINAPI_(kernel32, WaitForSingleObject, 2) { return win_wait(c, 1, &a[0], false, a[1]); }
WINAPI_(kernel32, WaitForSingleObjectEx, 3) { return win_wait(c, 1, &a[0], false, a[1]); }
WINAPI_(kernel32, WaitForMultipleObjects, 4) {
    std::vector<uint32_t> hs(a[0]);
    for (uint32_t i = 0; i < a[0]; i++) hs[i] = LD32(a[1] + 4 * i);
    return win_wait(c, (int)a[0], hs.data(), a[2] != 0, a[3]);
}
WINAPI_(kernel32, WaitForMultipleObjectsEx, 5) {
    std::vector<uint32_t> hs(a[0]);
    for (uint32_t i = 0; i < a[0]; i++) hs[i] = LD32(a[1] + 4 * i);
    return win_wait(c, (int)a[0], hs.data(), a[2] != 0, a[3]);
}

/* ── events, mutexes, semaphores ─────────────────────────────────────────── */

namespace {

struct WinEvent : WinWaitable {
    bool manual, state;
    WinEvent(bool m, bool s) : WinWaitable(WinKind::Event), manual(m), state(s) {}
    bool signaled(uint32_t) override { return state; }
    void acquire(uint32_t) override { if (!manual) state = false; }
};

struct WinMutex : WinWaitable {
    uint32_t owner = 0, count = 0;
    WinMutex() : WinWaitable(WinKind::Mutex) {}
    bool signaled(uint32_t tid) override { return owner == 0 || owner == tid; }
    void acquire(uint32_t tid) override { owner = tid; count++; }
};

struct WinSemaphore : WinWaitable {
    int32_t count, max;
    WinSemaphore(int32_t c, int32_t m) : WinWaitable(WinKind::Semaphore), count(c), max(m) {}
    bool signaled(uint32_t) override { return count > 0; }
    void acquire(uint32_t) override { count--; }
};

/* A named object: the existing one (and ERROR_ALREADY_EXISTS), or a new one.
 * A new one leaves the last error 0, which is how a program tells them apart. */
uint32_t create_named(Ctx* c, const std::u16string& name, WinKind kind, WinObject* (*make)(void*), void* arg) {
    if (!name.empty()) {
        WinObject* found = nullptr;
        {
            std::lock_guard<std::mutex> l(g_handles_lock);
            auto it = g_named.find(name);
            if (it != g_named.end() && it->second->kind == kind) { found = it->second; found->refs++; }
        }
        if (found) {
            uint32_t h = win_handle_new(found);
            win_set_last_error(c, ERROR_ALREADY_EXISTS);
            return h;
        }
    }
    WinObject* o = make(arg);
    if (!name.empty()) {
        std::lock_guard<std::mutex> l(g_handles_lock);
        o->refs++;   // the name keeps it
        g_named[name] = o;
    }
    win_set_last_error(c, ERROR_SUCCESS);
    return win_handle_new(o);
}

struct EventArgs { bool manual, state; };
WinObject* make_event(void* p) { auto* e = (EventArgs*)p; return new WinEvent(e->manual, e->state); }
WinObject* make_mutex(void*) { return new WinMutex(); }
struct SemArgs { int32_t count, max; };
WinObject* make_semaphore(void* p) { auto* s = (SemArgs*)p; return new WinSemaphore(s->count, s->max); }

uint32_t create_event(Ctx* c, uint32_t manual, uint32_t initial, const std::u16string& name) {
    EventArgs e{manual != 0, initial != 0};
    return create_named(c, name, WinKind::Event, make_event, &e);
}

uint32_t create_mutex(Ctx* c, uint32_t owned, const std::u16string& name) {
    uint32_t h = create_named(c, name, WinKind::Mutex, make_mutex, nullptr);
    if (owned) {
        uint32_t err = win_last_error(c);
        win_wait(c, 1, &h, false, INFINITE);
        win_set_last_error(c, err);
    }
    return h;
}

uint32_t open_named(Ctx* c, const std::u16string& name, WinKind kind) {
    WinObject* o = nullptr;
    {
        std::lock_guard<std::mutex> l(g_handles_lock);
        auto it = g_named.find(name);
        if (it != g_named.end() && it->second->kind == kind) { o = it->second; o->refs++; }
    }
    if (!o) { win_set_last_error(c, ERROR_FILE_NOT_FOUND); return 0; }
    return win_handle_new(o);
}

template <typename T>
T* get_as(uint32_t h, WinKind k) {
    WinObject* o = win_handle_get(h);
    if (o && o->kind == k) return (T*)o;
    win_object_release(o);
    return nullptr;
}

} // namespace

WINAPI_(kernel32, CreateEventA, 4) { return create_event(c, a[1], a[2], a[3] ? win_ansi_to16(win_read8(a[3])) : u""); }
WINAPI_(kernel32, CreateEventW, 4) { return create_event(c, a[1], a[2], a[3] ? win_read16(a[3]) : u""); }
WINAPI_(kernel32, CreateEventExW, 4) {
    // flags: CREATE_EVENT_MANUAL_RESET 1, CREATE_EVENT_INITIAL_SET 2
    return create_event(c, a[2] & 1, a[2] & 2, a[1] ? win_read16(a[1]) : u"");
}
WINAPI_(kernel32, OpenEventW, 3) { return open_named(c, win_read16(a[2]), WinKind::Event); }
WINAPI_(kernel32, OpenEventA, 3) { return open_named(c, win_ansi_to16(win_read8(a[2])), WinKind::Event); }

static uint32_t set_event(uint32_t h, int how) {
    WinEvent* e = get_as<WinEvent>(h, WinKind::Event);
    if (!e) return 0;
    {
        std::lock_guard<std::mutex> l(win_wait_lock);
        e->state = how != 0;
        if (how) win_wake(e);
    }
    if (how == 2) {
        // PulseEvent: wake who waits now, then reset. Waiters re-check under
        // the lock, so give them a moment to see the state.
        sched_yield();
        std::lock_guard<std::mutex> l(win_wait_lock);
        e->state = false;
    }
    win_object_release(e);
    return 1;
}
void win_event_set(uint32_t h) { set_event(h, 1); }
WINAPI_(kernel32, SetEvent, 1) { return set_event(a[0], 1); }
WINAPI_(kernel32, ResetEvent, 1) { return set_event(a[0], 0); }
WINAPI_(kernel32, PulseEvent, 1) { return set_event(a[0], 2); }

WINAPI_(kernel32, CreateMutexA, 3) { return create_mutex(c, a[1], a[2] ? win_ansi_to16(win_read8(a[2])) : u""); }
WINAPI_(kernel32, CreateMutexW, 3) { return create_mutex(c, a[1], a[2] ? win_read16(a[2]) : u""); }
WINAPI_(kernel32, OpenMutexW, 3) { return open_named(c, win_read16(a[2]), WinKind::Mutex); }
WINAPI_(kernel32, ReleaseMutex, 1) {
    WinMutex* m = get_as<WinMutex>(a[0], WinKind::Mutex);
    if (!m) return 0;
    bool ok;
    {
        std::lock_guard<std::mutex> l(win_wait_lock);
        ok = m->owner == win_tid(c) && m->count > 0;
        if (ok && --m->count == 0) {
            m->owner = 0;
            win_wake(m);
        }
    }
    win_object_release(m);
    return ok;
}

WINAPI_(kernel32, CreateSemaphoreA, 4) {
    SemArgs s{(int32_t)a[1], (int32_t)a[2]};
    return create_named(c, a[3] ? win_ansi_to16(win_read8(a[3])) : u"", WinKind::Semaphore, make_semaphore, &s);
}
WINAPI_(kernel32, CreateSemaphoreW, 4) {
    SemArgs s{(int32_t)a[1], (int32_t)a[2]};
    return create_named(c, a[3] ? win_read16(a[3]) : u"", WinKind::Semaphore, make_semaphore, &s);
}
WINAPI_(kernel32, ReleaseSemaphore, 3) {
    WinSemaphore* s = get_as<WinSemaphore>(a[0], WinKind::Semaphore);
    if (!s) return 0;
    bool ok;
    {
        std::lock_guard<std::mutex> l(win_wait_lock);
        if (a[2]) ST32(a[2], (uint32_t)s->count);
        ok = s->count + (int32_t)a[1] <= s->max;
        if (ok) {
            s->count += (int32_t)a[1];
            win_wake(s);
        }
    }
    win_object_release(s);
    return ok;
}

WINAPI_(kernel32, CloseHandle, 1) {
    if (a[0] == kCurrentProcess || a[0] == kCurrentThread) return 1;
    if (!win_handle_close(a[0])) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    return 1;
}

WINAPI_(kernel32, DuplicateHandle, 7) {
    uint32_t src = a[1], out = a[3];
    uint32_t h;
    if (src == kCurrentThread) {
        WinThread* t = thread_of(c);
        t->refs++;
        h = win_handle_new(t);
    } else if (src == kCurrentProcess) {
        h = kCurrentProcess;
    } else {
        h = win_handle_dup(src);
    }
    if (!h) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    if (out) ST32(out, h);
    if (a[6] & 1) win_handle_close(src);   // DUPLICATE_CLOSE_SOURCE
    return 1;
}

/* ── critical sections ───────────────────────────────────────────────────
 * The program's CRITICAL_SECTION (24 bytes) keeps its fields up to date --
 * OwningThread and RecursionCount are read by programs -- and names, in
 * LockSemaphore, the host mutex that does the work. */

namespace {
/* A recursive lock with no depth limit (bionic's recursive mutexes have one). */
struct CsLock {
    std::mutex m;
    std::condition_variable cv;
    uint32_t owner = 0, count = 0;
    void lock(uint32_t tid) {
        std::unique_lock<std::mutex> l(m);
        while (owner && owner != tid) cv.wait(l);
        owner = tid;
        count++;
    }
    bool try_lock(uint32_t tid) {
        std::lock_guard<std::mutex> l(m);
        if (owner && owner != tid) return false;
        owner = tid;
        count++;
        return true;
    }
    bool unlock(uint32_t tid) {
        std::lock_guard<std::mutex> l(m);
        if (owner != tid || !count) return false;
        if (--count == 0) { owner = 0; cv.notify_one(); }
        return true;
    }
};

std::mutex g_cs_lock;
std::vector<CsLock*> g_cs;
std::vector<uint32_t> g_cs_free;

CsLock* cs_mutex(uint32_t cs) {
    uint32_t id = LD32(cs + 16);
    std::lock_guard<std::mutex> l(g_cs_lock);
    if (id == 0 || id > g_cs.size() || !g_cs[id - 1]) {
        // Never initialized (or already deleted): give it one, as a zeroed
        // static critical section is a program bug Windows would hang on.
        auto* m = new CsLock();
        if (!g_cs_free.empty()) { id = g_cs_free.back(); g_cs_free.pop_back(); g_cs[id - 1] = m; }
        else { g_cs.push_back(m); id = (uint32_t)g_cs.size(); }
        ST32(cs + 16, id);
    }
    return g_cs[id - 1];
}

void cs_init(uint32_t cs, uint32_t spin) {
    ST32(cs + 0, 0xFFFFFFFFu);   // no debug info
    ST32(cs + 4, 0xFFFFFFFFu);   // LockCount: free
    ST32(cs + 8, 0);
    ST32(cs + 12, 0);
    ST32(cs + 16, 0);
    ST32(cs + 20, spin);
    cs_mutex(cs);
}
} // namespace

WINAPI_(kernel32, InitializeCriticalSection, 1) { cs_init(a[0], 0); return 0; }
WINAPI_(kernel32, InitializeCriticalSectionAndSpinCount, 2) { cs_init(a[0], a[1]); return 1; }
WINAPI_(kernel32, InitializeCriticalSectionEx, 3) { cs_init(a[0], a[1]); return 1; }
WINAPI_(kernel32, SetCriticalSectionSpinCount, 2) { uint32_t old = LD32(a[0] + 20); ST32(a[0] + 20, a[1]); return old; }
WINAPI_(kernel32, DeleteCriticalSection, 1) {
    uint32_t id = LD32(a[0] + 16);
    std::lock_guard<std::mutex> l(g_cs_lock);
    if (id && id <= g_cs.size() && g_cs[id - 1]) {
        delete g_cs[id - 1];
        g_cs[id - 1] = nullptr;
        g_cs_free.push_back(id);
    }
    ST32(a[0] + 16, 0);
    return 0;
}
static void cs_entered(Ctx* c, uint32_t cs, CsLock* m) {
    ST32(cs + 12, m->owner);
    ST32(cs + 8, m->count);
    ST32(cs + 4, m->count - 1);
    if (m->count == 10000) {
        rt_log("windows: critical section 0x%x is held 10000 times over by thread 0x%x", cs, m->owner);
        rt_log_backtrace(c);
    }
}
WINAPI_(kernel32, EnterCriticalSection, 1) {
    CsLock* m = cs_mutex(a[0]);
    m->lock(win_tid(c));
    cs_entered(c, a[0], m);
    return 0;
}
WINAPI_(kernel32, TryEnterCriticalSection, 1) {
    CsLock* m = cs_mutex(a[0]);
    if (!m->try_lock(win_tid(c))) return 0;
    cs_entered(c, a[0], m);
    return 1;
}
WINAPI_(kernel32, LeaveCriticalSection, 1) {
    CsLock* m = cs_mutex(a[0]);
    uint32_t tid = win_tid(c);
    {
        std::lock_guard<std::mutex> l(m->m);
        if (m->owner == tid && m->count == 1) { ST32(a[0] + 12, 0); ST32(a[0] + 8, 0); ST32(a[0] + 4, 0xFFFFFFFFu); }
        else if (m->owner == tid) { ST32(a[0] + 8, m->count - 1); ST32(a[0] + 4, m->count - 2); }
    }
    if (!m->unlock(tid)) rt_log("windows: LeaveCriticalSection of 0x%x, which this thread does not hold", a[0]);
    return 0;
}

/* ── interlocked operations and SLists ───────────────────────────────────── */

#define I32(p) ((uint32_t*)G2H(p))
WINAPI_(kernel32, InterlockedIncrement, 1) { return __atomic_add_fetch(I32(a[0]), 1, __ATOMIC_SEQ_CST); }
WINAPI_(kernel32, InterlockedDecrement, 1) { return __atomic_sub_fetch(I32(a[0]), 1, __ATOMIC_SEQ_CST); }
WINAPI_(kernel32, InterlockedExchange, 2) { return __atomic_exchange_n(I32(a[0]), a[1], __ATOMIC_SEQ_CST); }
WINAPI_(kernel32, InterlockedExchangeAdd, 2) { return __atomic_fetch_add(I32(a[0]), a[1], __ATOMIC_SEQ_CST); }
WINAPI_(kernel32, InterlockedCompareExchange, 3) {
    uint32_t expected = a[2];
    __atomic_compare_exchange_n(I32(a[0]), &expected, a[1], false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}

/* An SLIST_HEADER on x86: Next (4 bytes), Depth (2), Sequence (2), swapped as one 64-bit value. */
#define SLIST(p) ((uint64_t*)G2H(p))
static inline uint64_t slist_make(uint32_t next, uint32_t depth, uint32_t seq) {
    return (uint64_t)next | ((uint64_t)(depth & 0xFFFF) << 32) | ((uint64_t)(seq & 0xFFFF) << 48);
}
WINAPI_(kernel32, InitializeSListHead, 1) { __atomic_store_n(SLIST(a[0]), 0, __ATOMIC_SEQ_CST); return 0; }
WINAPI_(kernel32, InterlockedPushEntrySList, 2) {
    uint64_t old = __atomic_load_n(SLIST(a[0]), __ATOMIC_SEQ_CST);
    for (;;) {
        ST32(a[1], (uint32_t)old);
        uint64_t nu = slist_make(a[1], (uint32_t)(old >> 32) + 1, (uint32_t)(old >> 48) + 1);
        if (__atomic_compare_exchange_n(SLIST(a[0]), &old, nu, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return (uint32_t)old;
    }
}
WINAPI_(kernel32, InterlockedPopEntrySList, 1) {
    uint64_t old = __atomic_load_n(SLIST(a[0]), __ATOMIC_SEQ_CST);
    for (;;) {
        uint32_t first = (uint32_t)old;
        if (!first) return 0;
        uint64_t nu = slist_make(LD32(first), (uint32_t)(old >> 32) - 1, (uint32_t)(old >> 48) + 1);
        if (__atomic_compare_exchange_n(SLIST(a[0]), &old, nu, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return first;
    }
}
WINAPI_(kernel32, InterlockedFlushSList, 1) {
    uint64_t old = __atomic_load_n(SLIST(a[0]), __ATOMIC_SEQ_CST);
    for (;;) {
        uint64_t nu = slist_make(0, 0, (uint32_t)(old >> 48) + 1);
        if (__atomic_compare_exchange_n(SLIST(a[0]), &old, nu, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return (uint32_t)old;
    }
}
WINAPI_(kernel32, QueryDepthSList, 1) { return (uint32_t)(__atomic_load_n(SLIST(a[0]), __ATOMIC_SEQ_CST) >> 32) & 0xFFFF; }
