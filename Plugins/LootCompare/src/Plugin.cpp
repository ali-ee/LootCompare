// Loot Compare: shows how the hovered item or passive node would change your character, as Path of Building
// computes it. Phase 0: the PoB worker, its installer ("Update PoB") and a debug compare in the settings.
// Phase 1: the live character (tree, gear, gems) read from the game once a second and rebuilt in PoB when it
// changes, with PoB's numbers checked against the game's in the settings.
// Phase 3: the same for a passive tree node (PoB's "Allocating this node will give you: ...").
// Phase 2: the item the game shows a tooltip for (mouse or pad focus) compared in every slot it fits, in a small
// window beside the game's tooltip, with PoB's own lines ("Equipping this item in Weapon 1 will give you: ...").
// It only reads the game and draws; it never clicks, presses keys or writes game memory.

#include "../../../POEFixer/plugin_sdk/PluginSDK.h"
#include "../../../POEFixer/imgui/IconsFontAwesome6.h"
#include "../../../POEFixer/imgui/imgui.h"
#include "../../../POEFixer/imgui/imgui_internal.h"
#include "../../../POEFixer/plugin_sdk/PluginUi.h"

#include "CharacterReader.h"
#include "Common.h"
#include "Guard.h"
#include "HoverReader.h"
#include "Offsets.h"
#include "PobUpdater.h"
#include "WorkerHost.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <sstream>
#include <string>
#include <vector>

namespace lc {

LogFile& Log() {
    static LogFile log;
    return log;
}
LogFile& WorkerLog() {
    static LogFile log;
    return log;
}

namespace {

constexpr char kVersion[] = "1.0.0";
constexpr int kWatchPeriodMs = 1000;

// A known-good PoE2 item for the debug compare (from the feasibility spike).
constexpr char kTestDagger[] =
    "Rarity: Rare\n"
    "Spike Fang\n"
    "Plate Piercer\n"
    "Item Level: 82\n"
    "Quality: 20\n"
    "Implicits: 1\n"
    "Ambushing Hits with this weapon Break 1800 Armour\n"
    "198% increased Physical Damage\n"
    "Adds 38 to 66 Physical Damage\n"
    "24% increased Attack Speed\n"
    "+29 to Dexterity\n";

std::string ReadFileText(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string Number(const nlohmann::json& j, const char* key, int decimals = 0) {
    if (!j.contains(key) || !j[key].is_number()) return "-";
    char b[48];
    snprintf(b, sizeof(b), "%.*f", decimals, j[key].get<double>());
    return b;
}

// dkjson writes an empty Lua table as {}: treat any non-array as empty.
const nlohmann::json& ArrayOr(const nlohmann::json& j, const char* key) {
    static const nlohmann::json empty = nlohmann::json::array();
    return (j.contains(key) && j[key].is_array()) ? j[key] : empty;
}

}  // namespace

class LootComparePlugin : public PluginSDK::Plugin {
public:
    const char* GetName() const override { return "Loot Compare"; }

    void OnEnable(bool) override {
        const fs::path dir = PluginFolder();
        Log().Open(dir / L"logs" / L"lootcompare.log");
        WorkerLog().Open(dir / L"logs" / L"worker.log");
        Log().SetForward([this](const std::string& line) {
            if (ctx()) ctx()->Log.Info(line.c_str());
        });
        Log().Write(std::string("enabled, version ") + kVersion);
        m_updater = std::make_unique<PobUpdater>(dir / L"pob");
        LoadSettings();
        Log().Write(LoadOffsets(dir / L"data" / L"offsets.json"));
        m_hoverReader = std::make_unique<HoverReader>(ctx());
        m_itemReader = std::make_unique<CharacterReader>(ctx());
        StartWorker();
        StartWatcher();
    }

    void OnDisable() override {
        StopWatcher();
        if (m_updater) m_updater->Cancel();
        m_worker.Stop();
        m_updater.reset();
        m_calls.clear();
        m_hoverReader.reset();
        m_itemReader.reset();
        m_cmpCache.clear();
        m_cmpId = 0;
        Log().Write("disabled");
        Log().SetForward(nullptr);
        Log().Close();
        WorkerLog().Close();
    }

    // Every frame's work runs guarded (Guard.h): a C++ error is logged and the frame goes on with ImGui's stack put
    // back; a fault is logged with its step and address before POEFixer's own handling.
    void DrawUI() override {
        Bind();
        Guarded("DrawUI", [this] { Tick(); });
        ImGuiErrorRecoveryState state;
        ImGui::ErrorRecoveryStoreState(&state);
        if (!Guarded("DrawUI", [this] { LC_STEP("compare window"); DrawCompareWindow(); }))
            ImGui::ErrorRecoveryTryToRecoverState(&state);
    }

    void DrawSettings() override {
        Bind();
        Guarded("DrawSettings", [this] { Tick(); });
        ImGuiErrorRecoveryState state;
        ImGui::ErrorRecoveryStoreState(&state);
        if (!Guarded("DrawSettings", [this] { LC_STEP("settings page"); DrawSettingsPage(); }))
            ImGui::ErrorRecoveryTryToRecoverState(&state);
    }

private:
    void DrawSettingsPage() {
        using namespace PluginUi;
        const Palette pal = Colors();
        // Two cards per row when the page is wide enough, else one under the other.
        auto twoUp = [&](const char* id, auto&& left, auto&& right) {
            if (WideEnoughForTwoColumns() &&
                ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
                ImGui::TableNextColumn();
                left();
                ImGui::TableNextColumn();
                right();
                ImGui::EndTable();
            } else {
                left();
                ImGui::Spacing();
                right();
            }
        };
        twoUp("##lcRow1", [&] { DrawCompareCard(pal); }, [&] { DrawPobCard(pal); });
        ImGui::Spacing();
        twoUp("##lcRow2", [&] { DrawCharacterCard(pal); }, [&] { DrawSkillsCard(pal); });
        ImGui::Spacing();
        const auto state = m_worker.GetState();

        // ---- Debug
        if (BeginDiagnostics("Tests of the calculator: load the bundled test build, then compare a test item or a "
                             "passive node against it. Answers come from Path of Building, not from the game.")) {
            const bool ready = state == WorkerHost::State::Ready;
            ImGui::BeginDisabled(!ready);
            if (ImGui::Button("Load test build")) {
                const std::string xml = ReadFileText(PluginFolder() / L"worker" / L"test" / L"test_build.xml");
                if (xml.empty()) m_debugNote = "worker\\test\\test_build.xml is missing";
                else Call("build", {{"cmd", "build"}, {"xml", xml}}, 60000);
            }
            ImGui::SameLine();
            if (ImGui::Button("Compare test dagger")) Call("item", {{"cmd", "item"}, {"text", kTestDagger}});
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90.0f);
            ImGui::InputInt("##node", &m_nodeId, 0);
            ImGui::SameLine();
            if (ImGui::Button("Compare node")) Call("node", {{"cmd", "node"}, {"node", m_nodeId}});
            ImGui::EndDisabled();
            if (!m_debugNote.empty()) ImGui::TextColored(pal.Warning, "%s", m_debugNote.c_str());
            if (m_testBuild)
                ImGui::TextColored(pal.Warning, "The test build is loaded: hover compares are paused until Rebuild now.");
            ImGui::Separator();
            if (Check("Log hover details", "lcLogHover", &m_logHover,
                      "Writes one line per hovered item or passive to Loot Compare's log (for reporting a problem).")) SaveSettings();
            ImGui::SameLine();
            if (ImGui::Button(ICON_FA_FLOPPY_DISK " Save snapshot")) SaveSnapshot();
            Tip("Writes what was read (tree, gear, gems) to logs\\character.json, to test the conversion offline.");
            if (!m_liveNote.empty()) ImGui::TextDisabled("%s", m_liveNote.c_str());
            bool own = !m_useSdk.load();
            if (ImGui::Checkbox("Use own memory reads", &own)) {
                m_useSdk = !own;
                SaveSettings();
                RequestRebuild();
            }
            Tip("Reads the character and the hovered tooltip with Loot Compare's own game memory offsets instead of "
                "POEFixer's (438 and later). Only for when the new reads go wrong; an older POEFixer uses the own reads anyway.");
            ImGui::SameLine();
            if (ImGui::Button("Compare reads")) CompareReads();
            Tip("Reads the character both ways and writes logs\\reads_sdk.json and logs\\reads_own.json.");
            if (!m_readsNote.empty()) ImGui::TextDisabled("%s", m_readsNote.c_str());
            ImGui::Separator();
            DrawCalls(pal);
            EndDiagnostics();
        }
    }

private:
    struct CallResult {
        int id = 0;
        std::string label;
        bool done = false;
        nlohmann::json answer;
    };

    void Bind() const {
        if (ctx()->ImGuiContext) ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
    }

    void StartWorker() {
        if (!m_updater) return;
        const fs::path root = m_updater->CurrentRoot();
        m_workerTag = m_updater->CurrentTag();
        if (root.empty()) {
            m_worker.Stop();
            Log().Write("Path of Building is not installed yet: press Update PoB in the settings");
            return;
        }
        const fs::path dir = PluginFolder() / L"worker";
        m_worker.Start({dir / L"luajit.exe", dir / L"worker.lua", root});
    }

