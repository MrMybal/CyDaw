#include "PaneCache.h"

#include <cydaw/base/File.h>

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

namespace cydaw::v2 {

namespace {
double milliseconds() { return cydaw::base::Time::getMillisecondCounterHiRes(); }
} // namespace

void PaneCache::begin(const double budgetMs)
{
    // The letters moved in their picture: every display is drawn again.
    const auto* atlas = ImGui::GetIO().Fonts;
    const auto fonts = atlas != nullptr && atlas->TexData != nullptr ? atlas->TexData->UniqueID * 31 + atlas->TexData->Width + atlas->TexData->Height : 0;
    if (fonts != fontsSeen_) {
        fontsSeen_ = fonts;
        panes_.clear();
    }
    const auto frame = ImGui::GetFrameCount();
    std::erase_if(panes_, [frame](const auto& entry) { return frame - entry.second.seen > 120; });
    // With many of them in view each waits its turn, the oldest first: as
    // old as a turn round them all takes at that pace.
    interval_ = worked_ > 0 && replayed_ > 0 ? std::min(0.25, 0.9 * ImGui::GetIO().DeltaTime * static_cast<double>(worked_ + replayed_) / worked_) : 0.0;
    began_ = ImGui::GetTime();
    spent_ = 0.0;
    budget_ = budgetMs;
    worked_ = replayed_ = 0;
}

bool PaneCache::due(const std::uint64_t card, const std::uint64_t version, const ImVec2 corner, const float scale, const bool near,
                    const bool alive)
{
    const auto found = panes_.find(card);
    if (found == panes_.end())
        return true;
    auto& pane = found->second;
    pane.seen = ImGui::GetFrameCount();
    if (near || pane.version != version)
        return true;
    // Cut by the canvas's edge when it was drawn: what shows now is new.
    if (!pane.whole && (std::abs(corner.x - pane.corner.x) > 0.5f || std::abs(corner.y - pane.corner.y) > 0.5f))
        return true;
    const auto age = began_ - pane.drawn;
    // Drawn at another size: sharp again as soon as there is time.
    if (std::abs(pane.scale - scale) > scale * 0.001f)
        return spent_ < budget_ || age > 0.5;
    if (!alive)
        return age > 2.0 && spent_ < budget_;
    return (age >= interval_ && spent_ < budget_) || age > 0.5;
}

void PaneCache::start(ImDrawList* const list)
{
    startedAt_ = milliseconds();
    // A command of its own: what follows is all the display's.
    list->AddDrawCmd();
    firstVertex_ = list->VtxBuffer.Size;
    firstIndex_ = list->IdxBuffer.Size;
    // (Left empty it goes back into the one before.)
    firstCommand_ = std::max(0, list->CmdBuffer.Size - 2);
    outerMin_ = list->GetClipRectMin();
    outerMax_ = list->GetClipRectMax();
}

void PaneCache::keep(const std::uint64_t card, ImDrawList* const list, const ImVec2 corner, const ImVec2 end, const float scale,
                     const std::uint64_t version)
{
    ++worked_;
    spent_ += milliseconds() - startedAt_;
    auto& pane = panes_[card];
    pane.corner = corner;
    pane.scale = scale;
    pane.whole = corner.x >= outerMin_.x && corner.y >= outerMin_.y && end.x <= outerMax_.x && end.y <= outerMax_.y;
    pane.version = version;
    pane.drawn = began_;
    pane.seen = ImGui::GetFrameCount();
    pane.vertices.assign(list->VtxBuffer.Data + firstVertex_, list->VtxBuffer.Data + list->VtxBuffer.Size);
    pane.indices.clear();
    pane.parts.clear();
    for (auto at = firstCommand_; at < list->CmdBuffer.Size; ++at) {
        const auto& command = list->CmdBuffer[at];
        const auto from = std::max(static_cast<int>(command.IdxOffset), firstIndex_);
        // (The last command's count is only written when the next begins.)
        const auto to = at + 1 < list->CmdBuffer.Size ? static_cast<int>(command.IdxOffset + command.ElemCount) : list->IdxBuffer.Size;
        if (to <= from || command.UserCallback != nullptr)
            continue;
        // The canvas's own edges are where they are when it is drawn again.
        constexpr auto far = 1.0e6f;
        const ImVec4 clip(command.ClipRect.x <= outerMin_.x ? -far : command.ClipRect.x, command.ClipRect.y <= outerMin_.y ? -far : command.ClipRect.y,
                          command.ClipRect.z >= outerMax_.x ? far : command.ClipRect.z, command.ClipRect.w >= outerMax_.y ? far : command.ClipRect.w);
        pane.parts.push_back({ clip, command.TexRef, static_cast<std::uint32_t>(pane.indices.size()), static_cast<std::uint32_t>(to - from) });
        for (auto index = from; index < to; ++index)
            pane.indices.push_back(static_cast<std::uint32_t>(list->IdxBuffer[index]) + command.VtxOffset - static_cast<std::uint32_t>(firstVertex_));
    }
}

bool PaneCache::replay(const std::uint64_t card, ImDrawList* const list, const ImVec2 corner, const float scale)
{
    const auto found = panes_.find(card);
    if (found == panes_.end())
        return false;
    ++replayed_;
    const auto& pane = found->second;
    const auto ratio = scale / pane.scale;
    const auto still = std::abs(ratio - 1.0f) < 0.001f;
    // On whole points, as its letters were.
    const ImVec2 to(still ? pane.corner.x + std::round(corner.x - pane.corner.x) : corner.x,
                    still ? pane.corner.y + std::round(corner.y - pane.corner.y) : corner.y);
    const auto x = [&](const float at) { return still ? at + to.x - pane.corner.x : to.x + (at - pane.corner.x) * ratio; };
    const auto y = [&](const float at) { return still ? at + to.y - pane.corner.y : to.y + (at - pane.corner.y) * ratio; };
    for (const auto& part : pane.parts) {
        // Each part's own points: gathered together, as the list numbers them.
        auto low = 0xffffffffu;
        auto high = 0u;
        for (auto at = 0u; at < part.indexCount; ++at) {
            low = std::min(low, pane.indices[part.firstIndex + at]);
            high = std::max(high, pane.indices[part.firstIndex + at]);
        }
        if (high < low || high >= pane.vertices.size())
            continue;
        list->PushClipRect({ x(part.clip.x), y(part.clip.y) }, { x(part.clip.z), y(part.clip.w) }, true);
        list->PushTexture(part.texture);
        const auto count = static_cast<int>(high - low + 1);
        list->PrimReserve(static_cast<int>(part.indexCount), count);
        const auto base = list->_VtxCurrentIdx;
        for (auto at = 0u; at < part.indexCount; ++at)
            list->_IdxWritePtr[at] = static_cast<ImDrawIdx>(base + pane.indices[part.firstIndex + at] - low);
        for (auto at = 0; at < count; ++at) {
            auto vertex = pane.vertices[low + static_cast<std::uint32_t>(at)];
            vertex.pos = { x(vertex.pos.x), y(vertex.pos.y) };
            list->_VtxWritePtr[at] = vertex;
        }
        list->_IdxWritePtr += part.indexCount;
        list->_VtxWritePtr += count;
        list->_VtxCurrentIdx += static_cast<unsigned int>(count);
        list->PopTexture();
        list->PopClipRect();
    }
    return true;
}

} // namespace cydaw::v2
