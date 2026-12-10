/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3,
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

#include "src/platforms/atomic-kms/server/kms/crtc_assignment.h"
#include "src/platforms/atomic-kms/server/kms/display_sink.h"
#include "src/platforms/atomic-kms/server/kms/plane_capabilities.h"
#include "src/platforms/atomic-kms/server/kms/quirks.h"
#include "src/server/report/null_report_factory.h"
#include "mock_kms_framebuffer.h"
#include "mock_kms_output.h"

#include <mir/graphics/dmabuf_buffer.h>
#include <mir/graphics/drm_formats.h>
#include <mir/graphics/texture.h>
#include <mir/graphics/transformation.h>
#include <mir/test/doubles/mock_buffer.h>
#include <mir/test/doubles/mock_dmabuf_buffer.h>
#include <mir/test/doubles/mock_drm.h>
#include <mir/test/doubles/mock_gbm.h>
#include <mir/test/doubles/mock_renderable.h>
#include <mir_test_framework/udev_environment.h>

#include <drm_fourcc.h>
#include <fcntl.h>
#include <gbm.h>
#include <glm/gtc/matrix_transform.hpp>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cerrno>
#include <cstdint>

#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mg = mir::graphics;
namespace mga = mir::graphics::atomic;
namespace mgk = mir::graphics::kms;
namespace geom = mir::geometry;
namespace mt = mir::test;
namespace mtd = mir::test::doubles;

using mir::test::doubles::MockDMABufBuffer;
using mir::test::doubles::StubDMABufBuffer;

using namespace testing;

namespace
{
geom::Size const output_size{56, 78};
geom::Rectangle const display_area{{12, 34}, output_size};
uint64_t const supported_modifier{DRM_FORMAT_MOD_LINEAR};

auto make_stub_dmabuf(geom::Size size, std::optional<uint64_t> modifier = supported_modifier)
    -> std::shared_ptr<StubDMABufBuffer>
{
    return std::make_shared<StubDMABufBuffer>(
        size,
        mg::DRMFormat{DRM_FORMAT_NV12},
        modifier,
        mg::gl::Texture::Layout::GL);
}
uint64_t const other_modifier{0x0100000000000002ULL};

mga::PlaneId const legal_overlay_id{50};
uint32_t const client_fb_id{0xabcd};
geom::Size const client_size{20, 10};
geom::RectangleF const client_full_source{{0, 0}, geom::SizeF{client_size}};
geom::Point const client_top_left{20, 40};

auto make_client_framebuffer(
    mga::FormatModifier const& format_modifier = {DRM_FORMAT_NV12, supported_modifier},
    mg::gl::Texture::Layout layout = mg::gl::Texture::Layout::GL) -> std::shared_ptr<mga::DirectScanoutFramebuffer>
{
    return std::make_shared<mga::DirectScanoutFramebuffer>(
        std::make_shared<uint32_t>(client_fb_id), client_size, format_modifier, layout);
}

auto client_element(
    std::shared_ptr<mg::Framebuffer> const& framebuffer,
    geom::Point const& top_left = client_top_left) -> mg::DisplayElement
{
    return {{top_left, client_size}, client_full_source, framebuffer};
}

mga::CrtcPlaneCapabilities legal_capabilities()
{
    auto overlay = mga::PlaneCapability{
        .id = legal_overlay_id,
        .zpos = {},
        .formats = {{DRM_FORMAT_NV12, supported_modifier}},
        .alpha_max = mga::PropertyValue{0xffff},
        .blend_none = {},
        .fixed_opaque = false,
        .bt709_limited = mga::Bt709Limited{1, 2},
        .can_be_above_primary = true};
    return mga::CrtcPlaneCapabilities{
        .crtc_id = {},
        .primary = {},
        .overlays = {std::move(overlay)}};
}

auto shared_capabilities(mga::CrtcPlaneCapabilities capabilities)
    -> std::shared_ptr<mga::CrtcPlaneCapabilities const>
{
    return std::make_shared<mga::CrtcPlaneCapabilities const>(std::move(capabilities));
}

class StubSurfaceHasFreeBuffersQuirk : public mga::GbmQuirks::SurfaceHasFreeBuffersQuirk
{
public:
    auto gbm_surface_has_free_buffers(gbm_surface*) const -> int override
    {
        return 1;
    }
};

class AtomicDisplaySinkTest : public Test
{
protected:
    void SetUp() override
    {
        devices.add_standard_device("standard-drm-devices");
        drm_fd = mir::Fd{::open("/dev/dri/card0", O_RDWR | O_CLOEXEC)};
        ASSERT_GE(drm_fd, 0);

        ON_CALL(*output, has_crtc_mismatch())
            .WillByDefault(Return(false));
        ON_CALL(*output, max_refresh_rate())
            .WillByDefault(Return(60));
        ON_CALL(*output, post_cursor())
            .WillByDefault(Return(true));
        ON_CALL(*output, size())
            .WillByDefault(Return(output_size));

        ON_CALL(*output, plane_capabilities())
            .WillByDefault(Return(shared_capabilities(legal_capabilities())));
        ON_CALL(*output, test_presentation(_)).WillByDefault(Return(true));

        sink = make_sink();
    }

    auto make_sink(
        glm::mat2 const& transformation = glm::mat2{1},
        mga::PlanePromotion promotion = mga::PlanePromotion::available,
        mga::BypassOption bypass = mga::BypassOption::allowed) -> std::unique_ptr<mga::DisplaySink>
    {
        auto crtc = mgk::DRMModeCrtcUPtr{new drmModeCrtc{}, [](drmModeCrtc*) {}};
        crtc->crtc_id = 1;
        auto plane = mgk::DRMModePlaneUPtr{new drmModePlane{}, [](drmModePlane*) {}};
        plane->plane_id = 2;

        return std::make_unique<mga::DisplaySink>(
            drm_fd,
            nullptr,
            bypass,
            promotion,
            mir::report::null_display_report(),
            output,
            display_area,
            transformation,
            std::make_shared<mga::GbmQuirks>(std::make_unique<StubSurfaceHasFreeBuffersQuirk>()),
            0,
            mga::CrtcAssignment{std::move(crtc), std::move(plane)});
    }

