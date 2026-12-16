#include "SummaryExport.h"
#include "../summary/SummaryCompare.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/debug/AiTrace.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/avatar/data/AvatarAssetCache.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <cinttypes>
#include <climits>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using namespace mugen;
using namespace mugen::sim;

// 工具版本号。
constexpr const char* kVersion = "mugen_sim_cli 1.0 (snapshot v24)";

// 场景清单条目。
struct ManifestEntry
{
    std::string name;
    std::string script;
    int32_t room = 0;
    int32_t occupation = 1;
    int32_t level = 1;
    uint64_t seed = 31;
    uint64_t frames = 700;
    int32_t copy = 0;
    // 可选职业装配；省略时使用创角职业默认值。
    conf::ProfessionId professionId = conf::ProfessionId::None;
};

// 打印用法。
void usage()
{
    std::fprintf(stderr,
                 "Usage:\n"
                 "  mugen_sim_cli --version\n"
                 "  mugen_sim_cli run-empty --frames N\n"
                 "  mugen_sim_cli run-summary --scenario <name> --crit min|max [--manifest path] [--output path]\n"
                 "  mugen_sim_cli compare-scenario --scenario <name> --crit min|max [--manifest path]\n"
                 "  mugen_sim_cli compare-scenario --all [--manifest path]\n"
                 "  mugen_sim_cli run-ai-room <roomId> --frames N [--class 1-7] [--seed N] [--level N] [--stall N] [--ai-trace <path>]\n"
                 "  mugen_sim_cli compare-summary <golden> <actual> [--deviations file]\n"
                  "script rows: frame slot dir <Neutral|Up|UpRight|Right|DownRight|Down|DownLeft|Left|UpLeft>\n"
                  "script rows: frame slot <press|release|tap> <Key>\n"
                 "script rows: frame cmd <revive|return>\n"
                 "export-summary also accepts: frame buff <hero|dummy1|dummy2|all-dummies> <buffId>\n");
}

// 解析非负整数。
bool parseNumber(std::string_view text, uint64_t& value)
{
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size();
}

// 挂载 Content VFS 并加载配置。
void loadAssets()
{
    if (!test::ensureContentVfs())
        throw std::runtime_error("Cannot mount Content VFS");
    auto& config = conf::Config::instance();
    if (!config.loaded() && !config.load("/mugen/config/config.bin"))
        throw std::runtime_error("Cannot load config.bin");
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded() && !avatar.load("/mugen/config/avatar.bin"))
        throw std::runtime_error("Cannot load avatar.bin");
}

// 读取房间配置构建世界设置。
WorldSetup roomSetup(int32_t roomId, uint64_t seed)
{
    WorldSetup setup;
    setup.seed   = seed;
    setup.mode   = WorldMode::Battle;
    setup.roomId = roomId;
    return setup;
}

// 按职业装配离线技能并进入房间的战斗世界，供脚本驱动。
World combatWorld(int32_t roomId, uint64_t seed, int32_t occupation, int32_t level = 1, int32_t copyId = 0,
                  conf::ProfessionId professionId = conf::ProfessionId::None)
{
    loadAssets();
    World world;
    auto setup = roomSetup(roomId, seed);
    const auto characterClass = character_class::fromId(occupation);
    if (!characterClass)
        throw std::invalid_argument("Unknown character class: " + std::to_string(occupation));
    const auto roleId = character_class::defaultRoleId(*characterClass);
    if (!roleId)
        throw std::invalid_argument("Character class has no default role: " + std::to_string(occupation));
    PlayerSetup player = professionId != conf::ProfessionId::None
                             ? mugen::loadout::defaultSetup(*roleId, professionId)
                             : mugen::loadout::defaultSetup(*roleId);
    player.level  = level;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.copyId           = copyId;
    setup.aiEnabled        = false;
    setup.useScenarioHooks = false;
    if (bootstrapBattle(world, setup).empty())
        throw std::runtime_error("Cannot enter room " + std::to_string(roomId));
    return world;
}

// 与 combatWorld 相同但开启怪物 AI，供 AI 冒烟测试。
World combatWorldAi(int32_t roomId, uint64_t seed, int32_t occupation, int32_t level = 1)
{
    loadAssets();
    World world;
    auto setup = roomSetup(roomId, seed);
    const auto characterClass = character_class::fromId(occupation);
    if (!characterClass)
        throw std::invalid_argument("Unknown character class: " + std::to_string(occupation));
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(*characterClass));
    player.level  = level;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.copyId           = 0;
    setup.aiEnabled        = true;
    setup.useScenarioHooks = false;
    if (bootstrapBattle(world, setup).empty())
        throw std::runtime_error("Cannot enter room " + std::to_string(roomId));
    return world;
}

