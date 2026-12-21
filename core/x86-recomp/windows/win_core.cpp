// win_core.cpp -- how the Windows layer's answers are registered: by
// "dll.dll!name", the form an import calls in the runtime's registry and
// the form a pointer calls (GetProcAddress, a vtable) here.

#include "win.h"

#include <set>

namespace {
std::mutex& lock() { static std::mutex m; return m; }
std::map<std::string, RecompFn>& callables() { static std::map<std::string, RecompFn> m; return m; }
std::set<std::string>& dlls() { static std::set<std::string> s; return s; }
} // namespace

WinApi::WinApi(const char* name, RecompFn imported, RecompFn callable) {
    rt_registry_add(rt_hle_registry(), name, imported);
    std::lock_guard<std::mutex> l(lock());
    callables()[name] = callable;
    std::string n = name;
    dlls().insert(n.substr(0, n.find('!')));
}

RecompFn win_callable(const char* name) {
    std::lock_guard<std::mutex> l(lock());
    auto it = callables().find(name);
    return it == callables().end() ? nullptr : it->second;
}

bool win_answers_dll(const std::string& dll) {
    std::lock_guard<std::mutex> l(lock());
    return dlls().count(dll) != 0;
}
