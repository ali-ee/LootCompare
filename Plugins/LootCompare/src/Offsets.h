#pragma once
// Loot Compare - every game memory offset the readers use, in one table. The compiled-in values are for PoE2
// client 1.0.1.2.2 (Build Planner's, checked against the game with hover logs).
// data\offsets.json beside the DLL overrides them: written with the defaults when missing, read at enable.
// Values are numbers or "0x..." strings; unknown keys are ignored, missing keys keep the default. After a game
// patch, a fixed offset goes into that file without a rebuild.

#include <cstdint>
#include <filesystem>
#include <string>

namespace lc {

// X(name, default, group, what)
#define LC_OFFSETS(X)                                                                                             \
    X(psdSlot, 0x310, "tree", "game UI root: -> PSD (the gamepad root has it 0x10 further)")                      \
    X(gamepadRootShift, 0x10, "tree", "extra shift of psdSlot on the gamepad UI root")                             \
    X(passiveObjSlot, 0x7918, "tree", "PSD: -> passive object")                                                    \
    X(passiveObjAlias, 0x7910, "tree", "PSD: alias = passive object + objSelfBias")                                \
    X(objSelfBias, 0x10, "tree", "passive object: bias of the self pointers")                                      \
    X(objSelfA, 0x18, "tree", "passive object: == object + objSelfBias")                                           \
    X(objSelfB, 0x20, "tree", "passive object: == object")                                                         \
    X(objClassByte, 0x1BA, "tree", "passive object: u8, low 5 bits class, high 3 bits ascendancy")                 \
    X(objAllocated, 0x1C8, "tree", "passive object: vector<u32> allocated (low16 graph id, byte 2 weapon set)")   \
    X(objAttributes, 0x1F8, "tree", "passive object: vector<u32> choices (low16 node, high16 option)")            \
    X(objJewelSockets, 0x240, "tree", "passive object: jewel sockets vector")                                      \
    X(jewelSocketStride, 0x18, "tree", "jewel socket entry size")                                                  \
    X(jewelSocketGraphId, 0x10, "tree", "jewel socket entry: u16 graph id")                                        \
    X(objLevel, 0x2E8, "tree", "passive object: character level")                                                  \
    X(invItems, 0x170, "items", "InventoryStruct: cell vector (item struct: +0 entity, +8 start, +0x10 end)")      \
    X(entityDetails, 0x08, "items", "entity: -> details")                                                          \
    X(entityComponents, 0x10, "items", "entity: component pointer vector")                                         \
    X(detailsLookup, 0x28, "items", "details: -> component lookup")                                                \
    X(lookupBuckets, 0x28, "items", "lookup: buckets {char* name, i32 index}")                                     \
    X(qualityValue, 0x18, "items", "Quality component: i32 quality")                                               \
    X(skillGemLevel, 0x24, "items", "SkillGem component: i32 level")                                               \
    X(socketsOwner, 0x08, "items", "Sockets component: -> owner entity")                                           \
    X(socketsEntities, 0x30, "items", "Sockets component: six socketed entities")                                  \
    X(socketsCounts, 0x60, "items", "Sockets component: vector<u8> (socket count)")                                \
    X(elemManager, 0x90, "hover", "any UI element: -> UI manager")                                                 \
    X(mgrRoot, 0x760, "hover", "UI manager: -> true UI root (== parent of the game UI root)")                      \
    X(mgrTooltipOwner, 0x850, "hover", "UI manager: -> element whose tooltip shows (mouse or pad focus)")          \
    X(itemElEntity, 0x4E0, "hover", "item element: -> item entity")                                                \
    X(itemElTooltip, 0x598, "hover", "item / passive element: -> its tooltip element")                             \
    X(elemTooltips, 0x120, "hover", "any UI element: vector of its tooltips (entry 0x20 or 0x18)")                 \
    X(nodeSkillInfo, 0x2C8, "hover", "passive node element: -> SkillInfo (+0 -> PassiveSkills row, unaligned)")    \
    X(rowGraphId, 0x30, "hover", "PassiveSkills row: u16 graph id (PoB node id)")                                  \
    X(statDps, 691, "stats", "skill stat id: DPS x100")                                                            \
    X(statAverageHit, 1964, "stats", "skill stat id: average hit x100")                                             \
    X(statWeaponSet, 23267, "stats", "player stat key: active weapon set 1 or 2 (0 = do not read)")

struct Offsets {
#define LC_FIELD(name, def, group, what) uint32_t name = def;
    LC_OFFSETS(LC_FIELD)
#undef LC_FIELD
};

// The table in use. Set once at enable (LoadOffsets) before any reader thread starts; read-only afterwards.
const Offsets& Off();

// Loads `file` over the defaults (writes it with the defaults when missing). Returns a line for the log:
// how many values came from the file, and any it could not read.
std::string LoadOffsets(const std::filesystem::path& file);

}  // namespace lc