    auto make_candidate(
        std::shared_ptr<StubDMABufBuffer> const& dmabuf,
        geom::Rectangle const& screen_position) const
        -> std::shared_ptr<NiceMock<mtd::MockRenderable>>
    {
        std::shared_ptr<NiceMock<mtd::MockBuffer>> buffer{
            new NiceMock<mtd::MockBuffer>(),
            [dmabuf](auto* buffer) { delete buffer; }};
        ON_CALL(*buffer, native_buffer_base())
            .WillByDefault(Return(dmabuf.get()));

        auto renderable = make_plain_renderable(screen_position);
        ON_CALL(*renderable, buffer())
            .WillByDefault(Return(buffer));
        ON_CALL(*renderable, src_bounds())
            .WillByDefault(Return(geom::RectangleD{{0, 0}, dmabuf->size()}));
        return renderable;
    }

    auto make_candidate(geom::Rectangle const& screen_position) const
        -> std::shared_ptr<NiceMock<mtd::MockRenderable>>
    {
        return make_candidate(make_stub_dmabuf(screen_position.size), screen_position);
    }

    auto make_plain_renderable(geom::Rectangle const& screen_position) const
        -> std::shared_ptr<NiceMock<mtd::MockRenderable>>
    {
        auto renderable = std::make_shared<NiceMock<mtd::MockRenderable>>();
        ON_CALL(*renderable, screen_position())
            .WillByDefault(Return(screen_position));
        ON_CALL(*renderable, transformation())
            .WillByDefault(Return(glm::mat4{1}));
        return renderable;
    }

    void expect_plan(
        std::optional<mg::LogicalStacking> const& stacking,
        mg::RenderableList const& renderables,
        std::size_t selected) const
    {
        ASSERT_TRUE(stacking);
        ASSERT_THAT(stacking->layers, SizeIs(2));
        auto const compositing = std::get_if<mg::CompositingLayer>(&stacking->layers[0]);
        auto const direct = std::get_if<mg::DirectLayer>(&stacking->layers[1]);
        ASSERT_THAT(compositing, NotNull());
        ASSERT_THAT(direct, NotNull());
        auto const expected = renderables
            | std::views::filter([&](auto const& renderable) { return renderable != renderables[selected]; })
            | std::ranges::to<std::vector>();
        EXPECT_THAT(compositing->renderables, ElementsAreArray(expected));
        EXPECT_EQ(direct->renderable, renderables[selected]);
    }

    auto fullscreen_element(std::shared_ptr<mg::Framebuffer> const& framebuffer) const -> mg::DisplayElement
    {
        return {display_area, {{0, 0}, geom::SizeF{display_area.size}}, framebuffer};
    }

    auto legal_primary() const -> mg::DisplayElement
    {
        return fullscreen_element(std::make_shared<NiceMock<mt::MockKMSFramebuffer>>());
    }

    mir_test_framework::UdevEnvironment devices;
    NiceMock<mtd::MockDRM> drm;
    mir::Fd drm_fd;
    std::shared_ptr<NiceMock<mt::MockKMSOutput>> const output{
        std::make_shared<NiceMock<mt::MockKMSOutput>>()};
    std::unique_ptr<mga::DisplaySink> sink;
};

class BypassProhibitedAtomicDisplaySinkTest : public AtomicDisplaySinkTest
{
protected:
    void SetUp() override
    {
        AtomicDisplaySinkTest::SetUp();
        sink = make_sink(
            glm::mat2{1},
            mga::PlanePromotion::available,
            mga::BypassOption::prohibited);
    }
};

class DmaBufImportTest : public Test
{
protected:
    void SetUp() override
    {
        ON_CALL(gbm, gbm_bo_import(_, _, _, _))
            .WillByDefault(Return(gbm.fake_gbm.bo));
        ON_CALL(drm, drmModeAddFB2WithModifiers(_, _, _, _, _, _, _, _, _, _))
            .WillByDefault(DoAll(SetArgPointee<8>(client_fb_id), Return(0)));
    }

    auto make_buffer(
        std::optional<uint64_t> modifier = supported_modifier,
        mg::gl::Texture::Layout layout = mg::gl::Texture::Layout::GL)
        -> std::shared_ptr<NiceMock<MockDMABufBuffer>>
    {
        return std::make_shared<NiceMock<MockDMABufBuffer>>(
            client_size,
            mg::DRMFormat{DRM_FORMAT_NV12},
            modifier,
            layout,
            std::vector<mg::DMABufBuffer::PlaneDescriptor>{{mir::Fd{}, client_size.width.as_uint32_t(), 0}});
    }

