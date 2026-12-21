// linux_rt.cpp -- a Linux program's process: its ELF image and dynamic
// relocations, its threads (stack, x86-64 TLS), the System V calling
// convention for calls into it, setjmp/longjmp, and the start the kernel
// gives it (argc, argv, envp, auxv on the stack).

#include "../src/rt.h"
#include "rt_x11.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

extern char** environ;

RtImage g_image;

/* ── the image ───────────────────────────────────────────────────────────── */

struct Elf64Ehdr { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff;
                   uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct Elf64Phdr { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; };

bool rt_load_image(const char* path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { rt_log("cannot open %s: %s", path, strerror(errno)); return false; }
    Elf64Ehdr eh;
    if (pread(fd, &eh, sizeof eh, 0) != (ssize_t)sizeof eh || memcmp(eh.ident, "\177ELF", 4) != 0 || eh.machine != 62) {
        rt_log("%s is not an x86-64 ELF", path);
        close(fd);
        return false;
    }
    Elf64Phdr ph[32];
    if (eh.phnum > 32 || pread(fd, ph, sizeof(Elf64Phdr) * eh.phnum, eh.phoff) != (ssize_t)(sizeof(Elf64Phdr) * eh.phnum)) {
        rt_log("%s: bad program headers", path);
        close(fd);
        return false;
    }
    uint64_t page = (uint64_t)sysconf(_SC_PAGESIZE);
    g_image.lo = ~0ull;
    g_image.hi = 0;
    // Map the union of the loadable segments' pages once, read-write: the
    // lifted code never executes guest bytes, so nothing here needs exec.
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != 1) continue;
        uint64_t lo = ph[i].vaddr & ~(page - 1), hi = (ph[i].vaddr + ph[i].memsz + page - 1) & ~(page - 1);
        if (lo < g_image.lo) g_image.lo = lo;
        if (hi > g_image.hi) g_image.hi = hi;
    }
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != 1) continue;
        uint64_t lo = ph[i].vaddr & ~(page - 1), hi = (ph[i].vaddr + ph[i].memsz + page - 1) & ~(page - 1);
        for (uint64_t p = lo; p < hi; p += page) {
            void* want = (void*)(uintptr_t)p;
            // Skip pages a previous segment already mapped (segments may share a page).
            unsigned char vec;
            if (mincore(want, page, &vec) == 0) continue;
            void* got = mmap(want, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (got != want) {
                rt_log("cannot map the program at 0x%llx (%s): the address is taken",
                       (unsigned long long)p, got == MAP_FAILED ? strerror(errno) : "elsewhere");
                close(fd);
                return false;
            }
        }
        if (ph[i].filesz && pread(fd, (void*)(uintptr_t)ph[i].vaddr, ph[i].filesz, ph[i].offset) != (ssize_t)ph[i].filesz) {
            rt_log("%s: short read of segment %d", path, i);
            close(fd);
            return false;
        }
    }
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type == 6) { g_image.phdr = ph[i].vaddr; g_image.phnum = eh.phnum; }        // PT_PHDR
        if (ph[i].type == 7) {                                                                   // PT_TLS
            g_image.tls_image = ph[i].vaddr; g_image.tls_filesz = ph[i].filesz;
            g_image.tls_memsz = ph[i].memsz; g_image.tls_align = ph[i].align ? ph[i].align : 1;
        }
        if (ph[i].type == 4) {                                                                   // PT_NOTE: the build id
            char note[256];
            uint64_t n = ph[i].filesz < sizeof note ? ph[i].filesz : sizeof note;
            memcpy(note, (void*)(uintptr_t)ph[i].vaddr, n);
            for (uint64_t o = 0; o + 12 <= n;) {
                uint32_t namesz, descsz, type;
                memcpy(&namesz, note + o, 4); memcpy(&descsz, note + o + 4, 4); memcpy(&type, note + o + 8, 4);
                uint64_t desc = o + 12 + ((namesz + 3) & ~3u);
                if (type == 3 && desc + descsz <= n) {
                    char hex[129] = {0};
                    for (uint32_t k = 0; k < descsz && k < 64; k++) snprintf(hex + 2 * k, 3, "%02x", (unsigned char)note[desc + k]);
                    if (strcmp(hex, g_prog->build_id) != 0) {
                        rt_log("%s has build id %s but the code was lifted from %s", path, hex, g_prog->build_id);
                        close(fd);
                        return false;
                    }
                }
                o = desc + ((descsz + 3) & ~3u);
            }
        }
    }
    if (!g_image.phdr) { g_image.phdr = g_image.lo + eh.phoff; g_image.phnum = eh.phnum; }
    close(fd);
    g_image.path = path;
    rt_log("mapped %s at 0x%llx-0x%llx", path, (unsigned long long)g_image.lo, (unsigned long long)g_image.hi);
    return true;
}

