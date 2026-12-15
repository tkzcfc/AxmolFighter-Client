#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace gameui::skill_presentation
{
std::string name(int32_t leafId);
std::string description(int32_t leafId);
enum class Page { Profession, Main, Slots };
bool ownsConflict(Page page);
bool ownsRetry(Page page);
std::string saveFeedback(Page page);
void confirmDraft(Page page, std::weak_ptr<void> subscription, bool retry, std::function<void()> afterDiscard = {});
}  // namespace gameui::skill_presentation