    NiceMock<mtd::MockDRM> drm;
    NiceMock<mtd::MockGBM> gbm;
    // MockDRM and MockGBM intercept every call, so no real fd is needed.
    mir::Fd const drm_fd;
    mga::DmaBufDisplayAllocator allocator{
        std::shared_ptr<struct gbm_device>{gbm.fake_gbm.device, [](struct gbm_device*) {}}, drm_fd};
};

struct PostCase
{
    bool flip_ok;
    std::optional<bool> crtc_ok;
    bool expected;
};

class AtomicPostResult : public AtomicDisplaySinkTest, public WithParamInterface<PostCase>
{
};

struct RejectionCase
{
    std::string_view name;
    std::optional<uint64_t> modifier{supported_modifier};
    uint32_t format{DRM_FORMAT_NV12};
    float alpha{1.0f};
    geom::Rectangle destination{display_area};
    glm::mat4 transformation{1};
    MirOrientation orientation{mir_orientation_normal};
    MirMirrorMode mirror{mir_mirror_mode_none};
    std::optional<geom::Rectangle> clip{};
    mg::gl::Texture::Layout layout{mg::gl::Texture::Layout::GL};
    geom::RectangleD source{{0, 0}, output_size};
};

class AtomicPlanRejection : public AtomicDisplaySinkTest, public WithParamInterface<RejectionCase>
{
};

struct IneligibleOutputCase
{
    std::string_view name;
    std::shared_ptr<mga::CrtcPlaneCapabilities const> capabilities{shared_capabilities(legal_capabilities())};
    glm::mat2 transformation{glm::mat2{1}};
    mga::PlanePromotion promotion{mga::PlanePromotion::available};
    geom::Size reported_output_size{output_size};
};

class AtomicPlanIneligibleOutput : public AtomicDisplaySinkTest, public WithParamInterface<IneligibleOutputCase>
{
};

struct PlaneCase
{
    std::string_view name;
    bool above_primary{true};
    bool bt709_limited{true};
    uint64_t modifier{supported_modifier};
    std::optional<mga::PropertyValue> alpha_max{mga::PropertyValue{0xffff}};
    bool append_legal_plane{false};
    bool expected{false};
};

class AtomicPlanPlaneLegality : public AtomicDisplaySinkTest, public WithParamInterface<PlaneCase>
{
};

struct SceneElement
{
    geom::Rectangle area;
    bool dmabuf{false};
    glm::mat4 transformation{1};
    uint64_t modifier{supported_modifier};
    MirOrientation orientation{mir_orientation_normal};
};

struct SceneCase
{
    std::string_view name;
    std::vector<SceneElement> elements;
    std::optional<std::size_t> selected;
};

class AtomicPlanScene : public AtomicDisplaySinkTest, public WithParamInterface<SceneCase>
{
};

/// Matches a state that presents `primary` plus exactly one client plane showing `client` on `plane` at `destination`
auto presents_primary_and_one_client_plane(
    mg::FBHandle const& primary,
    mg::FBHandle const& client,
    mga::PlaneId plane,
    geom::Point destination) -> Matcher<mga::PresentationState const&>
{
    return AllOf(
        Property(&mga::PresentationState::primary, Ref(primary)),
        Property(&mga::PresentationState::client_planes, ElementsAre(FieldsAre(plane, Pointer(&client), destination))));
}

struct MixedProposalCase
{
    std::string_view name;
    geom::Displacement offset;
};

class AtomicMixedProposal : public AtomicDisplaySinkTest, public WithParamInterface<MixedProposalCase>
{
};

/// One property of an otherwise legal client element that the sink must reject
struct RejectedClientCase
{
    std::string_view name;
    mga::FormatModifier format;
    mg::gl::Texture::Layout layout;
    geom::Rectangle destination;
    geom::RectangleF source;
};

class AtomicMixedRejectedClient : public AtomicDisplaySinkTest, public WithParamInterface<RejectedClientCase>
{
};
}

TEST_P(AtomicPostResult, post_reports_presentation_result)
{
    auto const& param = GetParam();
    auto const framebuffer = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    ASSERT_TRUE(sink->overlay({fullscreen_element(framebuffer)}));

    InSequence sequence;
    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::primary, Ref(*framebuffer))))
        .WillOnce(Return(param.flip_ok));
    if (param.crtc_ok.has_value())
    {
        EXPECT_CALL(*output, set_crtc(Ref(*framebuffer)))
            .WillOnce(Return(*param.crtc_ok));
    }
    else
    {
        EXPECT_CALL(*output, set_crtc(_))
            .Times(0);
    }

    EXPECT_EQ(param.expected, sink->post());
}

INSTANTIATE_TEST_SUITE_P(
    Presentation,
    AtomicPostResult,
    Values(PostCase{true, std::nullopt, true}, PostCase{false, true, true}, PostCase{false, false, false}),
    [](TestParamInfo<PostCase> const& info)
    {
        if (info.param.flip_ok)
        {
            return "page_flip_succeeds";
        }
        return info.param.crtc_ok.value_or(false) ? "set_crtc_recovers" : "presentation_fails";
    });

TEST_F(AtomicDisplaySinkTest, post_updates_only_cursor_without_a_queued_frame)
{
    EXPECT_CALL(*output, page_flip(_))
        .Times(0);
    EXPECT_CALL(*output, set_crtc(_))
        .Times(0);
    EXPECT_CALL(*output, post_cursor()).WillOnce(Return(true));

    EXPECT_TRUE(sink->post());
}

TEST_F(AtomicDisplaySinkTest, cursor_only_post_reports_failure)
{
    EXPECT_CALL(*output, post_cursor()).WillOnce(Return(false));
    EXPECT_FALSE(sink->post());
}

TEST_F(AtomicDisplaySinkTest, refresh_handler_is_forwarded_to_output)
{
    std::function<void()> handler;
    EXPECT_CALL(*output, register_refresh_handler(_)).WillOnce(SaveArg<0>(&handler));
    int refreshes{0};
    sink->register_refresh_handler([&] { ++refreshes; });
    ASSERT_TRUE(handler);
    handler();
    EXPECT_THAT(refreshes, Eq(1));
}

