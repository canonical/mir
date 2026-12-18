/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "src/server/frontend_wayland/output_manager.h"

#include <mir/executor.h>
#include <mir/observer_registrar.h>
#include <mir/graphics/display_configuration_observer.h>
#include <mir/test/doubles/stub_display_configuration.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <wayland-server-core.h>

namespace mf = mir::frontend;
namespace mg = mir::graphics;
namespace mw = mir::wayland;
namespace mtd = mir::test::doubles;

using namespace testing;

namespace
{

struct TransformTestParams
{
    int32_t transform;
    MirOrientation orientation;
    MirMirrorMode mirror_mode;
};
}

class OutputManagerTest : public Test
{
};

class OutputManagerTransformTest : public OutputManagerTest, public WithParamInterface<TransformTestParams>
{
};

TEST_P(OutputManagerTransformTest, output_transform_to_orientation_and_mirror_mode)
{
    const auto [transform, orientation, mirror_mode] = GetParam();
    auto const result = mf::OutputManager::from_output_transform(transform);
    EXPECT_THAT(std::get<0>(result), Eq(orientation));
    EXPECT_THAT(std::get<1>(result), Eq(mirror_mode));
}

TEST_P(OutputManagerTransformTest, orientation_and_mirror_mode_to_output_transform)
{
    const auto [transform, orientation, mirror_mode] = GetParam();
    auto const result = mf::OutputManager::to_output_transform(orientation, mirror_mode);
    EXPECT_THAT(result, Eq(transform));
}

INSTANTIATE_TEST_SUITE_P(OutputManagerTransformTest, OutputManagerTransformTest, ::testing::Values(
    TransformTestParams(mw::Output::Transform::normal, mir_orientation_normal, mir_mirror_mode_none),
    TransformTestParams(mw::Output::Transform::_90, mir_orientation_left, mir_mirror_mode_none),
    TransformTestParams(mw::Output::Transform::_180, mir_orientation_inverted, mir_mirror_mode_none),
    TransformTestParams(mw::Output::Transform::_270, mir_orientation_right, mir_mirror_mode_none),
    TransformTestParams(mw::Output::Transform::flipped, mir_orientation_normal, mir_mirror_mode_horizontal),
    TransformTestParams(mw::Output::Transform::flipped_90, mir_orientation_left, mir_mirror_mode_horizontal),
    TransformTestParams(mw::Output::Transform::flipped_180, mir_orientation_inverted, mir_mirror_mode_horizontal),
    TransformTestParams(mw::Output::Transform::flipped_270, mir_orientation_right, mir_mirror_mode_horizontal)
));

TEST_F(OutputManagerTest, output_transform_throws_when_invalid)
{
    EXPECT_THROW(mf::OutputManager::from_output_transform(123), std::out_of_range);
}

namespace
{
class RecordingRegistrar : public mir::ObserverRegistrar<mg::DisplayConfigurationObserver>
{
public:
    void register_interest(std::weak_ptr<mg::DisplayConfigurationObserver> const& obs) override
    {
        observer = obs;
    }

    void register_interest(
        std::weak_ptr<mg::DisplayConfigurationObserver> const& obs,
        mir::Executor&) override
    {
        observer = obs;
    }

    void register_early_observer(
        std::weak_ptr<mg::DisplayConfigurationObserver> const& obs,
        mir::Executor&) override
    {
        observer = obs;
    }

    void unregister_interest(mg::DisplayConfigurationObserver const&) override
    {
        observer.reset();
    }

    void apply(std::shared_ptr<mg::DisplayConfiguration const> const& config)
    {
        observer.lock()->configuration_applied(config);
    }

    std::weak_ptr<mg::DisplayConfigurationObserver> observer;
};

auto used_outputs(size_t count) -> std::shared_ptr<mg::DisplayConfiguration const>
{
    return std::make_shared<mtd::StubDisplayConfig>(std::vector<std::pair<bool, bool>>(count, {true, true}));
}
}

TEST_F(OutputManagerTest, outputs_missing_from_new_configuration_are_removed)
{
    std::unique_ptr<wl_display, decltype(&wl_display_destroy)> const display{wl_display_create(), &wl_display_destroy};
    auto const registrar = std::make_shared<RecordingRegistrar>();
    auto const executor = std::shared_ptr<mir::Executor>{std::shared_ptr<void>{}, &mir::immediate_executor};

    mf::OutputManager manager{display.get(), executor, registrar};

    registrar->apply(used_outputs(4));
    for (auto id = 1; id <= 4; ++id)
        EXPECT_TRUE(manager.output_for(mg::DisplayConfigurationOutputId{id}).has_value()) << "id=" << id;

    registrar->apply(used_outputs(2));
    for (auto id = 1; id <= 2; ++id)
        EXPECT_TRUE(manager.output_for(mg::DisplayConfigurationOutputId{id}).has_value()) << "id=" << id;
    for (auto id = 3; id <= 4; ++id)
        EXPECT_FALSE(manager.output_for(mg::DisplayConfigurationOutputId{id}).has_value()) << "id=" << id;
}

TEST_F(OutputManagerTest, unused_outputs_are_removed)
{
    std::unique_ptr<wl_display, decltype(&wl_display_destroy)> const display{wl_display_create(), &wl_display_destroy};
    auto const registrar = std::make_shared<RecordingRegistrar>();
    auto const executor = std::shared_ptr<mir::Executor>{std::shared_ptr<void>{}, &mir::immediate_executor};

    mf::OutputManager manager{display.get(), executor, registrar};

    registrar->apply(used_outputs(2));
    ASSERT_TRUE(manager.output_for(mg::DisplayConfigurationOutputId{2}).has_value());

    registrar->apply(std::make_shared<mtd::StubDisplayConfig>(
        std::vector<std::pair<bool, bool>>{{true, true}, {true, false}}));
    EXPECT_TRUE(manager.output_for(mg::DisplayConfigurationOutputId{1}).has_value());
    EXPECT_FALSE(manager.output_for(mg::DisplayConfigurationOutputId{2}).has_value());
}
