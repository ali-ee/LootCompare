#include "WorkerHost.h"

#include "Common.h"

#include <array>
#include <vector>

namespace lc {

namespace {

using Clock = std::chrono::steady_clock;

std::wstring Quote(const std::wstring& s) { return L"\"" + s + L"\""; }

}  // namespace

const char* WorkerHost::StateName(State s) {
    switch (s) {
        case State::Stopped: return "stopped";
        case State::Starting: return "starting";
        case State::Ready: return "ready";
        case State::Failed: return "failed";
    }
    return "?";
}

WorkerHost::~WorkerHost() { Stop(); }

std::string WorkerHost::Status() const {
    std::lock_guard lock(m_mutex);
    return m_status;
}

std::string WorkerHost::PobVersion() const {
    std::lock_guard lock(m_mutex);
    return m_pobVersion;
}

bool WorkerHost::Start(const Paths& paths) {
    Stop();
    std::error_code ec;
    for (const auto* p : {&paths.luajit, &paths.workerLua}) {
        if (!std::filesystem::is_regular_file(*p, ec)) {
            std::lock_guard lock(m_mutex);
            m_status = "missing " + PathText(*p);
            m_state = State::Failed;
            return false;
        }
    }
    if (!std::filesystem::is_directory(paths.pobRoot / L"src", ec)) {
        std::lock_guard lock(m_mutex);
        m_status = "Path of Building is not installed (" + PathText(paths.pobRoot) + ")";
        m_state = State::Failed;
        return false;
    }

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr, errR = nullptr, errW = nullptr;
    auto closeAll = [&] {
        for (HANDLE h : {inR, inW, outR, outW, errR, errW})
            if (h) CloseHandle(h);
    };
    if (!CreatePipe(&inR, &inW, &sa, 0) || !CreatePipe(&outR, &outW, &sa, 1 << 16) || !CreatePipe(&errR, &errW, &sa, 0)) {
        closeAll();
        std::lock_guard lock(m_mutex);
        m_status = "CreatePipe failed (" + std::to_string(GetLastError()) + ")";
        m_state = State::Failed;
        return false;
    }
    SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);

    // Inherit exactly the three child ends, nothing else Fixer or another plugin left inheritable.
    std::array<HANDLE, 3> inherit{inR, outW, errW};
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<uint8_t> attrBuf(attrSize);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize) ||
        !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(),
                                   inherit.size() * sizeof(HANDLE), nullptr, nullptr)) {
        closeAll();
        std::lock_guard lock(m_mutex);
        m_status = "process attributes failed (" + std::to_string(GetLastError()) + ")";
        m_state = State::Failed;
        return false;
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = inR;
    si.StartupInfo.hStdOutput = outW;
    si.StartupInfo.hStdError = errW;
    si.lpAttributeList = attrs;

    std::wstring cmd = Quote(paths.luajit.wstring()) + L" " + Quote(paths.workerLua.wstring()) + L" " +
                       Quote(paths.pobRoot.wstring());
    const std::wstring cwd = (paths.pobRoot / L"src").wstring();
    PROCESS_INFORMATION pi{};
    const BOOL created = CreateProcessW(paths.luajit.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                        cwd.c_str(), &si.StartupInfo, &pi);
    const DWORD createError = GetLastError();
    DeleteProcThreadAttributeList(attrs);
    CloseHandle(inR);
    CloseHandle(outW);
    CloseHandle(errW);
    inR = outW = errW = nullptr;
    if (!created) {
        closeAll();
        std::lock_guard lock(m_mutex);
        m_status = "could not start luajit.exe (" + std::to_string(createError) + ")";
        m_state = State::Failed;
        return false;
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li));
        AssignProcessToJobObject(job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    uint64_t generation = 0;
    {
        std::lock_guard lock(m_mutex);
        m_paths = paths;
        m_havePaths = true;
        m_process = pi.hProcess;
        m_pid = pi.dwProcessId;
        m_job = job;
        m_stdinWrite = inW;
        m_stdoutRead = outR;
        m_stderrRead = errR;
        m_stopWriter = false;
        m_outbox.clear();
        m_pending.clear();
        m_answers.clear();
        m_pobVersion.clear();
        m_startupMs = 0;
        m_startedAt = Clock::now();
        m_status = "starting Path of Building";
        m_state = State::Starting;
        generation = ++m_generation;
    }
    Log().Write("worker started (pid " + std::to_string(pi.dwProcessId) + ", PoB at " + PathText(paths.pobRoot) + ")");
    m_reader = std::thread([this, outR, generation] { ReaderLoop(outR, generation); });
    m_errors = std::thread([this, errR] { ErrorLoop(errR); });
    m_writer = std::thread([this, generation] { WriterLoop(generation); });
    return true;
}

