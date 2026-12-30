#pragma once
// Loot Compare - the PoB worker process (luajit.exe worker.lua <pobRoot>) and its line-JSON protocol
// (worker\worker.lua has the message list).
//
// Threads: the caller (render / watcher thread) only queues requests and picks up answers; a writer thread
// feeds stdin, a reader thread parses stdout, a third copies stderr into logs\worker.log. Nothing here
// blocks the caller except Stop (at most ~2 s while the process exits).
//
// The process is in a job object that kills it when Fixer exits. A worker that dies, hangs past a request's
// timeout or never becomes ready is marked Failed; Tick restarts it up to kMaxAutoRestarts times in a row
// (2 s, 5 s, 15 s later), then waits for Restart().

#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>

#include "../../../lib/nlohmann/json.hpp"

namespace lc {

class WorkerHost {
public:
    enum class State { Stopped, Starting, Ready, Failed };

    struct Paths {
        std::filesystem::path luajit;      // worker\luajit.exe
        std::filesystem::path workerLua;   // worker\worker.lua
        std::filesystem::path pobRoot;     // pob\<version> (holds src\, runtime\lua\, manifest.xml)
    };

    WorkerHost() = default;
    ~WorkerHost();
    WorkerHost(const WorkerHost&) = delete;
    WorkerHost& operator=(const WorkerHost&) = delete;

    // Starts the worker (stopping a running one first). Returns false when the files are missing or the
    // process could not be created (Status() says why).
    bool Start(const Paths& paths);
    void Stop();
    // Manual restart: clears the auto-restart count.
    bool Restart();

    // Queues a request; "id" is set here. Answers arrive through Take. Requests queued while the worker
    // starts are sent once it is ready. Returns the id, or 0 when no worker runs.
    int Send(nlohmann::json request, int timeoutMs = 15000);
    // The answer to `id` once it has arrived (or a {"ok":false,"error":...} when the worker failed).
    std::optional<nlohmann::json> Take(int id);

    // Timeouts and auto-restart. Call often (every frame is fine).
    void Tick();

    State GetState() const { return m_state.load(); }
    std::string Status() const;
    std::string PobVersion() const;
    int StartupMs() const { return m_startupMs.load(); }
    unsigned long ProcessId() const { return m_pid.load(); }

    static const char* StateName(State s);

private:
    struct Pending {
        std::chrono::steady_clock::time_point deadline;
        int timeoutMs = 15000;
    };

    void ReaderLoop(HANDLE out, uint64_t generation);
    void ErrorLoop(HANDLE err);
    void WriterLoop(uint64_t generation);
    void Fail(const std::string& why, uint64_t generation);   // locks
    void FailPendingLocked(const std::string& why);
    void CloseHandles();
    void JoinThreads();

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::atomic<State> m_state{State::Stopped};
    std::string m_status;
    std::string m_pobVersion;
    std::atomic<int> m_startupMs{0};
    std::atomic<unsigned long> m_pid{0};
    Paths m_paths;
    bool m_havePaths = false;

    HANDLE m_process = nullptr;
    HANDLE m_job = nullptr;
    HANDLE m_stdinWrite = nullptr;
    HANDLE m_stdoutRead = nullptr;
    HANDLE m_stderrRead = nullptr;
    std::thread m_reader, m_writer, m_errors;
    uint64_t m_generation = 0;     // moves on every start: threads of an older process stop touching state
    bool m_stopWriter = false;

    int m_nextId = 1;
    std::deque<std::pair<int, std::string>> m_outbox;      // {id, serialized request} not yet written
    std::unordered_map<int, Pending> m_pending;            // written or queued, no answer yet
    std::unordered_map<int, nlohmann::json> m_answers;     // arrived, not taken yet
    std::chrono::steady_clock::time_point m_startedAt{};
    std::chrono::steady_clock::time_point m_readySince{};

    int m_autoRestarts = 0;
    std::chrono::steady_clock::time_point m_nextRestart{};
    static constexpr int kMaxAutoRestarts = 3;
    static constexpr int kStartupTimeoutMs = 60000;
};

}  // namespace lc