// 统计存活的敌对角色数量。
size_t countEnemies(World& world)
{
    size_t count = 0;
    world.ecs().each<IdentityComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const HealthComponent& health) {
            if (world.ecs().has<DespawningComponent>(entity))
                return;
            const EntityRoleType type = identity.roleType;
            if (((type >= EntityRoleType::kMonster && type <= EntityRoleType::kBoss) ||
                 (type >= EntityRoleType::kCopperOre && type <= EntityRoleType::kGoldOre)) &&
                health.hp > Fixed{})
                ++count;
        });
    return count;
}

// 直接写入 CLI 的缓冲流，不在世界中累积节点日志。
class AiTraceFile final : public sim::debug::AiTraceSink
{
public:
    explicit AiTraceFile(const std::string& path) : m_output(path, std::ios::binary)
    {
        if (!m_output)
            throw std::runtime_error("Cannot open AI trace: " + path);
        m_output.exceptions(std::ios::failbit | std::ios::badbit);
        m_output << "frame\tentity\ttreeId\tnodeId\tbranch\tstatus\n";
    }

    void record(const sim::debug::AiTraceEvent& event) override
    {
        m_output << event.frame << '\t' << event.entity.value << '\t' << event.treeId << '\t' << event.nodeId << '\t'
                 << event.branch << '\t';
        if (!event.status)
        {
            m_output << "skipped\n";
            return;
        }
        switch (*event.status)
        {
        case ai::BehaviorStatus::Failure:
            m_output << "failure\n";
            break;
        case ai::BehaviorStatus::Success:
            m_output << "success\n";
            break;
        case ai::BehaviorStatus::Running:
            m_output << "running\n";
            break;
        }
    }

    void close() { m_output.close(); }

private:
    std::ofstream m_output;
};

// run-ai-room：开启 AI 跑完整关卡，输出胜负、是否卡死；进程断言/崩溃即失败。
int runAiRoom(int argc, char** argv)
{
    const char* usageText =
        "Expected run-ai-room <roomId> --frames N [--class 1-7] [--seed N] [--level N] [--stall N] [--ai-trace <path>]";
    std::string tracePath;
    int32_t roomId = 2010101;
    uint64_t frames = 3000;
    int32_t occupation = 1;
    uint64_t seed = 31;
    int32_t level = 1;
    uint64_t stallFrames = 600;
    if (argc < 5)
        throw std::invalid_argument(usageText);
    {
        uint64_t value = 0;
        if (!parseNumber(argv[2], value) || value > INT32_MAX)
            throw std::invalid_argument(usageText);
        roomId = static_cast<int32_t>(value);
    }
    for (int index = 3; index < argc; ++index)
    {
        const std::string_view arg(argv[index]);
        if (index + 1 >= argc)
            throw std::invalid_argument(usageText);
        const std::string value = argv[++index];
        if (arg == "--ai-trace")
        {
            if (value.empty() || !tracePath.empty() || value.starts_with("--"))
                throw std::invalid_argument(usageText);
            tracePath = value;
            continue;
        }
        uint64_t number         = 0;
        if (!parseNumber(value, number))
            throw std::invalid_argument(usageText);
        if (arg == "--frames")
            frames = number;
        else if (arg == "--class")
            occupation = static_cast<int32_t>(number);
        else if (arg == "--seed")
            seed = number;
        else if (arg == "--level")
            level = static_cast<int32_t>(number);
        else if (arg == "--stall")
            stallFrames = number;
        else
            throw std::invalid_argument(usageText);
    }

    World world = combatWorldAi(roomId, seed, occupation, level);
    std::optional<AiTraceFile> trace;
    std::optional<sim::debug::ScopedAiTrace> scope;
    if (!tracePath.empty())
        scope.emplace(world, trace.emplace(tracePath));
    const auto finish = [&](int result) {
        if (trace)
            trace->close();
        return result;
    };

    int32_t lastState        = -1;
    size_t lastEnemies       = 0;
    int64_t lastHeroHp       = -1;
    uint64_t lastProgress    = 0;
    const Entity hero        = world.ecs().singleton<PlayerSlots>().entities.empty()
                                   ? Entity{}
                                   : world.ecs().singleton<PlayerSlots>().entities.begin()->second;
    for (uint64_t frame = 1; frame <= frames; ++frame)
    {
        FrameInput input;
        input.frame = frame;
        // 一直按住右，每 24 帧点按一次普攻。
        PlayerInput player;
        player.slot      = 0;
        player.direction = InputDirection::Right;
        if (frame % 24 == 0)
        {
            player.pressed  = InputKey::Attack;
            player.released = InputKey::Attack;
        }
        input.players.push_back(player);
        if (!world.tick(input))
            throw std::runtime_error("World rejected frame input");

        const auto& room = world.ecs().singleton<sim::RoomState>();
        if (room.victory || room.failure)
        {
            std::printf("run-ai-room room=%d result=%s frame=%llu enemies=%zu heroHp=%lld\n", roomId,
                        room.victory ? "victory" : "failure",
                        static_cast<unsigned long long>(frame), countEnemies(world),
                        static_cast<long long>(hero.value != 0 && world.ecs().has<HealthComponent>(hero)
                                                   ? world.ecs().get<HealthComponent>(hero).hp.toInt()
                                                   : 0));
            return finish(0);
        }
        const size_t enemies = countEnemies(world);
        const int64_t heroHp = hero.value == 0 || !world.ecs().alive(hero) || !world.ecs().has<HealthComponent>(hero)
                                   ? 0
                                   : world.ecs().get<HealthComponent>(hero).hp.toInt();
        const int32_t state = static_cast<int32_t>(room.state);
        if (state != lastState || enemies != lastEnemies || heroHp != lastHeroHp)
        {
            lastState     = state;
            lastEnemies   = enemies;
            lastHeroHp    = heroHp;
            lastProgress  = frame;
        }
        if (frame - lastProgress > stallFrames)
        {
            std::printf("run-ai-room room=%d stalled at frame=%llu (no progress for %llu frames, state=%d enemies=%zu heroHp=%lld)\n",
                        roomId, static_cast<unsigned long long>(frame),
                        static_cast<unsigned long long>(stallFrames), state, enemies,
                        static_cast<long long>(heroHp));
            return finish(1);
        }
    }
    std::printf("run-ai-room room=%d reached frame cap=%llu without outcome (state=%d enemies=%zu heroHp=%lld)\n", roomId,
                static_cast<unsigned long long>(frames), lastState, lastEnemies,
                static_cast<long long>(lastHeroHp));
    return finish(1);
}

