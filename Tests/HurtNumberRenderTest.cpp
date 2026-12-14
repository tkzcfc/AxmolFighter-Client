#include "doctest/doctest.h"
#include "mugen/render/battle/HurtNumber.h"

#ifdef RUNTIME_IN_AXMOL

#    include "support/SyntheticPresentationFixture.h"

#    include <algorithm>
#    include <string_view>
#    include <utility>
#    include <vector>

namespace
{
using namespace mugen;

// 只借用图形环境初始化，字体与图集均从正式 Content 加载。
class HurtScene
{
public:
    HurtScene() : m_numbers(m_root)
    {
        m_target = m_world.ecs().create();
        sim::TransformComponent transform;
        transform.position.x = Fixed::fromInt(180);
        transform.position.y = Fixed::fromInt(40);
        transform.position.z = Fixed::fromInt(120);
        m_world.ecs().add(m_target, transform);
    }

    ~HurtScene() { m_numbers.clear(); }

    void consume(sim::PresentationPayload payload)
    {
        m_numbers.consume({0, m_target, 0, 0, std::move(payload)}, m_world);
    }

    // 隐藏的预热标签仍在根节点下，不能按子节点顺序识别本次输出。
    std::vector<ax::Label*> visible()
    {
        std::vector<ax::Label*> labels;
        for (auto* child : m_root.getChildren())
            if (auto* label = dynamic_cast<ax::Label*>(child); label && label->isVisible())
                labels.push_back(label);
        return labels;
    }

    void update(float delta) { m_numbers.update(delta); }
    void removePosition() { m_world.ecs().remove<sim::TransformComponent>(m_target); }

private:
    ax::AutoreleasePool m_pool;
    ax::Node m_root;
    HurtNumber m_numbers;
    sim::World m_world;
    Entity m_target;
};

// getLetter 触发布局，能区分仅保存了字符串和实际存在的位图字形。
void requireGlyphs(ax::Label& label, std::string_view text, std::string_view font)
{
    REQUIRE(label.getString() == text);
    CHECK(label.getBMFontFilePath() == font);
    CHECK_GT(label.getOpacity(), 0);
    for (int index = 0; index < static_cast<int>(text.size()); ++index)
    {
        auto* glyph = label.getLetter(index);
        REQUIRE(glyph);
        REQUIRE(glyph->getTexture());
        // 排除其他表现测试使用的同路径 1×1 合成字形。
        CHECK_GT(glyph->getTextureRect().size.width, 1.0f);
        CHECK_GT(glyph->getTextureRect().size.height, 1.0f);
    }
}

constexpr auto kWordFont = "/mugen/font/hurt_word.fnt";
}  // namespace