bool WorkerHost::Restart() {
    Paths paths;
    {
        std::lock_guard lock(m_mutex);
        if (!m_havePaths) return false;
        paths = m_paths;
        m_autoRestarts = 0;
    }
    return Start(paths);
}

void WorkerHost::Stop() {
    HANDLE process = nullptr, stdinWrite = nullptr;
    {
        std::lock_guard lock(m_mutex);
        if (!m_process && !m_reader.joinable() && !m_writer.joinable() && !m_errors.joinable()) {
            if (m_state != State::Failed) m_state = State::Stopped;
            return;
        }
        ++m_generation;   // the old threads stop touching state
        m_stopWriter = true;
        process = m_process;
        stdinWrite = m_stdinWrite;
        m_stdinWrite = nullptr;
        FailPendingLocked("worker stopped");
        m_state = State::Stopped;
        m_status = "stopped";
    }
    m_cv.notify_all();
    if (m_writer.joinable()) {
        CancelSynchronousIo(m_writer.native_handle());   // a write blocked on a hung child
        m_writer.join();
    }
    if (stdinWrite) CloseHandle(stdinWrite);              // EOF on stdin ends the worker's loop
    if (process && WaitForSingleObject(process, 1500) != WAIT_OBJECT_0) {
        if (m_job) TerminateJobObject(m_job, 1);
        else TerminateProcess(process, 1);
        WaitForSingleObject(process, 2000);
    }
    JoinThreads();
    CloseHandles();
}

void WorkerHost::JoinThreads() {
    if (m_reader.joinable()) m_reader.join();
    if (m_errors.joinable()) m_errors.join();
    if (m_writer.joinable()) m_writer.join();
}

void WorkerHost::CloseHandles() {
    std::lock_guard lock(m_mutex);
    for (HANDLE* h : {&m_process, &m_job, &m_stdinWrite, &m_stdoutRead, &m_stderrRead}) {
        if (*h) {
            CloseHandle(*h);
            *h = nullptr;
        }
    }
}

int WorkerHost::Send(nlohmann::json request, int timeoutMs) {
    std::lock_guard lock(m_mutex);
    const State s = m_state.load();
    if (s != State::Starting && s != State::Ready) return 0;
    const int id = m_nextId++;
    request["id"] = id;
    m_outbox.emplace_back(id, request.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n");
    // The timeout runs from the moment the request is written (WriterLoop); until then the startup
    // timeout covers a queued request.
    m_pending[id] = Pending{Clock::now() + std::chrono::milliseconds(timeoutMs + kStartupTimeoutMs), timeoutMs};
    m_cv.notify_all();
    return id;
}

std::optional<nlohmann::json> WorkerHost::Take(int id) {
    std::lock_guard lock(m_mutex);
    const auto it = m_answers.find(id);
    if (it == m_answers.end()) return std::nullopt;
    nlohmann::json j = std::move(it->second);
    m_answers.erase(it);
    return j;
}

void WorkerHost::FailPendingLocked(const std::string& why) {
    for (const auto& [id, p] : m_pending) m_answers[id] = nlohmann::json{{"id", id}, {"ok", false}, {"error", why}};
    m_pending.clear();
    m_outbox.clear();
    if (m_answers.size() > 256) m_answers.clear();   // nobody is collecting them
}

void WorkerHost::Fail(const std::string& why, uint64_t generation) {
    {
        std::lock_guard lock(m_mutex);
        if (generation != m_generation || m_state == State::Stopped || m_state == State::Failed) return;
        m_state = State::Failed;
        m_status = why;
        FailPendingLocked(why);
        static constexpr int kBackoffMs[] = {2000, 5000, 15000};
        m_nextRestart = Clock::now() + std::chrono::milliseconds(kBackoffMs[m_autoRestarts < 3 ? m_autoRestarts : 2]);
        if (m_job) TerminateJobObject(m_job, 3);
        else if (m_process) TerminateProcess(m_process, 3);
    }
    m_cv.notify_all();
    Log().Write("worker failed: " + why);
}

void WorkerHost::Tick() {
    bool restart = false;
    std::string fail;
    uint64_t generation = 0;
    {
        std::lock_guard lock(m_mutex);
        const auto now = Clock::now();
        generation = m_generation;
        const State s = m_state.load();
        if (s == State::Starting && now - m_startedAt > std::chrono::milliseconds(kStartupTimeoutMs)) {
            fail = "Path of Building did not start within 60 s";
        } else if (s == State::Ready) {
            for (const auto& [id, p] : m_pending)
                if (now > p.deadline) {
                    fail = "request " + std::to_string(id) + " timed out";
                    break;
                }
            if (m_autoRestarts && now - m_readySince > std::chrono::seconds(60)) m_autoRestarts = 0;
        } else if (s == State::Failed && m_havePaths && m_autoRestarts < kMaxAutoRestarts && now >= m_nextRestart) {
            ++m_autoRestarts;
            restart = true;
        }
    }
    if (!fail.empty()) Fail(fail, generation);
    if (restart) {
        Paths paths;
        {
            std::lock_guard lock(m_mutex);
            paths = m_paths;
        }
        Log().Write("restarting the worker (attempt " + std::to_string(m_autoRestarts) + ")");
        Start(paths);
    }
}

void WorkerHost::WriterLoop(uint64_t generation) {
    for (;;) {
        std::string line;
        HANDLE pipe = nullptr;
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, [&] {
                return m_stopWriter || generation != m_generation ||
                       (m_state == State::Ready && !m_outbox.empty());
            });
            if (m_stopWriter || generation != m_generation) return;
            const int id = m_outbox.front().first;
            line = std::move(m_outbox.front().second);
            m_outbox.pop_front();
            pipe = m_stdinWrite;
            // The request's timeout runs from now on.
            if (const auto it = m_pending.find(id); it != m_pending.end())
                it->second.deadline = Clock::now() + std::chrono::milliseconds(it->second.timeoutMs);
        }
        const char* p = line.data();
        size_t left = line.size();
        while (left > 0) {
            DWORD wrote = 0;
            if (!pipe || !WriteFile(pipe, p, static_cast<DWORD>(left), &wrote, nullptr) || wrote == 0) {
                Fail("could not write to the worker (" + std::to_string(GetLastError()) + ")", generation);
                return;
            }
            p += wrote;
            left -= wrote;
        }
    }
}

