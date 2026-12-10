#include "doctest/doctest.h"

#include "axmol.h"
#include "ui/input/ClickRunModeStore.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace gameui;
using mugen::sim::ClickRunMode;

namespace
{
constexpr int64_t kCharacterA = 9007199254740993LL;  // 2^53 + 1
constexpr int64_t kCharacterB = 123456789012345LL;
constexpr std::string_view kAbsentProbe = "\x1F" "clickRunMode.storeTest.absent";

std::string requireKey(int64_t characterId)
{
    std::string error;
    const auto key = clickRunModeStorageKey(characterId, error);
    REQUIRE(key.has_value());
    return *key;
}

std::optional<std::string> readRaw(const std::string& key)
{
    auto* storage = ax::UserDefault::getInstance();
    const auto text = storage->getStringForKey(key.c_str(), kAbsentProbe);
    if (text.data() == kAbsentProbe.data())
        return std::nullopt;
    return std::string(text);
}

// 捕获既有字节并在用例结束（含失败）时只还原本任务键。
class UserDefaultKeyGuard
{
public:
    void own(std::string key)
    {
        auto original = readRaw(key);
        m_entries.emplace_back(std::move(key), std::move(original));
    }

    UserDefaultKeyGuard() = default;
    UserDefaultKeyGuard(const UserDefaultKeyGuard&) = delete;
    UserDefaultKeyGuard& operator=(const UserDefaultKeyGuard&) = delete;

    ~UserDefaultKeyGuard()
    {
        auto* storage = ax::UserDefault::getInstance();
        for (const auto& [key, original] : m_entries)
        {
            if (!original)
                storage->deleteValueForKey(key.c_str());
            else
                storage->setStringForKey(key.c_str(), *original);
        }
        storage->flush();
    }

private:
    std::vector<std::pair<std::string, std::optional<std::string>>> m_entries;
};
}  // namespace

TEST_SUITE("ClickRunModeStore")
{
    TEST_CASE("absent read returns Run without creating a key")
    {
        UserDefaultKeyGuard guard;
        const auto key = requireKey(kCharacterA);
        guard.own(key);
        auto* storage = ax::UserDefault::getInstance();
        storage->deleteValueForKey(key.c_str());
        storage->flush();
        REQUIRE_FALSE(readRaw(key).has_value());

        const auto mode = loadClickRunModeForCharacter(kCharacterA);
        REQUIRE(mode.has_value());
        CHECK(*mode == ClickRunMode::Run);
        CHECK_FALSE(readRaw(key).has_value());
    }

    TEST_CASE("stored missing-key probe is rejected rather than treated as absent")
    {
        UserDefaultKeyGuard guard;
        const auto key = requireKey(kCharacterA);
        guard.own(key);
        auto* storage = ax::UserDefault::getInstance();
        storage->setStringForKey(key.c_str(), kAbsentProbe);
        storage->flush();

        CHECK_FALSE(loadClickRunModeForCharacter(kCharacterA).has_value());
        const auto raw = readRaw(key);
        REQUIRE(raw.has_value());
        CHECK(*raw == kAbsentProbe);
    }

    TEST_CASE("source 2 returns Run and leaves raw 2 unchanged")
    {
        UserDefaultKeyGuard guard;
        const auto key = requireKey(kCharacterA);
        guard.own(key);
        auto* storage = ax::UserDefault::getInstance();
        storage->setStringForKey(key.c_str(), "2");
        storage->flush();

        const auto mode = loadClickRunModeForCharacter(kCharacterA);
        REQUIRE(mode.has_value());
        CHECK(*mode == ClickRunMode::Run);
        const auto raw = readRaw(key);
        REQUIRE(raw.has_value());
        CHECK(*raw == "2");
    }

    TEST_CASE("invalid stored values reject and remain byte-identical")
    {
        UserDefaultKeyGuard guard;
        const auto key = requireKey(kCharacterA);
        guard.own(key);
        auto* storage = ax::UserDefault::getInstance();
        for (const char* text : {"99", "abc", "", "3", "00"})
        {
            storage->setStringForKey(key.c_str(), text);
            storage->flush();
            CHECK_FALSE(loadClickRunModeForCharacter(kCharacterA).has_value());
            const auto raw = readRaw(key);
            REQUIRE(raw.has_value());
            CHECK(*raw == text);
        }
    }

    TEST_CASE("valid save and load round-trip both canonical modes")
    {
        UserDefaultKeyGuard guard;
        const auto key = requireKey(kCharacterA);
        guard.own(key);

        REQUIRE(saveClickRunModeForCharacter(kCharacterA, ClickRunMode::Run));
        auto loaded = loadClickRunModeForCharacter(kCharacterA);
        REQUIRE(loaded.has_value());
        CHECK(*loaded == ClickRunMode::Run);
        auto raw = readRaw(key);
        REQUIRE(raw.has_value());
        CHECK(*raw == "0");

        REQUIRE(saveClickRunModeForCharacter(kCharacterA, ClickRunMode::WalkThenRun));
        loaded = loadClickRunModeForCharacter(kCharacterA);
        REQUIRE(loaded.has_value());
        CHECK(*loaded == ClickRunMode::WalkThenRun);
        raw = readRaw(key);
        REQUIRE(raw.has_value());
        CHECK(*raw == "1");
    }

    TEST_CASE("invalid save does not write or alter a prior value")
    {
        UserDefaultKeyGuard guard;
        const auto key = requireKey(kCharacterA);
        guard.own(key);
        REQUIRE(saveClickRunModeForCharacter(kCharacterA, ClickRunMode::WalkThenRun));
        auto prior = readRaw(key);
        REQUIRE(prior.has_value());
        CHECK(*prior == "1");

        CHECK_FALSE(saveClickRunModeForCharacter(0, ClickRunMode::Run));
        CHECK_FALSE(saveClickRunModeForCharacter(-1, ClickRunMode::WalkThenRun));
        CHECK_FALSE(saveClickRunModeForCharacter(kCharacterA, static_cast<ClickRunMode>(2)));
        CHECK_FALSE(saveClickRunModeForCharacter(kCharacterA, static_cast<ClickRunMode>(255)));
        CHECK_FALSE(loadClickRunModeForCharacter(0).has_value());

        const auto raw = readRaw(key);
        REQUIRE(raw.has_value());
        CHECK(*raw == "1");
    }

    TEST_CASE("distinct character ids remain independent")
    {
        UserDefaultKeyGuard guard;
        const auto keyA = requireKey(kCharacterA);
        const auto keyB = requireKey(kCharacterB);
        guard.own(keyA);
        guard.own(keyB);
        CHECK(keyA != keyB);

        REQUIRE(saveClickRunModeForCharacter(kCharacterA, ClickRunMode::Run));
        REQUIRE(saveClickRunModeForCharacter(kCharacterB, ClickRunMode::WalkThenRun));

        const auto modeA = loadClickRunModeForCharacter(kCharacterA);
        const auto modeB = loadClickRunModeForCharacter(kCharacterB);
        REQUIRE(modeA.has_value());
        REQUIRE(modeB.has_value());
        CHECK(*modeA == ClickRunMode::Run);
        CHECK(*modeB == ClickRunMode::WalkThenRun);

        const auto rawA = readRaw(keyA);
        const auto rawB = readRaw(keyB);
        REQUIRE(rawA.has_value());
        REQUIRE(rawB.has_value());
        CHECK(*rawA == "0");
        CHECK(*rawB == "1");
    }
}