    void Tick() {
        // DrawUI and DrawSettings both call this while the settings page is open: once per frame is enough.
        const int frame = ImGui::GetFrameCount();
        if (frame == m_tickFrame) return;
        m_tickFrame = frame;
        LC_STEP("worker");
        m_worker.Tick();
        LC_STEP("equipment scan");
        TickEquipmentScan();
        LC_STEP("toggle key");
        TickToggleKey();
        LC_STEP("live build");
        TickLive();
        LC_STEP("hover");
        TickHover();
        LC_STEP("calls");
        // A finished install starts (or moves) the calculator onto the new version.
        if (m_updater && !m_updater->Running()) {
            const auto p = m_updater->Get();
            if (p.phase == PobUpdater::Phase::Done && m_updater->CurrentTag() != m_workerTag) StartWorker();
        }
        for (auto& c : m_calls) {
            if (c.done) continue;
            if (auto a = m_worker.Take(c.id)) {
                c.answer = std::move(*a);
                c.done = true;
                // The test build replaced the character in the calculator: hover compares wait for the live
                // build again (Rebuild now, or the next change of the character), and nothing cached is reused.
                if (c.label == "build" && c.answer.value("ok", false)) {
                    m_testBuild = true;
                    ++m_buildSerial;
                    m_cmpCache.clear();
                }
            }
        }
    }

    // The SDK reads worn gear from the inventory snapshots, which exist only after ScanEquipment asks for them: once a
    // second (the host's advice: at most that), here on the render thread; the watcher reads them a frame later.
    void TickEquipmentScan() {
        if (!m_useSdk.load()) return;
        const auto now = std::chrono::steady_clock::now();
        if (now - m_lastScan < std::chrono::seconds(1)) return;
        m_lastScan = now;
        ctx()->Inventory.ScanEquipment();
    }

    void Call(const char* label, nlohmann::json req, int timeoutMs = 15000) {
        m_debugNote.clear();
        const int id = m_worker.Send(std::move(req), timeoutMs);
        if (!id) {
            m_debugNote = "the calculator is not running";
            return;
        }
        m_calls.insert(m_calls.begin(), CallResult{id, label, false, {}});
        if (m_calls.size() > 6) m_calls.pop_back();
    }

    static void DrawLines(const nlohmann::json& lines, const nlohmann::json& tones, const PluginUi::Palette& pal) {
        for (size_t i = 0; i < lines.size(); ++i) {
            const std::string text = lines[i].is_string() ? lines[i].get<std::string>() : std::string();
            const std::string tone = (i < tones.size() && tones[i].is_string()) ? tones[i].get<std::string>() : "";
            const ImVec4 col = tone == "+" ? ImVec4(0.2f, 1.0f, 0.47f, 1.0f)
                               : tone == "-" ? ImVec4(0.87f, 0.0f, 0.13f, 1.0f)
                                             : pal.Text;
            ImGui::TextColored(col, "    %s", text.c_str());
        }
    }

    void DrawPobCard(const PluginUi::Palette& pal) {
        using namespace PluginUi;
        BeginCard("##lcPob");
        Heading(ICON_FA_CALCULATOR, "Path of Building",
                "Loot Compare runs Path of Building (PoE2) in the background to work out how an item or a passive "
                "would change your character. It is downloaded from GitHub when you press Update PoB.");
        const std::string tag = m_updater ? m_updater->CurrentTag() : std::string();
        ImGui::Text("Installed: %s", tag.empty() ? "none" : tag.c_str());

        const auto state = m_worker.GetState();
        ImU32 pill = ImGui::ColorConvertFloat4ToU32(pal.Warning);
        if (state == WorkerHost::State::Ready) pill = ImGui::ColorConvertFloat4ToU32(pal.Success);
        if (state == WorkerHost::State::Failed) pill = ImGui::ColorConvertFloat4ToU32(pal.Error);
        ImGui::TextUnformatted("Calculator:");
        ImGui::SameLine();
        StatusPill(WorkerHost::StateName(state), pill);
        if (state == WorkerHost::State::Ready) {
            ImGui::SameLine();
            ImGui::TextDisabled("PoB %s, started in %d ms", m_worker.PobVersion().c_str(), m_worker.StartupMs());
        } else {
            const std::string st = m_worker.Status();
            if (!st.empty()) ImGui::TextWrapped("%s", st.c_str());
        }

        const bool updating = m_updater && m_updater->Running();
        ImGui::BeginDisabled(updating || !m_updater);
        if (ImGui::Button(ICON_FA_DOWNLOAD " Update PoB")) m_updater->Start(false);
        Tip("Downloads the newest Path of Building (PoE2) release from GitHub (a 500 MB download, 160 MB on disk) when it is "
            "newer than the installed one. Nothing else is sent or downloaded.");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(updating || tag.empty());
        if (ImGui::Button(ICON_FA_ROTATE " Restart calculator")) StartWorker();
        ImGui::EndDisabled();
        if (updating) {
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) m_updater->Cancel();
        }
        if (m_updater) {
            const auto p = m_updater->Get();
            if (p.phase != PobUpdater::Phase::Idle) {
                std::string line = p.message;
                if (p.phase == PobUpdater::Phase::Downloading)
                    line += "  " + std::to_string(p.bytes >> 20) + " MB" +
                            (p.total ? " of " + std::to_string(p.total >> 20) + " MB" : std::string());
                if (p.phase == PobUpdater::Phase::Extracting) line += "  " + std::to_string(p.filesWritten) + " files";
                const ImVec4 col = p.phase == PobUpdater::Phase::Failed ? pal.Error : pal.TextSecondary;
                ImGui::PushStyleColor(ImGuiCol_Text, col);
                ImGui::TextWrapped("%s", line.c_str());
                ImGui::PopStyleColor();
            }
        }
        EndCard();
    }

    void DrawCalls(const PluginUi::Palette& pal) {
        for (const auto& c : m_calls) {
            ImGui::PushID(c.id);
            if (!c.done) {
                ImGui::TextDisabled("%s #%d: waiting...", c.label.c_str(), c.id);
                ImGui::PopID();
                continue;
            }
            const auto& a = c.answer;
            if (!a.value("ok", false)) {
                ImGui::TextColored(pal.Error, "%s #%d failed: %s", c.label.c_str(), c.id, a.value("error", "?").c_str());
                ImGui::PopID();
                continue;
            }
            ImGui::Text("%s #%d  (%s ms)", c.label.c_str(), c.id, Number(a, "ms", 1).c_str());
            if (c.label == "build" && a.contains("summary")) {
                const auto& s = a["summary"];
                ImGui::TextWrapped(
                    "    main skill %s | life %s  ES %s  mana %s | res %s/%s/%s/%s | evasion %s | DPS %s | %s items, %s "
                    "passives",
                    s.value("mainSkill", "").c_str(), Number(s, "life").c_str(), Number(s, "es").c_str(),
                    Number(s, "mana").c_str(), Number(s, "fire").c_str(), Number(s, "cold").c_str(),
                    Number(s, "lightning").c_str(), Number(s, "chaos").c_str(), Number(s, "evasion").c_str(),
                    Number(s, "dps", 1).c_str(), Number(s, "items").c_str(), Number(s, "nodes").c_str());
            } else if (c.label == "item") {
                ImGui::Text("    %s", a.value("item", "").c_str());
                for (const auto& s : ArrayOr(a, "slots")) {
                    const auto& lines = ArrayOr(s, "lines");
                    if (lines.empty() && s.value("replacing", "").empty()) continue;   // empty slots
                    if (lines.empty())
                        ImGui::TextDisabled("    %s: no change in the shown stats", s.value("slot", "").c_str());
                    DrawLines(lines, ArrayOr(s, "tones"), pal);   // PoB's header ("Equipping this item in ...") first
                }
            } else if (c.label == "node") {
                ImGui::Text("  %s %s (%s node%s):", a.value("mode", "") == "add" ? "Allocating" : "Removing",
                            a.value("name", "").c_str(), Number(a, "nodes").c_str(),
                            a.value("nodes", 0) == 1 ? "" : "s");
                const auto& lines = ArrayOr(a, "lines");
                DrawLines(lines, ArrayOr(a, "tones"), pal);
                if (lines.empty()) ImGui::TextDisabled("    no change in the shown stats");
            }
            ImGui::PopID();
        }
    }

    // ---- Live character ------------------------------------------------------------------------------

    void StartWatcher() {
        m_watchStop = false;
        m_watch = std::thread([this] { WatchLoop(); });
    }

    void StopWatcher() {
        {
            std::lock_guard<std::mutex> lk(m_liveMx);
            m_watchStop = true;
        }
        m_watchCv.notify_all();
        if (m_watch.joinable()) m_watch.join();
    }

