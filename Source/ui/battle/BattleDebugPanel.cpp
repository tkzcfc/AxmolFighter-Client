#include "ui/battle/BattleDebugPanel.h"
#include "mugen/sim/debug/DebugCommands.h"

#include "imgui.h"

namespace gameui
{
void BattleDebugPanel::render(mugen::sim::World& world, bool& paused, bool& singleStep, bool& collisionDebug)
{
    ImGui::Begin("Battle Debug");
    const auto frame = mugen::sim::view::debugFrame(world);
    ImGui::Text("world hash %llu %016llx", static_cast<unsigned long long>(frame),
                static_cast<unsigned long long>(mugen::sim::view::debugHash(world)));
    ImGui::Text("Frame %llu  %.2fs", static_cast<unsigned long long>(frame),
                static_cast<double>(frame) / 30.0);
    ImGui::Checkbox("Pause", &paused);
    if (ImGui::Button("Single step"))
        singleStep = true;
    ImGui::Checkbox("Collision boxes (F8)", &collisionDebug);
    ImGui::Separator();
    const mugen::Entity player = mugen::sim::view::playerEntity(world, 0);
    if (player.value == 0)
        ImGui::TextUnformatted(mugen::sim::view::kNoProfessionTree.data());
    else
    {
        const auto basicRows  = mugen::sim::view::basicActionRows(world, player);
        const auto hotbarRows = mugen::sim::view::hotbarRows(world, player);
        if (basicRows.empty() && hotbarRows.empty())
            ImGui::TextUnformatted(mugen::sim::view::kNoProfessionTree.data());
        else
        {
            ImGui::TextUnformatted("action  leaf  skill  pool");
            for (const auto& row : basicRows)
                ImGui::Text("%d  %d  %d  %s", static_cast<int>(row.action), static_cast<int>(row.leafId), row.skillId,
                            mugen::sim::skillEntryName(*row.entry).c_str());
            ImGui::TextUnformatted("hotbar  page  leaf  skill  pool");
            int index = 0;
            for (const auto& row : hotbarRows)
            {
                ImGui::Text("%d  %d  %d  %d  %s", static_cast<int>(row.slotId), row.page, static_cast<int>(row.leafId), row.skillId,
                            !row.entry.has_value() ? "-" : mugen::sim::skillEntryName(*row.entry).c_str());
                if (row.entry.has_value())
                {
                    ImGui::SameLine();
                    ImGui::PushID(index);
                    if (ImGui::Button("Cast"))
                        mugen::sim::debug::debugCastEntry(world, player, *row.entry);
                    ImGui::PopID();
                }
                ++index;
            }
        }
    }
    ImGui::Separator();
    std::vector<mugen::sim::view::RoleDebugView> roles;
    mugen::sim::view::collectRoleDebug(world, roles);
    for (const auto& role : roles)
    {
        ImGui::Text("entity=%u role=%d level=%d status=%d pos=(%.2f, %.2f, %.2f)", role.entity.value, role.roleId,
                    role.level, role.state, role.position.x.toFloatForRender(), role.position.y.toFloatForRender(),
                    role.position.z.toFloatForRender());
    }
    ImGui::End();
}

void BattleDebugPanel::renderNet(mugen::sim::World& world, const BattleNetInfo& net)
{
    ImGui::Begin("Battle Debug");
    const auto frame = mugen::sim::view::debugFrame(world);
    ImGui::Text("world hash %llu %016llx", static_cast<unsigned long long>(frame),
                static_cast<unsigned long long>(mugen::sim::view::debugHash(world)));
    ImGui::Text("Frame %llu  %.2fs", static_cast<unsigned long long>(frame),
                static_cast<double>(frame) / 30.0);
    renderNetLatency(net);
    ImGui::Separator();
    std::vector<mugen::sim::view::RoleDebugView> roles;
    mugen::sim::view::collectRoleDebug(world, roles);
    for (const auto& role : roles)
    {
        ImGui::Text("entity=%u role=%d level=%d status=%d pos=(%.2f, %.2f, %.2f)", role.entity.value, role.roleId,
                    role.level, role.state, role.position.x.toFloatForRender(), role.position.y.toFloatForRender(),
                    role.position.z.toFloatForRender());
    }
    ImGui::End();
}

void BattleDebugPanel::renderNetLatency(const BattleNetInfo& net)
{
    // 绿 / 黄 / 红：<100ms 流畅，<200ms 可接受，之后输入领先量会明显拉长。
    ImVec4 color(0.4f, 1.0f, 0.4f, 1.0f);
    if (net.m_rttMs >= 200)
        color = ImVec4(1.0f, 0.4f, 0.3f, 1.0f);
    else if (net.m_rttMs >= 100)
        color = ImVec4(1.0f, 0.85f, 0.3f, 1.0f);
    ImGui::TextColored(color, "延迟(RTT): %lld ms  抖动: %lld ms", static_cast<long long>(net.m_rttMs),
                       static_cast<long long>(net.m_jitterMs));
    ImGui::Text("输入领先: %u 帧 (~%u ms)", net.m_leadFrames, net.m_leadFrames * net.m_frameMs);
    ImGui::Text("本地输入延迟: %u 帧 (~%u ms) [%s]", net.m_localDelayFrames, net.m_localDelayFrames * net.m_frameMs,
                net.m_localDelayMode);
}
}  // namespace gameui
