/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <mir/graphics/graphic_buffer_allocator.h>
#include <mir/test/doubles/stub_buffer_allocator.h>
#include "src/server/shell/decoration/basic_manager.h"
#include "src/server/shell/decoration/decoration.h"

#include <mir/test/doubles/stub_observer_registrar.h>
#include <mir/test/doubles/stub_shell.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <src/server/shell/decoration/decoration_strategy.h>

namespace ms = mir::scene;
namespace msh = mir::shell;
namespace msd = mir::shell::decoration;
namespace mt = mir::test;
namespace mtd = mir::test::doubles;

using namespace testing;

class StubDecoration
    : public msd::Decoration
{
    void set_scale(float /*new_scale*/) override {};
    void restyle() override {};
};

struct DecorationBasicManager
    : Test
{
    void SetUp() override
    {
        manager.init(shell);
        EXPECT_CALL(*this, build_decoration())
            .Times(AnyNumber())
            .WillRepeatedly([](){ return new StubDecoration; });
        EXPECT_CALL(*this, decoration_destroyed(_))
            .Times(AnyNumber());
    }

    // user needs to wrap the raw pointer in a unique_ptr because GTest is dumb
    MOCK_METHOD(msd::Decoration*, build_decoration, (), ());

    MOCK_METHOD(void, decoration_destroyed, (msd::Decoration*), ());

    std::shared_ptr<mir::ObserverRegistrar<mir::graphics::DisplayConfigurationObserver>>
        registrar{std::make_shared<mtd::StubObserverRegistrar<mir::graphics::DisplayConfigurationObserver>>()};

    std::shared_ptr<mir::graphics::GraphicBufferAllocator> allocator{std::make_shared<mtd::StubBufferAllocator>()};
    msd::BasicManager manager{
        msd::DecorationStrategy::default_decoration_strategy(allocator),
        *registrar,
        [this](
            std::shared_ptr<msd::DecorationStrategy> const&,
            std::shared_ptr<msh::Shell> const&,
            std::shared_ptr<ms::Surface> const&) -> std::unique_ptr<msd::Decoration>
        {
            return std::unique_ptr<msd::Decoration>(build_decoration());
        }};
    std::shared_ptr<msh::Shell> shell{std::make_shared<mtd::StubShell>()};
};

class MockDecoration
    : public msd::Decoration
{
public:
    MockDecoration(DecorationBasicManager* mock)
        : mock{mock}
    {
    }

    ~MockDecoration()
    {
        mock->decoration_destroyed(this);
    }

    MOCK_METHOD(void, set_scale, (float), (override));
    MOCK_METHOD(void, restyle, (), (override));

    DecorationBasicManager* const mock;
};

TEST_F(DecorationBasicManager, calls_build_decoration)
{
    auto const surface = std::make_shared<mtd::StubSurface>();
    EXPECT_CALL(*this, build_decoration())
        .Times(1)
        .WillOnce([](){ return new StubDecoration; });
    manager.decorate(surface);
}

TEST_F(DecorationBasicManager, decorating_multiple_surfaces_is_fine)
{
    auto const surface_a = std::make_shared<mtd::StubSurface>();
    auto const surface_b = std::make_shared<mtd::StubSurface>();
    manager.decorate(surface_a);
    manager.decorate(surface_b);
}

TEST_F(DecorationBasicManager, decorating_a_surface_is_idempotent)
{
    auto const surface = std::make_shared<mtd::StubSurface>();
    EXPECT_CALL(*this, build_decoration())
        .Times(1)
        .WillOnce([](){ return new StubDecoration; });
    manager.decorate(surface);
    manager.decorate(surface);
    manager.decorate(surface);
}

TEST_F(DecorationBasicManager, is_decorated_is_true_only_while_surface_is_decorated)
{
    auto const surface_a = std::make_shared<mtd::StubSurface>();
    auto const surface_b = std::make_shared<mtd::StubSurface>();
    EXPECT_FALSE(manager.is_decorated(surface_a));
    manager.decorate(surface_a);
    EXPECT_TRUE(manager.is_decorated(surface_a));
    EXPECT_FALSE(manager.is_decorated(surface_b));
    manager.undecorate(surface_a);
    EXPECT_FALSE(manager.is_decorated(surface_a));
}

TEST_F(DecorationBasicManager, undecorate_unknown_surface_is_fine)
{
    auto const surface_a = std::make_shared<mtd::StubSurface>();
    auto const surface_b = std::make_shared<mtd::StubSurface>();
    EXPECT_CALL(*this, build_decoration())
        .Times(0);
    manager.undecorate(surface_a);
    manager.undecorate(surface_b);
}

TEST_F(DecorationBasicManager, undecorate_unknown_surface_is_fine_when_there_are_decorations)
{
    auto const surface_a = std::make_shared<mtd::StubSurface>();
    auto const surface_b = std::make_shared<mtd::StubSurface>();
    auto const surface_c = std::make_shared<mtd::StubSurface>();
    auto const surface_d = std::make_shared<mtd::StubSurface>();
    manager.decorate(surface_a);
    manager.decorate(surface_b);
    manager.undecorate(surface_c);
    manager.undecorate(surface_d);
}

