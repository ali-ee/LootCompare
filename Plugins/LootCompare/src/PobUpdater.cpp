#include "PobUpdater.h"

#include "Common.h"

#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <fstream>
#include <functional>
#include <sstream>
#include <vector>

#include "../../../lib/miniz/miniz.h"
#include "../../../lib/nlohmann/json.hpp"

#pragma comment(lib, "winhttp.lib")

namespace lc {

namespace {

constexpr wchar_t kApiHost[] = L"api.github.com";
constexpr wchar_t kReleasePath[] = L"/repos/PathOfBuildingCommunity/PathOfBuilding-PoE2/releases/latest";
constexpr uint64_t kMaxDownload = 2ull * 1024 * 1024 * 1024;   // 2 GB: far above a source archive
constexpr uint64_t kMaxUnpacked = 3ull * 1024 * 1024 * 1024;
constexpr int kMaxFiles = 200000;

bool SafeTag(const std::string& tag) {
    if (tag.empty() || tag.size() > 64) return false;
    for (const char c : tag)
        if (!(isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) return false;
    return tag != "." && tag != "..";
}

// "src/TreeData/1_0/..." -> 1*1000 + 0, else -1.
int TreeVersionOf(const std::string& rel, std::string* folder = nullptr) {
    static const std::string prefix = "src/TreeData/";
    if (rel.compare(0, prefix.size(), prefix) != 0) return -1;
    const size_t slash = rel.find('/', prefix.size());
    if (slash == std::string::npos) return -1;
    const std::string name = rel.substr(prefix.size(), slash - prefix.size());
    const size_t us = name.find('_');
    if (us == std::string::npos || us == 0 || us + 1 >= name.size()) return -1;
    for (size_t i = 0; i < name.size(); ++i)
        if (i != us && !isdigit(static_cast<unsigned char>(name[i]))) return -1;
    if (folder) *folder = name;
    return std::atoi(name.substr(0, us).c_str()) * 1000 + std::atoi(name.substr(us + 1).c_str());
}

bool SafeRelative(const std::string& rel) {
    if (rel.empty() || rel[0] == '/' || rel.find('\\') != std::string::npos || rel.find(':') != std::string::npos)
        return false;
    size_t start = 0;
    while (start <= rel.size()) {
        const size_t end = rel.find('/', start);
        const std::string part = rel.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part == "..") return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

struct WinHttp {
    HINTERNET session = nullptr, connect = nullptr, request = nullptr;
    ~WinHttp() {
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
        if (session) WinHttpCloseHandle(session);
    }
};

// GET https://host/path; the body goes to sink(data, size) (return false to stop). Follows redirects.
// total receives Content-Length (0 when absent). Returns "" on success, else the error.
std::string HttpGet(const std::wstring& host, const std::wstring& path,
                    const std::function<bool(const char*, size_t)>& sink, uint64_t* total,
                    const std::atomic<bool>& cancel) {
    WinHttp h;
    h.session = WinHttpOpen(L"LootCompare-POEFixer-plugin/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h.session) return "WinHttpOpen failed (" + std::to_string(GetLastError()) + ")";
    WinHttpSetTimeouts(h.session, 10000, 10000, 15000, 10000);   // short: Cancel() waits for a read
    h.connect = WinHttpConnect(h.session, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!h.connect) return "could not reach " + Narrow(host);
    h.request = WinHttpOpenRequest(h.connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                   WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!h.request) return "WinHttpOpenRequest failed (" + std::to_string(GetLastError()) + ")";
    const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
    if (!WinHttpSendRequest(h.request, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(h.request, nullptr))
        return "request to " + Narrow(host) + " failed (" + std::to_string(GetLastError()) + ")";
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(h.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) return Narrow(host) + " answered HTTP " + std::to_string(status);
    if (total) {
        wchar_t len[32] = {};
        DWORD lenSize = sizeof(len);
        *total = WinHttpQueryHeaders(h.request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, len,
                                     &lenSize, WINHTTP_NO_HEADER_INDEX)
                     ? _wcstoui64(len, nullptr, 10)
                     : 0;
    }
    std::vector<char> buf(1 << 16);
    for (;;) {
        if (cancel) return "cancelled";
        DWORD got = 0;
        if (!WinHttpReadData(h.request, buf.data(), static_cast<DWORD>(buf.size()), &got))
            return "download interrupted (" + std::to_string(GetLastError()) + ")";
        if (got == 0) return {};
        if (!sink(buf.data(), got)) return cancel ? "cancelled" : "write failed";
    }
}

size_t WriteToFile(void* opaque, mz_uint64, const void* buf, size_t n) {
    return std::fwrite(buf, 1, n, static_cast<FILE*>(opaque));
}

}  // namespace

const char* PobUpdater::PhaseName(Phase p) {
    switch (p) {
        case Phase::Idle: return "idle";
        case Phase::Checking: return "checking";
        case Phase::Downloading: return "downloading";
        case Phase::Extracting: return "unpacking";
        case Phase::Done: return "installed";
        case Phase::UpToDate: return "up to date";
        case Phase::Failed: return "failed";
    }
    return "?";
}

PobUpdater::~PobUpdater() {
    Cancel();
}

void PobUpdater::Start(bool force) {
    if (m_running.exchange(true)) return;
    if (m_thread.joinable()) m_thread.join();
    m_cancel = false;
    {
        std::lock_guard lock(m_mutex);
        m_progress = Progress{};
        m_progress.phase = Phase::Checking;
        m_progress.message = "asking GitHub for the newest release";
    }
    m_thread = std::thread([this, force] {
        Run(force);
        m_running = false;
    });
}

void PobUpdater::Cancel() {
    m_cancel = true;
    if (m_thread.joinable()) m_thread.join();
}

PobUpdater::Progress PobUpdater::Get() const {
    std::lock_guard lock(m_mutex);
    return m_progress;
}

void PobUpdater::Set(Phase p, const std::string& msg) {
    {
        std::lock_guard lock(m_mutex);
        m_progress.phase = p;
        m_progress.message = msg;
    }
    if (p == Phase::Failed || p == Phase::Done || p == Phase::UpToDate) Log().Write("Update PoB: " + msg);
}

std::string PobUpdater::CurrentTag() const {
    std::ifstream f(m_pobDir / L"current.txt", std::ios::binary);
    std::string tag;
    std::getline(f, tag);
    while (!tag.empty() && (tag.back() == '\r' || tag.back() == ' ')) tag.pop_back();
    std::error_code ec;
    if (!SafeTag(tag) || !fs::is_regular_file(m_pobDir / Widen(tag) / L"src" / L"HeadlessWrapper.lua", ec)) return {};
    return tag;
}

fs::path PobUpdater::CurrentRoot() const {
    const std::string tag = CurrentTag();
    return tag.empty() ? fs::path() : m_pobDir / Widen(tag);
}

void PobUpdater::Run(bool force) {
    std::error_code ec;
    fs::create_directories(m_pobDir, ec);

    std::string body;
    const std::string err = HttpGet(
        kApiHost, kReleasePath,
        [&](const char* d, size_t n) {
            body.append(d, n);
            return body.size() < 4u * 1024 * 1024;
        },
        nullptr, m_cancel);
    if (!err.empty()) return Set(Phase::Failed, "could not ask GitHub: " + err);
    const nlohmann::json rel = nlohmann::json::parse(body, nullptr, false);
    const std::string tag = rel.is_object() ? rel.value("tag_name", "") : "";
    if (!SafeTag(tag)) return Set(Phase::Failed, "GitHub's answer has no usable release tag");
    {
        std::lock_guard lock(m_mutex);
        m_progress.tag = tag;
    }
    const std::string current = CurrentTag();
    if (!force && current == tag) return Set(Phase::UpToDate, "Path of Building " + tag + " is the newest release");

    // Download the tag's source archive (api.github.com redirects to codeload.github.com).
    Set(Phase::Downloading, "downloading Path of Building " + tag);
    const fs::path zip = m_pobDir / Widen(tag + ".zip.part");
    {
        FILE* f = _wfopen(zip.c_str(), L"wb");
        if (!f) return Set(Phase::Failed, "could not write " + PathText(zip));
        uint64_t total = 0, got = 0;
        const std::string derr = HttpGet(
            kApiHost, Widen("/repos/PathOfBuildingCommunity/PathOfBuilding-PoE2/zipball/" + tag),
            [&](const char* d, size_t n) {
                got += n;
                {
                    std::lock_guard lock(m_mutex);
                    m_progress.bytes = got;
                }
                return got <= kMaxDownload && std::fwrite(d, 1, n, f) == n && !m_cancel;
            },
            &total, m_cancel);
        {
            std::lock_guard lock(m_mutex);
            m_progress.total = total;
        }
        std::fclose(f);
        if (!derr.empty()) {
            fs::remove(zip, ec);
            return Set(Phase::Failed, "download failed: " + derr);
        }
    }

    // Unpack into <tag>.tmp, then swap it in.
    Set(Phase::Extracting, "unpacking Path of Building " + tag);
    const fs::path tmp = m_pobDir / Widen(tag + ".tmp");
    fs::remove_all(tmp, ec);
    const bool ok = Extract(zip, tmp);
    fs::remove(zip, ec);
    if (!ok) {
        fs::remove_all(tmp, ec);
        if (m_cancel) return Set(Phase::Failed, "cancelled");
        return;   // Extract set the message
    }
    const fs::path dest = m_pobDir / Widen(tag);
    fs::remove_all(dest, ec);
    fs::rename(tmp, dest, ec);
    if (ec) {
        fs::remove_all(tmp, ec);
        return Set(Phase::Failed, "could not move the new version into place (" + ec.message() + ")");
    }
    {
        const fs::path curTmp = m_pobDir / L"current.txt.tmp";
        std::ofstream(curTmp, std::ios::binary | std::ios::trunc) << tag << "\n";
        fs::rename(curTmp, m_pobDir / L"current.txt", ec);
        if (ec) return Set(Phase::Failed, "could not write current.txt (" + ec.message() + ")");
    }
    Prune(tag, current);
    Set(Phase::Done, "Path of Building " + tag + " installed");
}

bool PobUpdater::Extract(const fs::path& zipPath, const fs::path& dest) {
    FILE* zf = _wfopen(zipPath.c_str(), L"rb");
    if (!zf) {
        Set(Phase::Failed, "could not open the download");
        return false;
    }
    _fseeki64(zf, 0, SEEK_END);
    const auto size = static_cast<mz_uint64>(_ftelli64(zf));
    _fseeki64(zf, 0, SEEK_SET);
    mz_zip_archive za{};
    if (!mz_zip_reader_init_cfile(&za, zf, size, 0)) {
        std::fclose(zf);
        Set(Phase::Failed, "the download is no valid zip archive");
        return false;
    }
    struct Closer {
        mz_zip_archive* za;
        FILE* f;
        ~Closer() {
            mz_zip_reader_end(za);
            std::fclose(f);
        }
    } closer{&za, zf};

    const mz_uint count = mz_zip_reader_get_num_files(&za);
    if (count == 0 || count > static_cast<mz_uint>(kMaxFiles)) {
        Set(Phase::Failed, "unexpected archive size (" + std::to_string(count) + " entries)");
        return false;
    }
    // Pass 1: the archive's top folder and the newest passive tree.
    std::string top;
    int newest = -1;
    std::string newestFolder;
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&za, i, &st)) continue;
        const std::string name = st.m_filename;
        const size_t slash = name.find('/');
        if (slash == std::string::npos) continue;
        if (top.empty()) top = name.substr(0, slash + 1);
        if (name.compare(0, top.size(), top) != 0) continue;
        std::string folder;
        const int v = TreeVersionOf(name.substr(top.size()), &folder);
        if (v > newest) {
            newest = v;
            newestFolder = folder;
        }
    }
    if (top.empty() || newest < 0) {
        Set(Phase::Failed, "the archive does not look like Path of Building (no passive tree found)");
        return false;
    }

    // Pass 2: write what the worker needs.
    uint64_t written = 0;
    int files = 0;
    bool haveWrapper = false;
    std::error_code ec;
    for (mz_uint i = 0; i < count; ++i) {
        if (m_cancel) return false;
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&za, i, &st) || st.m_is_directory) continue;
        const std::string name = st.m_filename;
        if (name.compare(0, top.size(), top) != 0) continue;
        const std::string rel = name.substr(top.size());
        const bool keep =
            rel == "manifest.xml" || rel == "LICENSE.md" || rel.rfind("runtime/lua/", 0) == 0 ||
            (rel.rfind("src/", 0) == 0 && rel.rfind("src/Export/", 0) != 0 &&
             (TreeVersionOf(rel) < 0 || TreeVersionOf(rel) == newest));
        if (!keep) continue;
        if (!SafeRelative(rel)) {
            Set(Phase::Failed, "unsafe path in the archive: " + rel);
            return false;
        }
        written += st.m_uncomp_size;
        if (written > kMaxUnpacked) {
            Set(Phase::Failed, "the archive unpacks to more than 3 GB");
            return false;
        }
        const fs::path out = dest / fs::path(Widen(rel));
        fs::create_directories(out.parent_path(), ec);
        FILE* f = _wfopen(out.c_str(), L"wb");
        if (!f) {
            Set(Phase::Failed, "could not write " + PathText(out));
            return false;
        }
        const bool extracted = mz_zip_reader_extract_to_callback(&za, i, WriteToFile, f, 0) != 0;
        std::fclose(f);
        if (!extracted) {
            Set(Phase::Failed, "could not unpack " + rel);
            return false;
        }
        if (rel == "src/HeadlessWrapper.lua") haveWrapper = true;
        ++files;
        if ((files & 63) == 0) {
            std::lock_guard lock(m_mutex);
            m_progress.filesWritten = files;
        }
    }
    {
        std::lock_guard lock(m_mutex);
        m_progress.filesWritten = files;
    }
    if (!haveWrapper) {
        Set(Phase::Failed, "the archive has no src/HeadlessWrapper.lua");
        return false;
    }
    Log().Write("Update PoB: unpacked " + std::to_string(files) + " files (" + std::to_string(written >> 20) +
                " MB), passive tree " + newestFolder);
    return true;
}

void PobUpdater::Prune(const std::string& keepA, const std::string& keepB) {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(m_pobDir, ec)) {
        if (!e.is_directory(ec)) continue;
        const std::string name = Narrow(e.path().filename().wstring());
        if (name == keepA || name == keepB) continue;
        if (!SafeTag(name)) continue;
        fs::remove_all(e.path(), ec);
        Log().Write("Update PoB: removed old version " + name);
    }
}

}  // namespace lc
