// win_file.cpp -- files as a Windows program sees them.
//
// The program's drive C: is made of host folders:
//   C:\Game\...             the game's own files (RECOMP_ROOT, else the program's folder)
//   C:\Users\Player\...     the user's profile: Documents, AppData (RECOMP_HOME, else HOME)
//   C:\...                  anything else, in the profile's folder drive_c
// Windows paths are case-insensitive: a component that is not there as
// written is looked up ignoring case.

#include "win.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

namespace {

std::string g_root, g_home, g_drive_c;
std::u16string g_exe16;
std::u16string g_cwd = u"C:\\Game";
std::mutex g_cwd_lock;

const std::u16string kGame = u"C:\\Game", kProfile = u"C:\\Users\\Player";

std::u16string lower16(std::u16string s) {
    for (auto& ch : s) if (ch >= u'A' && ch <= u'Z') ch = ch - u'A' + u'a';
    return s;
}

/* RECOMP_TRACE_FILES: each file the program opens, looks at or searches for, and whether it was there. */
void trace_file(const char* what, const std::u16string& name, const char* result) {
    static const bool on = getenv("RECOMP_TRACE_FILES") != nullptr;
    if (on) rt_log("files: %s %s: %s", what, win_utf8(name).c_str(), result);
}

/* An absolute, normalized Windows path: C:\a\b, no '.', '..', '/' or doubled separators. */
std::u16string absolute(std::u16string p) {
    if (p.rfind(u"\\\\?\\", 0) == 0) p = p.substr(4);
    for (auto& ch : p) if (ch == u'/') ch = u'\\';
    std::u16string full;
    if (p.size() >= 2 && p[1] == u':') {
        full = p.size() >= 3 && p[2] == u'\\' ? p : std::u16string(1, p[0]) + u":\\" + p.substr(2);
    } else if (!p.empty() && p[0] == u'\\') {
        full = u"C:" + p;
    } else {
        std::lock_guard<std::mutex> l(g_cwd_lock);
        full = g_cwd + u"\\" + p;
    }
    std::vector<std::u16string> parts;
    size_t at = 3;
    while (at <= full.size()) {
        size_t end = full.find(u'\\', at);
        if (end == std::u16string::npos) end = full.size();
        std::u16string part = full.substr(at, end - at);
        if (part == u"..") { if (!parts.empty()) parts.pop_back(); }
        else if (!part.empty() && part != u".") parts.push_back(part);
        at = end + 1;
    }
    std::u16string out = std::u16string(1, (char16_t)(full[0] >= u'a' && full[0] <= u'z' ? full[0] - 32 : full[0])) + u":";
    for (auto& part : parts) out += u"\\" + part;
    if (parts.empty()) out += u"\\";
    return out;
}

/* [name] in [dir], ignoring case when it is not there as written. */
std::string find_ci(const std::string& dir, const std::string& name, bool* found) {
    struct stat st;
    if (lstat((dir + "/" + name).c_str(), &st) == 0) { *found = true; return name; }
    std::string want = win_lower(name);
    if (DIR* d = opendir(dir.c_str())) {
        while (struct dirent* e = readdir(d)) {
            if (win_lower(e->d_name) == want) {
                std::string actual = e->d_name;
                closedir(d);
                *found = true;
                return actual;
            }
        }
        closedir(d);
    }
    *found = false;
    return name;
}

std::string mkdirs_for(const std::string& host) {
    std::string at;
    for (size_t i = 1; i < host.size(); i++)
        if (host[i] == '/') mkdir(host.substr(0, i).c_str(), 0755);
    return host;
}

} // namespace

void win_files_init(const char* exe_host_path) {
    char buf[4096];
    const char* root = getenv("RECOMP_ROOT");
    std::string exe = realpath(exe_host_path, buf) ? buf : exe_host_path;
    std::string exedir = exe.substr(0, exe.find_last_of('/'));
    g_root = root && realpath(root, buf) ? buf : exedir;
    const char* home = getenv("RECOMP_HOME");
    if (!home) home = getenv("HOME");
    g_home = home ? home : exedir + "/home";
    mkdir(g_home.c_str(), 0700);
    g_drive_c = g_home + "/drive_c";
    mkdir(g_drive_c.c_str(), 0700);
    // The folders every profile has.
    static const char* const dirs[] = {"Documents", "AppData", "AppData/Roaming", "AppData/Local", "AppData/Local/Temp",
                                       "Desktop", "Saved Games"};
    for (const char* d : dirs) mkdir((g_home + "/" + d).c_str(), 0700);
    std::string rel = exe.rfind(g_root + "/", 0) == 0 ? exe.substr(g_root.size() + 1) : exe.substr(exedir.size() + 1);
    for (auto& ch : rel) if (ch == '/') ch = '\\';
    g_exe16 = kGame + u"\\" + win_utf16(rel);
    g_cwd = g_exe16.substr(0, g_exe16.find_last_of(u'\\'));
    rt_log("windows: C:\\Game is %s, C:\\Users\\Player is %s; the program is %s", g_root.c_str(), g_home.c_str(),
           win_utf8(g_exe16).c_str());
}