// 脚本按键名 → InputKey。
std::optional<InputKey> parseKeyName(const std::string& name)
{
    static const std::map<std::string, InputKey> kKeys = {
        {"Attack", InputKey::Attack},     {"Jump", InputKey::Jump},         {"Skill", InputKey::Skill},
        {"Dodge", InputKey::Dodge},       {"Crazy", InputKey::Crazy},       {"Awaken", InputKey::Awaken},
        {"Artifact1", InputKey::Artifact1}, {"Artifact2", InputKey::Artifact2},
        {"Hotbar1", InputKey::Hotbar1},   {"Hotbar2", InputKey::Hotbar2},   {"Hotbar3", InputKey::Hotbar3},
        {"Hotbar4", InputKey::Hotbar4},   {"Hotbar5", InputKey::Hotbar5},   {"Hotbar6", InputKey::Hotbar6},
        {"Hotbar7", InputKey::Hotbar7},   {"Hotbar8", InputKey::Hotbar8},   {"Hotbar9", InputKey::Hotbar9},
        {"Hotbar10", InputKey::Hotbar10}, {"Hotbar11", InputKey::Hotbar11}, {"Hotbar12", InputKey::Hotbar12},
        {"Hotbar13", InputKey::Hotbar13}, {"Hotbar14", InputKey::Hotbar14},
        {"Hotbar15", InputKey::Hotbar15}, {"Hotbar16", InputKey::Hotbar16},
    };
    const auto it = kKeys.find(name);
    if (it == kKeys.end())
        return std::nullopt;
    return it->second;
}
// 脚本方向名 → InputDirection。
std::optional<InputDirection> parseDirectionName(const std::string& name)
{
    static const std::map<std::string, InputDirection> kDirections = {
        {"Neutral", InputDirection::Neutral},     {"Up", InputDirection::Up},
        {"UpRight", InputDirection::UpRight},     {"Right", InputDirection::Right},
        {"DownRight", InputDirection::DownRight}, {"Down", InputDirection::Down},
        {"DownLeft", InputDirection::DownLeft},   {"Left", InputDirection::Left},
        {"UpLeft", InputDirection::UpLeft},
    };
    const auto it = kDirections.find(name);
    if (it == kDirections.end())
        return std::nullopt;
    return it->second;
}