    // Watcher thread: read the character once a second; a build that differs from the last one sent and
    // reads the same twice in a row (no half-swapped gear) is queued for TickLive to send.
    void WatchLoop() {
        CharacterReader reader(ctx());
        std::string stickyMain;
        uint64_t prevHash = 0;
        std::unique_lock<std::mutex> lk(m_liveMx);
        while (!m_watchStop) {
            lk.unlock();
            CharacterSnapshot snap;
            uint64_t hash = 0;
            // A fault here is no plugin call: POEFixer cannot catch it, so the log line is all there is.
            if (!Guarded("watcher", [&] {
                    LC_STEP("character read");
                    reader.SetUseSdk(m_useSdk.load());
                    snap = reader.Read();
                })) {
                snap = CharacterSnapshot{};
                snap.problem = "read failed (see the log)";
            }
            // The game evaluates DPS only for the skill its character sheet shows: keep the last one seen.
            if (!snap.mainSkill.empty()) stickyMain = snap.mainSkill;
            std::string pinned;
            {
                std::lock_guard<std::mutex> plk(m_liveMx);
                pinned = m_pinnedSkill;
            }
            snap.mainSkill = pinned.empty() ? stickyMain : pinned;
            // An area load shows every inventory empty for a moment: never build a naked character from that.
            if (snap.valid && snap.items.empty() && snap.gems.empty()) {
                snap.valid = false;
                snap.problem = "inventories empty (loading?)";
            }
            if (snap.valid) Guarded("watcher", [&] { LC_STEP("build hash"); hash = snap.BuildHash(); });
            lk.lock();
            m_live = std::make_shared<CharacterSnapshot>(std::move(snap));
            if (hash && hash == prevHash && hash != m_sentHash) m_pendingHash = hash;
            prevHash = hash;
            m_watchCv.wait_for(lk, std::chrono::milliseconds(kWatchPeriodMs), [this] { return m_watchStop.load(); });
        }
    }

    std::shared_ptr<const CharacterSnapshot> Live() {
        std::lock_guard<std::mutex> lk(m_liveMx);
        return m_live;
    }

    // Render thread: send a queued rebuild, collect its answer; a restarted calculator gets the build again.
    void TickLive() {
        const auto state = m_worker.GetState();
        if (state != WorkerHost::State::Ready) {
            if (m_workerWasReady) {
                std::lock_guard<std::mutex> lk(m_liveMx);
                m_sentHash = 0;          // the next calculator starts empty
                m_buildId = 0;
            }
            m_workerWasReady = false;
            return;
        }
        if (!m_workerWasReady) {
            m_workerWasReady = true;
            std::lock_guard<std::mutex> lk(m_liveMx);
            if (m_live && m_live->valid) m_pendingHash = m_live->BuildHash();
        }
        if (m_buildId) {
            if (auto a = m_worker.Take(m_buildId)) {
                m_buildId = 0;
                m_lastBuild = std::move(*a);
                m_testBuild = false;
                ++m_buildSerial;
                m_cmpCache.clear();
                if (m_lastBuild.value("ok", false)) {
                    Log().Write("live build: " + m_lastBuild["summary"].dump() + " report " + m_lastBuild["report"].dump());
                } else {
                    Log().Write("live build failed: " + m_lastBuild.value("error", "?"));
                }
            }
            return;
        }
        std::shared_ptr<const CharacterSnapshot> snap;
        uint64_t hash = 0;
        {
            std::lock_guard<std::mutex> lk(m_liveMx);
            if (!m_pendingHash || !m_live || !m_live->valid) return;
            snap = m_live;
            hash = m_pendingHash;
            m_pendingHash = 0;
            m_sentHash = hash;
        }
        m_buildSnap = snap;
        nlohmann::json ch = snap->ToJson();
        ch["resPenalty"] = m_resPenalty;
        m_buildId = m_worker.Send({{"cmd", "character"}, {"char", std::move(ch)}}, 60000);
        m_buildSentAt = std::chrono::steady_clock::now();
    }

    void RequestRebuild() {
        std::lock_guard<std::mutex> lk(m_liveMx);
        m_sentHash = 0;
        if (m_live && m_live->valid) m_pendingHash = m_live->BuildHash();
    }

    // settings.json beside the DLL: {"resPenalty": -60}.
    void LoadSettings() {
        try {
            const std::string text = ReadFileText(PluginFolder() / L"settings.json");
            if (text.empty()) return;
            const auto j = nlohmann::json::parse(text);
            const int p = j.value("resPenalty", -60);
            if (p <= 0 && p >= -60 && p % 10 == 0) m_resPenalty = p;
            m_showCompare = j.value("compareWindow", true);
            m_showOffence = j.value("showOffence", true);
            m_showDefence = j.value("showDefence", true);
            m_showOther = j.value("showOther", true);
            m_side = std::clamp(j.value("side", 0), 0, 1);
            m_fontScale = std::clamp(j.value("fontScale", 1.0f), 0.7f, 1.6f);
            m_toggleVk = std::clamp(j.value("toggleKey", 0), 0, 255);
            m_logHover = j.value("logHover", false);
            m_useSdk = !j.value("ownReads", false);
            m_weaponSetMode = std::clamp(j.value("weaponSet", 0), 0, 2);
            m_pinnedSkill = j.value("mainSkill", std::string());
        } catch (const std::exception& e) {
            Log().Write(std::string("settings.json ignored: ") + e.what());
        }
    }

    void SaveSettings() {
        std::ofstream f(PluginFolder() / L"settings.json", std::ios::binary);
        f << nlohmann::json{{"resPenalty", m_resPenalty}, {"compareWindow", m_showCompare},
                            {"showOffence", m_showOffence}, {"showDefence", m_showDefence}, {"showOther", m_showOther},
                            {"side", m_side}, {"fontScale", m_fontScale}, {"toggleKey", m_toggleVk},
                            {"logHover", m_logHover}, {"weaponSet", m_weaponSetMode},
                            {"mainSkill", m_pinnedSkill}, {"ownReads", !m_useSdk.load()}}.dump(1);
    }

    // Diagnostics: the character read with the SDK and with our own reads, both written to logs, and what differs.
    void CompareReads() {
        CharacterReader r(ctx());
        r.SetUseSdk(true);
        const CharacterSnapshot a = r.Read();
        r.SetUseSdk(false);
        const CharacterSnapshot b = r.Read();
        const fs::path dir = PluginFolder() / L"logs";
        std::error_code ec;
        fs::create_directories(dir, ec);
        auto write = [&](const wchar_t* name, const CharacterSnapshot& s) {
            nlohmann::json j = s.valid ? s.ToJson() : nlohmann::json::object();
            j["_valid"] = s.valid;
            j["_problem"] = s.problem;
            j["_sources"] = s.sources;
            j["_weaponSet"] = s.weaponSet;
            j["_readMs"] = s.readMs;
            std::ofstream(dir / name, std::ios::binary) << j.dump(1);
            return j;
        };
        nlohmann::json ja = write(L"reads_sdk.json", a), jb = write(L"reads_own.json", b);
        std::string diff;
        for (const char* k : {"level", "classId", "ascendancy", "nodes", "attributes", "jewelSockets", "items", "gems", "_weaponSet"})
            if (ja.value(k, nlohmann::json()) != jb.value(k, nlohmann::json())) diff += std::string(diff.empty() ? "" : ", ") + k;
        m_readsNote = "SDK: " + (a.valid ? a.sources + ", " + Fmt(a.readMs, 1) + " ms" : a.problem) + " | own: " +
                      (b.valid ? Fmt(b.readMs, 1) + " ms" : b.problem) + " | differ: " + (diff.empty() ? "nothing" : diff);
        Log().Write("compare reads: " + m_readsNote);
    }

    // Writes the live snapshot (the character command's payload) to logs\character.json for tests.
    void SaveSnapshot() {
        const auto snap = Live();
        if (!snap || !snap->valid) { m_liveNote = "no character read yet"; return; }
        const fs::path file = PluginFolder() / L"logs" / L"character.json";
        std::ofstream f(file, std::ios::binary);
        f << snap->ToJson().dump(1);
        m_liveNote = "saved " + Narrow(file.wstring());
    }

    static std::string Fmt(double v, int decimals = 0) {
        char b[48];
        snprintf(b, sizeof(b), "%.*f", decimals, v);
        return b;
    }

