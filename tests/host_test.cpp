// Headless test of PobUpdater + WorkerHost (no POEFixer needed).
//   host_test.exe <pobDir> <workerDir> [--skip-update]
// 1. Update PoB into <pobDir> (real GitHub download) unless --skip-update.
// 2. Start the worker from <workerDir> on the installed version; load worker\test\test_build.xml;
//    compare the test dagger and node 1499; print the answers.
// 3. Kill the worker process from outside and check that Tick restarts it.

#include <cstdio>
#include <iostream>
#include <sstream>
#include <thread>

#include "../Plugins/LootCompare/src/Common.h"
#include "../Plugins/LootCompare/src/PobUpdater.h"
#include "../Plugins/LootCompare/src/WorkerHost.h"

namespace lc {
LogFile& Log() {
    static LogFile l;
    return l;
}
LogFile& WorkerLog() {
    static LogFile l;
    return l;
}
}  // namespace lc

using namespace lc;

static nlohmann::json Wait(WorkerHost& w, int id, int seconds) {
    for (int i = 0; i < seconds * 20; ++i) {
        w.Tick();
        if (auto a = w.Take(id)) return *a;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return {{"ok", false}, {"error", "test timeout"}};
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const fs::path pobDir = Widen(argv[1]), workerDir = Widen(argv[2]);
    const bool skipUpdate = argc > 3 && std::string(argv[3]) == "--skip-update";
    Log().Open(pobDir.parent_path() / L"host_test.log");
    WorkerLog().Open(pobDir.parent_path() / L"host_test_worker.log");
    Log().SetForward([](const std::string& s) { std::cout << "  [log] " << s << "\n"; });

    PobUpdater up(pobDir);
    if (!skipUpdate) {
        const auto t0 = std::chrono::steady_clock::now();
        up.Start(false);
        PobUpdater::Phase last = PobUpdater::Phase::Idle;
        while (up.Running()) {
            const auto p = up.Get();
            if (p.phase != last) {
                std::cout << "update: " << PobUpdater::PhaseName(p.phase) << " - " << p.message << "\n";
                last = p.phase;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        const auto p = up.Get();
        const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "update result: " << PobUpdater::PhaseName(p.phase) << " - " << p.message << " (" << (p.bytes >> 20)
                  << " MB, " << p.filesWritten << " files, " << secs << " s)\n";
        if (p.phase == PobUpdater::Phase::Failed) return 1;
    }
    const fs::path root = up.CurrentRoot();
    std::cout << "installed: " << up.CurrentTag() << " at " << PathText(root) << "\n";
    if (root.empty()) return 1;

    WorkerHost w;
    if (!w.Start({workerDir / L"luajit.exe", workerDir / L"worker.lua", root})) {
        std::cout << "start failed: " << w.Status() << "\n";
        return 1;
    }
    std::ifstream f(workerDir / L"test" / L"test_build.xml", std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    // Queued while the worker starts: must be sent once it is ready.
    const int b = w.Send({{"cmd", "build"}, {"xml", ss.str()}}, 60000);
    const auto ba = Wait(w, b, 90);
    std::cout << "state " << WorkerHost::StateName(w.GetState()) << ", PoB " << w.PobVersion() << ", startup "
              << w.StartupMs() << " ms\n";
    std::cout << "build: " << ba.dump().substr(0, 600) << "\n";
    const char* dagger =
        "Rarity: Rare\nSpike Fang\nPlate Piercer\nItem Level: 82\nQuality: 20\nImplicits: 1\n"
        "Ambushing Hits with this weapon Break 1800 Armour\n198% increased Physical Damage\n"
        "Adds 38 to 66 Physical Damage\n24% increased Attack Speed\n+29 to Dexterity\n";
    const auto ia = Wait(w, w.Send({{"cmd", "item"}, {"text", dagger}}), 30);
    std::cout << "item ok=" << ia.value("ok", false) << " ms=" << ia.value("ms", 0.0) << "\n";
    if (ia.contains("slots") && ia["slots"].is_array())
        for (const auto& s : ia["slots"]) {
            if (!s.contains("lines") || !s["lines"].is_array() || s["lines"].empty()) continue;
            std::cout << "  " << s.value("slot", "") << " (replacing " << s.value("replacing", "") << "):\n";
            for (size_t i = 0; i < s["lines"].size(); ++i)
                std::cout << "    [" << (s.contains("tones") && s["tones"].is_array() ? s["tones"][i].get<std::string>() : "?")
                          << "] " << s["lines"][i].get<std::string>() << "\n";
        }
    const auto na = Wait(w, w.Send({{"cmd", "node"}, {"node", 1499}}), 30);
    std::cout << "node: " << na.dump() << "\n";

    // Crash recovery: kill luajit from outside; expect Failed, then an automatic restart to Ready.
    std::cout << "killing the worker...\n";
    if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, w.ProcessId())) {
        TerminateProcess(h, 9);
        CloseHandle(h);
    }
    for (int i = 0; i < 400 && w.GetState() != WorkerHost::State::Failed; ++i) {
        w.Tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    std::cout << "after kill: " << WorkerHost::StateName(w.GetState()) << " - " << w.Status() << "\n";
    for (int i = 0; i < 600 && w.GetState() != WorkerHost::State::Ready; ++i) {
        w.Tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::cout << "after restart: " << WorkerHost::StateName(w.GetState()) << "\n";
    const auto pa = Wait(w, w.Send({{"cmd", "ping"}}), 10);
    std::cout << "ping: " << pa.dump() << "\n";
    w.Stop();
    std::cout << "stopped: " << WorkerHost::StateName(w.GetState()) << "\n";
    return 0;
}