TEST_F(AtomicDisplaySinkTest, constructor_configures_output_with_crtc_and_plane)
{
    uint32_t const expected_crtc_id{123};
    uint32_t const expected_plane_id{456};

    auto crtc = mgk::DRMModeCrtcUPtr{new drmModeCrtc{}, [](drmModeCrtc*) {}};
    crtc->crtc_id = expected_crtc_id;
    auto plane = mgk::DRMModePlaneUPtr{new drmModePlane{}, [](drmModePlane*) {}};
    plane->plane_id = expected_plane_id;

    uint32_t passed_crtc_id{0};
    uint32_t passed_plane_id{0};

    EXPECT_CALL(*output, configure(_, _, _, _))
        .WillOnce(
            [&](geom::Displacement, size_t, mgk::DRMModeCrtcUPtr received_crtc, mgk::DRMModePlaneUPtr received_plane)
            {
                passed_crtc_id = received_crtc->crtc_id;
                passed_plane_id = received_plane->plane_id;
            });

    auto test_sink = std::make_unique<mga::DisplaySink>(
        drm_fd,
        nullptr,
        mga::BypassOption::allowed,
        mga::PlanePromotion::available,
        mir::report::null_display_report(),
        output,
        display_area,
        glm::mat2{1},
        std::make_shared<mga::GbmQuirks>(std::make_unique<StubSurfaceHasFreeBuffersQuirk>()),
        7,
        mga::CrtcAssignment{std::move(crtc), std::move(plane)});

    EXPECT_THAT(passed_crtc_id, Eq(expected_crtc_id));
    EXPECT_THAT(passed_plane_id, Eq(expected_plane_id));
}

TEST_F(AtomicDisplaySinkTest, failed_post_keeps_the_previously_visible_framebuffer_alive)
{
    auto frame_a = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    auto frame_b = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    auto frame_c = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    std::weak_ptr<mg::Framebuffer> const weak_a{frame_a};
    std::weak_ptr<mg::Framebuffer> const weak_b{frame_b};

    InSequence sequence;
    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::primary, Ref(*frame_a))))
        .WillOnce(Return(true));
    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::primary, Ref(*frame_b))))
        .WillOnce(Return(false));
    EXPECT_CALL(*output, set_crtc(Ref(*frame_b)))
        .WillOnce(Return(false));
    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::primary, Ref(*frame_c))))
        .WillOnce(Return(true));

    ASSERT_TRUE(sink->overlay({fullscreen_element(frame_a)}));
    frame_a.reset();
    ASSERT_TRUE(sink->post());
    EXPECT_FALSE(weak_a.expired());

    ASSERT_TRUE(sink->overlay({fullscreen_element(frame_b)}));
    frame_b.reset();
    EXPECT_FALSE(sink->post());
    EXPECT_FALSE(weak_a.expired());
    EXPECT_TRUE(weak_b.expired());
    EXPECT_TRUE(sink->post());

    ASSERT_TRUE(sink->overlay({fullscreen_element(frame_c)}));
    EXPECT_TRUE(sink->post());
    EXPECT_TRUE(weak_a.expired());
}

TEST_F(AtomicDisplaySinkTest, replacing_a_queued_frame_retires_only_the_replaced_frame)
{
    auto frame_a = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    auto frame_b = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    auto const frame_c = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    std::weak_ptr<mg::Framebuffer> const weak_a{frame_a};
    std::weak_ptr<mg::Framebuffer> const weak_b{frame_b};

    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::primary, Ref(*frame_a))))
        .WillOnce(Return(true));

    ASSERT_TRUE(sink->overlay({fullscreen_element(frame_a)}));
    frame_a.reset();
    ASSERT_TRUE(sink->post());

    ASSERT_TRUE(sink->overlay({fullscreen_element(frame_b)}));
    frame_b.reset();
    ASSERT_TRUE(sink->overlay({fullscreen_element(frame_c)}));

    EXPECT_FALSE(weak_a.expired());
    EXPECT_TRUE(weak_b.expired());

    sink.reset();
    EXPECT_TRUE(weak_a.expired());
}

TEST_F(AtomicDisplaySinkTest, overlay_must_be_a_single_fullscreen_element)
{
    auto const framebuffer = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    auto element = fullscreen_element(framebuffer);

    EXPECT_TRUE(sink->overlay({element}));

    element.screen_positon.size = {20, 20};
    EXPECT_FALSE(sink->overlay({element}));
}

TEST_P(AtomicPlanRejection, plan_presentation_rejects_ineligible_candidate)
{
    auto const& param = GetParam();
    auto const dmabuf = std::make_shared<StubDMABufBuffer>(
        output_size, mg::DRMFormat{param.format}, param.modifier, param.layout);
    auto candidate = make_candidate(dmabuf, display_area);
    ON_CALL(*candidate, alpha()).WillByDefault(Return(param.alpha));
    ON_CALL(*candidate, screen_position()).WillByDefault(Return(param.destination));
    ON_CALL(*candidate, transformation()).WillByDefault(Return(param.transformation));
    ON_CALL(*candidate, orientation()).WillByDefault(Return(param.orientation));
    ON_CALL(*candidate, mirror_mode()).WillByDefault(Return(param.mirror));
    ON_CALL(*candidate, clip_area()).WillByDefault(Return(param.clip));
    ON_CALL(*candidate, src_bounds()).WillByDefault(Return(param.source));
    auto capabilities = legal_capabilities();
    capabilities.overlays.front().formats.push_back({DRM_FORMAT_NV12, DRM_FORMAT_MOD_INVALID});
    ON_CALL(*output, plane_capabilities())
        .WillByDefault(Return(shared_capabilities(std::move(capabilities))));

    EXPECT_FALSE(sink->plan_presentation({candidate}).has_value());
}