// 读取脚本：输入行 frame slot dir|press|release|tap <名字>，以及 frame buff target buffId、frame cmd <命令>。
// 同帧同槽位的多行合并成一份 PlayerInput；按住状态跨帧延续。
struct LoadedScript
{
    std::map<uint64_t, FrameInput> inputs;
    std::vector<sim_cli::BuffInject> buffs;
};
LoadedScript loadScript(const std::string& path, uint64_t frames)
{
    std::ifstream file(path);
    if (!file)
        throw std::runtime_error("Cannot open command script: " + path);
    LoadedScript script;
    // 各槽位按住状态与最近写入的帧。
    struct SlotState
    {
        PlayerInput input;
        uint64_t frame = 0;
    };
    std::map<uint32_t, SlotState> states;
    std::string line;
    uint64_t lineNumber = 0;
    while (std::getline(file, line))
    {
        ++lineNumber;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line.front() == '#')
            continue;
        std::istringstream row(line);
        uint64_t frame = 0;
        std::string head;
        if (!(row >> frame >> head))
            throw std::invalid_argument("Invalid command script line " + std::to_string(lineNumber));
        if (head == "buff")
        {
            std::string target;
            int64_t buffId = 0;
            std::string extra;
            if (!(row >> target >> buffId) || (row >> extra) || frame == 0 || frame > frames || buffId <= 0 ||
                buffId > INT32_MAX ||
                (target != "hero" && target != "dummy1" && target != "dummy2" && target != "all-dummies"))
                throw std::invalid_argument("Invalid command script line " + std::to_string(lineNumber));
            script.buffs.push_back({frame, target, static_cast<int32_t>(buffId)});
            continue;
        }
        if (head == "cmd")
        {
            std::string command;
            std::string extra;
            if (!(row >> command) || (row >> extra) || frame == 0 || frame > frames)
                throw std::invalid_argument("Invalid command script line " + std::to_string(lineNumber));
            SystemCommand systemCommand;
            if (command == "revive")
                systemCommand = ReviveCommand{0};
            else if (command == "return")
                systemCommand = ReturnToTownCommand{0};
            else
                throw std::invalid_argument("Invalid command script line " + std::to_string(lineNumber));
            auto& input = script.inputs[frame];
            input.frame = frame;
            input.systemCommands.push_back(std::move(systemCommand));
            continue;
        }
        uint32_t slot = 0;
        const auto [slotEnd, slotError] = std::from_chars(head.data(), head.data() + head.size(), slot);
        std::string verb;
        std::string name;
        std::string extra;
        if (slotError != std::errc{} || slotEnd != head.data() + head.size() || !(row >> verb >> name) ||
            (row >> extra) || frame == 0 || frame > frames)
            throw std::invalid_argument("Invalid command script line " + std::to_string(lineNumber));
        auto& state = states[slot];
        if (frame < state.frame)
            throw std::invalid_argument("Script input lines must be in frame order, line " + std::to_string(lineNumber));
        if (state.frame != frame)
        {
            state.input          = unchangedInput(state.input);
            state.input.slot     = slot;
            state.frame          = frame;
        }
        auto& player = state.input;
        if (verb == "dir")
        {
            const auto direction = parseDirectionName(name);
            if (!direction)
                throw std::invalid_argument("Invalid direction on script line " + std::to_string(lineNumber));
            player.direction = *direction;
        }
        else
        {
            const auto key = parseKeyName(name);
            if (!key)
                throw std::invalid_argument("Invalid key on script line " + std::to_string(lineNumber));
            const bool held = hasAny(player.held, *key);
            if (verb == "press" && !held)
            {
                player.held |= *key;
                player.pressed |= *key;
            }
            else if (verb == "release" && held)
            {
                player.held &= ~*key;
                player.released |= *key;
            }
            else if (verb == "tap" && !held)
            {
                player.pressed |= *key;
                player.released |= *key;
            }
            else
                throw std::invalid_argument("Invalid key edge on script line " + std::to_string(lineNumber));
        }
        if (!isValidPlayerInput(player))
            throw std::invalid_argument("Invalid player input on script line " + std::to_string(lineNumber));
        auto& input = script.inputs[frame];
        input.frame = frame;
        auto existing = std::find_if(input.players.begin(), input.players.end(),
                                     [slot](const PlayerInput& p) { return p.slot == slot; });
        if (existing == input.players.end())
            input.players.push_back(player);
        else
            *existing = player;
    }
    return script;
}

