#pragma once

#include "ui/core/FeatureId.h"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gameui
{

struct NpcFunctionFacts
{
    int32_t sourceCode = 0;
    std::string name;
    int32_t openLevel = 0;
    std::vector<int32_t> subsystems;
};

enum class NpcFunctionStatus
{
    Ready,
    NoFunction,
    DataUnavailable,
    UnknownFunction,
    MalformedFunction,
    Disabled,
    Locked,
    UnsupportedFunction,
    UnsupportedArguments,
};

struct NpcFunctionResolution
{
    NpcFunctionStatus status = NpcFunctionStatus::NoFunction;
    // Present only for a supported final screen; callers must check status before opening.
    std::optional<FeatureId> feature;
    int32_t requiredLevel = 0;
    int32_t resolvedSourceCode = 0;
    std::optional<std::string_view> label;
};

// Owns validated exported text and function facts. Queries perform no IO or state changes.
class NpcInteractionData
{
public:
    // Both documents must be complete. Failure clears all previous data and returns an English error.
    bool load(std::string_view textJson, std::string_view functionsJson, std::string& error);
    bool loaded() const { return m_loaded; }

    // Missing, empty and whitespace-only text is unresolved. Views remain valid until load/destruction.
    std::optional<std::string_view> name(int32_t npcId) const;
    std::optional<std::string_view> speech(int32_t textId) const;
    // Chat ids identify independent alternatives; this lookup never joins or splits dialogue pages.
    std::optional<std::string_view> chat(int32_t textContentId) const;
    const NpcFunctionFacts* functionFacts(int32_t sourceCode) const;

    // Only systemId.front() is a route; remaining values are unsupported constructor arguments.
    NpcFunctionResolution resolve(std::span<const int32_t> systemId, int32_t roleLevel) const;

private:
    bool m_loaded = false;
    std::map<int32_t, std::string> m_names;
    std::map<int32_t, std::string> m_speech;
    std::map<int32_t, std::string> m_chat;
    std::map<int32_t, NpcFunctionFacts> m_functions;
};

}  // namespace gameui