std::u16string win_exe_path16() { return g_exe16; }
std::u16string win_profile16() { return kProfile; }
std::u16string win_cwd16() { std::lock_guard<std::mutex> l(g_cwd_lock); return g_cwd; }

std::string win_host_path(const std::u16string& path, bool* exists) {
    std::u16string full = absolute(path), low = lower16(full);
    std::string base;
    std::u16string rest;
    auto under = [&](const std::u16string& prefix, const std::string& host) {
        std::u16string lp = lower16(prefix);
        if (low == lp || low.rfind(lp + u"\\", 0) == 0) {
            base = host;
            rest = full.size() > prefix.size() ? full.substr(prefix.size() + 1) : u"";
            return true;
        }
        return false;
    };
    if (!under(kGame, g_root) && !under(kProfile, g_home)) {
        if (low.size() < 3 || low[0] != u'c') { if (exists) *exists = false; return g_drive_c + "/.no-such-drive"; }
        base = g_drive_c;
        rest = full.substr(3);
    }
    std::string host = base;
    bool all = true;
    size_t at = 0;
    while (at < rest.size()) {
        size_t end = rest.find(u'\\', at);
        if (end == std::u16string::npos) end = rest.size();
        std::string part = win_utf8(rest.substr(at, end - at));
        bool found = false;
        if (all) part = find_ci(host, part, &found);
        all = all && found;
        host += "/" + part;
        at = end + 1;
    }
    if (exists) *exists = all;
    return host;
}

uint32_t win_errno_error(int e) {
    switch (e) {
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES: case EPERM: case EROFS: return ERROR_ACCESS_DENIED;
    case EEXIST: return ERROR_ALREADY_EXISTS;
    case ENOTEMPTY: return ERROR_DIR_NOT_EMPTY;
    case ENOMEM: return ERROR_NOT_ENOUGH_MEMORY;
    case EBADF: return ERROR_INVALID_HANDLE;
    default: return ERROR_ACCESS_DENIED;
    }
}

uint64_t win_filetime_from_unix_ns(int64_t ns) { return (uint64_t)(ns / 100) + 116444736000000000ull; }
int64_t win_unix_ns_from_filetime(uint64_t ft) { return ((int64_t)ft - 116444736000000000ll) * 100; }

/* ── handles to files ────────────────────────────────────────────────────── */