INSTANTIATE_TEST_SUITE_P(
    CandidateEligibility,
    AtomicPlanRejection,
    Values(
        RejectionCase{.name = "missing_modifier", .modifier = std::nullopt},
        RejectionCase{.name = "wrong_format", .format = DRM_FORMAT_XRGB8888},
        RejectionCase{.name = "translucent", .alpha = 0.5f},
        RejectionCase{.name = "scaled_destination", .destination = {display_area.top_left, output_size / 2}},
        RejectionCase{.name = "outside_output",
                      .destination = {display_area.top_left + geom::DeltaX{output_size.width.as_int()}, output_size}},
        RejectionCase{.name = "transformed_surface", .transformation = glm::mat4{2.0f}},
        RejectionCase{.name = "invalid_modifier", .modifier = DRM_FORMAT_MOD_INVALID},
        RejectionCase{.name = "orientation", .orientation = mir_orientation_left},
        RejectionCase{.name = "mirror", .mirror = mir_mirror_mode_horizontal},
        RejectionCase{.name = "clip", .clip = display_area},
        RejectionCase{.name = "y_inverted", .layout = mg::gl::Texture::Layout::TopRowFirst},
        RejectionCase{.name = "source_offset", .source = {{1, 0}, output_size}},
        RejectionCase{.name = "cropped_source", .source = {{0, 0}, output_size / 2}}),
    [](TestParamInfo<RejectionCase> const& info)
    {
        return std::string{info.param.name};
    });

TEST_F(AtomicDisplaySinkTest, shaped_opaque_format_candidate_is_promoted)
{
    auto candidate = make_candidate(display_area);
    ON_CALL(*candidate, alpha()).WillByDefault(Return(1.0f));
    ON_CALL(*candidate, shaped()).WillByDefault(Return(true));

    expect_plan(sink->plan_presentation({candidate}), {candidate}, 0);
}

TEST_P(AtomicPlanIneligibleOutput, plane_promotion_requires_eligible_output)
{
    auto const& param = GetParam();
    ON_CALL(*output, size())
        .WillByDefault(Return(param.reported_output_size));
    ON_CALL(*output, plane_capabilities())
        .WillByDefault(Return(param.capabilities));
    sink = make_sink(param.transformation, param.promotion);

    auto candidate = make_candidate(display_area);

    EXPECT_FALSE(sink->plan_presentation({candidate}).has_value());
    EXPECT_FALSE(sink->overlay({legal_primary(), client_element(make_client_framebuffer())}));
}

INSTANTIATE_TEST_SUITE_P(
    OutputEligibility,
    AtomicPlanIneligibleOutput,
    Values(
        IneligibleOutputCase{.name = "plane_promotion_unavailable", .promotion = mga::PlanePromotion::unavailable},
        IneligibleOutputCase{.name = "no_plane_capabilities", .capabilities = nullptr},
        IneligibleOutputCase{.name = "output_size_mismatch", .reported_output_size = geom::Size{55, 78}},
        IneligibleOutputCase{.name = "non_identity_output_transformation", .transformation = glm::mat2{2.0f}}),
    [](TestParamInfo<IneligibleOutputCase> const& info)
    {
        return std::string{info.param.name};
    });

TEST_P(AtomicPlanPlaneLegality, plan_presentation_requires_a_legal_plane)
{
    auto const& param = GetParam();
    auto capabilities = legal_capabilities();
    auto& plane = capabilities.overlays.front();
    plane.can_be_above_primary = param.above_primary;
    if (!param.bt709_limited)
        plane.bt709_limited = std::nullopt;
    plane.formats = {{DRM_FORMAT_NV12, param.modifier}};
    plane.alpha_max = param.alpha_max;
    if (param.append_legal_plane)
        capabilities.overlays.push_back(legal_capabilities().overlays.front());
    ON_CALL(*output, plane_capabilities())
        .WillByDefault(Return(shared_capabilities(std::move(capabilities))));

    auto candidate = make_candidate(display_area);

    auto const stacking = sink->plan_presentation({candidate});

    if (param.expected)
        expect_plan(stacking, {candidate}, 0);
    else
        EXPECT_FALSE(stacking);
}

INSTANTIATE_TEST_SUITE_P(
    PlaneLegality,
    AtomicPlanPlaneLegality,
    Values(
        PlaneCase{.name = "cannot_be_above_primary", .above_primary = false},
        PlaneCase{.name = "no_bt709_limited", .bt709_limited = false},
        PlaneCase{.name = "modifier_not_supported", .modifier = other_modifier},
        PlaneCase{.name = "partial_alpha_max", .alpha_max = mga::PropertyValue{0x7fff}},
        PlaneCase{.name = "opaque_alpha_max", .expected = true},
        PlaneCase{.name = "no_alpha_property", .alpha_max = std::nullopt, .expected = true},
        PlaneCase{.name = "legal_second_plane", .above_primary = false,
                  .append_legal_plane = true, .expected = true}),
    [](TestParamInfo<PlaneCase> const& info)
    {
        return std::string{info.param.name};
    });

TEST_P(AtomicPlanScene, selects_largest_unobstructed_candidate)
{
    auto const& param = GetParam();
    mg::RenderableList renderables;
    for (auto const& element : param.elements)
    {
        auto renderable = element.dmabuf
            ? make_candidate(make_stub_dmabuf(element.area.size, element.modifier), element.area)
            : make_plain_renderable(element.area);
        ON_CALL(*renderable, transformation()).WillByDefault(Return(element.transformation));
        ON_CALL(*renderable, orientation()).WillByDefault(Return(element.orientation));
        renderables.push_back(std::move(renderable));
    }

    auto const stacking = sink->plan_presentation(renderables);

    if (param.selected)
        expect_plan(stacking, renderables, *param.selected);
    else
        EXPECT_FALSE(stacking);
}

