#pragma once
// Loot Compare - small shared helpers: paths, UTF-8 <-> UTF-16, a plugin log file.

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>

namespace lc {

namespace fs = std::filesystem;

// The folder this DLL was loaded from (Plugins\LootCompare).
inline fs::path PluginFolder() {
    static const fs::path folder = [] {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&PluginFolder), &self);
        wchar_t buf[MAX_PATH * 4] = {};
        GetModuleFileNameW(self, buf, static_cast<DWORD>(std::size(buf)));
        return fs::path(buf).parent_path();
    }();
    return folder;
}

inline std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

inline std::string PathText(const fs::path& p) { return Narrow(p.wstring()); }

// A line-based log file with a timestamp per line; also forwarded to the host log (set by the plugin).
// Rotated at start when it is larger than 2 MB (one .old kept). Any thread.
class LogFile {
public:
    void Open(const fs::path& file) {
        std::lock_guard lock(m_mutex);
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        if (fs::exists(file, ec) && fs::file_size(file, ec) > 2u * 1024 * 1024) {
            fs::path old = file;
            old += L".old";
            fs::remove(old, ec);
            fs::rename(file, old, ec);
        }
        m_out.open(file, std::ios::app | std::ios::binary);
    }
    void Close() {
        std::lock_guard lock(m_mutex);
        m_out.close();
    }
    void SetForward(std::function<void(const std::string&)> fn) {
        std::lock_guard lock(m_mutex);
        m_forward = std::move(fn);
    }
    void Write(const std::string& line, bool forward = true) {
        std::lock_guard lock(m_mutex);
        if (m_out.is_open()) {
            char stamp[32];
            const std::time_t t = std::time(nullptr);
            std::tm tm{};
            localtime_s(&tm, &t);
            std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S ", &tm);
            m_out << stamp << line << "\n";
            m_out.flush();
        }
        if (forward && m_forward) m_forward("LootCompare: " + line);
    }

private:
    std::mutex m_mutex;
    std::ofstream m_out;
    std::function<void(const std::string&)> m_forward;
};

LogFile& Log();          // the plugin log (logs\lootcompare.log)
LogFile& WorkerLog();    // the worker's stderr (logs\worker.log)

}  // namespace lc