    // One row of the check table: PoB's value, the game's, and how far apart (green within 2 %).
    static void CheckRow(const char* label, const nlohmann::json& s, const char* key, double game, int decimals,
                         const PluginUi::Palette& pal) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(label);
        ImGui::TableNextColumn();
        const bool has = s.contains(key) && s[key].is_number();
        const double pob = has ? s[key].get<double>() : 0.0;
        ImGui::TextUnformatted(has ? Fmt(pob, decimals).c_str() : "-");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(game > 0 ? Fmt(game, decimals).c_str() : "-");
        ImGui::TableNextColumn();
        if (has && game > 0) {
            const double diff = (pob - game) / game * 100.0;
            const bool close = diff > -2.0 && diff < 2.0;
            ImGui::TextColored(close ? pal.Success : pal.Warning, "%+.1f %%", diff);
        }
    }

    // ---- Hover compare -------------------------------------------------------------------------------

    static uint64_t Fnv(const std::string& text) {
        uint64_t h = 1469598103934665603ull;
        for (const unsigned char c : text) h = (h ^ c) * 1099511628211ull;
        return h;
    }

    // Items PoB has no slot for: currency, gems, runes and soul cores, quest items, maps, waystones ...
    static bool Comparable(const std::string& path) {
        static const char* kSkip[] = {"Metadata/Items/Currency", "Metadata/Items/Gem", "Metadata/Items/SoulCores",
                                      "Metadata/Items/QuestItems", "Metadata/Items/Maps", "Metadata/Items/MapFragments",
                                      "Metadata/Items/DivinationCards", "Metadata/Items/Pinnacle",
                                      "Metadata/Items/Waystones", "Metadata/Items/Tablets", "Metadata/Items/Relics",
                                      "Metadata/Items/Expedition", "Metadata/Items/Ultimatum"};
        if (path.rfind("Metadata/Items/", 0) != 0) return false;
        for (const char* p : kSkip)
            if (path.rfind(p, 0) == 0) return false;
        return true;
    }

    // A drop on the ground: the inner item of one of the world's WorldItem entities (or one of them itself).
    // Run once per new hover; the entity list is walked only for world items.
    bool OnGround(uint64_t entity) const {
        bool found = false;
        ctx()->Entities.Enumerate([&](const PluginSDK::Entity& e) {
            if (!e.Components.WorldItem) return true;
            if (e.Address == entity) { found = true; return false; }
            const auto inner = ctx()->Entities.GetWorldItemInner(e.Address);
            if (inner && inner->Address == entity) { found = true; return false; }
            return true;
        });
        return found;
    }

    // The toggle key: shows / hides the compare window while the game is in front (not while a key is being bound).
    void TickToggleKey() {
        if (!m_toggleVk) return;
        const bool down = (::GetAsyncKeyState(m_toggleVk) & 0x8000) != 0;
        if (down && !m_toggleHeld && ctx()->Game.IsForeground() && !PluginUi::IsCapturingHotkey()) {
            m_showCompare = !m_showCompare;
            SaveSettings();
        }
        m_toggleHeld = down;
    }

    bool BuildReady() const {
        return m_worker.GetState() == WorkerHost::State::Ready && m_lastBuild.value("ok", false) && m_buildSnap &&
               !m_testBuild;
    }

    static constexpr uint64_t kNodeKey = 1ull << 63;   // cache keys of passives: this bit | graph id

    // Render thread, every frame: what the game's tooltip shows (an item or a passive); a new item is read once
    // (its facts give the cache key) and sent to the worker when it is free; answers are cached until the build
    // changes.
    void TickHover() {
        if (m_cmpId) {
            if (auto a = m_worker.Take(m_cmpId)) {
                m_cmpId = 0;
                if (m_cmpSerial == m_buildSerial) {
                    if (!a->value("ok", false)) Log().Write("compare failed: " + a->value("error", "?"));
                    m_cmpCache[m_cmpKey] = std::move(*a);
                    if (m_cmpCache.size() > 300) m_cmpCache.clear();
                }
            } else if (m_worker.GetState() != WorkerHost::State::Ready) {
                m_cmpId = 0;
            }
        }
        if (!m_showCompare || !m_hoverReader) { m_hover = Hover{}; return; }
        m_hoverReader->SetUseSdk(m_useSdk.load());
        if (m_itemReader) m_itemReader->SetUseSdk(m_useSdk.load());
        m_hover = m_hoverReader->Poll();
        const bool mgr = m_hoverReader->ManagerFound() || m_hoverReader->SdkActive();
        if (mgr != m_mgrLogged) {
            m_mgrLogged = mgr;
            Log().Write(mgr ? "hover: UI manager found" : "hover: UI manager lost");
        }
        if (m_logHover && m_hover.owner != m_lastOwner && m_hoverLogLines < 300) {
            m_lastOwner = m_hover.owner;
            if (m_hover.owner && !m_hover.entity && !m_hover.node) {
                ++m_hoverLogLines;
                Log().Write("hover: tooltip owner that is neither an item nor a passive");
            }
        }
        const uint64_t target = m_hover.entity ? m_hover.entity : m_hover.node ? (kNodeKey | m_hover.node) : 0;
        // Diagnostics: one log line per hovered item or passive, 0.5 s after the hover starts.
        if (m_logHover && target && target == m_hoverTarget && !m_hoverLogged &&
            std::chrono::steady_clock::now() - m_hoverStart > std::chrono::milliseconds(500) && m_hoverLogLines < 300) {
            m_hoverLogged = true;
            ++m_hoverLogLines;
            const HoverRect& t = m_hover.tooltip;
            const HoverRect& e = m_hover.element;
            const nlohmann::json* a = HoverAnswer();
            char b[512];
            snprintf(b, sizeof(b),
                     "hover: %s [%s] | equipped %d ground %d comparable %d | tooltip source %d (%.0f,%.0f %.0fx%.0f) | "
                     "element %.0f,%.0f %.0fx%.0f | answer %s",
                     m_hoverName.c_str(), m_hoverPath.c_str(), m_hoverEquipped, m_hoverOnGround, m_hoverKey != 0, m_hover.source, t.x, t.y, t.w,
                     t.h, e.x, e.y, e.w, e.h, !a ? "none" : a->value("ok", false) ? "ok" : a->value("error", "?").c_str());
            Log().Write(b);
            if (m_hoverLogLines < 60) Log().Write("hover detail: " + m_hoverReader->Describe(m_hover.owner));
        }
        if (target != m_hoverTarget) {
            m_hoverTarget = target;
            m_hoverStart = std::chrono::steady_clock::now();
            m_hoverLogged = false;
            m_hoverKey = 0;
            m_hoverName.clear();
            m_hoverPath.clear();
            m_hoverEquipped = false;
            m_hoverOnGround = false;
            m_cmpFact = nlohmann::json();
            if (m_hover.entity && m_itemReader) {
                const ItemFact f = m_itemReader->ReadItem(m_hover.entity);
                m_hoverName = f.name.empty() ? f.base : f.name + ", " + f.base;
                m_hoverPath = f.path;
                if (m_buildSnap)
                    for (const auto& eq : m_buildSnap->items)
                        if (eq.entity == m_hover.entity) m_hoverEquipped = true;
                m_hoverOnGround = OnGround(m_hover.entity);
                if (Comparable(f.path) && !f.base.empty() && !m_hoverEquipped && !m_hoverOnGround) {
                    m_cmpFact = f.ToJson();
                    m_hoverSet = -1;   // the key (facts + weapon set) is made below
                }
            } else if (m_hover.node && (m_hover.sdk || PassiveShaped(m_hover.element))) {
                m_hoverName = "passive " + std::to_string(m_hover.node);
                m_hoverKey = kNodeKey | m_hover.node;
            }
        }
        // Items: the key holds the weapon set compared against (the game's active one, or the setting's).
        if (!m_cmpFact.is_null()) {
            const int set = ActiveWeaponSet();
            if (set != m_hoverSet) {
                m_hoverSet = set;
                m_hoverKey = Fnv(m_cmpFact.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + "#set" +
                                 std::to_string(set)) & ~kNodeKey;
            }
        }
        if (!m_hoverKey || m_cmpId || !BuildReady() || m_cmpCache.count(m_hoverKey)) return;
        m_cmpKey = m_hoverKey;
        m_cmpSerial = m_buildSerial;
        if (m_hoverKey & kNodeKey)
            m_cmpId = m_worker.Send({{"cmd", "node"}, {"node", static_cast<int>(m_hoverKey & 0xFFFF)}}, 10000);
        else
            m_cmpId = m_worker.Send({{"cmd", "item"}, {"fact", m_cmpFact}, {"sets", m_hoverSet}}, 10000);
    }

    // The weapon set weapons are compared against: the setting's, else the game's active one (set I when unread).
    int ActiveWeaponSet() {
        if (m_weaponSetMode) return m_weaponSetMode;
        const auto live = Live();
        return live && live->weaponSet == 2 ? 2 : 1;
    }

    // A passive node's element is about square (127x108); the experience bar R3 opens (407x18) also reads as one.
    static bool PassiveShaped(const HoverRect& e) {
        return e.ok && e.w > 0 && e.h >= 30 && e.w <= e.h * 2.5f && e.h <= e.w * 2.5f;
    }

    const nlohmann::json* HoverAnswer() const {
        if ((!m_hover.entity && !m_hover.node) || !m_hoverKey) return nullptr;
        const auto it = m_cmpCache.find(m_hoverKey);
        return it == m_cmpCache.end() ? nullptr : &it->second;
    }

    // Which section a compare line belongs to: 0 Attack, 1 Defences, 2 Stats (by PoB's stat label).
    static int StatGroup(const std::string& t) {
        auto has = [&](const char* k) { return t.find(k) != std::string::npos; };
        if (has("Movement Speed") || has("Cost") || has("Proj. Speed")) return 2;   // costs and speeds, not defences/attack
        for (const char* k : {"Life", "Energy Shield", "Armour", "Evasion", "Evade", "Dodge", "Resist", "Res. Over", "Max Hit",
                              "Hit Pool", "Block", "Ward", "Deflect", "Ailment", "Stun", "Avoid", "Damage Taken", "Reduction",
                              "Suppress", "Guard", "guard", "Net Recovery", "Degen"})
            if (has(k)) return 1;
        for (const char* k : {"DPS", "Damage", "Attack Rate", "Cast Rate", "Crit", "Accuracy", "Speed", "Penetrat",
                              "Hit Chance", "Impale", "Bleed", "Poison", "Ignite", "Shock", "Chill", "Freeze"})
            if (has(k)) return 0;
        return 2;
    }
    // Header lines (no tone) always show; a stat line shows when its group is on.
    bool LineShown(const std::string& text, const std::string& tone) const {
        if (tone.empty()) return true;
        const int g = StatGroup(text);
        return g == 0 ? m_showOffence : g == 1 ? m_showDefence : m_showOther;
    }

    // Opens the window beside the game's tooltip: on the preferred side when there is room, else the other side,
    // else the side with more room; kept on screen vertically. False (nothing to End) until the tooltip is known.
    bool BeginBesideTooltip() {
        if (!m_hover.tooltip.ok) return false;
        const HoverRect& tip = m_hover.tooltip;
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        const float gap = ImGui::GetFontSize() * 0.4f;
        const float roomLeft = tip.x - gap, roomRight = vp->Size.x - (tip.x + tip.w) - gap;
        const float first = m_side == 0 ? roomLeft : roomRight, second = m_side == 0 ? roomRight : roomLeft;
        const bool preferred = first >= m_cmpWidth || (second < m_cmpWidth && first >= second);
        const bool left = (m_side == 0) == preferred;
        ImVec2 pos(vp->Pos.x + (left ? tip.x - gap : tip.x + tip.w + gap), vp->Pos.y + tip.y);
        const ImVec2 pivot(left ? 1.0f : 0.0f, 0.0f);
        pos.y = std::max(vp->Pos.y, std::min(pos.y, vp->Pos.y + vp->Size.y - m_cmpHeight));
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
        ImGui::SetNextWindowBgAlpha(0.94f);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                       ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                       ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings;
        const bool open = ImGui::Begin("##LootCompareHover", nullptr, flags);
        if (open) ImGui::SetWindowFontScale(m_fontScale);
        return true;   // Begin always needs its End
    }
    void EndBesideTooltip() {
        m_cmpWidth = ImGui::GetWindowWidth();
        m_cmpHeight = ImGui::GetWindowHeight();
        ImGui::End();
    }

    // What the window says while there is no answer yet for an item or passive it would compare.
    std::string PendingText() const {
        switch (m_worker.GetState()) {
        case WorkerHost::State::Starting: return "Path of Building is starting...";
        case WorkerHost::State::Stopped:
        case WorkerHost::State::Failed: return "Path of Building is not running (see Loot Compare's settings).";
        default: break;
        }
        if (!BuildReady()) {
            if (!m_lastBuild.is_null() && !m_lastBuild.value("ok", true))
                return "Your character could not be read: " + m_lastBuild.value("error", std::string("?"));
            return "Reading your character...";
        }
        if (std::chrono::steady_clock::now() - m_hoverStart < std::chrono::milliseconds(200)) return {};   // no flicker
        return "Comparing...";
    }

    // One compare line in columns (see the worker's annotate): PoB's stat name, the change, its label and a note.
    struct CmpRow { std::string text, tone, stat, value, label, note; };
    struct StatIcon { const char* icon; ImVec4 col; };

    // The small icon before a stat line, by PoB's stat name (the label when the worker sent none); none for the rest.
    static StatIcon IconFor(const std::string& stat, const std::string& label) {
        const std::string& k = stat.empty() ? label : stat;
        auto starts = [&](const char* p) { return k.rfind(p, 0) == 0; };
        auto has = [&](const char* p) { return k.find(p) != std::string::npos; };
        if (starts("Fire")) return {ICON_FA_FIRE, ImVec4(1.0f, 0.45f, 0.2f, 1.0f)};
        if (starts("Cold")) return {ICON_FA_SNOWFLAKE, ImVec4(0.45f, 0.75f, 1.0f, 1.0f)};
        if (starts("Lightning")) return {ICON_FA_BOLT, ImVec4(1.0f, 0.88f, 0.3f, 1.0f)};
        if (starts("Chaos")) return {ICON_FA_SKULL, ImVec4(0.8f, 0.45f, 0.95f, 1.0f)};
        if (starts("Physical")) return {ICON_FA_HAND_FIST, ImVec4(0.8f, 0.75f, 0.65f, 1.0f)};
        const ImVec4 coin(0.95f, 0.8f, 0.35f, 1.0f), timing(0.8f, 0.8f, 0.8f, 1.0f), proj(0.85f, 0.85f, 0.7f, 1.0f);
        if (has("Cost") && (starts("ES") || starts("Ward") || starts("Rage") || starts("Soul") || starts("Energy Shield") ||
                            starts("Runic Ward")))
            return {ICON_FA_COINS, coin};
        if (has("MovementSpeed") || has("Movement Speed")) return {ICON_FA_SHOE_PRINTS, ImVec4(0.8f, 0.8f, 0.8f, 1.0f)};
        if (has("Evade")) return {ICON_FA_WIND, ImVec4(0.5f, 0.9f, 0.55f, 1.0f)};
        if (has("Deflect")) return {ICON_FA_ARROWS_TO_CIRCLE, ImVec4(0.75f, 0.85f, 0.95f, 1.0f)};
        if (has("Suppression") || has("Dodge")) return {ICON_FA_PERSON_FALLING_BURST, ImVec4(0.75f, 0.85f, 0.95f, 1.0f)};
        if (has("Ward")) return {ICON_FA_GEM, ImVec4(0.95f, 0.85f, 0.5f, 1.0f)};
        if (has("Guard")) return {ICON_FA_SHIELD_HALVED, ImVec4(0.95f, 0.95f, 0.95f, 1.0f)};
        if (has("NetRegen") || has("Degen") || has("Net Recovery")) return {ICON_FA_HEART_PULSE, ImVec4(0.95f, 0.4f, 0.45f, 1.0f)};
        if (!has("Seal") && !starts("Soul")) {
            if (has("Time")) return {ICON_FA_STOPWATCH, timing};
            if (has("Cooldown")) return {ICON_FA_ARROW_ROTATE_RIGHT, timing};
            if (has("Duration") && !has("Leech")) return {ICON_FA_HOURGLASS_HALF, timing};
        }
        if (has("ProjectileCount") || has("Projectile Count") || has("Fork") || has("Split")) return {ICON_FA_ARROWS_SPLIT_UP_AND_LEFT, proj};
        if (has("Pierce")) return {ICON_FA_ARROW_RIGHT_TO_BRACKET, proj};
        if (has("Chain")) return {ICON_FA_LINK, proj};
        if (has("ProjectileSpeed") || has("Proj. Speed")) return {ICON_FA_ARROW_TREND_UP, proj};
        if (has("Radius")) return {ICON_FA_EXPAND, proj};
        if (starts("Rage")) return {ICON_FA_FIRE_FLAME_CURVED, ImVec4(0.8f, 0.2f, 0.15f, 1.0f)};
        if (has("MinionLimit") || has("Minion Limit")) return {ICON_FA_USERS, ImVec4(0.75f, 0.75f, 0.9f, 1.0f)};
        if (has("AuraEffect") || has("CurseEffect") || has("Aura Effect") || has("Curse Effect"))
            return {ICON_FA_WAND_MAGIC_SPARKLES, ImVec4(0.8f, 0.6f, 1.0f, 1.0f)};
        if (starts("Loot") || has("Item Quantity") || has("Item Rarity")) return {ICON_FA_SACK_DOLLAR, coin};
        if (k == "Str" || k == "ReqStr" || has("Strength")) return {ICON_FA_DUMBBELL, ImVec4(0.95f, 0.45f, 0.4f, 1.0f)};
        if (k == "Dex" || k == "ReqDex" || has("Dexterity")) return {ICON_FA_PERSON_RUNNING, ImVec4(0.5f, 0.9f, 0.55f, 1.0f)};
        if (k == "Int" || k == "ReqInt" || has("Intelligence")) return {ICON_FA_BRAIN, ImVec4(0.45f, 0.65f, 1.0f, 1.0f)};
        if (has("EHP") || has("Hit Pool")) return {ICON_FA_SHIELD_HEART, ImVec4(0.9f, 0.9f, 0.9f, 1.0f)};
        if (has("EnergyShield") || has("Energy Shield")) return {ICON_FA_SHIELD_HALVED, ImVec4(0.4f, 0.85f, 1.0f, 1.0f)};
        if (has("Life")) return {ICON_FA_HEART, ImVec4(0.95f, 0.3f, 0.3f, 1.0f)};
        if (has("Mana")) return {ICON_FA_DROPLET, ImVec4(0.35f, 0.55f, 1.0f, 1.0f)};
        if (has("Spirit")) return {ICON_FA_STAR, ImVec4(0.9f, 0.85f, 0.6f, 1.0f)};
        if (has("Armour")) return {ICON_FA_SHIELD, ImVec4(0.8f, 0.7f, 0.55f, 1.0f)};
        if (has("Evasion")) return {ICON_FA_WIND, ImVec4(0.5f, 0.9f, 0.55f, 1.0f)};
        if (has("Block")) return {ICON_FA_SHIELD, ImVec4(0.75f, 0.75f, 0.75f, 1.0f)};
        if (has("Accuracy") || has("HitChance") || has("Hit Chance")) return {ICON_FA_BULLSEYE, ImVec4(1.0f, 0.6f, 0.3f, 1.0f)};
        if (has("DPS") || has("Damage") || has("Hit") || has("Dot") || k == "CombinedAvg")
            return {ICON_FA_BURST, ImVec4(1.0f, 0.6f, 0.3f, 1.0f)};
        if (has("Crit")) return {ICON_FA_CROSSHAIRS, ImVec4(1.0f, 0.6f, 0.3f, 1.0f)};
        if (k == "Speed" || has("Rate")) return {ICON_FA_GAUGE_HIGH, ImVec4(1.0f, 0.6f, 0.3f, 1.0f)};
        return {nullptr, ImVec4()};
    }

    // Stat lines rows[from, to) under the section headings, each section a table: icon | stat | change | note.
    // The change is right-aligned with an arrow for its direction, coloured by PoB's verdict (green better, red worse).
    void DrawStatSections(const std::vector<CmpRow>& rows, size_t from, size_t to, int block) const {
        static const char* kNames[3] = {ICON_FA_HAND_FIST "  Attack", ICON_FA_SHIELD_HALVED "  Defences", ICON_FA_CHART_SIMPLE "  Stats"};
        static const ImVec4 kCols[3] = {ImVec4(1.0f, 0.62f, 0.32f, 1.0f), ImVec4(0.45f, 0.72f, 1.0f, 1.0f), ImVec4(0.8f, 0.8f, 0.8f, 1.0f)};
        const ImVec4 pos4(0.2f, 1.0f, 0.47f, 1.0f), neg4(0.87f, 0.0f, 0.13f, 1.0f), grey(0.62f, 0.62f, 0.62f, 1.0f);
        const float indent = ImGui::GetFontSize() * 0.6f;
        for (int g = 0; g < 3; ++g) {
            bool anyRow = false;
            for (size_t i = from; i < to && !anyRow; ++i) anyRow = StatGroup(rows[i].label) == g && LineShown(rows[i].label, rows[i].tone);
            if (!anyRow) continue;
            ImGui::Spacing();
            ImGui::TextColored(kCols[g], "%s", kNames[g]);
            ImGui::Indent(indent);
            ImGui::PushID(block * 3 + g);
            if (ImGui::BeginTable("##rows", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings,
                                  ImVec2(0, 0))) {
                for (size_t i = from; i < to; ++i) {
                    const CmpRow& r = rows[i];
                    if (StatGroup(r.label) != g || !LineShown(r.label, r.tone)) continue;
                    const ImVec4 col = r.tone == "+" ? pos4 : r.tone == "-" ? neg4 : grey;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    const StatIcon ic = IconFor(r.stat, r.label);
                    if (ic.icon) ImGui::TextColored(ic.col, "%s", ic.icon);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(r.label.c_str());
                    ImGui::TableSetColumnIndex(2);
                    if (!r.value.empty()) {
                        const std::string v = std::string(r.value[0] == '-' ? ICON_FA_CARET_DOWN : ICON_FA_CARET_UP) + " " + r.value;
                        const float w = ImGui::CalcTextSize(v.c_str()).x, avail = ImGui::GetContentRegionAvail().x;
                        if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
                        ImGui::TextColored(col, "%s", v.c_str());
                    }
                    ImGui::TableSetColumnIndex(3);
                    if (!r.note.empty()) ImGui::TextColored(grey, "%s", ArrowNote(r.note).c_str());
                }
                ImGui::EndTable();
            }
            ImGui::PopID();
            ImGui::Unindent(indent);
        }
    }
    // "(replacing <item>)" with the item's name in gold, like the game's unique and rare names.
    static void DrawReplacing(const std::string& name) {
        const ImVec4 grey(0.62f, 0.62f, 0.62f, 1.0f), gold(0xFC / 255.0f, 0xDF / 255.0f, 0x54 / 255.0f, 1.0f);
        ImGui::TextColored(grey, "(replacing");
        ImGui::SameLine();
        ImGui::TextColored(gold, "%s", name.c_str());
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(grey, ")");
    }
    // The worker writes "(44% -> 74%)"; the window shows an arrow icon in place of "->".
    static std::string ArrowNote(std::string s) {
        for (size_t p; (p = s.find("->")) != std::string::npos;) s.replace(p, 2, ICON_FA_ARROW_RIGHT_LONG);
        return s;
    }

    // The compare window beside the game's tooltip, in PoB's colours.
    void DrawCompareWindow() {
        if (!m_showCompare || !m_hoverKey) return;
        const ImVec4 pos4(0.2f, 1.0f, 0.47f, 1.0f), neg4(0.87f, 0.0f, 0.13f, 1.0f);
        const ImVec4 grey(0.62f, 0.62f, 0.62f, 1.0f), white(1.0f, 1.0f, 1.0f, 1.0f);
        const nlohmann::json* a = HoverAnswer();
        if (a && !a->value("ok", false)) return;   // PoB could not compare it (unknown base or node): the card says why
        if (!a) {
            const std::string text = PendingText();
            if (text.empty() || !BeginBesideTooltip()) return;
            ImGui::TextColored(white, "%s", m_hoverName.c_str());
            ImGui::TextColored(grey, "%s", text.c_str());
            EndBesideTooltip();
            return;
        }
        const auto& slots = ArrayOr(*a, "slots");
        const bool isNode = a->contains("mode");   // the node command's answer: lines of its own
        bool any = isNode && !ArrayOr(*a, "lines").empty();
        for (const auto& sl : slots)
            if (sl.value("count", 0) > 0 || !sl.value("replacing", "").empty()) any = true;
        if (!any) return;   // a flask or charm, or no slot shows a change for an empty slot
        if (!BeginBesideTooltip()) return;

        auto str = [](const nlohmann::json& arr, size_t i) {
            return (i < arr.size() && arr[i].is_string()) ? arr[i].get<std::string>() : std::string();
        };
        // One answer's lines in blocks: each block's header lines (white, notes grey), then its stat lines in the
        // sections Attack / Defences / Stats, as a table: icon, stat, change, note. A new header after stat lines
        // (PoB's "Player:" after "Minion:", a passive's path) starts a new block. With no stat line shown, the
        // headers and "No change to the shown stats".
        auto drawLines = [&](const nlohmann::json& a2, const char* id) {
            const auto& lines = ArrayOr(a2, "lines");
            const auto& tones = ArrayOr(a2, "tones");
            const auto& stats = ArrayOr(a2, "stats");
            const auto& values = ArrayOr(a2, "values");
            const auto& labels = ArrayOr(a2, "labels");
            const auto& notes = ArrayOr(a2, "notes");
            std::vector<CmpRow> rows;
            rows.reserve(lines.size());
            for (size_t i = 0; i < lines.size(); ++i) {
                CmpRow r{str(lines, i), str(tones, i), str(stats, i), str(values, i), str(labels, i), str(notes, i)};
                if (r.label.empty()) r.label = r.text;   // a worker without the columns: the whole line as the stat
                rows.push_back(std::move(r));
            }
            bool stat = false;
            for (const auto& r : rows)
                if (!r.tone.empty() && LineShown(r.label, r.tone)) stat = true;
            ImGui::PushID(id);
            size_t i = 0;
            int block = 0;
            while (i < rows.size()) {
                for (; i < rows.size() && rows[i].tone.empty(); ++i) {
                    const std::string& t = rows[i].text;
                    if (t.rfind("(replacing ", 0) == 0 && t.size() > 12 && t.back() == ')')
                        DrawReplacing(t.substr(11, t.size() - 12));
                    else
                        ImGui::TextColored(t.rfind("(", 0) == 0 ? grey : white, "%s", t.c_str());
                }
                const size_t from = i;
                while (i < rows.size() && !rows[i].tone.empty()) ++i;
                if (from < i) DrawStatSections(rows, from, i, block++);
            }
            ImGui::PopID();
            if (!stat) ImGui::TextColored(grey, "No change to the shown stats");
        };
        bool first = true;
        if (isNode) {
            ImGui::TextColored(white, "%s", a->value("name", "").c_str());
            drawLines(*a, "node");
            first = false;
        }
        for (const auto& sl : slots) {
            const int count = sl.value("count", 0);
            const bool replacing = !sl.value("replacing", "").empty();
            if (count == 0 && !replacing) continue;
            if (!first) {   // a line between the slots (two rings, two weapons): reads as two windows
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                ImGui::Separator();
                ImGui::PopStyleColor();
                ImGui::Spacing();
            }
            first = false;
            if (count == 0) {
                ImGui::TextColored(white, "Equipping this item in %s:", sl.value("label", sl.value("slot", "")).c_str());
                DrawReplacing(sl.value("replacing", ""));
                ImGui::TextColored(grey, "No change to the shown stats");
                continue;
            }
            drawLines(sl, sl.value("slot", "").c_str());
        }
        const auto& skipped = ArrayOr(*a, "skipped");
        if (!skipped.empty())
            ImGui::TextColored(grey, "%zu mod%s PoB does not know left out", skipped.size(), skipped.size() == 1 ? "" : "s");
        EndBesideTooltip();
    }

    void DrawCompareCard(const PluginUi::Palette& pal) {
        using namespace PluginUi;
        BeginCard("##lcCompare");
        Heading(ICON_FA_SCALE_BALANCED, "Item and passive compare",
                "When the game shows an item's or a passive's tooltip (mouse hover or the controller's focus), a small window beside it "
                "lists what equipping the item (per slot it fits) or allocating the passive would change, as Path of Building computes it for your "
                "live character. Items on the ground are left out (drops are almost always unidentified).");
        if (ImGui::Checkbox("Show the compare window beside item and passive tooltips", &m_showCompare)) SaveSettings();

        const LabelColumn col({"Campaign", "Weapon set", "Stats", "Side", "Text size", "Toggle key"});
        {
            static const char* kPenalties[] = {"Act 1 (0%)", "Act 2 (-10%)", "Act 3 (-20%)", "Act 4 (-30%)",
                                               "Act 5 (-40%)", "Act 6 (-50%)", "Endgame (-60%)"};
            int idx = -m_resPenalty / 10;
            col.Row("Campaign");
            if (Combo("##lcAct", idx, kPenalties, IM_ARRAYSIZE(kPenalties))) {
                m_resPenalty = -10 * idx;
                SaveSettings();
                RequestRebuild();
            }
            Tip("Where you are in the campaign: it sets the elemental resistance penalty. The game does not expose it, "
                "so set it here; PoB's resistances are only right with the right value.");
            const auto live = Live();
            const int seen = live ? live->weaponSet : 0;
            const std::string autoText = seen == 2 ? "Active set (II now)" : seen == 1 ? "Active set (I now)" : "Active set (not read: I)";
            const char* kSets[] = {autoText.c_str(), "Always set I", "Always set II"};
            col.Row("Weapon set");
            if (Combo("##lcSet", m_weaponSetMode, kSets, 3)) SaveSettings();
            Tip("The weapon set a weapon is compared against: the one the game has active, or a fixed one. Set II's "
                "lines use your main skill when it can use set II's weapons, else set II's best skill (the window "
                "names it)."); 
        }
        col.RowNoWidth("Sections");
        bool changed = Check("Attack", "lcOff", &m_showOffence, "Damage, DPS, attack and cast rate, critical hits, accuracy.");
        ImGui::SameLine();
        changed |= Check("Defences", "lcDef", &m_showDefence, "Life, energy shield, armour, evasion, resistances, max hit, block.");
        ImGui::SameLine();
        changed |= Check("Stats", "lcOther", &m_showOther, "Attributes, mana, spirit, movement speed and the rest.");
        col.Row("Side");
        changed |= Combo("##lcSide", m_side, {"Left of the tooltip", "Right of the tooltip"});
        Tip("The side tried first; the window moves to the other side when there is no room.");
        changed |= SliderFloatRow(col, "Text size", "##lcFont", &m_fontScale, 0.7f, 1.6f, "%.1fx");
        col.RowNoWidth("Toggle key");
        changed |= HotkeyCapture("##lcToggle", &m_toggleVk, "A key that shows or hides the compare window while the game is in front.");
        if (changed) SaveSettings();

        if (m_showCompare) {
            const bool mgr = m_hoverReader && (m_hoverReader->ManagerFound() || m_hoverReader->SdkActive());
            if (!mgr) ImGui::TextColored(pal.Warning, "The game's UI manager was not found (not in game?).");
            else if (!m_hover.entity && !m_hover.node) ImGui::TextDisabled("No item or passive tooltip shows%s.", m_hover.gamepad ? " (controller UI)" : "");
            else {
                ImGui::TextDisabled("Tooltip: %s%s%s%s", m_hoverName.c_str(), m_hoverEquipped ? " (equipped)" : "",
                                    m_hoverOnGround ? " (on the ground: not compared)" : "",
                                    m_hover.tooltip.ok ? "" : " (tooltip position unknown)");
                if (const nlohmann::json* a = HoverAnswer()) {
                    if (!a->value("ok", false)) ImGui::TextColored(pal.Warning, "PoB: %s", a->value("error", "?").c_str());
                    else if (a->contains("note")) ImGui::TextDisabled("%s", a->value("note", "").c_str());
                    else ImGui::TextDisabled("Answered in %s ms", Number(*a, "ms", 1).c_str());
                } else if (m_hoverKey) {
                    ImGui::TextDisabled("%s", PendingText().c_str());
                }
            }
        }
        EndCard();
    }

    void DrawCharacterCard(const PluginUi::Palette& pal) {
        using namespace PluginUi;
        BeginCard("##lcLive");
        Heading(ICON_FA_USER, "Character",
                "Your passive tree, gear and skill gems are read from the game once a second and rebuilt in Path of "
                "Building when they change. PoB's numbers sit next to the game's own: they should match closely "
                "(PoB has no buffs, charges or enemy settings here).");
        const auto snap = Live();
        if (!snap) ImGui::TextDisabled("Reading...");
        else if (!snap->valid) ImGui::TextColored(pal.Warning, "Not read: %s", snap->problem.c_str());

        if (m_buildId) {
            ImGui::TextDisabled("Building in PoB...");
        } else if (!m_lastBuild.is_null() && !m_lastBuild.value("ok", false)) {
            ImGui::TextColored(pal.Error, "PoB build failed: %s", m_lastBuild.value("error", "?").c_str());
        } else if (!m_lastBuild.is_null()) {
            const auto& s = m_lastBuild["summary"];
            const auto& b = m_buildSnap;
            std::string who = m_lastBuild.value("ascendancy", "");
            if (who.empty()) who = m_lastBuild.value("className", "");
            ImGui::Text("Level %d %s, main skill %s%s", b ? b->level : 0, who.c_str(),
                        s.value("mainSkill", "").c_str(), m_lastBuild.value("mainFound", false) ? "" : " (PoB's highest DPS)");

            // PoB against the game: life, energy shield, mana and the main skill's DPS.
            const std::string mainId = s.value("mainSkillId", "");
            double gameDps = 0;
            if (b)
                for (const auto& sk : b->skills)
                    if (!sk.averageHit && sk.name == mainId) gameDps = sk.dps;
            const std::string dpsLabel = s.value("mainSkill", "Main skill") + " DPS";
            if (ImGui::BeginTable("##check", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("");
                ImGui::TableSetupColumn("PoB");
                ImGui::TableSetupColumn("Game");
                ImGui::TableSetupColumn("Diff");
                ImGui::TableHeadersRow();
                CheckRow("Life", s, "life", b ? b->life : 0, 0, pal);
                CheckRow("Energy Shield", s, "es", b ? b->es : 0, 0, pal);
                CheckRow("Mana", s, "mana", b ? b->mana : 0, 0, pal);
                CheckRow(dpsLabel.c_str(), s, "dps", gameDps, 1, pal);
                ImGui::EndTable();
            }

            // What PoB could not take over, as counts; the lists on demand.
            const auto& r = m_lastBuild["report"];
            const auto& skipped = ArrayOr(r, "skipped");
            const auto& approx = ArrayOr(r, "approx");
            const auto& unknown = ArrayOr(r, "unknownGems");
            const auto& unsupported = ArrayOr(r, "unsupported");
            std::string counts;
            auto count = [&](const char* name, size_t n) {
                if (n) counts += (counts.empty() ? "" : "   ") + std::string(name) + " " + std::to_string(n);
            };
            count("Unknown mods", skipped.size());
            count("Approximate values", approx.size());
            count("Unknown gems", unknown.size());
            count("Unknown passive lines", unsupported.size());
            if (counts.empty()) ImGui::TextColored(pal.Success, "PoB took over every mod, gem and passive line.");
            else ImGui::TextColored(pal.Warning, "%s", counts.c_str());

            if (ImGui::TreeNode("Details###lcLiveDetails")) {
                if (snap && snap->valid)
                    ImGui::TextDisabled("%zu passives, %zu items, %zu skill gems, read in %.1f ms%s; built in PoB in %s ms",
                                        snap->nodes.size(), snap->items.size(), snap->gems.size(), snap->readMs,
                                        snap->gamepadRoot ? " (controller UI)" : "", Number(m_lastBuild, "ms").c_str());
                if (snap && snap->valid && !snap->sources.empty()) ImGui::TextDisabled("Read from: %s", snap->sources.c_str());
                ImGui::TextDisabled("Resistances in PoB: %s / %s / %s / %s   Evasion %s   Spirit %s",
                                    Number(s, "fire").c_str(), Number(s, "cold").c_str(), Number(s, "lightning").c_str(),
                                    Number(s, "chaos").c_str(), Number(s, "evasion").c_str(), Number(s, "spirit").c_str());
                auto list = [&](const char* title, const nlohmann::json& a, const char* tip) {
                    if (a.empty()) return;
                    ImGui::TextColored(pal.Warning, "%s (%zu)", title, a.size());
                    Tip(tip);
                    for (const auto& x : a) ImGui::TextDisabled("    %s", x.is_string() ? x.get<std::string>().c_str() : "?");
                };
                list("Mods PoB does not know", skipped,
                     "Left out of the build: Path of Building has no text for these mod ids (often a skill a unique grants).");
                list("Values written approximately", approx,
                     "The game's value fits none of PoB's ranges for this mod; the nearest value in range was used.");
                list("Gems PoB does not know", unknown, "Left out of the build.");
                list("Passive lines PoB cannot read", unsupported,
                     "Path of Building leaves these out. The game applies them while their condition holds, so its "
                     "numbers can be higher than PoB's.");
                ImGui::TreePop();
            }
        }
        if (ImGui::Button(ICON_FA_ROTATE " Rebuild now")) RequestRebuild();
        Tip("Sends the character to Path of Building again, also when nothing changed.");
        EndCard();
    }

    // Skills: PoB's DPS per weapon set next to the game's, and the main skill (the game's or one the player picks).
    void DrawSkillsCard(const PluginUi::Palette& pal) {
        using namespace PluginUi;
        BeginCard("##lcSkills");
        Heading(ICON_FA_BOLT, "Skills",
                "Path of Building's DPS of each skill as the main skill, on each weapon set it can use. The main skill "
                "is the one whose numbers the compare window shows: by default the one on the game's character sheet.");
        const auto& skills = ArrayOr(m_lastBuild, "skills");
        if (m_lastBuild.is_null() || !m_lastBuild.value("ok", false) || skills.empty()) {
            ImGui::TextDisabled("Waiting for the character's build.");
            EndCard();
            return;
        }
        const auto& s = m_lastBuild["summary"];
        const std::string mainId = s.value("mainSkillId", "");
        const auto& b = m_buildSnap;

        // The main skill: the game's (sticky: the last skill its sheet showed) or a pinned one.
        std::string current = "The game's (" + s.value("mainSkill", "?") + ")";
        if (!m_pinnedSkill.empty())
            for (const auto& ps : skills)
                if (ps.value("skillId", "") == m_pinnedSkill) current = ps.value("name", m_pinnedSkill);
        const LabelColumn col({"Main skill"});
        col.Row("Main skill");
        if (ImGui::BeginCombo("##lcMain", current.c_str())) {
            if (ImGui::Selectable("The game's (the skill on its character sheet)", m_pinnedSkill.empty())) SetPinnedSkill("");
            for (const auto& ps : skills) {
                const std::string id = ps.value("skillId", "");
                if (id.empty()) continue;
                const std::string label = ps.value("name", id) + "###" + id;
                if (ImGui::Selectable(label.c_str(), id == m_pinnedSkill)) SetPinnedSkill(id);
            }
            ImGui::EndCombo();
        }
        Tip("The skill whose DPS the compare window shows. The game's: the skill its character sheet shows "
            "(kept when the sheet shows none).");

        bool sets = false;
        for (const auto& ps : skills) if (ps.contains("set2") || ps.contains("set1")) sets = true;
        if (ImGui::BeginTable("##skills", sets ? 4 : 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("Skill");
            if (sets) {
                ImGui::TableSetupColumn("DPS set I");
                ImGui::TableSetupColumn("DPS set II");
            } else {
                ImGui::TableSetupColumn("DPS");
            }
            ImGui::TableSetupColumn("Game");
            ImGui::TableHeadersRow();
            for (const auto& ps : skills) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const bool isMain = ps.value("skillId", "") == mainId;
                if (isMain) ImGui::TextColored(pal.Accent, "%s *", ps.value("name", "?").c_str());
                else ImGui::TextUnformatted(ps.value("name", "?").c_str());
                auto num = [&](const char* key) {
                    ImGui::TableNextColumn();
                    if (ps.contains(key) && ps[key].is_number()) ImGui::TextUnformatted(Fmt(ps[key].get<double>(), 1).c_str());
                    else ImGui::TextDisabled("-");
                };
                if (sets) { num("set1"); num("set2"); } else num("dps");
                ImGui::TableNextColumn();
                double game = 0;
                if (b) for (const auto& sk : b->skills) if (!sk.averageHit && sk.name == ps.value("skillId", "")) game = sk.dps;
                if (game > 0) ImGui::TextUnformatted(Fmt(game, 1).c_str());
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("* main skill.  \"-\": not usable with that set's weapons.  The game shows DPS only "
                            "for the skill on its character sheet.");
        EndCard();
    }

    void SetPinnedSkill(const std::string& id) {
        {
            std::lock_guard<std::mutex> lk(m_liveMx);
            m_pinnedSkill = id;
        }
        SaveSettings();
        RequestRebuild();
    }

    std::thread m_watch;
    std::mutex m_liveMx;
    std::condition_variable m_watchCv;
    std::atomic<bool> m_watchStop{false};
    std::shared_ptr<const CharacterSnapshot> m_live;   // m_liveMx
    uint64_t m_pendingHash = 0;                         // m_liveMx: a build to send
    uint64_t m_sentHash = 0;                            // m_liveMx: the build last sent
    int m_resPenalty = -60;                             // render thread only
    int m_weaponSetMode = 0;                            // weapons compared in: 0 both sets, 1 set I, 2 set II
    std::string m_pinnedSkill;                          // Phase 1.6: a skill the player pins (empty: the game's)
    bool m_workerWasReady = false;
    int m_buildId = 0;
    std::chrono::steady_clock::time_point m_buildSentAt{};
    std::shared_ptr<const CharacterSnapshot> m_buildSnap;
    nlohmann::json m_lastBuild;
    std::string m_liveNote;

    // Phase 2: hover compare (render thread only).
    std::unique_ptr<HoverReader> m_hoverReader;
    std::unique_ptr<CharacterReader> m_itemReader;
    bool m_showCompare = true;
    bool m_showOffence = true, m_showDefence = true, m_showOther = true;   // stat groups in the window
    int m_side = 0;                                     // 0 left of the tooltip first, 1 right first
    float m_fontScale = 1.0f;                           // the window's text size
    int m_toggleVk = 0;                                 // a key that shows / hides the window (0 none)
    bool m_toggleHeld = false;
    std::atomic<bool> m_useSdk{true};                   // POEFixer 438 reads (else own memory reads; setting ownReads)
    std::chrono::steady_clock::time_point m_lastScan{};  // last ScanEquipment
    std::string m_readsNote;                            // Diagnostics: Compare reads
    bool m_logHover = false;                            // per-hover diagnostics in the log (off by default)
    int m_tickFrame = -1;                               // ImGui frame of the last Tick
    bool m_testBuild = false;                           // the debug test build is in the calculator, not the live one
    uint64_t m_buildSerial = 0;                         // +1 per build answer: cached compares are for one build
    Hover m_hover;                                      // this frame's
    uint64_t m_hoverTarget = 0;                         // the item entity or kNodeKey | node m_hoverKey was made for
    uint64_t m_hoverKey = 0;                            // FNV of its facts: the cache key (an entity address can be reused)
    std::string m_hoverName;                            // for the settings card
    std::string m_hoverPath;                            // the item's metadata path (hover log)
    int m_hoverSet = -1;                                // the weapon set m_hoverKey was made for
    bool m_hoverEquipped = false;
    bool m_hoverOnGround = false;
    std::chrono::steady_clock::time_point m_hoverStart{};
    bool m_hoverLogged = true, m_mgrLogged = false;
    uint64_t m_lastOwner = 0;
    int m_hoverLogLines = 0;                       // a drop on the ground (left out: almost always unidentified)
    std::unordered_map<uint64_t, nlohmann::json> m_cmpCache;   // key -> the item command's answer
    int m_cmpId = 0;
    uint64_t m_cmpKey = 0, m_cmpSerial = 0;
    nlohmann::json m_cmpFact;                           // the hovered item's facts (sent when the worker is free)
    std::string m_cmpNote;
    float m_cmpWidth = 360.0f, m_cmpHeight = 200.0f;    // the window's last size (placement beside the tooltip)

    WorkerHost m_worker;
    std::unique_ptr<PobUpdater> m_updater;
    std::string m_workerTag;
    std::vector<CallResult> m_calls;
    std::string m_debugNote;
    int m_nodeId = 1499;
};

}  // namespace lc

extern "C" PLUGIN_API PluginSDK::Plugin* CreatePlugin() { return new lc::LootComparePlugin(); }
extern "C" PLUGIN_API void DestroyPlugin(PluginSDK::Plugin* plugin) { delete plugin; }

POEFIXER_PLUGIN_INFO(
    "LootCompare",
    "Loot Compare",
    "1.0.0",
    "ali-ee",
    "Shows how the hovered item or passive node would change your character, as Path of Building computes it.")