INSTANTIATE_TEST_SUITE_P(
    ScenePolicy, AtomicPlanScene,
    Values(
        SceneCase{"excludes_only_direct_candidate", {{{{12, 34}, {20, 20}}}, {display_area, true}}, 1},
        SceneCase{"largest_area_in_middle", {{{{12, 34}, {40, 6}}, true}, {{{12, 44}, {20, 20}}, true},
                                             {{{38, 44}, {6, 40}}, true}, {{{50, 90}, {10, 10}}}}, 1},
        SceneCase{"equal_area_prefers_frontmost", {{{{12, 34}, {20, 10}}, true},
                                                   {{{40, 34}, {10, 20}}, true}}, 1},
        SceneCase{"touching_edges_do_not_overlap", {{{{12, 34}, {30, 30}}, true},
                                                     {{{42, 34}, {10, 10}}}}, 0},
        SceneCase{"unsupported_modifier_falls_back", {{{{12, 34}, {30, 30}}, true, glm::mat4{1}, other_modifier},
                                                      {{{44, 34}, {20, 20}}, true}}, 1},
        SceneCase{"blocked_large_falls_back", {{{{12, 34}, {30, 30}}, true}, {{{12, 34}, {10, 10}}},
                                              {{{44, 34}, {20, 20}}, true}}, 2},
        SceneCase{"overlapping_plain_ui", {{display_area, true}, {{{12, 34}, {10, 10}}}}, std::nullopt},
        SceneCase{"w_scaling_transform_above", {{{{12, 34}, {30, 30}}, true},
                                                {{{50, 34}, {20, 20}}, false, glm::mat4{2.0f}}}, std::nullopt},
        SceneCase{"half_turn_above_disjoint", {{{{12, 34}, {30, 30}}, true},
            {{{50, 34}, {10, 10}}, false, glm::mat4{mg::transformation(mir_orientation_inverted)}}}, 0},
        SceneCase{"quarter_turn_above_disjoint", {{{{12, 34}, {30, 30}}, true},
            {{{50, 34}, {10, 10}}, false, glm::mat4{mg::transformation(mir_orientation_left)}}}, 0},
        SceneCase{"oriented_above_disjoint", {{{{12, 34}, {30, 30}}, true},
            {.area = {{50, 34}, {10, 10}}, .orientation = mir_orientation_left}}, 0},
        SceneCase{"oriented_footprint_avoids_false_block", {{{{12, 34}, {30, 30}}, true},
            {.area = {{30, 10}, {20, 40}}, .orientation = mir_orientation_left}}, 0},
        SceneCase{"translated_above_overlaps", {{{{12, 34}, {30, 30}}, true},
            {{{50, 34}, {10, 10}}, false,
             glm::translate(glm::mat4{1}, glm::vec3{-45.0f, 0.0f, 0.0f})}}, std::nullopt},
        SceneCase{"tilted_above_blocks", {{{{12, 34}, {30, 30}}, true},
            {{{50, 34}, {10, 10}}, false,
             glm::rotate(glm::mat4{1}, 0.5f, glm::vec3{1.0f, 0.0f, 0.0f})}}, std::nullopt},
        SceneCase{"disjoint_plain_ui", {{{{12, 34}, {30, 30}}, true}, {{{50, 34}, {20, 20}}}}, 0},
        SceneCase{"partly_outside_sink", {{{display_area.top_left + geom::DeltaX{1}, output_size}, true}}, 0}),
    [](TestParamInfo<SceneCase> const& info) { return std::string{info.param.name}; });

TEST_P(AtomicMixedProposal, overlay_queues_mixed_state_when_accepted)
{
    auto const& param = GetParam();
    auto const primary_fb = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    auto const client_fb = make_client_framebuffer();

    EXPECT_CALL(
        *output,
        test_presentation(presents_primary_and_one_client_plane(
            *primary_fb, *client_fb, legal_overlay_id, geom::Point{} + param.offset)))
        .WillOnce(Return(true));

    EXPECT_TRUE(
        sink->overlay(
            {fullscreen_element(primary_fb), client_element(client_fb, display_area.top_left + param.offset)}));

    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::primary, Ref(*primary_fb))))
        .WillOnce(Return(true));
    EXPECT_TRUE(sink->post());
}

// The kernel clips a partly off-screen destination, so the sink still proposes it (RejectedClient
// covers a non-overlapping destination).
INSTANTIATE_TEST_SUITE_P(
    MixedProposal,
    AtomicMixedProposal,
    Values(
        MixedProposalCase{.name = "inside_output", .offset = {8, 6}},
        MixedProposalCase{.name = "partly_outside_output", .offset = {-10, -5}}),
    [](TestParamInfo<MixedProposalCase> const& info) { return std::string{info.param.name}; });

TEST_P(AtomicMixedRejectedClient, overlay_rejects_a_client_it_cannot_scan_out)
{
    auto const& param = GetParam();
    mg::DisplayElement const client{
        param.destination, param.source, make_client_framebuffer(param.format, param.layout)};

    EXPECT_FALSE(sink->overlay({legal_primary(), client}));
}

INSTANTIATE_TEST_SUITE_P(
    RejectedClient,
    AtomicMixedRejectedClient,
    Values(
        RejectedClientCase{
            .name = "unsupported_modifier",
            .format = {DRM_FORMAT_NV12, other_modifier},
            .layout = mg::gl::Texture::Layout::GL,
            .destination = {client_top_left, client_size},
            .source = client_full_source},
        RejectedClientCase{
            .name = "layout_not_gl",
            .format = {DRM_FORMAT_NV12, supported_modifier},
            .layout = mg::gl::Texture::Layout::TopRowFirst,
            .destination = {client_top_left, client_size},
            .source = client_full_source},
        RejectedClientCase{
            .name = "scaled_destination",
            .format = {DRM_FORMAT_NV12, supported_modifier},
            .layout = mg::gl::Texture::Layout::GL,
            .destination = {client_top_left, client_size / 2},
            .source = client_full_source},
        RejectedClientCase{
            .name = "cropped_source",
            .format = {DRM_FORMAT_NV12, supported_modifier},
            .layout = mg::gl::Texture::Layout::GL,
            .destination = {client_top_left, client_size},
            .source = {{0, 0}, client_full_source.size / 2}},
        RejectedClientCase{
            .name = "completely_outside_output",
            .format = {DRM_FORMAT_NV12, supported_modifier},
            .layout = mg::gl::Texture::Layout::GL,
            .destination = {display_area.top_left + geom::Displacement{output_size.width.as_int(), 0}, client_size},
            .source = client_full_source}),
    [](TestParamInfo<RejectedClientCase> const& info) { return std::string{info.param.name}; });