TEST_SUITE("HurtNumberRender")
{
    TEST_CASE("each tip token selects its own bitmap glyph")
    {
        REQUIRE(mugen::test::ensurePresentationGraphics());
        HurtScene scene;
        constexpr std::pair<const char*, const char*> cases[] = {
            {"MISS", "M"}, {"DODGE", "D"}, {"BIND", "B"}, {"CRITICAL", "C"}, {"EXTRA", "E"},
            {"FLASH", "F"}, {"ICE", "I"}, {"INTROSPECTION", "N"}, {"POISON", "P"},
            {"CORROSION", "R"}, {"STUN", "S"}};
        ax::Label* pooledWord = nullptr;
        for (const auto& [token, glyph] : cases)
        {
            INFO(token);
            scene.consume(sim::HurtNumberTips{token});
            const auto labels = scene.visible();
            CHECK_EQ(labels.size(), 1U);
            if (labels.size() == 1)
            {
                if (pooledWord)
                    CHECK(labels.front() == pooledWord);
                pooledWord = labels.front();
                CHECK_EQ(pooledWord->getOpacity(), 255);
                requireGlyphs(*labels.front(), glyph, kWordFont);
            }
            scene.update(1.0f);
            REQUIRE(scene.visible().empty());
        }
    }

    TEST_CASE("critical damage shares one offset with its raised word through fade")
    {
        REQUIRE(mugen::test::ensurePresentationGraphics());
        HurtScene scene;
        sim::HurtNumber hit{};
        hit.value = 4827;
        hit.critical = true;
        SUBCASE("projected contact")
        {
            hit.hasContact = true;
            hit.contact.x = Fixed::fromInt(650);
            hit.contact.y = Fixed::fromInt(150);
        }
        SUBCASE("entity position") {}
        scene.consume(hit);
        const auto labels = scene.visible();
        REQUIRE_EQ(labels.size(), 2U);
        auto* word = labels[0];
        auto* number = labels[1];
        if (number->getString() == "C")
            std::swap(word, number);
        requireGlyphs(*word, "C", kWordFont);
        requireGlyphs(*number, "4827", "/mugen/font/hurt_crit.fnt");
        // 两条定位路径相距超过抖动范围，避免错误锚点也通过相对位置检查。
        const float anchorX = hit.hasContact ? 650.0f : 180.0f;
        const float anchorY = hit.hasContact ? 150.0f : 380.0f;
        CHECK_GE(number->getPositionX(), anchorX - 30.0f);
        CHECK_LE(number->getPositionX(), anchorX + 30.0f);
        CHECK_GE(number->getPositionY(), anchorY - 30.0f);
        CHECK_LE(number->getPositionY(), anchorY + 30.0f);
        const auto checkPair = [&] {
            CHECK(word->isVisible());
            CHECK(number->isVisible());
            CHECK_EQ(word->getPositionX(), doctest::Approx(number->getPositionX()));
            const auto wordBounds = word->getBoundingBox();
            const auto numberBounds = number->getBoundingBox();
            CHECK_GT(wordBounds.size.height, 0.0f);
            CHECK_GT(numberBounds.size.height, 0.0f);
            CHECK_GE(wordBounds.getMinY(), numberBounds.getMaxY());
        };
        checkPair();
        scene.update(0.05f);
        CHECK_GT(number->getScaleY(), 1.0f);
        CHECK_GT(word->getScaleY(), 1.0f);
        checkPair();
        scene.update(0.70f);
        CHECK_GT(number->getOpacity(), 0);
        CHECK_LT(number->getOpacity(), 255);
        CHECK_EQ(word->getOpacity(), number->getOpacity());
        checkPair();
        scene.update(0.25f);
        CHECK(scene.visible().empty());
    }

    TEST_CASE("same-frame damage and status words on one target stay separated while scaling")
    {
        REQUIRE(mugen::test::ensurePresentationGraphics());
        HurtScene scene;
        sim::HurtNumber hit{};
        hit.value = 4827;
        scene.consume(hit);
        scene.consume(sim::HurtNumberTips{"POISON"});
        scene.consume(sim::HurtNumberTips{"STUN"});
        const auto labels = scene.visible();
        REQUIRE_EQ(labels.size(), 3U);
        const auto checkGlyphs = [&](std::string_view text, std::string_view font) {
            const auto it = std::find_if(labels.begin(), labels.end(),
                                         [text](ax::Label* label) { return label->getString() == text; });
            REQUIRE(it != labels.end());
            requireGlyphs(**it, text, font);
        };
        checkGlyphs("4827", "/mugen/font/hurt_normal.fnt");
        checkGlyphs("P", kWordFont);
        checkGlyphs("S", kWordFont);
        const auto checkBounds = [&] {
            for (size_t i = 0; i < labels.size(); ++i)
            {
                CHECK(labels[i]->isVisible());
                for (size_t j = 0; j < i; ++j)
                    CHECK_FALSE(labels[i]->getBoundingBox().intersectsRect(labels[j]->getBoundingBox()));
            }
        };
        checkBounds();
        scene.update(0.05f);
        for (auto* label : labels)
            CHECK_GT(label->getScaleY(), 1.0f);
        checkBounds();
    }

    TEST_CASE("one ordinary hit evicts the oldest complete critical pair at the 64 label limit")
    {
        REQUIRE(mugen::test::ensurePresentationGraphics());
        HurtScene scene;
        sim::HurtNumber hit{};
        hit.critical = true;
        hit.value = 1;
        scene.consume(hit);
        const auto oldest = scene.visible();
        REQUIRE_EQ(oldest.size(), 2U);
        for (int value = 2; value <= 32; ++value)
        {
            hit.value = value;
            scene.consume(hit);
        }
        REQUIRE_EQ(scene.visible().size(), 64U);
        hit.critical = false;
        hit.value = 99;
        scene.consume(hit);
        const auto remaining = scene.visible();
        REQUIRE_EQ(remaining.size(), 63U);
        for (auto* label : oldest)
            CHECK_FALSE(label->isVisible());
        int words = 0;
        int ordinary = 0;
        for (auto* label : remaining)
        {
            if (label->getString() == "C")
                ++words;
            else if (label->getString() == "99")
            {
                ++ordinary;
                requireGlyphs(*label, "99", "/mugen/font/hurt_normal.fnt");
            }
        }
        CHECK_EQ(words, 31);
        CHECK_EQ(ordinary, 1);
        scene.update(1.0f);
        CHECK(scene.visible().empty());
    }

    TEST_CASE("ordinary damage shows only digits and reuses the expired label")
    {
        REQUIRE(mugen::test::ensurePresentationGraphics());
        HurtScene scene;
        sim::HurtNumber hit{};
        hit.value = 1234567890;
        scene.consume(hit);
        const auto first = scene.visible();
        REQUIRE_EQ(first.size(), 1U);
        requireGlyphs(*first.front(), "1234567890", "/mugen/font/hurt_normal.fnt");
        scene.update(1.0f);
        REQUIRE(scene.visible().empty());
        hit.value = 9;
        scene.consume(hit);
        const auto second = scene.visible();
        REQUIRE_EQ(second.size(), 1U);
        CHECK(second.front() == first.front());
        CHECK_EQ(second.front()->getOpacity(), 255);
        requireGlyphs(*second.front(), "9", "/mugen/font/hurt_normal.fnt");
    }

    TEST_CASE("unknown tips and tips without a position leave the pool hidden")
    {
        REQUIRE(mugen::test::ensurePresentationGraphics());
        HurtScene scene;
        REQUIRE(scene.visible().empty());
        for (const auto* token : {"", "miss", "MISS_EXTRA", "C", "UNKNOWN"})
        {
            INFO(token);
            scene.consume(sim::HurtNumberTips{token});
            CHECK(scene.visible().empty());
        }
        scene.removePosition();
        scene.consume(sim::HurtNumberTips{"MISS"});
        CHECK(scene.visible().empty());
    }
}

#endif
