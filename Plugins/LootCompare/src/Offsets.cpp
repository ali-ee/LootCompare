// Loot Compare - Offsets: the offset table and data\offsets.json. See Offsets.h.

#include "Offsets.h"

#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace lc {

namespace {
Offsets g_offsets;
}

const Offsets& Off() { return g_offsets; }

std::string LoadOffsets(const std::filesystem::path& file) {
    g_offsets = Offsets{};
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) {
        nlohmann::ordered_json j;
        j["_about"] = "Loot Compare memory offsets (PoE2 client 1.0.1.2.2). Edit only after a game patch; delete the "
                      "file to get the defaults back.";
        char hex[16];
#define LC_WRITE(name, def, group, what)                              \
    snprintf(hex, sizeof(hex), "0x%X", static_cast<unsigned>(def)); \
    j[group][#name] = hex;
        LC_OFFSETS(LC_WRITE)
#undef LC_WRITE
        std::filesystem::create_directories(file.parent_path(), ec);
        std::ofstream(file, std::ios::binary) << j.dump(2);
        return "offsets: defaults (wrote " + file.filename().string() + ")";
    }
    nlohmann::json j;
    try {
        std::ifstream f(file, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        j = nlohmann::json::parse(ss.str());
    } catch (const std::exception& e) {
        return std::string("offsets: ") + file.filename().string() + " ignored, defaults used (" + e.what() + ")";
    }
    int fromFile = 0, changed = 0;
    std::string bad;
    auto read = [&](const char* group, const char* name, uint32_t& field, uint32_t def) {
        if (!j.contains(group) || !j[group].is_object() || !j[group].contains(name)) return;
        const auto& v = j[group][name];
        uint64_t value = 0;
        bool ok = false;
        if (v.is_number_unsigned() || v.is_number_integer()) {
            value = v.get<uint64_t>();
            ok = true;
        } else if (v.is_string()) {
            try {
                size_t used = 0;
                const std::string s = v.get<std::string>();
                value = std::stoull(s, &used, 0);
                ok = used == s.size();
            } catch (...) {
            }
        }
        if (!ok || value > 0xFFFFFFull) {
            bad += std::string(bad.empty() ? "" : ", ") + name;
            return;
        }
        field = static_cast<uint32_t>(value);
        ++fromFile;
        if (field != def) ++changed;
    };
#define LC_READ(name, def, group, what) read(group, #name, g_offsets.name, def);
    LC_OFFSETS(LC_READ)
#undef LC_READ
    std::string line = "offsets: " + std::to_string(fromFile) + " from " + file.filename().string() + ", " +
                       std::to_string(changed) + " differ from the defaults";
    if (!bad.empty()) line += "; unreadable (defaults kept): " + bad;
    return line;
}

}  // namespace lc
