// Loot Compare - CharacterReader: the live character from game memory. See CharacterReader.h.

#include "CharacterReader.h"
#include "Offsets.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace lc {

namespace {

// Build Planner's offsets, PoE2 client 1.0.1.2.2.
constexpr uint32_t kObjBlock = 0x300;


constexpr size_t kMaxNodes = 400;

// Host inventory ids (Inventories.dat names are PoE1 legacy) -> PoB slots.
struct InvSlot {
    int id;
    const char* slot;
};
constexpr InvSlot kEquipment[] = {
    {2, "Body Armour"}, {3, "Weapon 1"}, {4, "Weapon 2"}, {5, "Helmet"},   {6, "Amulet"},
    {7, "Ring 1"},      {8, "Ring 2"},   {9, "Gloves"},   {10, "Boots"},   {11, "Belt"},
    {15, "Weapon 1 Swap"}, {16, "Weapon 2 Swap"},
};
constexpr int kInvFlasks = 12;            // x 0..1 flasks, 2..4 charms
constexpr int kInvJewels = 24;            // PassiveJewels1
constexpr int kInvSkillGems = 47;         // HeistNpcEquipment2 = SkillSlots1
constexpr int kInvAscendancySkills = 96;  // Prospero's Coins

// Skill stats (SDK: Stats.dat row + 1 on PoE2 1.0).

bool Plausible(uint64_t p) { return p >= 0x10000ull && p < 0x00007FFFFFFFFFFFull && (p & 7) == 0; }

struct Vec {
    uint64_t begin = 0, end = 0, cap = 0;
    bool ok = false;
    size_t count = 0;
};

Vec VecAt(const uint8_t* block, uint32_t off, uint32_t elem, size_t maxCount) {
    Vec v;
    std::memcpy(&v.begin, block + off, 8);
    std::memcpy(&v.end, block + off + 8, 8);
    std::memcpy(&v.cap, block + off + 16, 8);
    if (v.begin == 0 && v.end == 0) { v.ok = true; return v; }
    if (!Plausible(v.begin) || v.end < v.begin || v.cap < v.end || (v.end - v.begin) % elem) return v;
    v.count = static_cast<size_t>((v.end - v.begin) / elem);
    v.ok = v.count <= maxCount;
    return v;
}

uint64_t Fnv(uint64_t h, const std::string& s) {
    for (const unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}

}  // namespace

template <typename T>
bool CharacterReader::Get(uint64_t a, T& out) const {
    return a && m_ctx->Memory.Read(static_cast<uintptr_t>(a), &out, sizeof(T));
}

uint64_t CharacterReader::Ptr(uint64_t a) const {
    uint64_t p = 0;
    return Get(a, p) ? p : 0;
}

bool CharacterReader::ReadTree(CharacterSnapshot& s, std::string& why) {
    const uint64_t root = m_ctx->Ui.GetGameUiRoot();
    if (!Plausible(root)) { why = "no game UI root (not in game?)"; return false; }
    uint64_t obj = 0;
    for (const uint32_t shift : {0u, Off().gamepadRootShift}) {
        const uint64_t psd = Ptr(root + Off().psdSlot + shift);
        if (!Plausible(psd)) continue;
        const uint64_t o = Ptr(psd + Off().passiveObjSlot);
        if (!Plausible(o) || Ptr(psd + Off().passiveObjAlias) != o + Off().objSelfBias) continue;
        if (Ptr(o + Off().objSelfA) != o + Off().objSelfBias || Ptr(o + Off().objSelfB) != o) continue;
        obj = o;
        s.gamepadRoot = shift != 0;
        break;
    }
    if (!obj) { why = "passive data not found (offsets moved?)"; return false; }

    // offsets.json may move these: they must stay inside the one block read below.
    const uint32_t blockEnd = std::max({Off().objLevel + 4, Off().objClassByte + 1, Off().objAllocated + 24,
                                   Off().objAttributes + 24, Off().objJewelSockets + 24});
    if (blockEnd > kObjBlock) { why = "offsets.json: a passive object offset is beyond 0x300"; return false; }
    uint8_t block[kObjBlock];
    if (!m_ctx->Memory.Read(static_cast<uintptr_t>(obj), block, sizeof(block))) { why = "passive data unreadable"; return false; }
    int32_t level = 0;
    std::memcpy(&level, block + Off().objLevel, 4);
    if (level < 1 || level > 100) { why = "character level out of range"; return false; }
    s.level = level;
    const uint8_t cls = block[Off().objClassByte];
    s.classId = cls & 0x1F;
    s.ascendancy = cls >> 5;
    if (s.classId > 11) { why = "class byte out of range"; return false; }

    const Vec alloc = VecAt(block, Off().objAllocated, 4, kMaxNodes);
    const Vec attrs = VecAt(block, Off().objAttributes, 4, kMaxNodes);
    const Vec jewels = VecAt(block, Off().objJewelSockets, Off().jewelSocketStride, 64);
    if (!alloc.ok || !attrs.ok || !jewels.ok) { why = "passive lists malformed"; return false; }

    std::vector<uint32_t> buf(std::max({alloc.count, attrs.count, static_cast<size_t>(1)}));
    if (alloc.count) {
        if (!m_ctx->Memory.Read(static_cast<uintptr_t>(alloc.begin), buf.data(), alloc.count * 4)) { why = "passives unreadable"; return false; }
        int prev = -1;
        for (size_t i = 0; i < alloc.count; ++i) {
            const int id = static_cast<int>(buf[i] & 0xFFFF);
            const int set = static_cast<int>((buf[i] >> 16) & 0xFF);
            if (id <= prev || set > 3) { why = "passive list torn (read again)"; return false; }
            prev = id;
            s.nodes.emplace_back(id, set);
        }
    }
    if (attrs.count) {
        if (!m_ctx->Memory.Read(static_cast<uintptr_t>(attrs.begin), buf.data(), attrs.count * 4)) { why = "attribute choices unreadable"; return false; }
        for (size_t i = 0; i < attrs.count; ++i)
            s.attributes.emplace_back(static_cast<int>(buf[i] & 0xFFFF), static_cast<int>(buf[i] >> 16));
    }
    for (size_t i = 0; i < jewels.count; ++i) {
        uint16_t id = 0;
        if (!Get(jewels.begin + i * Off().jewelSocketStride + Off().jewelSocketGraphId, id)) { why = "jewel sockets unreadable"; return false; }
        s.jewelSockets.push_back(id);
    }
    return true;
}

// SDK: class, ascendancy, level and the passives (graph ids, weapon set, the option picked, jewel sockets).
bool CharacterReader::ReadTreeSdk(CharacterSnapshot& s) const {
    if (!m_useSdk || !m_ctx->Game.HasCharacterBuild()) return false;
    const PluginSDK::CharacterBuild b = m_ctx->Game.ReadCharacterBuild();
    if (b.Status < 0 || b.Level < 1 || b.Level > 100 || b.ClassId < 0 || b.ClassId > 11 || b.Passives.size() > kMaxNodes)
        return false;
    s.level = b.Level;
    s.classId = b.ClassId;
    s.ascendancy = b.AscendancyId;
    for (const auto& p : b.Passives) {
        if (p.Id <= 0 || p.Id > 0xFFFF || p.WeaponSet < 0 || p.WeaponSet > 3) return false;
        // A passive an item grants (an anoint, a jewel) comes with that item's mod: PoB allocates it from there.
        if (p.IsGranted) continue;
        s.nodes.emplace_back(p.Id, p.WeaponSet);
        if (p.ChoiceId > 0) s.attributes.emplace_back(p.Id, p.ChoiceId);
        if (p.IsJewelSocket) s.jewelSockets.push_back(p.Id);
    }
    std::sort(s.nodes.begin(), s.nodes.end());
    return true;
}

// The items of a worn inventory: the SDK snapshot of the last ScanEquipment, else our own read.
std::vector<CharacterReader::Cell> CharacterReader::Worn(int hostInventoryId, bool& fromSdk) const {
    fromSdk = false;
    if (m_useSdk) {
        const PluginSDK::InventorySnapshot snap = m_ctx->Inventory.ReadSnapshot(hostInventoryId);
        if (snap.Supported && snap.Ready) {
            std::vector<Cell> out;
            for (const auto& it : snap.Value.Items)
                if (Plausible(it.Address)) out.push_back({it.Address, it.SlotX, it.SlotY});
            std::sort(out.begin(), out.end(), [](const Cell& a, const Cell& b) { return a.y != b.y ? a.y < b.y : a.x < b.x; });
            fromSdk = true;
            return out;
        }
    }
    return Cells(hostInventoryId);
}

std::vector<CharacterReader::Cell> CharacterReader::Cells(int hostInventoryId) const {
    std::vector<Cell> out;
    const PluginSDK::Inventory inv = m_ctx->Inventory.Get(hostInventoryId);
    if (inv.InventoryId != hostInventoryId) return out;
    // The host lists equipment inventories empty: read the InventoryStruct (one pointer per cell).
    if (inv.Items.empty() && Plausible(inv.Address)) {
        uint64_t v[2] = {};
        if (!m_ctx->Memory.Read(inv.Address + Off().invItems, v, sizeof(v)) || !v[0] || v[1] <= v[0] || (v[1] - v[0]) % 8)
            return out;
        const uint64_t n = (v[1] - v[0]) / 8;
        if (n > 4096) return out;
        std::vector<uint64_t> cells(static_cast<size_t>(n));
        if (!m_ctx->Memory.Read(static_cast<uintptr_t>(v[0]), cells.data(), cells.size() * 8)) return out;
        std::sort(cells.begin(), cells.end());
        cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
        for (const uint64_t p : cells) {
            if (!Plausible(p)) continue;
            uint64_t entity = 0;
            int32_t st[2] = {};
            if (!Get(p, entity) || !Plausible(entity) || !m_ctx->Memory.Read(static_cast<uintptr_t>(p + 8), st, 8)) continue;
            out.push_back({entity, st[0], st[1]});
        }
    } else {
        for (const auto& it : inv.Items)
            if (Plausible(it.Address)) out.push_back({it.Address, it.SlotX, it.SlotY});
    }
    std::sort(out.begin(), out.end(), [](const Cell& a, const Cell& b) { return a.y != b.y ? a.y < b.y : a.x < b.x; });
    return out;
}

uint64_t CharacterReader::Component(uint64_t entity, const char* name) const {
    const uint64_t details = Ptr(entity + Off().entityDetails);
    if (!Plausible(details)) return 0;
    const uint64_t lookup = Ptr(details + Off().detailsLookup);
    if (!Plausible(lookup)) return 0;
    uint64_t bv[2] = {}, cv[2] = {};
    if (!m_ctx->Memory.Read(static_cast<uintptr_t>(lookup + Off().lookupBuckets), bv, sizeof(bv)) ||
        !m_ctx->Memory.Read(static_cast<uintptr_t>(entity + Off().entityComponents), cv, sizeof(cv)))
        return 0;
    if (!Plausible(bv[0]) || bv[1] <= bv[0] || bv[1] - bv[0] > 16 * 128 || !Plausible(cv[0]) || cv[1] < cv[0] ||
        (cv[1] - cv[0]) / 8 > 128)
        return 0;
    const uint64_t compCount = (cv[1] - cv[0]) / 8;
    const size_t nameLen = std::strlen(name);
    // The buckets (16 bytes each: name pointer, index) in one read instead of two per bucket.
    struct Bucket { uint64_t namePtr; int32_t index; int32_t pad; };
    static_assert(sizeof(Bucket) == 16);
    Bucket buckets[128];
    const size_t count = static_cast<size_t>((bv[1] - bv[0]) / 16);
    if (!m_ctx->Memory.Read(static_cast<uintptr_t>(bv[0]), buckets, count * sizeof(Bucket))) return 0;
    for (size_t i = 0; i < count; ++i) {
        const uint64_t namePtr = buckets[i].namePtr;
        const int32_t index = buckets[i].index;
        if (!Plausible(namePtr) || index < 0 || static_cast<uint64_t>(index) >= compCount) continue;
        char text[32] = {};
        if (!m_ctx->Memory.Read(static_cast<uintptr_t>(namePtr), text, sizeof(text) - 1)) continue;
        if (std::strncmp(text, name, nameLen + 1) != 0) continue;
        return Ptr(cv[0] + static_cast<uint64_t>(index) * 8);
    }
    return 0;
}

int CharacterReader::QualityOf(uint64_t entity) const {
    const uint64_t c = Component(entity, "Quality");
    int32_t q = 0;
    if (!Plausible(c) || !Get(c + Off().qualityValue, q) || q < 0 || q > 40) return 0;
    return q;
}

int CharacterReader::GemLevelOf(uint64_t entity) const {
    const uint64_t c = Component(entity, "SkillGem");
    int32_t lv = 0;
    if (!Plausible(c) || !Get(c + Off().skillGemLevel, lv) || lv < 1 || lv > 40) return 1;
    return lv;
}

std::vector<uint64_t> CharacterReader::SocketedOf(uint64_t entity, int* count) const {
    std::vector<uint64_t> out;
    if (count) *count = 0;
    const uint64_t c = Component(entity, "Sockets");
    if (!Plausible(c) || Ptr(c + Off().socketsOwner) != entity) return out;
    uint64_t sv[2] = {}, ents[6] = {};
    if (m_ctx->Memory.Read(static_cast<uintptr_t>(c + Off().socketsCounts), sv, sizeof(sv)) && sv[1] >= sv[0] &&
        sv[1] - sv[0] <= 6 && count)
        *count = static_cast<int>(sv[1] - sv[0]);
    if (!m_ctx->Memory.Read(static_cast<uintptr_t>(c + Off().socketsEntities), ents, sizeof(ents))) return out;
    for (const uint64_t e : ents)
        if (Plausible(e)) out.push_back(e);
    return out;
}

ItemFact CharacterReader::ReadItem(uint64_t entity) const {
    ItemFact f;
    f.entity = entity;
    const auto a = static_cast<uintptr_t>(entity);
    f.path = m_ctx->Inventory.ReadItemPath(a);
    f.base = m_ctx->Inventory.ReadItemBaseTypeName(a);
    f.name = m_ctx->Inventory.ReadItemUniqueName(a);
    const PluginSDK::ItemMods m = m_ctx->Inventory.ReadItemMods(a);
    f.rarity = m.Rarity;
    f.ilvl = m.ItemLevel;
    f.corrupted = m.IsCorrupted;
    auto copy = [](const std::vector<PluginSDK::Mod>& from, std::vector<ModFact>& to) {
        for (const auto& md : from) {
            if (md.Id.empty()) continue;
            ModFact mf{md.Id, {}};
            if (!md.Values.empty()) mf.v.assign(md.Values.begin(), md.Values.end());   // host 438+: every value
            else mf.v = {md.Value0, md.Value1};
            to.push_back(std::move(mf));
        }
    };
    copy(m.ImplicitMods, f.implicits);
    copy(m.ExplicitMods, f.explicits);
    copy(m.EnchantMods, f.enchants);
    if (m_useSdk && m_ctx->Inventory.HasItemDetails()) {
        const PluginSDK::ItemDetails d = m_ctx->Inventory.ReadItemDetails(a);
        if (d.Status == 1) {
            // Amulets, rings and belts state no quality of their own ("not known"): 0, as PoB has it.
            f.quality = d.HasQuality ? std::clamp(d.Quality, 0, 40) : 0;
            f.sockets = std::clamp(d.SocketCount, 0, 6);
            for (const auto& r : d.Socketed)
                if (!r.Name.empty()) f.runes.push_back(r.Name);
            return f;
        }
    }
    f.quality = QualityOf(entity);
    for (const uint64_t r : SocketedOf(entity, &f.sockets)) {
        const std::string name = m_ctx->Inventory.ReadItemBaseTypeName(static_cast<uintptr_t>(r));
        if (!name.empty()) f.runes.push_back(name);
    }
    return f;
}

GemFact CharacterReader::ReadGem(uint64_t entity, bool withSupports) const {
    GemFact g;
    const auto a = static_cast<uintptr_t>(entity);
    g.path = m_ctx->Inventory.ReadItemPath(a);
    g.name = m_ctx->Inventory.ReadItemBaseTypeName(a);
    g.level = GemLevelOf(entity);
    g.quality = QualityOf(entity);
    if (withSupports)
        for (const uint64_t s : SocketedOf(entity, nullptr)) g.supports.push_back(ReadGem(s, false));
    return g;
}

// SDK: the player's skill gems with their supports (not the ascendancy's skills, as before).
bool CharacterReader::ReadGemsSdk(CharacterSnapshot& s) const {
    if (!m_useSdk || !m_ctx->Inventory.HasSkillGems()) return false;
    const PluginSDK::SkillGemList list = m_ctx->Inventory.ReadSkillGems();
    if (list.Status < 0) return false;
    auto fact = [](const PluginSDK::GemInfo& g) {
        GemFact f;
        f.path = g.Path;
        f.name = g.Name;
        f.level = g.Level >= 1 && g.Level <= 40 ? g.Level : 1;
        f.quality = std::clamp(g.Quality, 0, 40);
        return f;
    };
    for (const auto& g : list.Gems) {
        if (g.Ascendancy) continue;
        GemFact f = fact(g);
        for (const auto& sup : g.Sockets) f.supports.push_back(fact(sup));
        s.gems.push_back(std::move(f));
    }
    return true;
}

void CharacterReader::ReadGame(CharacterSnapshot& s) const {
    const PluginSDK::Entity player = m_ctx->Entities.GetPlayer();
    if (!player.IsValid) return;
    if (m_useSdk && player.Components.Stats) {
        const int set = m_ctx->Components.ReadStats(player.Components.Stats).ActiveWeaponSet();
        if (set == 1 || set == 2) s.weaponSet = set;
    }
    if (!s.weaponSet && player.Components.Stats && Off().statWeaponSet)
        for (const auto& e : m_ctx->Components.EnumerateStats(player.Components.Stats))
            if (e.Key == static_cast<int>(Off().statWeaponSet) && (e.Value == 1 || e.Value == 2)) s.weaponSet = e.Value;
    if (player.Components.Life) {
        const PluginSDK::Life l = m_ctx->Components.ReadLife(player.Components.Life);
        if (l.Valid) {
            s.life = l.Health.Total;
            s.mana = l.Mana.Total;
            s.es = l.EnergyShield.Total;
        }
    }
    if (!player.Components.Actor) return;
    double best = 0;
    for (const auto& sk : m_ctx->Components.EnumerateActiveSkills(player.Components.Actor)) {
        if (!sk.SkillDetailsAddr || sk.Name.empty()) continue;
        GameSkill gs;
        gs.name = sk.Name;
        int dps = -1, hit = -1;
        for (const auto& e : m_ctx->Components.EnumerateSkillStats(sk.SkillDetailsAddr)) {
            if (e.StatId == static_cast<int>(Off().statDps) && dps < 0) dps = e.Value;
            if (e.StatId == static_cast<int>(Off().statAverageHit) && hit < 0) hit = e.Value;
        }
        if (dps > 0) gs.dps = dps / 100.0;
        else if (hit > 0) { gs.dps = hit / 100.0; gs.averageHit = true; }
        else continue;
        if (!gs.averageHit && gs.dps > best) { best = gs.dps; s.mainSkill = gs.name; }
        s.skills.push_back(std::move(gs));
    }
}

CharacterSnapshot CharacterReader::Read() {
    const auto t0 = std::chrono::steady_clock::now();
    CharacterSnapshot s;
    std::string why;
    const bool treeSdk = ReadTreeSdk(s);
    if (!treeSdk) {
        s = CharacterSnapshot{};
        if (!ReadTree(s, why)) {
            s.problem = why;
            return s;
        }
    }
    int wornSdk = 0, wornOwn = 0;
    auto worn = [&](int id) {
        bool sdk = false;
        auto cells = Worn(id, sdk);
        ++(sdk ? wornSdk : wornOwn);
        return cells;
    };
    for (const auto& e : kEquipment)
        for (const Cell& c : worn(e.id)) {
            ItemFact f = ReadItem(c.entity);
            f.slot = e.slot;
            s.items.push_back(std::move(f));
            break;   // one item per equipment slot
        }
    static const char* kFlaskSlots[] = {"Flask 1", "Flask 2", "Charm 1", "Charm 2", "Charm 3"};
    for (const Cell& c : worn(kInvFlasks)) {
        if (c.x < 0 || c.x > 4) continue;
        ItemFact f = ReadItem(c.entity);
        f.slot = kFlaskSlots[c.x];
        s.items.push_back(std::move(f));
    }
    int coin = 0;
    for (const Cell& c : Cells(kInvAscendancySkills)) {
        ItemFact f = ReadItem(c.entity);
        f.slot = "Prospero's Coin " + std::to_string(++coin);   // PoB's slot names
        s.items.push_back(std::move(f));
    }
    for (const Cell& c : worn(kInvJewels)) {
        ItemFact f = ReadItem(c.entity);
        f.jewelIndex = c.x;
        s.items.push_back(std::move(f));
    }
    const bool gemsSdk = ReadGemsSdk(s);
    if (!gemsSdk)
        for (const Cell& c : Cells(kInvSkillGems)) s.gems.push_back(ReadGem(c.entity, true));
    ReadGame(s);
    const bool details = m_useSdk && m_ctx->Inventory.HasItemDetails();
    const bool allValues = m_ctx->Inventory.HasAllModValues();   // ReadItemMods fills them on 438+ in both modes
    s.sources = std::string("tree ") + (treeSdk ? "SDK" : "own") +
                ", gear " + (wornOwn == 0 ? "SDK" : wornSdk == 0 ? "own" : "mixed") +
                ", quality/runes " + (details ? "SDK" : "own") + ", mod values " + (allValues ? "all" : "two") +
                ", gems " + (gemsSdk ? "SDK" : "own");
    s.valid = true;
    s.readMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return s;
}

// JSON ---------------------------------------------------------------------------------------------------

namespace {

nlohmann::json ModsJson(const std::vector<ModFact>& mods) {
    nlohmann::json a = nlohmann::json::array();
    for (const auto& m : mods) a.push_back({{"id", m.id}, {"v", m.v}});
    return a;
}

nlohmann::json GemJson(const GemFact& g) {
    nlohmann::json j = {{"path", g.path}, {"name", g.name}, {"level", g.level}, {"quality", g.quality}};
    nlohmann::json sup = nlohmann::json::array();
    for (const auto& s : g.supports) sup.push_back(GemJson(s));
    j["supports"] = std::move(sup);
    return j;
}

}  // namespace

nlohmann::json ItemFact::ToJson() const {
    nlohmann::json o = {{"base", base}, {"name", name}, {"path", path}, {"rarity", rarity},
                        {"ilvl", ilvl}, {"quality", quality}, {"corrupted", corrupted},
                        {"sockets", sockets}, {"runes", runes},
                        {"implicits", ModsJson(implicits)}, {"explicits", ModsJson(explicits)},
                        {"enchants", ModsJson(enchants)}};
    if (!slot.empty()) o["slot"] = slot;
    else if (jewelIndex >= 0) o["jewelIndex"] = jewelIndex;
    return o;
}

nlohmann::json CharacterSnapshot::ToJson() const {
    nlohmann::json j;
    j["level"] = level;
    j["classId"] = classId;
    j["ascendancy"] = ascendancy;
    nlohmann::json n = nlohmann::json::array(), at = nlohmann::json::array(), js = nlohmann::json::array();
    for (const auto& [id, set] : nodes) n.push_back({id, set});
    for (const auto& [node, opt] : attributes) at.push_back({node, opt});
    for (const int id : jewelSockets) js.push_back(id);
    j["nodes"] = std::move(n);
    j["attributes"] = std::move(at);
    j["jewelSockets"] = std::move(js);
    nlohmann::json it = nlohmann::json::array();
    for (const auto& f : items) it.push_back(f.ToJson());
    j["items"] = std::move(it);
    nlohmann::json g = nlohmann::json::array();
    for (const auto& gem : gems) g.push_back(GemJson(gem));
    j["gems"] = std::move(g);
    if (!mainSkill.empty()) j["mainSkill"] = mainSkill;
    return j;
}

uint64_t CharacterSnapshot::BuildHash() const {
    // mainSkill included: the caller keeps it sticky (the game evaluates DPS only for the skill its
    // character sheet shows), so a change is the player choosing another skill.
    return Fnv(1469598103934665603ull, ToJson().dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

}  // namespace lc
