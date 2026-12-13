#include "WidgetTestContext.h"
#include "ui/battle/LocalBattleMode.h"

#ifdef RUNTIME_IN_AXMOL

#include "support/SyntheticPresentationFixture.h"
#include "ui/battle/BattleHudPanel.h"
#include "ui/battle/BattleResultPanel.h"
#include "ui/core/FGUIPackageManager.h"

namespace gameui
{
namespace
{
class PackageHold
{
public:
    explicit PackageHold(std::vector<std::string> paths) : m_paths(std::move(paths))
    {
        REQUIRE(FGUIPackageManager::getInstance().load(m_paths));
    }
    ~PackageHold() { FGUIPackageManager::getInstance().unload(m_paths); }

private:
    std::vector<std::string> m_paths;
};

void checkMissingExport(const std::string& missing, const std::string& present)
{
    test::WidgetTestContext context;
    context.create();
    REQUIRE(AppContext::exists());
    auto* common = UIPackage::getByName("Common_Base");
    REQUIRE(common);
    REQUIRE_FALSE(UIPackage::getByName("Screen_Battle"));
    REQUIRE_FALSE(UIPackage::getByName("Res_SkillIcons"));
    REQUIRE_FALSE(UIPackage::getByName("Res_BuffIcons"));

    // 等长改名，保留真实包的偏移、组件数据和另一面板导出。
    constexpr auto path = "UI/Screen_Battle/Screen_Battle.fui";
    const auto data = ax::FileUtils::getInstance()->getDataFromFile(path);
    REQUIRE(data.getSize() > 0);
    std::string bytes(reinterpret_cast<const char*>(data.getBytes()), data.getSize());
    // 字符串表使用大端 16 位长度，排除同名路径和更长的资源名。
    mugen::test::PresentationBytes encoded;
    encoded.string(missing);
    const std::string entry(encoded.bytes().begin(), encoded.bytes().end());
    const auto pos = bytes.find(entry);
    REQUIRE(pos != std::string::npos);
    REQUIRE(bytes.find(entry, pos + entry.size()) == std::string::npos);
    bytes[pos + sizeof(uint16_t)] = '_';

    {
        PackageHold icons({"UI/Res_SkillIcons", "UI/Res_BuffIcons"});
        mugen::test::IsolatedPresentationVfs vfs;
        REQUIRE(vfs.ready());
        vfs.put(path, bytes);
        PackageHold battle({"UI/Screen_Battle"});
        auto* package = UIPackage::getByName("Screen_Battle");
        REQUIRE(package);
        REQUIRE_FALSE(package->getItemByName(missing));
        auto* renamed = package->getItemByName("_" + missing.substr(1));
        REQUIRE(renamed);
        REQUIRE(renamed->type == PackageItemType::COMPONENT);
        auto* other = package->getItemByName(present);
        REQUIRE(other);
        REQUIRE(other->type == PackageItemType::COMPONENT);

        LocalBattleMode mode;
        UIManager ui;
        if (missing == "BattleHudPanel")
            CHECK(ui.open<BattleHudPanel>(mode).expired());
        else
            CHECK(ui.open<BattleResultPanel>(DungeonBattleResult{}, [] {}, [] {}).expired());
        CHECK_FALSE(ui.getTopRenderedWidget());
        CHECK(UIPackage::getByName("Screen_Battle") == package);
        CHECK(UIPackage::getByName("Common_Base") == common);
        CHECK(UIPackage::getByName("Res_SkillIcons"));
        CHECK(UIPackage::getByName("Res_BuffIcons"));
    }
    CHECK_FALSE(UIPackage::getByName("Screen_Battle"));
    CHECK_FALSE(UIPackage::getByName("Res_SkillIcons"));
    CHECK_FALSE(UIPackage::getByName("Res_BuffIcons"));
}
}  // namespace

TEST_SUITE("UIWidgetExport")
{
    TEST_CASE("Battle HUD missing from a loaded package releases only the widget references")
    {
        checkMissingExport("BattleHudPanel", "BattleResultPanel");
        CHECK_FALSE(UIPackage::getByName("Common_Base"));
    }

    TEST_CASE("Battle result missing from a loaded package releases only the widget references")
    {
        checkMissingExport("BattleResultPanel", "BattleHudPanel");
        CHECK_FALSE(UIPackage::getByName("Common_Base"));
    }
}
}  // namespace gameui

#endif
