#pragma once
// Loot Compare - installs Path of Building Community (PoE2) for the worker.
//
// "Update PoB": asks GitHub for the newest release of PathOfBuildingCommunity/PathOfBuilding-PoE2, downloads its
// source archive (the tag's zipball) and unpacks into pob\<tag>\ only what the headless worker needs:
//   manifest.xml, LICENSE.md, runtime\lua\..., and src\... without src\Export\ and without the passive trees
//   of older game versions (src\TreeData\<N_N>\ other than the newest; PoB loads older trees only for
//   builds made on them, and the worker builds on the newest).
// pob\current.txt names the active version; the previous one is kept, older ones are deleted.
//
// One background thread; the plugin polls Progress(). Network use: only when the user presses the button.

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

namespace lc {

class PobUpdater {
public:
    enum class Phase { Idle, Checking, Downloading, Extracting, Done, UpToDate, Failed };

    struct Progress {
        Phase phase = Phase::Idle;
        std::string message;
        std::string tag;            // the release being installed / installed
        uint64_t bytes = 0;         // downloaded so far
        uint64_t total = 0;         // 0 = unknown (GitHub zipballs have no length)
        int filesWritten = 0;
    };

    explicit PobUpdater(std::filesystem::path pobDir) : m_pobDir(std::move(pobDir)) {}
    ~PobUpdater();

    // Starts the update thread unless one runs. force: reinstall even when the newest tag is installed.
    void Start(bool force = false);
    void Cancel();
    bool Running() const { return m_running.load(); }
    Progress Get() const;

    // The installed version (pob\current.txt) and its folder; empty when none.
    std::string CurrentTag() const;
    std::filesystem::path CurrentRoot() const;

    static const char* PhaseName(Phase p);

private:
    void Run(bool force);
    void Set(Phase p, const std::string& msg);
    bool Download(const std::wstring& host, const std::wstring& path, const std::filesystem::path& file);
    bool Extract(const std::filesystem::path& zip, const std::filesystem::path& dest);
    void Prune(const std::string& keepA, const std::string& keepB);

    std::filesystem::path m_pobDir;
    mutable std::mutex m_mutex;
    Progress m_progress;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_cancel{false};
};

}  // namespace lc