namespace {

enum : uint32_t {
    GENERIC_READ = 0x80000000u, GENERIC_WRITE = 0x40000000u, FILE_APPEND_DATA = 4,
    CREATE_NEW = 1, CREATE_ALWAYS = 2, OPEN_EXISTING = 3, OPEN_ALWAYS = 4, TRUNCATE_EXISTING = 5,
    FILE_ATTRIBUTE_READONLY = 1, FILE_ATTRIBUTE_DIRECTORY = 0x10, FILE_ATTRIBUTE_ARCHIVE = 0x20, FILE_ATTRIBUTE_NORMAL = 0x80,
    INVALID_HANDLE = 0xFFFFFFFFu,
};

struct WinFile : WinObject {
    int fd = -1;
    int console = 0;   // 1 stdout, 2 stderr, 3 stdin
    std::string host;
    std::string line;  // a console's unfinished line
    WinFile() : WinObject(WinKind::File) {}
    ~WinFile() override { if (fd >= 0 && !console) close(fd); }
};

uint32_t g_std[3];

WinFile* file_of(uint32_t h) {
    WinObject* o = win_handle_get(h);
    if (o && o->kind == WinKind::File) return (WinFile*)o;
    win_object_release(o);
    return nullptr;
}

uint32_t attributes(const struct stat& st) {
    if (S_ISDIR(st.st_mode)) return FILE_ATTRIBUTE_DIRECTORY;
    return FILE_ATTRIBUTE_ARCHIVE;
}

void put_filetime(uint32_t p, const struct timespec& ts) {
    if (!p) return;
    uint64_t ft = win_filetime_from_unix_ns((int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec);
    ST32(p, (uint32_t)ft);
    ST32(p + 4, (uint32_t)(ft >> 32));
}

void console_write(WinFile* f, const std::string& s) {
    f->line += s;
    size_t nl;
    while ((nl = f->line.find('\n')) != std::string::npos) {
        std::string l = f->line.substr(0, nl);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        rt_log("%s: %s", f->console == 2 ? "stderr" : "stdout", l.c_str());
        f->line.erase(0, nl + 1);
    }
}

uint32_t create_file(Ctx* c, const std::u16string& name, uint32_t access, uint32_t disposition, uint32_t flags) {
    std::u16string low = lower16(name);
    if (low == u"conout$" || low == u"conin$" || low == u"nul") {
        WinFile* f = new WinFile();
        f->console = low == u"conin$" ? 3 : low == u"nul" ? 0 : 1;
        if (low == u"nul") f->fd = open("/dev/null", O_RDWR | O_CLOEXEC);
        return win_handle_new(f);
    }
    bool exists;
    std::string host = win_host_path(name, &exists);
    int o = O_CLOEXEC;
    bool wr = (access & (GENERIC_WRITE | FILE_APPEND_DATA | 2)) != 0, rd = (access & (GENERIC_READ | 1)) != 0 || !wr;
    o |= rd && wr ? O_RDWR : wr ? O_WRONLY : O_RDONLY;
    struct stat st;
    bool there = stat(host.c_str(), &st) == 0;
    if (there && S_ISDIR(st.st_mode)) {
        if (!(flags & 0x02000000u)) { win_set_last_error(c, ERROR_ACCESS_DENIED); return INVALID_HANDLE; }
        o = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
    } else {
        switch (disposition) {
        case CREATE_NEW: o |= O_CREAT | O_EXCL; break;
        case CREATE_ALWAYS: o |= O_CREAT | O_TRUNC; break;
        case OPEN_ALWAYS: o |= O_CREAT; break;
        case TRUNCATE_EXISTING: o |= O_TRUNC; break;
        default: break;
        }
        if ((o & O_CREAT) && !wr) o = (o & ~O_RDONLY) | O_RDWR;
    }
    int fd = open(host.c_str(), o, 0644);
    trace_file(wr ? "open for writing" : "open", name, fd >= 0 ? "ok" : strerror(errno));
    if (fd < 0) {
        uint32_t err = errno == ENOENT && !exists ? (there ? ERROR_FILE_NOT_FOUND : ERROR_FILE_NOT_FOUND) : win_errno_error(errno);
        if (errno == EEXIST) err = ERROR_FILE_EXISTS;
        if (errno == ENOENT) {
            std::string parent = host.substr(0, host.find_last_of('/'));
            struct stat ps;
            if (stat(parent.c_str(), &ps) != 0) err = ERROR_PATH_NOT_FOUND;
        }
        win_set_last_error(c, err);
        return INVALID_HANDLE;
    }
    WinFile* f = new WinFile();
    f->fd = fd;
    f->host = host;
    // CREATE_ALWAYS and OPEN_ALWAYS succeed either way and say which it was.
    win_set_last_error(c, there && (disposition == CREATE_ALWAYS || disposition == OPEN_ALWAYS) ? ERROR_ALREADY_EXISTS : ERROR_SUCCESS);
    return win_handle_new(f);
}

} // namespace

WINAPI_(kernel32, CreateFileW, 7) { return create_file(c, win_read16(a[0]), a[1], a[4], a[5]); }
WINAPI_(kernel32, CreateFileA, 7) { return create_file(c, win_ansi_to16(win_read8(a[0])), a[1], a[4], a[5]); }

WINAPI_(kernel32, GetStdHandle, 1) {
    int k = a[0] == 0xFFFFFFF6u ? 2 : a[0] == 0xFFFFFFF5u ? 0 : a[0] == 0xFFFFFFF4u ? 1 : -1;
    if (k < 0) return INVALID_HANDLE;
    if (!g_std[k]) {
        WinFile* f = new WinFile();
        f->console = k == 0 ? 1 : k == 1 ? 2 : 3;
        f->fd = k == 0 ? 1 : k == 1 ? 2 : 0;
        g_std[k] = win_handle_new(f);
    }
    return g_std[k];
}
WINAPI_(kernel32, SetStdHandle, 2) {
    int k = a[0] == 0xFFFFFFF6u ? 2 : a[0] == 0xFFFFFFF5u ? 0 : a[0] == 0xFFFFFFF4u ? 1 : -1;
    if (k < 0) return 0;
    g_std[k] = a[1];
    return 1;
}

WINAPI_(kernel32, ReadFile, 5) {
    uint32_t h = a[0], buf = a[1], n = a[2], out = a[3], ov = a[4];
    WinFile* f = file_of(h);
    if (!f) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    ssize_t r;
    if (f->console == 3) r = 0;
    else if (ov) r = pread(f->fd, G2H(buf), n, (off_t)LD32(ov + 8) | ((off_t)LD32(ov + 12) << 32));
    else r = read(f->fd, G2H(buf), n);
    win_object_release(f);
    if (r < 0) { win_set_last_error(c, win_errno_error(errno)); return 0; }
    if (out) ST32(out, (uint32_t)r);
    if (ov) {
        ST32(ov + 0, 0);            // Internal: STATUS_SUCCESS
        ST32(ov + 4, (uint32_t)r);  // InternalHigh: the bytes moved
        if (uint32_t ev = LD32(ov + 16)) win_event_set(ev);
    }
    return 1;
}

WINAPI_(kernel32, WriteFile, 5) {
    uint32_t h = a[0], buf = a[1], n = a[2], out = a[3], ov = a[4];
    WinFile* f = file_of(h);
    if (!f) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    ssize_t r;
    if (f->console == 1 || f->console == 2) { console_write(f, std::string((const char*)G2H(buf), n)); r = n; }
    else if (ov) r = pwrite(f->fd, G2H(buf), n, (off_t)LD32(ov + 8) | ((off_t)LD32(ov + 12) << 32));
    else r = write(f->fd, G2H(buf), n);
    win_object_release(f);
    if (r < 0) { win_set_last_error(c, win_errno_error(errno)); return 0; }
    if (out) ST32(out, (uint32_t)r);
    if (ov) { ST32(ov + 0, 0); ST32(ov + 4, (uint32_t)r); }
    return 1;
}

static bool seek(WinFile* f, int64_t dist, uint32_t method, int64_t* pos) {
    int whence = method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : SEEK_END;
    off_t r = lseek(f->fd, (off_t)dist, whence);
    if (r < 0) return false;
    *pos = r;
    return true;
}

WINAPI_(kernel32, SetFilePointer, 4) {
    WinFile* f = file_of(a[0]);
    if (!f) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0xFFFFFFFFu; }
    int64_t dist = a[2] ? (int64_t)(((uint64_t)LD32(a[2]) << 32) | a[1]) : (int64_t)(int32_t)a[1];
    int64_t pos;
    bool ok = seek(f, dist, a[3], &pos);
    win_object_release(f);
    if (!ok) { win_set_last_error(c, ERROR_INVALID_PARAMETER); return 0xFFFFFFFFu; }
    if (a[2]) ST32(a[2], (uint32_t)((uint64_t)pos >> 32));
    win_set_last_error(c, ERROR_SUCCESS);
    return (uint32_t)pos;
}
WINAPI_(kernel32, SetFilePointerEx, 5) {
    WinFile* f = file_of(a[0]);
    if (!f) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    int64_t pos;
    bool ok = seek(f, (int64_t)(((uint64_t)a[2] << 32) | a[1]), a[4], &pos);
    win_object_release(f);
    if (!ok) { win_set_last_error(c, ERROR_INVALID_PARAMETER); return 0; }
    if (a[3]) { ST32(a[3], (uint32_t)pos); ST32(a[3] + 4, (uint32_t)((uint64_t)pos >> 32)); }
    return 1;
}
WINAPI_(kernel32, GetFileSize, 2) {
    WinFile* f = file_of(a[0]);
    struct stat st;
    bool ok = f && fstat(f->fd, &st) == 0;
    win_object_release(f);
    if (!ok) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0xFFFFFFFFu; }
    if (a[1]) ST32(a[1], (uint32_t)((uint64_t)st.st_size >> 32));
    return (uint32_t)st.st_size;
}
WINAPI_(kernel32, GetFileSizeEx, 2) {
    WinFile* f = file_of(a[0]);
    struct stat st;
    bool ok = f && fstat(f->fd, &st) == 0;
    win_object_release(f);
    if (!ok) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    ST32(a[1], (uint32_t)st.st_size);
    ST32(a[1] + 4, (uint32_t)((uint64_t)st.st_size >> 32));
    return 1;
}
WINAPI_(kernel32, GetFileType, 1) {
    WinFile* f = file_of(a[0]);
    uint32_t t = !f ? 0 : f->console ? 2 : 1;   // FILE_TYPE_CHAR, FILE_TYPE_DISK
    win_object_release(f);
    return t;
}
WINAPI_(kernel32, FlushFileBuffers, 1) { return 1; }
WINAPI_(kernel32, SetEndOfFile, 1) {
    WinFile* f = file_of(a[0]);
    bool ok = f && ftruncate(f->fd, lseek(f->fd, 0, SEEK_CUR)) == 0;
    win_object_release(f);
    return ok;
}
WINAPI_(kernel32, LockFile, 5) { return 1; }
WINAPI_(kernel32, UnlockFile, 5) { return 1; }
WINAPI_(kernel32, GetFileTime, 4) {
    WinFile* f = file_of(a[0]);
    struct stat st;
    bool ok = f && fstat(f->fd, &st) == 0;
    win_object_release(f);
    if (!ok) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    put_filetime(a[1], st.st_ctim);
    put_filetime(a[2], st.st_atim);
    put_filetime(a[3], st.st_mtim);
    return 1;
}
WINAPI_(kernel32, SetFileTime, 4) {
    WinFile* f = file_of(a[0]);
    if (!f) return 0;
    struct timespec ts[2] = {{0, UTIME_OMIT}, {0, UTIME_OMIT}};
    auto get = [](uint32_t p, struct timespec* t) {
        if (!p) return;
        int64_t ns = win_unix_ns_from_filetime(((uint64_t)LD32(p + 4) << 32) | LD32(p));
        t->tv_sec = ns / 1000000000ll;
        t->tv_nsec = ns % 1000000000ll;
    };
    get(a[2], &ts[0]);
    get(a[3], &ts[1]);
    bool ok = futimens(f->fd, ts) == 0;
    win_object_release(f);
    return ok;
}
WINAPI_(kernel32, GetFileInformationByHandle, 2) {
    WinFile* f = file_of(a[0]);
    struct stat st;
    bool ok = f && fstat(f->fd, &st) == 0;
    win_object_release(f);
    if (!ok) { win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    uint32_t p = a[1];
    ST32(p, attributes(st));
    put_filetime(p + 4, st.st_ctim);
    put_filetime(p + 12, st.st_atim);
    put_filetime(p + 20, st.st_mtim);
    ST32(p + 28, (uint32_t)st.st_dev);
    ST32(p + 32, (uint32_t)((uint64_t)st.st_size >> 32));
    ST32(p + 36, (uint32_t)st.st_size);
    ST32(p + 40, (uint32_t)st.st_nlink);
    ST32(p + 44, (uint32_t)((uint64_t)st.st_ino >> 32));
    ST32(p + 48, (uint32_t)st.st_ino);
    return 1;
}

/* ── paths and directories ───────────────────────────────────────────────── */

static uint32_t file_attributes(Ctx* c, const std::u16string& name) {
    struct stat st;
    bool ok = stat(win_host_path(name).c_str(), &st) == 0;
    trace_file("attributes of", name, ok ? "ok" : strerror(errno));
    if (!ok) { win_set_last_error(c, win_errno_error(errno)); return 0xFFFFFFFFu; }
    return attributes(st);
}
WINAPI_(kernel32, GetFileAttributesW, 1) { return file_attributes(c, win_read16(a[0])); }
WINAPI_(kernel32, GetFileAttributesA, 1) { return file_attributes(c, win_ansi_to16(win_read8(a[0]))); }
WINAPI_(kernel32, GetFileAttributesExW, 3) {
    struct stat st;
    std::u16string name = win_read16(a[0]);
    bool ok = stat(win_host_path(name).c_str(), &st) == 0;
    trace_file("attributes of", name, ok ? "ok" : strerror(errno));
    if (!ok) { win_set_last_error(c, win_errno_error(errno)); return 0; }
    uint32_t p = a[2];
    ST32(p, attributes(st));
    put_filetime(p + 4, st.st_ctim);
    put_filetime(p + 12, st.st_atim);
    put_filetime(p + 20, st.st_mtim);
    ST32(p + 28, (uint32_t)((uint64_t)st.st_size >> 32));
    ST32(p + 32, (uint32_t)st.st_size);
    return 1;
}
WINAPI_(kernel32, SetFileAttributesW, 2) { return 1; }
WINAPI_(kernel32, SetFileAttributesA, 2) { return 1; }

static uint32_t make_dir(Ctx* c, const std::u16string& name) {
    if (mkdir(win_host_path(name).c_str(), 0755) != 0) {
        win_set_last_error(c, errno == ENOENT ? ERROR_PATH_NOT_FOUND : win_errno_error(errno));
        return 0;
    }
    return 1;
}
WINAPI_(kernel32, CreateDirectoryW, 2) { return make_dir(c, win_read16(a[0])); }
WINAPI_(kernel32, CreateDirectoryA, 2) { return make_dir(c, win_ansi_to16(win_read8(a[0]))); }
static uint32_t posix_result(Ctx* c, int r) {
    if (r != 0) { win_set_last_error(c, win_errno_error(errno)); return 0; }
    return 1;
}
WINAPI_(kernel32, RemoveDirectoryW, 1) { return posix_result(c, rmdir(win_host_path(win_read16(a[0])).c_str())); }
WINAPI_(kernel32, RemoveDirectoryA, 1) { return posix_result(c, rmdir(win_host_path(win_ansi_to16(win_read8(a[0]))).c_str())); }
WINAPI_(kernel32, DeleteFileW, 1) { return posix_result(c, unlink(win_host_path(win_read16(a[0])).c_str())); }
WINAPI_(kernel32, DeleteFileA, 1) { return posix_result(c, unlink(win_host_path(win_ansi_to16(win_read8(a[0]))).c_str())); }

static uint32_t move_file(Ctx* c, const std::u16string& from, const std::u16string& to, bool replace) {
    std::string src = win_host_path(from), dst = win_host_path(to);
    struct stat st;
    if (!replace && stat(dst.c_str(), &st) == 0) { win_set_last_error(c, ERROR_ALREADY_EXISTS); return 0; }
    return posix_result(c, rename(src.c_str(), dst.c_str()));
}
WINAPI_(kernel32, MoveFileW, 2) { return move_file(c, win_read16(a[0]), win_read16(a[1]), false); }
WINAPI_(kernel32, MoveFileA, 2) { return move_file(c, win_ansi_to16(win_read8(a[0])), win_ansi_to16(win_read8(a[1])), false); }
WINAPI_(kernel32, MoveFileExW, 3) { return move_file(c, win_read16(a[0]), win_read16(a[1]), a[2] & 1); }
WINAPI_(kernel32, MoveFileExA, 3) { return move_file(c, win_ansi_to16(win_read8(a[0])), win_ansi_to16(win_read8(a[1])), a[2] & 1); }

WINAPI_(kernel32, CopyFileW, 3) {
    std::string src = win_host_path(win_read16(a[0])), dst = win_host_path(win_read16(a[1]));
    struct stat st;
    if (a[2] && stat(dst.c_str(), &st) == 0) { win_set_last_error(c, ERROR_FILE_EXISTS); return 0; }
    int in = open(src.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0) { win_set_last_error(c, win_errno_error(errno)); return 0; }
    int out = open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0) { close(in); win_set_last_error(c, win_errno_error(errno)); return 0; }
    char buf[65536];
    ssize_t n;
    bool ok = true;
    while ((n = read(in, buf, sizeof buf)) > 0) ok = ok && write(out, buf, n) == n;
    close(in);
    close(out);
    return ok;
}

