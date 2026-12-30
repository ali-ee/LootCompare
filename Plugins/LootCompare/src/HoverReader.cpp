// Loot Compare - HoverReader: the item under the game's tooltip. See HoverReader.h.

#include "HoverReader.h"
#include "Offsets.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <vector>

namespace lc {

namespace {

constexpr size_t kMaxTooltips = 4;
constexpr int64_t kFindEveryMs = 2000;
constexpr float kMaxPx = 20000.0f;

bool Plausible(uint64_t p) { return p >= 0x10000ull && p < 0x00007FFFFFFFFFFFull && (p & 7) == 0; }

bool Sane(const HoverRect& r) {
    return r.ok && std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.w) && std::isfinite(r.h) && r.w >= 1.0f &&
           r.h >= 1.0f && r.w <= kMaxPx && r.h <= kMaxPx && std::fabs(r.x) <= kMaxPx && std::fabs(r.y) <= kMaxPx;
}

HoverRect Union(const HoverRect& a, const HoverRect& b) {
    if (!a.ok) return b;
    if (!b.ok) return a;
    HoverRect u;
    u.x = std::min(a.x, b.x);
    u.y = std::min(a.y, b.y);
    u.w = std::max(a.x + a.w, b.x + b.w) - u.x;
    u.h = std::max(a.y + a.h, b.y + b.h) - u.y;
    u.ok = true;
    return u;
}

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

template <typename T>
bool HoverReader::Get(uint64_t a, T& out) const {
    return Plausible(a & ~7ull) && m_ctx->Memory.Read(static_cast<uintptr_t>(a), &out, sizeof(T));
}

uint64_t HoverReader::Ptr(uint64_t a) const {
    uint64_t v = 0;
    return Get(a, v) ? v : 0;
}

void HoverReader::FindManager(uint64_t root) {
    m_root = root;
    m_manager = 0;
    m_popup = 0;
    if (!Plausible(root)) return;
    const PluginSDK::UiElement re = m_ctx->Ui.Read(static_cast<uintptr_t>(root));
    if (!re.Valid || !Plausible(re.ParentAddress)) return;
    const uint64_t mgr = Ptr(root + Off().elemManager);
    if (!Plausible(mgr) || Ptr(mgr + Off().mgrRoot) != re.ParentAddress) return;
    m_manager = mgr;
    // The controller UI's popup layer. Looked up in both UIs: the host's controller flag can be "unknown", and
    // in the mouse UI the layer is hidden or absent, so it never gives a card there.
    const auto f = m_ctx->Ui.FindElements(static_cast<uintptr_t>(root), "popup_manager",
                                          PluginSDK::UiMatchKind::ControlName, 2, false, 1);
    if (!f.empty() && Plausible(f[0])) m_popup = f[0];
}

HoverRect HoverReader::Rect(uint64_t element) const {
    HoverRect r;
    if (!Plausible(element)) return r;
    r.ok = m_ctx->Ui.ComputeScreenRect(static_cast<uintptr_t>(element), r.x, r.y, r.w, r.h);
    if (!Sane(r)) r = HoverRect{};
    return r;
}

// The owner's visible tooltip: the item element's own tooltip pointer (+0x598), else an entry of its tooltip
// vector; accepted when it is a visible child of the owner with a sane rect. The vector's entry size is 0x20 in
// client 1.0.1.2.2 (Build Planner had 0x18): both are tried.
HoverRect HoverReader::TooltipOf(uint64_t owner) const {
    auto accept = [&](uint64_t tip) -> HoverRect {
        if (!Plausible(tip)) return {};
        const PluginSDK::UiElement te = m_ctx->Ui.Read(static_cast<uintptr_t>(tip));
        if (!te.Valid || te.ParentAddress != owner || !te.IsVisible) return {};
        HoverRect r = Rect(tip);
        if (r.ok) return r;
        // A passive's tooltip: its own size is garbage; the title [0] and body [1] give the box.
        const std::vector<uintptr_t> kids = m_ctx->Ui.GetChildren(static_cast<uintptr_t>(tip));
        for (size_t i = 0; i < kids.size() && i < 2; ++i) r = Union(r, Rect(kids[i]));
        return r;
    };
    HoverRect r = accept(Ptr(owner + Off().itemElTooltip));
    if (r.ok) return r;
    uint64_t v[2] = {};
    if (!m_ctx->Memory.Read(static_cast<uintptr_t>(owner + Off().elemTooltips), v, sizeof(v))) return {};
    if (!Plausible(v[0]) || v[1] <= v[0]) return {};
    const uint64_t bytes = v[1] - v[0];
    for (const uint32_t stride : {0x20u, 0x18u}) {
        if (bytes % stride || bytes / stride > kMaxTooltips) continue;
        for (uint64_t e = v[0]; e < v[1]; e += stride) {
            r = accept(Ptr(e));
            if (r.ok) return r;
        }
    }
    return {};
}

// Controller UI: the union of the popup layer's visible grandchildren (its children are a full-screen holder
// and an "Inspect Mode" label).
HoverRect HoverReader::PopupCard() const {
    HoverRect box;
    if (!Plausible(m_popup)) return box;
    const PluginSDK::UiElement pe = m_ctx->Ui.Read(static_cast<uintptr_t>(m_popup));
    if (!pe.Valid || !pe.IsVisible) return box;
    const std::vector<uintptr_t> kids = m_ctx->Ui.GetChildren(static_cast<uintptr_t>(m_popup));
    for (size_t i = 0; i < kids.size() && i < 8; ++i) {
        const PluginSDK::UiElement ke = m_ctx->Ui.Read(kids[i]);
        if (!ke.Valid || !ke.IsVisible) continue;
        const std::vector<uintptr_t> gk = m_ctx->Ui.GetChildren(kids[i]);
        for (size_t j = 0; j < gk.size() && j < 8; ++j) {
            const PluginSDK::UiElement ge = m_ctx->Ui.Read(gk[j]);
            if (!ge.Valid || !ge.IsVisible) continue;
            const HoverRect r = Rect(gk[j]);
            if (r.ok) box = Union(box, r);
        }
    }
    return box;
}

std::string HoverReader::Describe(uint64_t owner) const {
    std::string out;
    char b[256];
    auto elem = [&](uint64_t a) {
        const PluginSDK::UiElement e = m_ctx->Ui.Read(static_cast<uintptr_t>(a));
        HoverRect r;
        r.ok = m_ctx->Ui.ComputeScreenRect(static_cast<uintptr_t>(a), r.x, r.y, r.w, r.h);
        snprintf(b, sizeof(b), "%llx[v%d vis%d par%llx kids%d rect%d %.0f,%.0f %.0fx%.0f un %.0fx%.0f]",
                 static_cast<unsigned long long>(a), e.Valid, e.IsVisible, static_cast<unsigned long long>(e.ParentAddress),
                 e.ChildCount, r.ok, r.x, r.y, r.w, r.h, e.UnscaledWidth, e.UnscaledHeight);
        return std::string(b);
    };
    try {
        uint64_t v[3] = {};
        m_ctx->Memory.Read(static_cast<uintptr_t>(owner + Off().elemTooltips), v, sizeof(v));
        snprintf(b, sizeof(b), "owner %s tipvec %llx..%llx (%lld bytes):", elem(owner).c_str(),
                 static_cast<unsigned long long>(v[0]), static_cast<unsigned long long>(v[1]),
                 static_cast<long long>(v[1] - v[0]));
        out += b;
        if (Plausible(v[0]) && v[1] > v[0] && v[1] - v[0] <= 0x18 * 8)
            for (uint64_t e = v[0]; e < v[1]; e += 8) {
                const uint64_t q = Ptr(e);
                out += " +" + std::to_string(e - v[0]) + "=" + (Plausible(q) ? elem(q) : std::to_string(q));
            }
        // Also the item element's own tooltip pointer (Build Planner's itemElTooltip, +0x598).
        const uint64_t own = Ptr(owner + 0x598);
        out += " | +598=" + (Plausible(own) ? elem(own) : std::to_string(own));
        out += " | popup " + (Plausible(m_popup) ? elem(m_popup) : std::string("none"));
        if (Plausible(m_popup)) {
            const auto kids = m_ctx->Ui.GetChildren(static_cast<uintptr_t>(m_popup));
            for (size_t i = 0; i < kids.size() && i < 6; ++i) {
                out += " c" + std::to_string(i) + "=" + elem(kids[i]);
                const auto gk = m_ctx->Ui.GetChildren(kids[i]);
                for (size_t j = 0; j < gk.size() && j < 6; ++j) {
                    out += " g" + std::to_string(i) + std::to_string(j) + "=" + elem(gk[j]);
                    const auto ggk = m_ctx->Ui.GetChildren(gk[j]);
                    for (size_t k = 0; k < ggk.size() && k < 4; ++k)
                        out += " gg" + std::to_string(k) + "=" + elem(ggk[k]);
                }
            }
        }
    } catch (...) {
        out += " (exception)";
    }
    return out;
}

uint16_t HoverReader::NodeOf(uint64_t owner) const {
    const uint64_t info = Ptr(owner + Off().nodeSkillInfo);
    if (!Plausible(info)) return 0;
    uint64_t row = 0;   // unaligned: no alignment check
    if (!m_ctx->Memory.Read(static_cast<uintptr_t>(info), &row, sizeof(row)) || row < 0x10000ull || row >= 0x00007FFFFFFFFFFFull)
        return 0;
    uint16_t id = 0;
    if (!m_ctx->Memory.Read(static_cast<uintptr_t>(row + Off().rowGraphId), &id, sizeof(id))) return 0;
    return id;
}

Hover HoverReader::Poll() {
    Hover h;
    try {
        if (m_useSdk && m_ctx->Ui.HasGameTooltip()) {
            const auto t = m_ctx->Ui.ReadGameTooltip();
            if (t.Status == 0) return h;   // nothing hovered
            if (t.Status == 1) {
                h.sdk = true;
                h.owner = t.Element;
                h.gamepad = t.ControllerUi;
                if (t.Kind == PluginSDK::TooltipKind::Item && Plausible(t.ItemEntity)) h.entity = t.ItemEntity;
                else if (t.Kind == PluginSDK::TooltipKind::Passive && t.PassiveId > 0 && t.PassiveId <= 0xFFFF &&
                         t.PassiveName.rfind("Atlas", 0) != 0)   // the atlas tree: no PoB node
                    h.node = static_cast<uint16_t>(t.PassiveId);
                if (!h.entity && !h.node) return h;
                if (t.ElementRect.ok) h.element = {true, t.ElementRect.x, t.ElementRect.y, t.ElementRect.w, t.ElementRect.h};
                if (!Sane(h.element)) h.element = Rect(h.owner);
                if (t.Rect.ok) h.tooltip = {true, t.Rect.x, t.Rect.y, t.Rect.w, t.Rect.h};
                if (Sane(h.tooltip)) {
                    h.source = 3;
                    return h;
                }
                // No box yet (an element's first hover ever): our own read finds it, else nothing.
                h.tooltip = TooltipOf(h.owner);
                h.source = h.tooltip.ok ? 1 : 0;
                return h;
            }
            // -1 / -2: the host could not read it this frame; our own reads below.
        }
        const uint64_t root = m_ctx->Ui.GetGameUiRoot();
        const int64_t now = NowMs();
        if (root != m_root || now - m_lastFindMs >= kFindEveryMs || (m_manager == 0 && now - m_lastFindMs >= 250)) {
            FindManager(root);
            m_lastFindMs = now;
        }
        if (!m_manager) return h;
        const uint64_t owner = Ptr(m_manager + Off().mgrTooltipOwner);
        if (!Plausible(owner)) return h;
        const PluginSDK::UiElement oe = m_ctx->Ui.Read(static_cast<uintptr_t>(owner));
        if (!oe.Valid || !oe.IsVisible) return h;   // a stale owner: its element is hidden now
        h.owner = owner;
        const uint64_t entity = Ptr(owner + Off().itemElEntity);
        if (Plausible(entity)) {
            // The path is read once per owner and entity (a tooltip stays up for many frames); an empty read is
            // not remembered, so a read that failed is tried again next frame.
            if (owner != m_pathOwner || entity != m_pathEntity) {
                const std::string path = m_ctx->Inventory.ReadItemPath(static_cast<uintptr_t>(entity));
                m_pathOwner = path.empty() ? 0 : owner;
                m_pathEntity = path.empty() ? 0 : entity;
                m_pathIsItem = path.rfind("Metadata/Items/", 0) == 0;
            }
            if (m_pathIsItem && entity == m_pathEntity) h.entity = entity;
        }
        if (!h.entity) h.node = NodeOf(owner);
        if (!h.entity && !h.node) return h;
        h.element = Rect(owner);
        h.tooltip = TooltipOf(owner);
        h.source = h.tooltip.ok ? 1 : 0;
        if (!h.tooltip.ok) {
            h.tooltip = PopupCard();
            if (h.tooltip.ok) { h.source = 2; h.gamepad = true; }
        }
    } catch (...) {
        return Hover{};
    }
    return h;
}

}  // namespace lc
