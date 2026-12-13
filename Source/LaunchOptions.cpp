#include "LaunchOptions.h"
#include "axmol.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"

#include <charconv>

#ifdef _WIN32
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#    include <shellapi.h>
#endif

std::unordered_map<std::string, std::string> LaunchOptions::s_options;

void LaunchOptions::init(int argc, char** argv)
{
    s_options.clear();
    for (int i = 1; i < argc; ++i)
    {
        if (argv[i])
            parseArg(argv[i]);
    }
}

#ifdef _WIN32
void LaunchOptions::initFromWin32CommandLine()
{
    s_options.clear();
    int argc     = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        return;
    for (int i = 1; i < argc; ++i)
    {
        const int size = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
        if (size <= 1)
            continue;
        std::string arg(static_cast<size_t>(size), '\0');
        if (WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, arg.data(), size, nullptr, nullptr) != size)
            continue;
        arg.pop_back();
        parseArg(arg);
    }
    LocalFree(argv);
}
#endif

std::string_view LaunchOptions::get(std::string_view key)
{
    const auto it = s_options.find(std::string(key));
    return it == s_options.end() ? std::string_view{} : std::string_view(it->second);
}

bool LaunchOptions::has(std::string_view key)
{
    return s_options.find(std::string(key)) != s_options.end();
}

namespace
{
bool parsePositive(std::string_view text, int32_t& value)
{
    if (text.empty())
        return false;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && value > 0;
}

std::optional<int32_t> resolveRole(std::string_view text)
{
    using namespace mugen::character_class;
    int32_t id = 0;
    if (parsePositive(text, id))
    {
        // 数字既可指定角色也可指定职业，沿用角色优先的解析顺序。
        if (fromRoleId(id))
            return id;
        if (const auto cls = fromId(id))
            return defaultRoleId(*cls);
    }
    if (text == "swordman")
        return defaultRoleId(mugen::CharacterClass::kSwordman);
    if (text == "ranger")
        return defaultRoleId(mugen::CharacterClass::kRanger);
    if (text == "mage")
        return defaultRoleId(mugen::CharacterClass::kMage);
    return std::nullopt;
}
}  // namespace

std::optional<gameui::LocalBattleParams> LaunchOptions::offlineBattle()
{
    if (!has("offline-room"))
        return std::nullopt;

    gameui::LocalBattleParams params;
    const auto& config = mugen::conf::Config::instance();
    if (!parsePositive(get("offline-room"), params.roomId) || !config.find<mugen::conf::RoomConfig>(params.roomId))
    {
        AXLOGE("Invalid offline room argument");
        return std::nullopt;
    }
    if (has("offline-role"))
    {
        const auto role = resolveRole(get("offline-role"));
        if (!role)
        {
            AXLOGE("Invalid offline role argument");
            return std::nullopt;
        }
        params.roleId = *role;
    }
    if (has("autotest-frames") && !parsePositive(get("autotest-frames"), params.autotestFrames))
    {
        AXLOGE("Invalid autotest frame argument");
        return std::nullopt;
    }
    if (has("offline-pet") && (!parsePositive(get("offline-pet"), params.petId) ||
                               !config.find<mugen::conf::PetConfig>(params.petId)))
    {
        AXLOGE("Invalid offline pet argument");
        return std::nullopt;
    }
    return params;
}

void LaunchOptions::parseArg(std::string_view arg)
{
    if (arg.size() <= 2 || arg.substr(0, 2) != "--")
        return;
    arg.remove_prefix(2);
    const size_t eq = arg.find('=');
    if (eq == 0)
        return;
    if (eq == std::string_view::npos)
        s_options[std::string(arg)].clear();
    else
        s_options[std::string(arg.substr(0, eq))] = std::string(arg.substr(eq + 1));
}