static uint32_t full_path(Ctx* c, std::u16string name, uint32_t cap, uint32_t buf, uint32_t part, bool wide) {
    std::u16string full = absolute(name);
    if (!name.empty() && (name.back() == u'\\' || name.back() == u'/') && full.back() != u'\\') full += u'\\';
    if (wide) {
        if (full.size() + 1 > cap) return (uint32_t)full.size() + 1;
        win_write16(buf, cap, full);
        if (part) {
            size_t slash = full.find_last_of(u'\\');
            ST32(part, slash + 1 < full.size() ? buf + 2 * (uint32_t)(slash + 1) : 0);
        }
        return (uint32_t)full.size();
    }
    std::string s = win_16_to_ansi(full);
    if (s.size() + 1 > cap) return (uint32_t)s.size() + 1;
    win_write8(buf, cap, s);
    if (part) {
        size_t slash = s.find_last_of('\\');
        ST32(part, slash + 1 < s.size() ? buf + (uint32_t)(slash + 1) : 0);
    }
    return (uint32_t)s.size();
}
WINAPI_(kernel32, GetFullPathNameW, 4) { return full_path(c, win_read16(a[0]), a[1], a[2], a[3], true); }
WINAPI_(kernel32, GetFullPathNameA, 4) { return full_path(c, win_ansi_to16(win_read8(a[0])), a[1], a[2], a[3], false); }
WINAPI_(kernel32, GetLongPathNameW, 3) {
    std::u16string s = win_read16(a[0]);
    if (s.size() + 1 > a[2]) return (uint32_t)s.size() + 1;
    win_write16(a[1], a[2], s);
    return (uint32_t)s.size();
}