void rt_apply_relocs() {
    for (size_t i = 0; i < g_prog->reloc_count; i++) {
        const RecompReloc& r = g_prog->relocs[i];
        switch (r.type) {
        case 6: { // R_X86_64_GLOB_DAT
            uint64_t v = r.value ? r.value : hle_data_symbol(r.name);
            if (!v && strcmp(r.name, "__gmon_start__") != 0) rt_log("relocation: nothing defines %s", r.name);
            ST64(r.addr, v);
            break;
        }
        case 5: // R_X86_64_COPY
            if (!hle_copy_symbol(r.name, r.addr, r.size)) rt_log("relocation: cannot provide copied object %s", r.name);
            break;
        case 1: // R_X86_64_64
            ST64(r.addr, r.value ? r.value : hle_data_symbol(r.name));
            break;
        default:
            rt_log("relocation: type %u for %s at 0x%llx not handled", r.type, r.name, (unsigned long long)r.addr);
        }
    }
}

/* ── setjmp/longjmp ───────────────────────────────────────────────────────
 * The jmp_buf (in guest memory) keeps the callee-saved registers, the stack
 * pointer after setjmp returns, and the address it returns to. longjmp
 * restores them and unwinds the host stack to the lifted function that
 * called setjmp, which resumes at that address with rax = the value. */

static void save_jmp(Ctx* c, uint64_t env) {
    ST64(env + 0, c->rbx); ST64(env + 8, c->rbp); ST64(env + 16, c->r12);
    ST64(env + 24, c->r13); ST64(env + 32, c->r14); ST64(env + 40, c->r15);
    ST64(env + 48, c->rsp + 8);        // after the return
    ST64(env + 56, LD64(c->rsp));      // the return address
}

RECOMP_NORETURN static void do_longjmp(Ctx* c, uint64_t env, int val) {
    c->rbx = LD64(env + 0); c->rbp = LD64(env + 8); c->r12 = LD64(env + 16);
    c->r13 = LD64(env + 24); c->r14 = LD64(env + 32); c->r15 = LD64(env + 40);
    c->rsp = LD64(env + 48);
    c->rax = (uint32_t)(val ? val : 1);
    throw GuestUnwind{LD64(env + 56), c->rsp};
}

HLE(_setjmp) { save_jmp(c, c->rdi); c->rax = 0; }
HLE(setjmp) { save_jmp(c, c->rdi); c->rax = 0; }
HLE(__sigsetjmp) { save_jmp(c, c->rdi); c->rax = 0; }
HLE(longjmp) { do_longjmp(c, c->rdi, (int)c->rsi); }
HLE(__longjmp_chk) { do_longjmp(c, c->rdi, (int)c->rsi); }

/* ── guest threads ───────────────────────────────────────────────────────── */

Ctx* rt_ctx_create(size_t stack_size) {
    RtThread* t = new RtThread();
    memset(&t->ctx, 0, sizeof t->ctx);
    if (stack_size < (64u << 10)) stack_size = 64u << 10;
    void* stk = mmap(nullptr, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stk == MAP_FAILED) rt_fatal(nullptr, "cannot allocate a %zu byte guest stack", stack_size);
    t->stack_lo = (uint64_t)(uintptr_t)stk;
    t->stack_hi = t->stack_lo + stack_size;

    // x86-64 TLS (variant II): the thread pointer (fs) points at the TCB, and
    // the program's TLS block sits immediately below it. The TCB's first word
    // points to itself, and the stack-protector canary lives at fs:0x28.
    uint64_t align = g_image.tls_align > 64 ? g_image.tls_align : 64;
    uint64_t tls = (g_image.tls_memsz + align - 1) & ~(align - 1);
    size_t total = tls + 0x200 + align;
    uint8_t* block = (uint8_t*)calloc(1, total);
    uint64_t tcb = ((uint64_t)(uintptr_t)block + tls + align - 1) & ~(align - 1);
    if (g_image.tls_filesz) memcpy((void*)(uintptr_t)(tcb - tls), (void*)(uintptr_t)g_image.tls_image, g_image.tls_filesz);
    ST64(tcb + 0x00, tcb);
    ST64(tcb + 0x10, tcb);
    uint64_t canary;
    arc4random_buf(&canary, sizeof canary);
    canary &= ~0xffull;                       // glibc keeps the low byte zero
    ST64(tcb + 0x28, canary);
    ST64(tcb + 0x30, 0);
    t->tls_alloc = block;

    Ctx* c = &t->ctx;
    c->thread = t;
    c->fs_base = tcb;
    c->rsp = (t->stack_hi - 64) & ~15ull;
    c->mxcsr = 0x1f80;
    c->fcw = 0x037f;
    return c;
}

void rt_ctx_destroy(Ctx* c) {
    RtThread* t = c->thread;
    munmap((void*)(uintptr_t)t->stack_lo, t->stack_hi - t->stack_lo);
    free(t->tls_alloc);
    delete t;
}

