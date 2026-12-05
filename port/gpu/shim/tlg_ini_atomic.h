// SPDX-License-Identifier: GPL-2.0-or-later
// Preservation requirement: Aleff Freitas (Sraleff), iss_pc PR #574.
// Independent implementation: cooperating lock, ownership merge, atomic replacement.
#pragma once
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace TlgIni {
inline std::string Key(const std::string& line) {
    const auto first = line.find_first_not_of(" \t\r\n", line.compare(0,3,"\xef\xbb\xbf") == 0 ? 3 : 0);
    if (first == std::string::npos || line[first] == '#' || line[first] == ';') return {};
    const auto eq = line.find('=', first);
    if (eq == std::string::npos || eq == first) return {};
    const auto last = line.find_last_not_of(" \t", eq - 1);
    return last == std::string::npos || last < first ? std::string{} : line.substr(first, last-first+1);
}
// Last occurrence wins, matching sequential Load. Unknown non-key lines are retained.
inline std::string Merge(const std::string& previous, const std::string& serialized,
                         const std::set<std::string>& optional_owned = {}) {
    std::map<std::string, std::string> values;
    std::vector<std::string> order, other;
    std::set<std::string> owned = optional_owned;
    const auto collect = [&](const std::string& input, bool menu) {
        std::string clean = input;
        if (clean.compare(0, 3, "\xef\xbb\xbf") == 0) clean.erase(0, 3);
        std::istringstream stream(clean); std::string line;
        while (std::getline(stream, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto key = Key(line);
            if (key.empty()) { if (!menu) other.push_back(line); continue; }
            if (menu) owned.insert(key);
            if (!values.count(key)) order.push_back(key);
            values[key] = key + line.substr(line.find('='));
        }
    };
    collect(previous, false);
    for (const auto& key : owned) values.erase(key);
    // Menu keys not known until serialization are overwritten by the second collect.
    collect(serialized, true);
    std::string out;
    for (const auto& line : other) out += line + '\n';
    std::set<std::string> emitted;
    for (const auto& key : order)
        if (values.count(key) && emitted.insert(key).second) out += values[key] + '\n';
    return out;
}

class Lock {
#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE;
#else
    int h = -1;
#endif
public:
    bool held = false;
    explicit Lock(const std::filesystem::path& path) {
#ifdef _WIN32
        h = CreateFileW(path.c_str(), GENERIC_READ|GENERIC_WRITE,
                       FILE_SHARE_READ|FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
#else
        h = open(path.c_str(), O_CREAT|O_RDWR|O_CLOEXEC, 0600);
        if (h < 0) return;
#endif
        const auto end = std::chrono::steady_clock::now()+std::chrono::seconds(1);
        do {
#ifdef _WIN32
            OVERLAPPED ov{};
            held = LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov);
            if (!held && GetLastError() != ERROR_LOCK_VIOLATION) return;
#else
            held = flock(h, LOCK_EX|LOCK_NB) == 0;
            if (!held && errno != EWOULDBLOCK && errno != EAGAIN) return;
#endif
            if (held) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (std::chrono::steady_clock::now() < end);
    }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    ~Lock() {
#ifdef _WIN32
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
#else
        if (h >= 0) close(h);
#endif
    }
};

inline bool Read(const std::filesystem::path& path, std::string& text, bool& exists) {
    std::error_code ec;
    exists = std::filesystem::exists(path, ec);
    if (ec) return false;
    if (!exists) return true;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char chunk[4096];
    while (in) { in.read(chunk, sizeof(chunk)); text.append(chunk, static_cast<size_t>(in.gcount())); }
    return !in.bad() && in.eof();
}

// The configured file as a real filesystem path. Windows: the UTF-16 environment (_wgetenv), so a
// profile under a non-ASCII user name resolves exactly (the narrow getenv is in the ANSI code page,
// which is neither UTF-8 nor able to hold every name). POSIX: the environment's bytes, as before.
inline std::filesystem::path ConfigPath(const char* variable, const char* fallback) {
#ifdef _WIN32
    std::wstring wide_name(variable, variable + std::strlen(variable));
    const wchar_t* value = _wgetenv(wide_name.c_str());
    if (value && value[0]) return std::filesystem::path(value);
    return std::filesystem::path(std::wstring(fallback, fallback + std::strlen(fallback)));
#else
    const char* value = std::getenv(variable);
    return std::filesystem::path(value && value[0] ? value : fallback);
#endif
}

inline bool Save(const std::filesystem::path& name, const std::string& menu,
                 const std::set<std::string>& optional_owned = {}) {
    std::error_code ec;
    auto path = std::filesystem::weakly_canonical(name, ec);
    if (ec) return false;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return false;
    auto lock_path = path; lock_path += ".write-lock";
    Lock lock(lock_path); if (!lock.held) return false;
    std::string previous;
    bool exists = false;
    if (!Read(path, previous, exists)) return false;
    const auto text = Merge(previous, menu, optional_owned);
    if (exists && text == previous) return true;
    std::filesystem::path temp;
    FILE* file = nullptr;
#ifdef _WIN32
    static std::atomic<unsigned long> sequence{0};
    for (unsigned attempt=0; attempt<32 && !file; ++attempt) {
        temp = path; temp += L".tmp."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(sequence++);
        HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { if (GetLastError()==ERROR_FILE_EXISTS) continue; return false; }
        int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_BINARY);
        if (fd < 0) { CloseHandle(h); DeleteFileW(temp.c_str()); return false; }
        file = _fdopen(fd, "wb");
        if (!file) { _close(fd); DeleteFileW(temp.c_str()); return false; }
    }
#else
    std::string pattern = path.string()+".tmp.XXXXXX";
    std::vector<char> buffer(pattern.begin(), pattern.end()); buffer.push_back(0);
    int fd = mkstemp(buffer.data()); if (fd < 0) return false;
    temp = buffer.data();
    struct stat st{};
    if (exists && stat(path.c_str(), &st) == 0 && fchmod(fd, st.st_mode & 0777) != 0) {
        close(fd); unlink(temp.c_str()); return false;
    }
    file = fdopen(fd, "wb");
    if (!file) { close(fd); unlink(temp.c_str()); return false; }
#endif
    if (!file) return false;
    bool ok = fwrite(text.data(), 1, text.size(), file) == text.size() && fflush(file) == 0;
#ifdef _WIN32
    if (ok) ok = FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(file)))) != 0;
#else
    if (ok) ok = fsync(fileno(file)) == 0;
#endif
    if (fclose(file) != 0) ok = false;
    if (ok) {
#ifdef _WIN32
        ok = exists ? ReplaceFileW(path.c_str(), temp.c_str(), nullptr, 0, nullptr, nullptr) != 0
                    : MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
#else
        ok = rename(temp.c_str(), path.c_str()) == 0;
        if (ok) { int d = open(path.parent_path().c_str(), O_RDONLY|O_DIRECTORY);
            if (d >= 0) { if (fsync(d) != 0) std::fprintf(stderr,"Settings: directory durability uncertain\n"); close(d); } }
#endif
    }
    if (!ok) std::filesystem::remove(temp, ec);
    // Never remove the stable lock file: waiters may have its inode open.
    return ok;
}
} // namespace TlgIni