TEST_F(AtomicDisplaySinkTest, overlay_rejects_a_mixed_state_the_test_commit_rejects)
{
    auto const primary_fb = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    auto const client_fb = make_client_framebuffer();
    auto const offset = geom::Displacement{8, 6};

    EXPECT_CALL(
        *output,
        test_presentation(presents_primary_and_one_client_plane(
            *primary_fb, *client_fb, legal_overlay_id, geom::Point{} + offset)))
        .WillOnce(Return(false));

    EXPECT_FALSE(
        sink->overlay({fullscreen_element(primary_fb), client_element(client_fb, display_area.top_left + offset)}));

    EXPECT_CALL(*output, page_flip(_)).Times(0);
    EXPECT_TRUE(sink->post());
}

TEST_F(AtomicDisplaySinkTest, overlay_rejects_a_client_without_a_direct_scanout_framebuffer)
{
    EXPECT_FALSE(
        sink->overlay({legal_primary(), client_element(std::make_shared<NiceMock<mt::MockKMSFramebuffer>>())}));
}

TEST_F(AtomicDisplaySinkTest, overlay_rejects_a_primary_that_is_not_fullscreen)
{
    auto primary = legal_primary();
    primary.screen_positon.size = client_size;

    EXPECT_FALSE(sink->overlay({primary, client_element(make_client_framebuffer())}));
}

TEST_F(AtomicDisplaySinkTest, overlay_rejects_a_mixed_state_while_a_modeset_is_pending)
{
    EXPECT_CALL(*output, test_presentation(_)).Times(0);

    sink->schedule_set_crtc();

    EXPECT_FALSE(sink->overlay({legal_primary(), client_element(make_client_framebuffer())}));
}

TEST_F(AtomicDisplaySinkTest, failed_set_crtc_keeps_the_modeset_gate)
{
    auto const framebuffer = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    auto const candidate = make_candidate(display_area);

    sink->schedule_set_crtc();
    EXPECT_FALSE(sink->plan_presentation({candidate}));

    EXPECT_CALL(*output, set_crtc(Ref(*framebuffer)))
        .WillOnce(Return(false))
        .WillOnce(Return(true));

    ASSERT_TRUE(sink->overlay({fullscreen_element(framebuffer)}));
    EXPECT_FALSE(sink->post());
    EXPECT_FALSE(sink->plan_presentation({candidate}));
    EXPECT_FALSE(sink->overlay({legal_primary(), client_element(make_client_framebuffer())}));

    ASSERT_TRUE(sink->overlay({fullscreen_element(framebuffer)}));
    EXPECT_TRUE(sink->post());
    EXPECT_TRUE(sink->plan_presentation({candidate}));
}

TEST_F(AtomicDisplaySinkTest, post_page_flips_an_accepted_mixed_state_until_the_client_is_replaced)
{
    auto const primary_fb = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();

    std::weak_ptr<mg::Framebuffer> weak_client;
    {
        auto client_fb = make_client_framebuffer();
        weak_client = client_fb;

        ASSERT_TRUE(sink->overlay({fullscreen_element(primary_fb), client_element(client_fb)}));

        EXPECT_CALL(
            *output,
            page_flip(presents_primary_and_one_client_plane(
                *primary_fb, *client_fb, legal_overlay_id, geom::Point{} + (client_top_left - display_area.top_left))))
            .WillOnce(Return(true));
    }

    EXPECT_TRUE(sink->post());
    EXPECT_FALSE(weak_client.expired());

    auto const replacement_fb = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    EXPECT_TRUE(sink->overlay({fullscreen_element(replacement_fb)}));

    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::client_planes, IsEmpty())))
        .WillOnce(Return(true));

    EXPECT_TRUE(sink->post());
    EXPECT_TRUE(weak_client.expired());
}

TEST_F(AtomicDisplaySinkTest, failed_mixed_post_reports_failure_without_falling_back_to_set_crtc)
{
    auto frame_a = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    auto const frame_b = std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    std::weak_ptr<mg::Framebuffer> const weak_a{frame_a};

    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::primary, Ref(*frame_a))))
        .WillOnce(Return(true));
    ASSERT_TRUE(sink->overlay({fullscreen_element(frame_a)}));
    ASSERT_TRUE(sink->post());

    std::weak_ptr<mg::Framebuffer> weak_client;
    {
        auto const client_fb = make_client_framebuffer();
        weak_client = client_fb;
        ASSERT_TRUE(sink->overlay({fullscreen_element(frame_a), client_element(client_fb)}));
    }

    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::primary, Ref(*frame_a))))
        .WillOnce(Return(false));
    // set_crtc would show the primary alone, so a failed mixed commit must ask the compositor to recover
    EXPECT_CALL(*output, set_crtc(_))
        .Times(0);

    frame_a.reset();
    EXPECT_FALSE(sink->post());
    EXPECT_TRUE(weak_client.expired());
    EXPECT_FALSE(weak_a.expired());

    EXPECT_CALL(*output, page_flip(Property(&mga::PresentationState::primary, Ref(*frame_b))))
        .WillOnce(Return(true));
    ASSERT_TRUE(sink->overlay({fullscreen_element(frame_b)}));

    EXPECT_TRUE(sink->post());
    EXPECT_TRUE(weak_a.expired());
}

