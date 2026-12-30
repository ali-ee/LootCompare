#pragma once
// Loot Compare - reads the live character: passive tree, equipped gear (with mods, quality and runes), jewels,
// skill gems with their supports, and the game's own numbers to check PoB against.
//
// From POEFixer 438 each part comes from the SDK (Game.ReadCharacterBuild, Inventory.ReadSnapshot of the worn
// equipment, ReadItemMods with all values, ReadItemDetails, ReadSkillGems, Stats::ActiveWeaponSet). A part the host
// cannot give (an older host, or a read that failed) falls back to our own memory reads below, and
// SetUseSdk(false) forces them all (Diagnostics). The equipment snapshots need Inventory.ScanEquipment(), which the
// plugin asks for on the render thread once a second.
//
// Own reads: read only. Offsets are Build Planner's (PoE2 client 1.0.1.2.2):
//   UiRoot +0x310 (gamepad root +0x320) -> PSD; PSD +0x7918 -> passive object (self pointers +0x18 / +0x20);
//   object +0x1C8 allocated u32 (low16 graph id, byte 2 weapon set), +0x1F8 attribute choices u32 (low16 node,
//   high16 option), +0x240 jewel sockets (stride 0x18, u16 graph id at +0x10), +0x2E8 level, +0x1BA class byte.
//   InventoryStruct +0x170 cell vector (item struct: +0 entity, +8 x/y start, +0x10 x/y end).
//   Components by name: entity +0x08 details, +0x28 lookup, +0x28 buckets {char*, i32}; entity +0x10 pointers.
//   Quality +0x18; SkillGem +0x24 level; Sockets +0x08 owner, +0x30 six entities, +0x60 vector<u8> count.
//
// Any thread: one Read() is a few hundred host reads (~1-3 ms). Every value is checked; a failed check
// gives valid == false and a reason, never a partial character.

#include "../../../POEFixer/plugin_sdk/PluginSDK.h"

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace lc {

struct ModFact {
    std::string id;
    std::vector<double> v;     // the rolled raw values in stat order (all of them from host 438, else two)
};

struct ItemFact {
    std::string slot;          // PoB slot name; empty for a jewel
    int jewelIndex = -1;       // PassiveJewels1 slot x (jewels only)
    std::string path, base, name;
    int rarity = 0, ilvl = 0, quality = 0, sockets = 0;
    bool corrupted = false;
    std::vector<std::string> runes;
    std::vector<ModFact> implicits, explicits, enchants;
    uint64_t entity = 0;       // the game's item entity (not sent)

    // One entry of the character command's "items" (also the item command's "fact").
    nlohmann::json ToJson() const;
};

struct GemFact {
    std::string path, name;
    int level = 1, quality = 0;
    std::vector<GemFact> supports;
};

struct GameSkill {
    std::string name;
    double dps = 0;            // stat 691 / 100, or the average hit (1964) when the skill shows no DPS
    bool averageHit = false;
};

struct CharacterSnapshot {
    bool valid = false;
    std::string problem;       // why not valid
    int level = 0, classId = -1, ascendancy = 0;
    bool gamepadRoot = false;
    std::vector<std::pair<int, int>> nodes;        // graph id, weapon set 0..3
    std::vector<std::pair<int, int>> attributes;   // node, option graph id
    std::vector<int> jewelSockets;
    std::vector<ItemFact> items;
    std::vector<GemFact> gems;
    // The game's own numbers (not sent to PoB: they check it).
    int life = 0, mana = 0, es = 0;
    std::vector<GameSkill> skills;
    std::string mainSkill;     // the skill with the highest game DPS ("" none shown)
    int weaponSet = 0;         // the game's active weapon set, 1 or 2 (0 not read). Not sent with the build:
                               // the game swaps sets with the skill used; only the compare follows it.
    double readMs = 0;
    std::string sources;       // where each part came from ("tree SDK, gear SDK, ..."), for the settings page

    // The "char" table of the worker's character command (lib/character.lua).
    nlohmann::json ToJson() const;
    // A hash of everything ToJson sends: a new value means "rebuild".
    uint64_t BuildHash() const;
};

class CharacterReader {
public:
    explicit CharacterReader(const PluginSDK::Context* ctx) : m_ctx(ctx) {}
    void SetUseSdk(bool on) { m_useSdk = on; }
    CharacterSnapshot Read();
    // One item entity's facts (base, rarity, mods by id, quality, runes): any item, equipped or not.
    ItemFact ReadItem(uint64_t entity) const;

private:
    template <typename T>
    bool Get(uint64_t a, T& out) const;
    uint64_t Ptr(uint64_t a) const;
    bool ReadTree(CharacterSnapshot& s, std::string& why);
    bool ReadTreeSdk(CharacterSnapshot& s) const;
    bool ReadGemsSdk(CharacterSnapshot& s) const;
    struct Cell { uint64_t entity; int x, y; };
    std::vector<Cell> Cells(int hostInventoryId) const;
    std::vector<Cell> Worn(int hostInventoryId, bool& fromSdk) const;
    uint64_t Component(uint64_t entity, const char* name) const;
    int QualityOf(uint64_t entity) const;
    int GemLevelOf(uint64_t entity) const;
    std::vector<uint64_t> SocketedOf(uint64_t entity, int* count) const;
    GemFact ReadGem(uint64_t entity, bool withSupports) const;
    void ReadGame(CharacterSnapshot& s) const;

    const PluginSDK::Context* m_ctx;
    bool m_useSdk = true;
};

}  // namespace lc