// 读取场景清单：name script room class level seed frames [copy [professionId]]。
std::vector<ManifestEntry> loadManifest(const std::string& path)
{
    std::ifstream file(path);
    if (!file)
        throw std::runtime_error("Cannot open manifest: " + path);
    const auto slash      = path.find_last_of("/\\");
    const std::string dir = slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
    std::vector<ManifestEntry> entries;
    std::string line;
    int lineNo = 0;
    while (std::getline(file, line))
    {
        ++lineNo;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::istringstream row(line);
        ManifestEntry entry;
        std::string script;
        if (!(row >> entry.name) || entry.name[0] == '#')
            continue;
        if (!(row >> script >> entry.room >> entry.occupation >> entry.level >> entry.seed >> entry.frames))
            throw std::runtime_error("Invalid manifest line " + std::to_string(lineNo));
        if (row >> entry.copy)
        {
            int32_t profession = 0;
            if (row >> profession)
                entry.professionId = static_cast<conf::ProfessionId>(profession);
        }
        entry.script = (!script.empty() && script[0] == '/') ? script : dir + script;
        entries.push_back(std::move(entry));
    }
    return entries;
}

// run-empty：空世界推进 N 帧并输出最终哈希。
int runEmpty(int argc, char** argv)
{
    uint64_t frames = 0;
    bool haveFrames = false;
    for (int i = 2; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--frames") == 0)
            haveFrames = parseNumber(argv[i + 1], frames);
    if (!haveFrames)
    {
        usage();
        return 2;
    }
    World world;
    WorldSetup setup;
    if (!world.init(setup))
    {
        std::fprintf(stderr, "Cannot initialize empty world\n");
        return 1;
    }
    for (uint64_t i = 0; i < frames; ++i)
    {
        FrameInput input;
        input.frame = world.frame() + 1;
        if (!world.tick(input))
            throw std::runtime_error("World rejected frame input");
    }
    std::printf("frames=%" PRIu64 " hash=%016" PRIx64 "\n", frames, world.hash());
    return 0;
}

// 按清单条目运行一次并写出摘要；outputPath 为空时打印到 stdout。
void runOne(const ManifestEntry& entry, const std::string& crit, const std::string& outputPath)
{
    const auto script = loadScript(entry.script, entry.frames);
    World world       = combatWorld(entry.room, entry.seed, entry.occupation, entry.level, entry.copy, entry.professionId);
    sim_cli::ExportParams params;
    params.scenario = entry.name;
    params.room     = entry.room;
    params.seed     = entry.seed;
    params.frames   = entry.frames;
    params.crit     = crit;
    const auto result = sim_cli::exportSummary(world, script.inputs, script.buffs, params);
    if (outputPath.empty())
    {
        std::cout << summary::writeSummary(result);
        return;
    }
    std::ofstream out(outputPath, std::ios::binary);
    if (!out)
        throw std::runtime_error("Cannot open summary output: " + outputPath);
    out << summary::writeSummary(result);
}

// run-summary 命令。
int runSummaryCommand(int argc, char** argv)
{
    const char* usageText = "Expected run-summary --scenario <name> --crit min|max [--manifest path] [--output path]";
    std::string scenario, crit, output, manifest = "data/golden_summaries/scenarios.txt";
    for (int index = 2; index < argc; ++index)
    {
        const std::string_view arg(argv[index]);
        if (index + 1 >= argc)
            throw std::invalid_argument(usageText);
        const std::string value = argv[++index];
        if (arg == "--scenario")
            scenario = value;
        else if (arg == "--crit")
            crit = value;
        else if (arg == "--output")
            output = value;
        else if (arg == "--manifest")
            manifest = value;
        else
            throw std::invalid_argument(usageText);
    }
    if (scenario.empty() || (crit != "min" && crit != "max"))
        throw std::invalid_argument(usageText);
    for (const auto& entry : loadManifest(manifest))
        if (entry.name == scenario)
        {
            runOne(entry, crit, output);
            return 0;
        }
    throw std::invalid_argument("Unknown scenario in manifest: " + scenario);
}

// 读取文本文件全部内容。
std::string readText(const std::string& path)
{
    std::ifstream file(path);
    if (!file)
        throw std::runtime_error("Cannot open file: " + path);
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

// 运行场景并与 golden 比对，返回 0（通过）或 1（失败）。
int compareOne(const ManifestEntry& entry, const std::string& crit, const std::string& goldenDir,
               const std::vector<summary::KnownDeviation>& deviations, std::ostream& out)
{
    summary::Summary golden;
    std::string parseError;
    const std::string goldenPath = goldenDir + "/" + entry.name + "." + crit + ".summary";
    if (!summary::parseSummary(readText(goldenPath), golden, parseError))
        throw std::runtime_error("Cannot parse golden: " + parseError);

    const auto script = loadScript(entry.script, entry.frames);
    World world       = combatWorld(entry.room, entry.seed, entry.occupation, entry.level, entry.copy, entry.professionId);
    sim_cli::ExportParams params;
    params.scenario = entry.name;
    params.room     = entry.room;
    params.seed     = entry.seed;
    params.frames   = entry.frames;
    params.crit     = crit;
    const auto actual = sim_cli::exportSummary(world, script.inputs, script.buffs, params);

    const auto report = summary::compareSummaries(golden, actual, deviations);
    out << (report.passed() ? "PASS" : "FAIL") << ' ' << entry.name << ' ' << crit;
    if (!report.passed())
        out << " errors=" << report.errors;
    out << " (golden=" << report.goldenLines << " actual=" << report.actualLines << " aligned=" << report.aligned << ")\n";
    if (!report.passed())
        summary::writeReport(report, golden, actual, out);
    return report.passed() ? 0 : 1;
}

// compare-scenario 命令：--scenario/--all。
int compareScenarioCommand(int argc, char** argv)
{
    const char* usageText =
        "Expected compare-scenario (--scenario <name> --crit min|max | --all) [--manifest path]";
    std::string scenario, crit, manifest = "data/golden_summaries/scenarios.txt";
    bool all = false;
    for (int index = 2; index < argc; ++index)
    {
        const std::string_view arg(argv[index]);
        if (arg == "--all")
        {
            all = true;
            continue;
        }
        if (index + 1 >= argc)
            throw std::invalid_argument(usageText);
        const std::string value = argv[++index];
        if (arg == "--scenario")
            scenario = value;
        else if (arg == "--crit")
            crit = value;
        else if (arg == "--manifest")
            manifest = value;
        else
            throw std::invalid_argument(usageText);
    }

    std::vector<summary::KnownDeviation> deviations;
    const auto slash = manifest.find_last_of("/\\");
    const std::string goldenDir = slash == std::string::npos ? std::string(".") : manifest.substr(0, slash);
    const std::string deviationsPath = goldenDir + "/known_deviations.txt";
    {
        std::ifstream file(deviationsPath);
        if (file)
        {
            std::string error;
            std::ostringstream buffer;
            buffer << file.rdbuf();
            if (!summary::parseKnownDeviations(buffer.str(), deviations, error))
                throw std::runtime_error("Cannot parse deviations: " + error);
        }
    }

    int rc = 0;
    if (all)
    {
        for (const auto& entry : loadManifest(manifest))
            for (const char* mode : {"min", "max"})
                rc |= compareOne(entry, mode, goldenDir, deviations, std::cout);
        return rc;
    }
    if (scenario.empty() || (crit != "min" && crit != "max"))
        throw std::invalid_argument(usageText);
    for (const auto& entry : loadManifest(manifest))
        if (entry.name == scenario)
            return compareOne(entry, crit, goldenDir, deviations, std::cout);
    throw std::invalid_argument("Unknown scenario in manifest: " + scenario);
}
}  // namespace

// 命令分发入口。
int main(int argc, char** argv)
{
    try
    {
        if (argc < 2)
        {
            usage();
            return 2;
        }
        const std::string_view command = argv[1];
        if (command == "--version")
        {
            std::printf("%s\n", kVersion);
            return 0;
        }
        if (command == "run-empty")
            return runEmpty(argc, argv);
        if (command == "run-summary")
            return runSummaryCommand(argc, argv);
        if (command == "compare-scenario")
            return compareScenarioCommand(argc, argv);
        if (command == "run-ai-room")
            return runAiRoom(argc, argv);
        if (command == "compare-summary")
        {
            std::string deviations;
            if (argc == 6 && std::string_view(argv[4]) == "--deviations")
                deviations = argv[5];
            else if (argc != 4)
            {
                usage();
                return 2;
            }
            return summary::runCompareSummary(argv[2], argv[3], deviations, std::cout);
        }
        usage();
        return 2;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