TEST_F(DmaBufImportTest, gbm_import_failure_returns_no_framebuffer)
{
    EXPECT_CALL(gbm, gbm_bo_import(_, _, _, _))
        .WillOnce(SetErrnoAndReturn(EINVAL, nullptr));
    EXPECT_CALL(drm, drmModeAddFB2WithModifiers(_, _, _, _, _, _, _, _, _, _)).Times(0);

    EXPECT_EQ(allocator.framebuffer_for(make_buffer()), nullptr);
}

TEST_F(DmaBufImportTest, add_fb_failure_releases_the_bo_and_the_buffer)
{
    auto buffer = make_buffer();
    std::weak_ptr<mg::DMABufBuffer> const weak_buffer{buffer};

    EXPECT_CALL(drm, drmModeAddFB2WithModifiers(_, _, _, _, _, _, _, _, _, _))
        .WillOnce(Return(-EINVAL));
    EXPECT_CALL(gbm, gbm_bo_destroy(gbm.fake_gbm.bo)).Times(1);
    EXPECT_CALL(drm, drmModeRmFB(_, _)).Times(0);

    EXPECT_EQ(allocator.framebuffer_for(buffer), nullptr);

    buffer.reset();
    EXPECT_TRUE(weak_buffer.expired());
}

TEST_F(DmaBufImportTest, framebuffer_keeps_the_bo_and_the_buffer_until_destroyed)
{
    auto buffer = make_buffer();
    std::weak_ptr<mg::DMABufBuffer> const weak_buffer{buffer};

    EXPECT_CALL(gbm, gbm_bo_destroy(_)).Times(0);
    EXPECT_CALL(drm, drmModeRmFB(_, _)).Times(0);

    auto framebuffer = allocator.framebuffer_for(buffer);
    ASSERT_NE(framebuffer, nullptr);

    buffer.reset();
    EXPECT_FALSE(weak_buffer.expired());

    Mock::VerifyAndClearExpectations(&gbm);
    Mock::VerifyAndClearExpectations(&drm);
    EXPECT_CALL(gbm, gbm_bo_destroy(gbm.fake_gbm.bo)).Times(1);
    EXPECT_CALL(drm, drmModeRmFB(_, _)).Times(1);

    framebuffer.reset();
    EXPECT_TRUE(weak_buffer.expired());
}

TEST_F(AtomicDisplaySinkTest, provides_allocator)
{
    EXPECT_THAT(
        sink->acquire_compatible_allocator<mg::DmaBufDisplayAllocator>(),
        NotNull());
}


TEST_F(BypassProhibitedAtomicDisplaySinkTest, standard_composition_can_be_posted)
{
    mg::FramebufferPtr framebuffer =
        std::make_unique<NiceMock<mt::MockKMSFramebuffer>>();

    sink->set_next_image(std::move(framebuffer));

    EXPECT_CALL(*output, page_flip(_))
        .WillOnce(Return(true));

    EXPECT_TRUE(sink->post());
}

TEST_F(BypassProhibitedAtomicDisplaySinkTest, reject_fullscreen_overlay)
{
    auto const framebuffer =
        std::make_shared<NiceMock<mt::MockKMSFramebuffer>>();
    EXPECT_FALSE(sink->overlay({fullscreen_element(framebuffer)}));
}

TEST_F(BypassProhibitedAtomicDisplaySinkTest, acquires_null_allocator)
{
    EXPECT_EQ(
        nullptr,
        sink->acquire_compatible_allocator<mg::DmaBufDisplayAllocator>());
}

TEST_F(BypassProhibitedAtomicDisplaySinkTest, no_presentation_plan)
{
    auto candidate = make_candidate(display_area);
    EXPECT_FALSE(sink->plan_presentation({candidate}));
}

TEST_F(DmaBufImportTest, explicit_modifier_is_imported_as_a_direct_scanout_framebuffer)
{
    auto const buffer = make_buffer(supported_modifier, mg::gl::Texture::Layout::TopRowFirst);
    EXPECT_CALL(*buffer, on_consumed()).Times(1);

    auto const framebuffer = allocator.framebuffer_for(buffer);

    auto const* const direct_fb = dynamic_cast<mga::DirectScanoutFramebuffer*>(framebuffer.get());
    ASSERT_THAT(direct_fb, NotNull());
    EXPECT_THAT(direct_fb->format_modifier(), Eq(mga::FormatModifier{DRM_FORMAT_NV12, supported_modifier}));
    EXPECT_THAT(direct_fb->layout(), Eq(mg::gl::Texture::Layout::TopRowFirst));
}

struct NonExplicitModifierCase
{
    std::string_view name;
    std::optional<uint64_t> modifier;
};

class NonExplicitModifierDmaBufImportTest :
    public DmaBufImportTest,
    public testing::WithParamInterface<NonExplicitModifierCase>
{
};

TEST_P(NonExplicitModifierDmaBufImportTest, non_explicit_modifier_is_imported_as_plain_framebuffer_and_consumed)
{
    auto const buffer = make_buffer(GetParam().modifier);
    EXPECT_CALL(*buffer, on_consumed()).Times(1);

    auto const framebuffer = allocator.framebuffer_for(buffer);

    ASSERT_THAT(framebuffer, NotNull());
    EXPECT_THAT(dynamic_cast<mga::DirectScanoutFramebuffer*>(framebuffer.get()), IsNull());
}

INSTANTIATE_TEST_SUITE_P(
    NonExplicitModifiers,
    NonExplicitModifierDmaBufImportTest,
    Values(
        NonExplicitModifierCase{.name = "implicit_modifier", .modifier = std::nullopt},
        NonExplicitModifierCase{.name = "invalid_modifier", .modifier = DRM_FORMAT_MOD_INVALID}),
    [](TestParamInfo<NonExplicitModifierCase> const& info)
    {
        return std::string{info.param.name};
    });
