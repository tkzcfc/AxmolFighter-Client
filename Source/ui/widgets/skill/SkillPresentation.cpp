#include "SkillPresentation.h"
#include "SkillLocalState.h"
#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/ProfessionTables.h"
#include "ui/widgets/common/MessageDialog.h"

#include "axmol.h"
#include "rapidjson/document.h"
#include "rapidjson/error/en.h"

#include <unordered_set>

namespace gameui::skill_presentation
{
namespace
{
constexpr auto kTextPath = "/UI/skill_text.json";

class SkillTextCache
{
public:
    SkillTextCache()
    {
        const auto text = ax::FileUtils::getInstance()->getStringFromFile(kTextPath);
        if (text.empty())
        {
            AXLOGE("SkillPresentation: cannot read {}", kTextPath);
            m_document.SetObject();
            return;
        }
        m_document.Parse<rapidjson::kParseValidateEncodingFlag>(text.data(), text.size());
        if (m_document.HasParseError())
        {
            AXLOGE("SkillPresentation: cannot parse {} at offset {}: {}", kTextPath,
                   m_document.GetErrorOffset(), rapidjson::GetParseError_En(m_document.GetParseError()));
            m_document.SetObject();
        }
        else if (!m_document.IsObject())
        {
            AXLOGE("SkillPresentation: expected an object in {}", kTextPath);
            m_document.SetObject();
        }
    }

    std::string text(int32_t leafId, const char* field, const char* errorText)
    {
        const auto key = std::to_string(leafId);
        const auto record = m_document.FindMember(key.c_str());
        if (record != m_document.MemberEnd() && record->value.IsObject())
        {
            const auto value = record->value.FindMember(field);
            if (value != record->value.MemberEnd() && value->value.IsString() && value->value.GetStringLength() > 0)
                return {value->value.GetString(), value->value.GetStringLength()};
        }
        if (m_reportedMissing.insert(leafId).second)
            AXLOGE("SkillPresentation: missing or invalid text for leaf {} in {}", leafId, kTextPath);
        return errorText;
    }

private:
    rapidjson::Document m_document;
    std::unordered_set<int32_t> m_reportedMissing;
};

SkillTextCache& cache()
{
    static SkillTextCache instance;
    return instance;
}
}  // namespace

std::string name(int32_t leafId)
{
    return cache().text(leafId, "name", "技能名称加载失败");
}

std::string description(int32_t leafId)
{
    return cache().text(leafId, "description", "技能说明加载失败，请检查资源是否完整。");
}

namespace
{
bool owns(Page page, SkillSave::Kind kind)
{
    switch (kind)
    {
    case SkillSave::Kind::Profession: return page == Page::Profession;
    case SkillSave::Kind::Upgrade: return page == Page::Main;
    case SkillSave::Kind::Slots: return page == Page::Slots || page == Page::Main;
    }
    return false;
}

std::string targetText(const SkillSave::Retry& action)
{
    switch (action.kind)
    {
    case SkillSave::Kind::Profession:
    {
        const auto* row = mugen::conf::Config::instance().find<mugen::conf::ProfessionConfig>(action.target);
        return row ? "转职为「" + row->name + "」" : std::string{};
    }
    case SkillSave::Kind::Upgrade:
        return "技能升级「" + name(action.leaf) + "」（编号 " + std::to_string(action.leaf) + "）" +
               std::to_string(action.expected) + " 级 → " + std::to_string(action.expected + 1) + " 级";
    case SkillSave::Kind::Slots:
    {
        std::string text = "技能装配（槽位 → 技能）";
        for (const auto& slot : SkillLocalState::instance().slotBindings())
        {
            text += "\n" + slot.label + " → ";
            text += slot.leafId ? name(slot.leafId) + "（" + std::to_string(slot.leafId) + "）" : "空槽";
        }
        return text;
    }
    }
    return {};
}
}  // namespace

bool ownsConflict(Page page)
{
    const auto action = SkillLocalState::instance().conflictAction();
    return action && owns(page, action->kind);
}

bool ownsRetry(Page page)
{
    const auto action = SkillLocalState::instance().retryAction();
    return action && owns(page, action->kind);
}

std::string saveFeedback(Page page)
{
    const auto& state = SkillLocalState::instance();
    if (const auto action = state.conflictAction())
    {
        if (!owns(page, action->kind))
        {
            switch (action->kind)
            {
            case SkillSave::Kind::Profession: return "转职尚未完成，请回转职界面核对。";
            case SkillSave::Kind::Upgrade: return "技能升级尚未完成，请回技能界面核对。";
            case SkillSave::Kind::Slots: return "技能装配尚未完成，请回技能界面核对。";
            }
        }
        if (state.retryAction() != action)
        {
            switch (action->kind)
            {
            case SkillSave::Kind::Profession: return "原转职目标已失效，无法重试。请返回放弃本次转职。";
            case SkillSave::Kind::Upgrade: return "职业或技能等级已变化，无法重试。请返回放弃本次升级。";
            case SkillSave::Kind::Slots: return "原技能装配已失效，无法重试。请返回放弃本次装配。";
            }
        }
        const auto label = action->kind == SkillSave::Kind::Slots ? "技能装配" : targetText(*action);
        return label + "：" + state.saveMessage() + "。返回可放弃。";
    }
    if (state.resultUnknown())
        return "结果待确认，请重新登录选角核对。重登会清除未提交的编辑。";
    if (state.saving())
        return state.saveMessage() + "，可先离开。";
    return state.saveMessage();
}

void confirmDraft(Page page, std::weak_ptr<void> subscription, bool retry, std::function<void()> afterDiscard)
{
    const auto& state = SkillLocalState::instance();
    const auto action = state.conflictAction();
    const auto retryTarget = state.retryAction();
    if (subscription.expired() || !action || !owns(page, action->kind) || (retry && retryTarget != action))
        return;
    const auto identity = AppContext::get().gameSession()->party.identity();
    const auto revision = state.slotSaveState().revision;
    const auto character = state.characterId();
    const auto profession = state.professionId();
    const auto slots = state.slotToLeaf();
    const auto target = targetText(*action);
    if (retry && target.empty())
    {
        MessageDialog::show("无法读取目标职业，请返回放弃本次转职。");
        return;
    }
    const bool invalid = retryTarget != action;
    const std::string question = retry ? "确认重新提交？" :
                                 invalid ? "原目标已失效，确认放弃这次修改？" : "确认放弃这次修改？";
    const auto label = target.empty() ? "转职（原职业编号 " + std::to_string(action->target) + "）" : target;
    MessageDialog::show(question + "\n" + label,
        [=]() {
            if (subscription.expired())
                return;
            auto& current = SkillLocalState::instance();
            const auto* session = AppContext::get().gameSession();
            if (!session || !session->party.matches(identity) || identity.characterId != character ||
                session->selectedCharacterID != character || session->selectedCharacter.characterID != character ||
                session->selectedCharacter.professionId != profession || current.characterId() != character ||
                current.professionId() != profession || current.slotSaveState().revision != revision ||
                current.conflictAction() != action || current.retryAction() != retryTarget ||
                current.slotToLeaf() != slots || targetText(*action) != target)
                return;
            if (retry)
                current.retryDraft();
            else
            {
                current.discardDraft();
                if (afterDiscard && !subscription.expired())
                    afterDiscard();
            }
        }, [] {}, MessageDialog::BackPolicy::Cancel);
}
}  // namespace gameui::skill_presentation