WINAPI_(kernel32, GetCurrentDirectoryW, 2) {
    std::u16string cwd = win_cwd16();
    if (cwd.size() + 1 > a[0]) return (uint32_t)cwd.size() + 1;
    win_write16(a[1], a[0], cwd);
    return (uint32_t)cwd.size();
}
WINAPI_(kernel32, GetCurrentDirectoryA, 2) {
    std::string cwd = win_16_to_ansi(win_cwd16());
    if (cwd.size() + 1 > a[0]) return (uint32_t)cwd.size() + 1;
    win_write8(a[1], a[0], cwd);
    return (uint32_t)cwd.size();
}
static uint32_t set_cwd(Ctx* c, const std::u16string& p) {
    struct stat st;
    if (stat(win_host_path(p).c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) { win_set_last_error(c, ERROR_PATH_NOT_FOUND); return 0; }
    std::u16string full = absolute(p);
    if (full.size() > 3 && full.back() == u'\\') full.pop_back();
    std::lock_guard<std::mutex> l(g_cwd_lock);
    g_cwd = full;
    return 1;
}
WINAPI_(kernel32, SetCurrentDirectoryW, 1) { return set_cwd(c, win_read16(a[0])); }
WINAPI_(kernel32, SetCurrentDirectoryA, 1) { return set_cwd(c, win_ansi_to16(win_read8(a[0]))); }

WINAPI_(kernel32, GetTempPathW, 2) {
    std::u16string t = kProfile + u"\\AppData\\Local\\Temp\\";
    if (t.size() + 1 > a[0]) return (uint32_t)t.size() + 1;
    win_write16(a[1], a[0], t);
    return (uint32_t)t.size();
}
WINAPI_(kernel32, GetTempPathA, 2) {
    std::string t = win_16_to_ansi(kProfile) + "\\AppData\\Local\\Temp\\";
    if (t.size() + 1 > a[0]) return (uint32_t)t.size() + 1;
    win_write8(a[1], a[0], t);
    return (uint32_t)t.size();
}
static uint32_t put_dir(uint32_t buf, uint32_t cap, const char* s, bool wide) {
    std::string v = s;
    if (wide) { if (v.size() + 1 > cap) return (uint32_t)v.size() + 1; win_write16(buf, cap, win_utf16(v)); }
    else { if (v.size() + 1 > cap) return (uint32_t)v.size() + 1; win_write8(buf, cap, v); }
    return (uint32_t)v.size();
}
WINAPI_(kernel32, GetSystemDirectoryW, 2) { return put_dir(a[0], a[1], "C:\\Windows\\System32", true); }
WINAPI_(kernel32, GetSystemDirectoryA, 2) { return put_dir(a[0], a[1], "C:\\Windows\\System32", false); }
WINAPI_(kernel32, GetWindowsDirectoryW, 2) { return put_dir(a[0], a[1], "C:\\Windows", true); }
WINAPI_(kernel32, GetWindowsDirectoryA, 2) { return put_dir(a[0], a[1], "C:\\Windows", false); }
WINAPI_(kernel32, GetSystemWindowsDirectoryW, 2) { return put_dir(a[0], a[1], "C:\\Windows", true); }

WINAPI_(kernel32, GetDiskFreeSpaceExW, 4) {
    struct statvfs sv;
    if (statvfs(g_home.c_str(), &sv) != 0) return 0;
    uint64_t free_b = (uint64_t)sv.f_bavail * sv.f_frsize, total = (uint64_t)sv.f_blocks * sv.f_frsize;
    auto put = [](uint32_t p, uint64_t v) { if (p) { ST32(p, (uint32_t)v); ST32(p + 4, (uint32_t)(v >> 32)); } };
    put(a[1], free_b);
    put(a[2], total);
    put(a[3], free_b);
    return 1;
}
WINAPI_(kernel32, GetDiskFreeSpaceA, 5) {
    struct statvfs sv;
    if (statvfs(g_home.c_str(), &sv) != 0) return 0;
    // In 4 KB clusters, capped as the old API is.
    uint64_t fr = (uint64_t)sv.f_bavail * sv.f_frsize / 4096, tot = (uint64_t)sv.f_blocks * sv.f_frsize / 4096;
    if (a[1]) ST32(a[1], 8);
    if (a[2]) ST32(a[2], 512);
    if (a[3]) ST32(a[3], fr > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)fr);
    if (a[4]) ST32(a[4], tot > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)tot);
    return 1;
}
WINAPI_(kernel32, GetDriveTypeW, 1) { return 3; }   // DRIVE_FIXED
WINAPI_(kernel32, GetDriveTypeA, 1) { return 3; }
WINAPI_(kernel32, GetLogicalDrives, 0) { return 1u << 2; }   // C:

/* ── finding files ───────────────────────────────────────────────────────── */

namespace {

struct WinFind : WinObject {
    std::vector<std::pair<std::string, struct stat>> entries;
    size_t next = 0;
    WinFind() : WinObject(WinKind::Find) {}
};

bool wild_match(const char16_t* p, const char16_t* s) {
    for (; *p; p++) {
        if (*p == u'*') {
            while (p[1] == u'*') p++;
            if (!p[1]) return true;
            for (; *s; s++) if (wild_match(p + 1, s)) return true;
            return false;
        }
        char16_t a = *p >= u'A' && *p <= u'Z' ? *p + 32 : *p, b = *s >= u'A' && *s <= u'Z' ? *s + 32 : *s;
        if (!*s || (*p != u'?' && a != b)) return false;
        s++;
    }
    return !*s;
}

void fill_find(uint32_t p, const std::string& name, const struct stat& st, bool wide) {
    ST32(p, attributes(st));
    put_filetime(p + 4, st.st_ctim);
    put_filetime(p + 12, st.st_atim);
    put_filetime(p + 20, st.st_mtim);
    ST32(p + 28, S_ISDIR(st.st_mode) ? 0 : (uint32_t)((uint64_t)st.st_size >> 32));
    ST32(p + 32, S_ISDIR(st.st_mode) ? 0 : (uint32_t)st.st_size);
    ST32(p + 36, 0);
    ST32(p + 40, 0);
    if (wide) {
        win_write16(p + 44, 260, win_utf16(name));
        ST16(p + 44 + 520, 0);
    } else {
        win_write8(p + 44, 260, win_utf8_to_ansi(name));
        ST8(p + 44 + 260, 0);
    }
}

uint32_t find_first(Ctx* c, const std::u16string& pattern, uint32_t data, bool wide) {
    std::u16string full = absolute(pattern);
    size_t slash = full.find_last_of(u'\\');
    std::u16string dir = full.substr(0, slash == 2 ? 3 : slash), mask = full.substr(slash + 1);
    bool exists;
    std::string host = win_host_path(dir, &exists);
    DIR* d = exists ? opendir(host.c_str()) : nullptr;
    if (!d) {
        trace_file("search", pattern, "no such folder");
        win_set_last_error(c, ERROR_PATH_NOT_FOUND);
        return INVALID_HANDLE;
    }
    WinFind* f = new WinFind();
    while (struct dirent* e = readdir(d)) {
        std::u16string n16 = win_utf16(e->d_name);
        if (!wild_match(mask.c_str(), n16.c_str())) continue;
        struct stat st;
        if (stat((host + "/" + e->d_name).c_str(), &st) != 0) continue;
        f->entries.emplace_back(e->d_name, st);
    }
    closedir(d);
    trace_file("search", pattern, (std::to_string(f->entries.size()) + " found").c_str());
    if (f->entries.empty()) { delete f; win_set_last_error(c, ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; }
    fill_find(data, f->entries[0].first, f->entries[0].second, wide);
    f->next = 1;
    return win_handle_new(f);
}

uint32_t find_next(Ctx* c, uint32_t h, uint32_t data, bool wide) {
    WinObject* o = win_handle_get(h);
    if (!o || o->kind != WinKind::Find) { win_object_release(o); win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    WinFind* f = (WinFind*)o;
    bool ok = f->next < f->entries.size();
    if (ok) { fill_find(data, f->entries[f->next].first, f->entries[f->next].second, wide); f->next++; }
    else win_set_last_error(c, ERROR_NO_MORE_FILES);
    win_object_release(o);
    return ok;
}

} // namespace

WINAPI_(kernel32, FindFirstFileW, 2) { return find_first(c, win_read16(a[0]), a[1], true); }
WINAPI_(kernel32, FindFirstFileA, 2) { return find_first(c, win_ansi_to16(win_read8(a[0])), a[1], false); }
WINAPI_(kernel32, FindFirstFileExW, 6) { return find_first(c, win_read16(a[0]), a[2], true); }
WINAPI_(kernel32, FindNextFileW, 2) { return find_next(c, a[0], a[1], true); }
WINAPI_(kernel32, FindNextFileA, 2) { return find_next(c, a[0], a[1], false); }
WINAPI_(kernel32, FindClose, 1) { return win_handle_close(a[0]); }

/* ── file mappings: a copy of the file in the program's memory ───────────── */

namespace {
struct WinMapping : WinObject {
    int fd = -1;
    uint64_t size = 0;
    WinMapping() : WinObject(WinKind::Mapping) {}
    ~WinMapping() override { if (fd >= 0) close(fd); }
};
std::map<uint32_t, uint32_t> g_views;   // view address -> its region
}

WINAPI_(kernel32, CreateFileMappingA, 6) {
    WinMapping* m = new WinMapping();
    m->size = ((uint64_t)a[3] << 32) | a[4];
    if (a[0] != INVALID_HANDLE) {
        WinFile* f = file_of(a[0]);
        if (!f) { delete m; win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
        m->fd = dup(f->fd);
        struct stat st;
        if (!m->size && fstat(f->fd, &st) == 0) m->size = (uint64_t)st.st_size;
        win_object_release(f);
    }
    win_set_last_error(c, ERROR_SUCCESS);
    return win_handle_new(m);
}
WINAPI_(kernel32, CreateFileMappingW, 6) { return w_kernel32_CreateFileMappingA(c, a); }
WINAPI_(kernel32, MapViewOfFile, 5) {
    WinObject* o = win_handle_get(a[0]);
    if (!o || o->kind != WinKind::Mapping) { win_object_release(o); win_set_last_error(c, ERROR_INVALID_HANDLE); return 0; }
    WinMapping* m = (WinMapping*)o;
    uint64_t off = ((uint64_t)a[2] << 32) | a[3];
    uint64_t len = a[4] ? a[4] : m->size - off;
    uint32_t p = win_valloc((uint32_t)len);
    if (p && m->fd >= 0) {
        ssize_t r = pread(m->fd, G2H(p), (size_t)len, (off_t)off);
        (void)r;
    }
    win_object_release(o);
    if (p) g_views[p] = p;
    return p;
}
WINAPI_(kernel32, UnmapViewOfFile, 1) {
    if (!g_views.count(a[0])) return 0;
    g_views.erase(a[0]);
    return win_vrelease(a[0]);
}

/* ── pipes and consoles: what a game reaches for only in its tools ────────── */

WINAPI_(kernel32, CreatePipe, 4) { win_set_last_error(c, ERROR_CALL_NOT_IMPLEMENTED); return 0; }
WINAPI_(kernel32, PeekNamedPipe, 6) { return 0; }
WINAPI_(kernel32, WriteConsoleW, 5) {
    WinFile* f = file_of(a[0]);
    if (f && f->console) console_write(f, win_utf8(win_read16(a[1], (int)a[2])));
    win_object_release(f);
    if (a[3]) ST32(a[3], a[2]);
    return 1;
}
WINAPI_(kernel32, WriteConsoleA, 5) {
    WinFile* f = file_of(a[0]);
    if (f && f->console) console_write(f, win_ansi_to_utf8(win_read8(a[1], (int)a[2])));
    win_object_release(f);
    if (a[3]) ST32(a[3], a[2]);
    return 1;
}
