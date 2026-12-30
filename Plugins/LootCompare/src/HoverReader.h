#pragma once
// Loot Compare - the item the game shows a tooltip for (mouse hover, or the pad's focus in the controller UI),
// and where that tooltip is on screen.
//
// From POEFixer 438: Ui.ReadGameTooltip (kind, item entity or passive id, the tooltip's and the owner's boxes, the
// controller UI). The tooltip's box is not known on an element's first hover ever: then our own read below gives it.
// An older host, or SetUseSdk(false), uses only our own reads.
//
// Own reads: read only. Offsets are Build Planner's (PoE2 client 1.0.1.2.2, GearReader.h / Offsets.h):
//   any UI element +0x90 -> UI manager, accepted when manager +0x760 == the parent of the game UI root;
//   manager +0x850 -> the element whose item tooltip shows (0 none; in the controller UI it follows the focus),
//   manager +0x80C / +0x810 i32 mouse (client px);
//   item element +0x4E0 -> its item entity;
//   passive node element +0x2C8 -> SkillInfo, +0 -> PassiveSkills row (unaligned), row +0x30 u16 graph id
//   (= PoB's node id); a passive's tooltip has no own size: its box is the union of its children [0] and [1];
//   item element +0x598 -> its tooltip element; any element +0x120 std::vector of its tooltips (entry 0x20 in
//   1.0.1.2.2, Build Planner had 0x18; the tooltip element first, ParentPtr == owner).
//   Controller UI: the card shows in the "popup_manager" layer (its visible grandchildren), searched in both UIs.
//
// Render thread, every frame: a handful of host reads; the manager is looked up again every 2 s.

#include "../../../POEFixer/plugin_sdk/PluginSDK.h"

#include <cstdint>
#include <string>

namespace lc {

struct HoverRect {
    bool ok = false;
    float x = 0, y = 0, w = 0, h = 0;   // game client px (Ui.ComputeScreenRect)
};

struct Hover {
    uint64_t owner = 0;    // the UI element the tooltip belongs to (0: no item tooltip shows)
    uint64_t entity = 0;   // its item entity (0: the element is not an item)
    uint16_t node = 0;     // its passive's graph id (0: not a passive tree node)
    HoverRect tooltip;     // the game's tooltip (or card); ok false when not found
    HoverRect element;     // the owner's own rectangle
    bool gamepad = false;  // the controller UI (its popup card was found)
    int source = 0;        // where the tooltip rect came from: 0 none, 1 the owner's tooltip, 2 the popup card,
                           // 3 the SDK
    bool sdk = false;      // what the tooltip belongs to came from the SDK (its kind is sure: no shape check needed)
};

class HoverReader {
public:
    explicit HoverReader(const PluginSDK::Context* ctx) : m_ctx(ctx) {}
    void SetUseSdk(bool on) { m_useSdk = on; }
    Hover Poll();
    bool ManagerFound() const { return m_manager != 0; }
    // The SDK's tooltip read is in use (host 438+, not switched off): no UI manager is needed then.
    bool SdkActive() const { return m_useSdk && m_ctx->Ui.HasGameTooltip(); }
    bool PopupFound() const { return m_popup != 0; }
    // Diagnostics: the owner's tooltip vector and the popup layer's tree (3 levels), one line of text.
    std::string Describe(uint64_t owner) const;

private:
    template <typename T>
    bool Get(uint64_t a, T& out) const;
    uint64_t Ptr(uint64_t a) const;
    void FindManager(uint64_t root);
    HoverRect Rect(uint64_t element) const;
    HoverRect TooltipOf(uint64_t owner) const;
    uint16_t NodeOf(uint64_t owner) const;
    HoverRect PopupCard() const;

    const PluginSDK::Context* m_ctx;
    uint64_t m_root = 0, m_manager = 0, m_popup = 0;
    uint64_t m_pathOwner = 0, m_pathEntity = 0;   // the last owner and entity whose item path was read
    bool m_pathIsItem = false;
    int64_t m_lastFindMs = -1000000;
    bool m_useSdk = true;
};

}  // namespace lc