void WorkerHost::ReaderLoop(HANDLE out, uint64_t generation) {
    std::string buffer;
    char chunk[16384];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(out, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
        buffer.append(chunk, got);
        size_t nl;
        while ((nl = buffer.find('\n')) != std::string::npos) {
            std::string line = buffer.substr(0, nl);
            buffer.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            nlohmann::json j = nlohmann::json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) {
                WorkerLog().Write("[stdout, not JSON] " + line.substr(0, 400), false);
                continue;
            }
            if (j.contains("event")) {
                const std::string ev = j.value("event", "");
                if (ev == "ready") {
                    {
                        std::lock_guard lock(m_mutex);
                        if (generation != m_generation) return;
                        m_pobVersion = j.value("pob", "?");
                        m_startupMs = j.value("ms", 0);
                        m_readySince = Clock::now();
                        m_status = "ready";
                        m_state = State::Ready;
                    }
                    m_cv.notify_all();
                    Log().Write("worker ready: Path of Building " + j.value("pob", "?") + " in " +
                                std::to_string(j.value("ms", 0)) + " ms");
                } else if (ev == "fatal") {
                    Fail("Path of Building failed to start: " + j.value("error", "?"), generation);
                }
                continue;
            }
            if (j.contains("id") && j["id"].is_number_integer()) {
                const int id = j["id"].get<int>();
                std::lock_guard lock(m_mutex);
                if (generation != m_generation) return;
                m_pending.erase(id);
                m_answers[id] = std::move(j);
                if (m_answers.size() > 256) m_answers.erase(m_answers.begin());
            }
        }
    }
    DWORD code = 0;
    {
        std::lock_guard lock(m_mutex);
        if (m_process) GetExitCodeProcess(m_process, &code);
    }
    Fail("the worker exited (code " + std::to_string(code) + ", see logs\\worker.log)", generation);
}

void WorkerHost::ErrorLoop(HANDLE err) {
    std::string buffer;
    char chunk[4096];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(err, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
        buffer.append(chunk, got);
        size_t nl;
        while ((nl = buffer.find('\n')) != std::string::npos) {
            std::string line = buffer.substr(0, nl);
            buffer.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) WorkerLog().Write(line, false);
        }
        if (buffer.size() > 65536) {
            WorkerLog().Write(buffer, false);
            buffer.clear();
        }
    }
    if (!buffer.empty()) WorkerLog().Write(buffer, false);
}

}  // namespace lc
