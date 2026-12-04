#include "TownNpcInteraction.h"

#include <algorithm>
#include <utility>

namespace gameui
{
namespace
{
using mugen::sim::InputDirection;

bool isTalk(const mugen::TownNpcTarget& target)
{
    return target.npcType == 1 || target.npcType == 3;
}

std::optional<std::string> functionFeedback(const NpcFunctionResolution& resolution)
{
    switch (resolution.status)
    {
    case NpcFunctionStatus::Ready:
    case NpcFunctionStatus::NoFunction:
        return std::nullopt;
    case NpcFunctionStatus::Locked:
        return fmt::format("{}将在角色达到{}级后开放", resolution.label.value_or("该功能"),
                           resolution.requiredLevel);
    case NpcFunctionStatus::Disabled:
        return "该功能暂未开放";
    case NpcFunctionStatus::DataUnavailable:
    case NpcFunctionStatus::UnknownFunction:
    case NpcFunctionStatus::MalformedFunction:
    case NpcFunctionStatus::UnsupportedFunction:
    case NpcFunctionStatus::UnsupportedArguments:
        return "暂时无法使用此功能";
    }
    return std::nullopt;
}
}  // namespace

std::optional<NpcDialogueParams> makeTownNpcDialogue(
    const mugen::conf::NpcConfig& npc, const NpcInteractionData& data,
    const std::function<int32_t(int32_t, int32_t)>& random)
{
    std::vector<std::string_view> alternatives;
    for (const int32_t id : npc.chatText)
        if (id > 0)
            if (const auto text = data.chat(id))
                alternatives.push_back(*text);
    if (alternatives.empty())
    {
        AXLOGW("TownNpcInteraction: NPC {} has no resolved chat text", npc.id);
        return std::nullopt;
    }
    NpcDialogueParams params;
    params.npcId = npc.id;
    if (const auto name = data.name(npc.id))
        params.name = *name;
    else
        AXLOGW("TownNpcInteraction: NPC {} has no resolved name", npc.id);
    params.text = alternatives[static_cast<size_t>(random(0, static_cast<int32_t>(alternatives.size() - 1)))];
    params.portraitResourceId = npc.npcExpression;
    return params;
}

TownNpcInteraction::TownNpcInteraction(TownNpcInteractionServices services)
    : m_services(std::move(services)), m_approach(std::make_unique<TownNpcApproach>())
{
}

TownNpcInteraction::~TownNpcInteraction()
{
    shutdown();
}

void TownNpcInteraction::bindPointer(fairygui::GComponent& background)
{
    m_background = &background;
    const auto weak = weak_from_this();
    const fairygui::EventTag tag(this);
    background.addEventListener(fairygui::UIEventType::TouchBegin, [weak](fairygui::EventContext* context) {
        if (const auto self = weak.lock())
            self->pointerBegin(context);
    }, tag);
    background.addEventListener(fairygui::UIEventType::TouchEnd, [weak](fairygui::EventContext* context) {
        if (const auto self = weak.lock())
            self->pointerEnd(context);
    }, tag);
    background.addEventListener(fairygui::UIEventType::Exit, [weak](fairygui::EventContext*) {
        if (const auto self = weak.lock())
            self->cancel();
    }, tag);
    background.displayObject()->schedule([weak](float) {
        if (const auto self = weak.lock())
            self->refreshBoundary();
    }, "townNpcBoundary");
}

bool TownNpcInteraction::worldInputBlocked() const
{
    return m_shutdown || !m_services.townActive() || m_services.overlayPresent(nullptr) ||
           m_approach->inputLocked();
}

void TownNpcInteraction::refreshBoundary()
{
    if (m_shutdown)
        return;
    const auto dialogue = m_dialogue.lock();
    const bool blocked = !m_services.townActive() || m_services.overlayPresent(dialogue.get());
    const bool interrupted = m_dialoguePending && m_services.uiSequence() != m_dialogueSequence;
    if ((blocked && !m_boundaryBlocked) || interrupted ||
        (m_selected && !validSelection()) || (m_pointer && !validTarget(m_pointer->target)))
        cancel();
    m_boundaryBlocked = blocked;
}

void TownNpcInteraction::pointerBegin(fairygui::EventContext* context)
{
    refreshBoundary();
    const auto* input = context->getInput();
    if (worldInputBlocked() || m_pointer || input->getTarget() != m_background.ptr() ||
        input->getButton() != ax::EventMouse::MouseButton::BUTTON_LEFT)
        return;
    auto target = m_services.pick(fairygui::GRoot::getInstance()->rootToWorld(input->getPosition()));
    if (!target || !isTalk(*target))
        return;
    m_pointer = PointerOwner{input->getTouchId(), *target};
    m_services.setPressed(target->handle);
    context->captureTouch();
}

void TownNpcInteraction::pointerEnd(fairygui::EventContext* context)
{
    if (m_shutdown)
        return;
    refreshBoundary();
    if (!m_pointer || context->getInput()->getTouchId() != m_pointer->pointerId)
        return;
    const auto pressed = *m_pointer;
    cancelPointer();
    const auto* input = context->getInput();
    // 取消事件的目标是 GRoot；即使保留了最后一个身体内坐标也不能调用。
    if (worldInputBlocked() || input->getTarget() != m_background.ptr())
        return;
    const auto target = m_services.pick(fairygui::GRoot::getInstance()->rootToWorld(input->getPosition()));
    if (!target || target->npcId != pressed.target.npcId || !(target->handle == pressed.target.handle))
        return;
    select(*target);
}

void TownNpcInteraction::cancelPointer()
{
    if (!m_pointer)
        return;
    m_pointer.reset();
    m_services.setPressed(std::nullopt);
}

TownNpcIdentity TownNpcInteraction::selectedIdentity() const
{
    return {m_occurrence, static_cast<size_t>(m_selected->handle.placementSlot), m_selected->npcId};
}

bool TownNpcInteraction::validSelection() const
{
    return validTarget(*m_selected);
}

bool TownNpcInteraction::validTarget(const mugen::TownNpcTarget& target) const
{
    const auto resolved = m_services.query(target.handle);
    return resolved && resolved->npcId == target.npcId && resolved->handle == target.handle;
}

void TownNpcInteraction::select(const mugen::TownNpcTarget& target)
{
    cancel();
    if (!m_hero || !isTalk(target) || !validTarget(target))
        return;
    m_selected = target;
    TownNpcApproachStart request;
    request.target = selectedIdentity();
    request.heroPosition = {m_hero->position.x, m_hero->position.z};
    request.authoredPosition = {mugen::Fixed::fromInt(target.groundX), mugen::Fixed::fromInt(target.groundZ)};
    request.offset = {mugen::Fixed::fromInt(m_services.random(-5, 5)),
                      mugen::Fixed::fromInt(m_services.random(-5, 5))};
    request.logicFrame = m_services.logicFrame();
    if (!m_approach->start(request))
        cancel();
}

void TownNpcInteraction::updateApproach(const mugen::sim::VisualEntityView& hero)
{
    if (!m_selected || !m_approach->active())
        return;
    TownNpcApproachStep step;
    step.logicFrame = m_services.logicFrame();
    step.heroPosition = {hero.position.x, hero.position.z};
    step.maxLogicStep = m_services.maxLogicStep;
    if (validSelection())
    {
        step.resolvedTarget = selectedIdentity();
        if (m_services.touching(m_selected->handle, hero))
            step.contact = step.resolvedTarget;
    }
    m_approach->update(step);
}

std::optional<mugen::sim::PlayerInput> TownNpcInteraction::sample(const mugen::sim::VisualEntityView& hero,
                                                               mugen::sim::InputSampler& sampler, bool inputReady)
{
    if (m_shutdown || !inputReady)
    {
        if (!m_forceNeutral && m_lastDirection == InputDirection::Neutral)
            return std::nullopt;
        auto input = sampler.sample(0);
        input.direction = InputDirection::Neutral;
        m_forceNeutral = false;
        m_lastDirection = InputDirection::Neutral;
        return input;
    }
    m_hero = hero;
    refreshBoundary();
    const bool physicalChanged = sampler.hasChange();
    auto input = sampler.sample(0);
    if (input.direction != InputDirection::Neutral && m_approach->active())
        manualInput();
    updateApproach(hero);
    if (m_approach->phase() == TownNpcApproachPhase::Unreached)
        cancel();
    if (const auto direction = m_approach->takeMoveIntent())
        m_autoDirection = *direction;
    input.direction = m_approach->active() ? m_autoDirection : input.direction;
    if (worldInputBlocked() || m_forceNeutral)
        input.direction = InputDirection::Neutral;
    const bool emit = physicalChanged || m_forceNeutral || input.direction != m_lastDirection;
    m_forceNeutral = false;
    m_lastDirection = input.direction;
    return emit ? std::optional{input} : std::nullopt;
}

void TownNpcInteraction::initializeContacts(const mugen::sim::VisualEntityView& hero)
{
    m_hero = hero;
    m_contacts.clear();
    for (const auto& target : m_services.targets())
        if (target.npcType == 2)
            m_contacts.push_back({target.handle, false});
}

void TownNpcInteraction::observeContacts(const mugen::sim::VisualEntityView& hero)
{
    if (m_shutdown)
        return;
    m_hero = hero;
    refreshBoundary();
    updateApproach(hero);
    if (const auto ready = m_approach->takeReady(); ready && m_selected && *ready == selectedIdentity())
        openDialogue();

    // 先更新所有进入沿，再路由一个功能；阻挡期间的接触也不能成为延迟触发。
    std::optional<mugen::TownNpcTarget> entered;
    std::vector<ContactLatch> next;
    for (const auto& target : m_services.targets())
    {
        if (target.npcType != 2)
            continue;
        const bool inside = m_services.touching(target.handle, hero);
        const auto old = std::find_if(m_contacts.begin(), m_contacts.end(), [&target](const ContactLatch& latch) {
            return latch.handle == target.handle;
        });
        if (inside && (old == m_contacts.end() || !old->inside) && !entered)
            entered = target;
        next.push_back({target.handle, inside});
    }
    m_contacts = std::move(next);
    if (!entered || m_selected || worldInputBlocked() || !validTarget(*entered))
        return;
    const auto resolution = m_services.feature(entered->npcId);
    if (resolution.status != NpcFunctionStatus::NoFunction)
    {
        cancel();
        dispatchFunction(resolution);
    }
}

void TownNpcInteraction::openDialogue()
{
    if (m_dialoguePending || !m_selected || !m_services.townActive() ||
        m_services.overlayPresent(nullptr) || !validSelection())
        return;
    if (m_services.levelGateBeforeDialogue(m_selected->npcId))
    {
        const auto resolution = m_services.feature(m_selected->npcId);
        if (resolution.status == NpcFunctionStatus::Locked)
        {
            cancel();
            dispatchFunction(resolution);
            return;
        }
    }
    auto params = m_services.dialogue(m_selected->npcId);
    if (!params)
    {
        cancel();
        return;
    }
    const auto occurrence = m_occurrence;
    const auto weak = weak_from_this();
    params->onClosed = [weak, occurrence](bool completed) {
        if (const auto self = weak.lock())
            self->dialogueClosed(occurrence, completed);
    };
    m_dialoguePending = true;
    m_dialogue = m_services.openDialogue(std::move(*params));
    m_dialogueSequence = m_services.uiSequence();
    m_forceNeutral = true;
    if (m_dialogue.expired())
        cancel();
}

void TownNpcInteraction::dialogueClosed(uint64_t occurrence, bool completed)
{
    if (m_shutdown || occurrence != m_occurrence || !m_dialoguePending)
        return;
    const auto dialogue = m_dialogue.lock();
    const bool current = completed && dialogue && dialogue->getState() == UIState::Hidden &&
                         m_services.townActive() && validSelection() &&
                         !m_services.overlayPresent(nullptr) && m_services.uiSequence() == m_dialogueSequence;
    std::optional<NpcFunctionResolution> resolution;
    if (current)
        resolution = m_services.feature(m_selected->npcId);
    // 先消费发生身份；功能打开可能立刻引起宿主的离场或界面回调。
    cancel();
    if (resolution)
        dispatchFunction(*resolution);
}

void TownNpcInteraction::dispatchFunction(const NpcFunctionResolution& resolution)
{
    if (resolution.status == NpcFunctionStatus::Ready)
        m_services.openFeature(*resolution.feature);
    else if (const auto message = functionFeedback(resolution))
        m_services.feedback(*message);
}

void TownNpcInteraction::manualInput()
{
    if (!m_approach->active())
        return;
    cancel();
    m_forceNeutral = false;
}

void TownNpcInteraction::cancel()
{
    if (m_shutdown)
        return;
    ++m_occurrence;
    cancelPointer();
    m_selected.reset();
    m_approach->cancel();
    m_autoDirection = InputDirection::Neutral;
    m_forceNeutral = true;
    m_dialoguePending = false;
    const auto dialogue = m_dialogue.lock();
    m_dialogue.reset();
    if (dialogue)
        dialogue->cancel();
}

void TownNpcInteraction::shutdown()
{
    if (m_shutdown)
        return;
    cancel();
    m_shutdown = true;
    if (auto* background = m_background.ptr())
    {
        const fairygui::EventTag tag(this);
        background->removeEventListener(fairygui::UIEventType::TouchBegin, tag);
        background->removeEventListener(fairygui::UIEventType::TouchEnd, tag);
        background->removeEventListener(fairygui::UIEventType::Exit, tag);
        background->displayObject()->unschedule("townNpcBoundary");
        if (auto* root = fairygui::GRoot::getInstance())
            root->getInputProcessor()->removeTouchMonitor(background);
    }
    m_background = nullptr;
    m_services = {};
}
}  // namespace gameui