static constexpr uint64_t kReturnSentinel = 0x7dfffffffff0ull;

uint64_t rt_guest_call(Ctx* c, uint64_t fn, int n, const uint64_t* args) {
    // A callback runs below the caller's frame on the same guest stack, and
    // leaves the registers the caller's own call may still read as they were.
    uint64_t saved[9] = {c->rdi, c->rsi, c->rdx, c->rcx, c->r8, c->r9, c->r10, c->r11, c->cur_fn};
    uint64_t* regs[6] = {&c->rdi, &c->rsi, &c->rdx, &c->rcx, &c->r8, &c->r9};
    for (int i = 0; i < n && i < 6; i++) *regs[i] = args[i];
    c->rax = 0;
    uint64_t sp = c->rsp;
    c->rsp = (sp - 8) & ~15ull;   // the callee sees a 16-byte aligned stack before the push
    uint64_t base = c->rsp;
    c->rsp -= 8;
    ST64(c->rsp, kReturnSentinel);
    rt_call(c, fn);
    if (c->rsp != base) rt_fatal(c, "guest callback 0x%llx returned with an unbalanced stack", (unsigned long long)fn);
    c->rsp = sp;
    c->rdi = saved[0]; c->rsi = saved[1]; c->rdx = saved[2]; c->rcx = saved[3];
    c->r8 = saved[4]; c->r9 = saved[5]; c->r10 = saved[6]; c->r11 = saved[7]; c->cur_fn = saved[8];
    return c->rax;
}

/* ── start ───────────────────────────────────────────────────────────────── */

void rt_start(int argc, char** argv, char** envp) {
    if (!g_prog) rt_fatal(nullptr, "no lifted program was loaded");
    rt_dispatch_init();
    rt_bind_imports();
    hle_init();
    rt_apply_relocs();
    // What any Linux desktop session has: the emulated X server is display :0,
    // and the home directory has the XDG base directories, which programs
    // create their own folders inside without creating the parents.
    setenv("DISPLAY", ":0", 0);
    if (const char* home = getenv("HOME")) {
        static const char* const dirs[] = {"", "/.local", "/.local/share", "/.config", "/.cache"};
        for (const char* d : dirs) {
            char path[4096];
            snprintf(path, sizeof path, "%s%s", home, d);
            mkdir(path, 0700);
        }
    }
    envp = environ;
    Ctx* c = rt_ctx_create(16u << 20);
    rt_set_current(c);

    // The initial stack, as the kernel builds it: argc, argv, envp, auxv.
    int envc = 0;
    while (envp && envp[envc]) envc++;
    static uint8_t random_bytes[16];
    arc4random_buf(random_bytes, sizeof random_bytes);
    uint64_t words = 1 + (uint64_t)argc + 1 + (uint64_t)envc + 1 + 6;
    uint64_t sp = (c->rsp - words * 8) & ~15ull;
    c->rsp = sp;
    uint64_t p = sp;
    ST64(p, (uint64_t)argc); p += 8;
    for (int i = 0; i < argc; i++) { ST64(p, (uint64_t)(uintptr_t)argv[i]); p += 8; }
    ST64(p, 0); p += 8;
    for (int i = 0; i < envc; i++) { ST64(p, (uint64_t)(uintptr_t)envp[i]); p += 8; }
    ST64(p, 0); p += 8;
    ST64(p, 6); ST64(p + 8, (uint64_t)sysconf(_SC_PAGESIZE)); p += 16;            // AT_PAGESZ
    ST64(p, 25); ST64(p + 8, (uint64_t)(uintptr_t)random_bytes); p += 16;         // AT_RANDOM
    ST64(p, 0); ST64(p + 8, 0);                                                   // AT_NULL
    c->rdx = 0;   // no rtld_fini

    rt_log("starting the program at 0x%llx", (unsigned long long)g_prog->entry);
    RecompFn entry = rt_lookup(g_prog->entry);
    if (!entry) rt_fatal(c, "the entry point 0x%llx was not lifted", (unsigned long long)g_prog->entry);
    entry(c);
    rt_fatal(c, "the program's entry point returned");
}

/* ── the host's screen and input, as the X server's ──────────────────────── */

void rt_screen_size(int w, int h) { x11_set_screen_size(w, h); }
bool rt_window_size(int* w, int* h) { return x11_game_window_size(w, h); }
void rt_input_motion(int x, int y) { x11_push_motion(x, y); }
void rt_input_button(int x, int y, int button, bool down) { x11_push_button(x, y, button, down); }
void rt_input_key(unsigned evdev, bool down) { x11_push_key(evdev + 8, down, 0); }   // X keycode = evdev + 8
void rt_input_focus(bool focused) { x11_push_focus(focused); }
void rt_input_close() { x11_push_close(); }
// A Linux program's controllers (SDL's, the joystick devices) are not answered yet.
void rt_input_pad(int, const RtPad*, bool) {}