TEST_F(DecorationBasicManager, undecorate_works)
{
    auto decoration_a = std::make_unique<MockDecoration>(this);
    auto decoration_b = std::make_unique<MockDecoration>(this);
    auto const surface_a = std::make_shared<mtd::StubSurface>();
    auto const surface_b = std::make_shared<mtd::StubSurface>();
    EXPECT_CALL(*this, decoration_destroyed(decoration_a.get()))
        .Times(1);
    EXPECT_CALL(*this, decoration_destroyed(decoration_b.get()))
        .Times(0);
    EXPECT_CALL(*this, build_decoration())
        .Times(2)
        .WillOnce([&](){ return decoration_a.release(); })
        .WillOnce([&](){ return decoration_b.release(); });
    manager.decorate(surface_a);
    manager.decorate(surface_b);
    manager.undecorate(surface_a);
    Mock::VerifyAndClearExpectations(this);
    EXPECT_CALL(*this, decoration_destroyed(_))
        .Times(AnyNumber());
}

TEST_F(DecorationBasicManager, undecorate_all_works)
{
    auto decoration_a = std::make_unique<MockDecoration>(this);
    auto decoration_b = std::make_unique<MockDecoration>(this);
    auto const surface_a = std::make_shared<mtd::StubSurface>();
    auto const surface_b = std::make_shared<mtd::StubSurface>();
    EXPECT_CALL(*this, decoration_destroyed(decoration_a.get()))
        .Times(1);
    EXPECT_CALL(*this, decoration_destroyed(decoration_b.get()))
        .Times(1);
    EXPECT_CALL(*this, build_decoration())
        .Times(2)
        .WillOnce([&](){ return decoration_a.release(); })
        .WillOnce([&](){ return decoration_b.release(); });
    manager.decorate(surface_a);
    manager.decorate(surface_b);
    manager.undecorate_all();
    Mock::VerifyAndClearExpectations(this);
}

TEST_F(DecorationBasicManager, does_not_build_decorations_while_locked)
{
    auto decoration_a = std::make_unique<MockDecoration>(this);
    auto decoration_b = std::make_unique<MockDecoration>(this);
    auto const surface_a = std::make_shared<mtd::StubSurface>();
    auto const surface_b = std::make_shared<mtd::StubSurface>();
    EXPECT_CALL(*this, build_decoration())
        .Times(2)
        .WillOnce([&]()
            {
                manager.decorate(surface_b);
                return decoration_a.release();
            })
        .WillOnce([&](){ return decoration_b.release(); });
    manager.decorate(surface_a);
}

TEST_F(DecorationBasicManager, restyle_during_build_is_deferred_until_build_completes)
{
    auto decoration = std::make_unique<MockDecoration>(this);
    auto const decoration_pointer = decoration.get();
    auto const surface = std::make_shared<mtd::StubSurface>();
    int builds{0};
    EXPECT_CALL(*this, build_decoration())
        .Times(1)
        .WillOnce([&]()
            {
                ++builds;
                manager.redecorate_all();
                return decoration.release();
            });
    EXPECT_CALL(*decoration_pointer, restyle())
        .Times(1);

    manager.decorate(surface);

    EXPECT_THAT(builds, Eq(1));
}

TEST_F(DecorationBasicManager, removal_cancels_a_restyle_queued_during_build)
{
    auto decoration_a = std::make_unique<MockDecoration>(this);
    auto decoration_b = std::make_unique<MockDecoration>(this);
    auto const surface = std::make_shared<mtd::StubSurface>();
    EXPECT_CALL(*decoration_a, restyle()).Times(0);
    int builds{0};
    EXPECT_CALL(*this, build_decoration())
        .Times(2)
        .WillRepeatedly([&]()
            {
                if (++builds == 1)
                {
                    manager.redecorate_all();
                    EXPECT_THAT(builds, Eq(1));
                    manager.undecorate(surface);
                }
                return builds == 1 ? decoration_a.release() : decoration_b.release();
            });

    manager.decorate(surface);
    EXPECT_THAT(builds, Eq(1));

    manager.decorate(surface);
    EXPECT_THAT(builds, Eq(2));
}

TEST_F(DecorationBasicManager, redecorate_all_restyles_in_place)
{
    auto decoration = std::make_unique<MockDecoration>(this);
    auto const decoration_pointer = decoration.get();
    auto const surface = std::make_shared<mtd::StubSurface>();
    EXPECT_CALL(*this, build_decoration())
        .Times(1)
        .WillOnce([&](){ return decoration.release(); });
    manager.decorate(surface);
    Mock::VerifyAndClearExpectations(this);

    // Rebuilding would recreate the decoration surface, raising it above windows stacked on top
    EXPECT_CALL(*decoration_pointer, restyle())
        .Times(1);
    EXPECT_CALL(*this, decoration_destroyed(decoration_pointer))
        .Times(0);
    EXPECT_CALL(*this, build_decoration())
        .Times(0);

    manager.redecorate_all();
    Mock::VerifyAndClearExpectations(this);
}

TEST_F(DecorationBasicManager, does_not_destroy_decorations_while_locked)
{
    auto decoration_a = std::make_unique<MockDecoration>(this);
    auto decoration_b = std::make_unique<MockDecoration>(this);
    auto const surface_a = std::make_shared<mtd::StubSurface>();
    auto const surface_b = std::make_shared<mtd::StubSurface>();
    EXPECT_CALL(*this, build_decoration())
        .Times(2)
        .WillOnce([&](){ return decoration_a.release(); })
        .WillOnce([&](){ return decoration_b.release(); });
    EXPECT_CALL(*this, decoration_destroyed(decoration_a.get()))
        .Times(1)
        .WillOnce([&](auto)
            {
                manager.undecorate(surface_b);
            });
    EXPECT_CALL(*this, decoration_destroyed(decoration_b.get()))
        .Times(1);
    manager.decorate(surface_a);
    manager.decorate(surface_b);
    manager.undecorate(surface_a);
    Mock::VerifyAndClearExpectations(this);
}
