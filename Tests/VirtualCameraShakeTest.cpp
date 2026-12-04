#include "doctest/doctest.h"

#include "mugen/render/VirtualCamera.h"

#ifdef RUNTIME_IN_AXMOL

namespace
{
// 初始化纯相机数学状态，不需要启动渲染器。
void prepareCamera(mugen::VirtualCamera& camera)
{
    camera.setFocusPosition(ax::Vec2::ZERO);
}
}  // namespace

TEST_SUITE("VirtualCamera.Shake")
{
    TEST_CASE("uses configured axes, cycles, and envelope")
    {
        mugen::VirtualCamera camera;
        prepareCamera(camera);

        CHECK(camera.shake(4.0f, 6.0f, 1000.0f, 2, "i", 1));
        camera.doUpdate(0.125f);
        camera.doUpdate(0.0f);
        CHECK(camera.getShakeOffset().x == doctest::Approx(0.0f).epsilon(0.0001));
        CHECK(camera.getShakeOffset().y == doctest::Approx(0.75f));

        camera.cancelShake();
        CHECK(camera.getShakeOffset().x == doctest::Approx(0.0f));
        CHECK(camera.getShakeOffset().y == doctest::Approx(0.0f));
        CHECK(camera.shake(4.0f, 6.0f, 1000.0f, 1, "i->d", 1));
        camera.doUpdate(0.25f);
        camera.doUpdate(0.0f);
        CHECK(camera.getShakeOffset().y == doctest::Approx(3.0f));

        camera.doUpdate(0.25f);
        camera.doUpdate(0.0f);
        CHECK(camera.getShakeOffset().x == doctest::Approx(-4.0f));
    }

    TEST_CASE("keeps only strictly higher priority and cancellation clears offset")
    {
        mugen::VirtualCamera camera;
        prepareCamera(camera);

        CHECK(camera.shake(2.0f, 4.0f, 1000.0f, 1, "d", 7));
        camera.doUpdate(0.0f);
        CHECK(camera.getShakeOffset().x == doctest::Approx(2.0f));
        CHECK_FALSE(camera.shake(20.0f, 40.0f, 1000.0f, 4, "i", 7));
        CHECK_FALSE(camera.shake(20.0f, 40.0f, 1000.0f, 4, "i", 6));
        CHECK(camera.getShakeOffset().x == doctest::Approx(2.0f));

        CHECK(camera.shake(20.0f, 40.0f, 1000.0f, 4, "d", 8));
        camera.doUpdate(0.0f);
        CHECK(camera.getShakeOffset().x == doctest::Approx(20.0f));
        camera.cancelShake();
        CHECK(camera.getShakeOffset().x == doctest::Approx(0.0f));
        CHECK(camera.getShakeOffset().y == doctest::Approx(0.0f));
        camera.doUpdate(0.25f);
        CHECK(camera.getShakeOffset().x == doctest::Approx(0.0f));
        CHECK(camera.getShakeOffset().y == doctest::Approx(0.0f));
    }

    TEST_CASE("rejects unsupported envelope and clears at the duration endpoint")
    {
        mugen::VirtualCamera camera;
        prepareCamera(camera);

        CHECK_FALSE(camera.shake(2.0f, 3.0f, 100.0f, 1, "hold", 1));
        CHECK_FALSE(camera.shake(2.0f, 3.0f, 0.0f, 1, "i", 1));
        CHECK_FALSE(camera.shake(2.0f, 3.0f, 100.0f, 0, "i", 1));

        CHECK(camera.shake(3.0f, 5.0f, 100.0f, 1, "d", 1));
        camera.doUpdate(0.1f);
        camera.doUpdate(0.001f);
        CHECK(camera.getShakeOffset().x == doctest::Approx(0.0f));
        CHECK(camera.getShakeOffset().y == doctest::Approx(0.0f));
        camera.doUpdate(0.0f);
        CHECK(camera.getShakeOffset().x == doctest::Approx(0.0f));
        CHECK(camera.getShakeOffset().y == doctest::Approx(0.0f));
    }
}

#endif
