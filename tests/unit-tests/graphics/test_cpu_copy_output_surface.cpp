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

#include <mir/graphics/cpu_copy_output_surface.h>

#include <mir/graphics/dmabuf_buffer.h>
#include <mir/graphics/drm_formats.h>
#include <mir/graphics/kms_framebuffer.h>
#include <mir/renderer/sw/pixel_source.h>
#include <mir/test/doubles/mock_dmabuf_buffer.h>
#include <mir/test/doubles/mock_egl.h>
#include <mir/test/doubles/mock_gl.h>
#include <mir/test/doubles/null_gl_config.h>

#include <drm_fourcc.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <vector>

namespace geom = mir::geometry;
namespace mg = mir::graphics;
namespace mgc = mir::graphics::common;
namespace mrs = mir::renderer::software;
namespace mtd = mir::test::doubles;

using namespace testing;

namespace
{
auto const display{reinterpret_cast<EGLDisplay>(0xd15)};
geom::Size const default_output_size{640, 480};

/// What has become of the framebuffers the fake display has handed out
struct Allocations
{
    int allocated{0};
    int destroyed{0};
    int mapped{0};
    mg::Framebuffer const* last_allocated{nullptr};
};

class FakeMapping : public mrs::Mapping<std::byte>
{
public:
    FakeMapping(geom::Size size, std::byte* data, size_t len) : size_{size}, data_{data}, len_{len} {}

    auto data() const -> std::byte* override { return data_; }
    auto len() const -> size_t override { return len_; }
    auto format() const -> MirPixelFormat override { return mir_pixel_format_xrgb_8888; }
    auto stride() const -> geom::Stride override { return geom::Stride{size_.width.as_int() * 4}; }
    auto size() const -> geom::Size override { return size_; }

private:
    geom::Size const size_;
    std::byte* const data_;
    size_t const len_;
};

/// A display framebuffer that is only good for a single frame, like the screen shooter's
class FakeMappableFB : public mg::CPUAddressableDisplayAllocator::MappableFB
{
public:
    FakeMappableFB(geom::Size size, bool exportable, std::shared_ptr<Allocations> allocations) :
        size_{size},
        dmabuf{size, mg::DRMFormat{DRM_FORMAT_XRGB8888}, DRM_FORMAT_MOD_LINEAR, mg::gl::Texture::Layout::TopRowFirst},
        exportable{exportable},
        allocations{std::move(allocations)},
        pixels(16)
    {
        this->allocations->allocated++;
    }

    ~FakeMappableFB() override { allocations->destroyed++; }

    auto as_dmabuf() -> mg::DMABufBuffer const* override { return exportable ? &dmabuf : nullptr; }

    auto map_writeable() -> std::unique_ptr<mrs::Mapping<std::byte>> override
    {
        allocations->mapped++;
        return std::make_unique<FakeMapping>(size_, pixels.data(), pixels.size());
    }

    auto format() const -> MirPixelFormat override { return mir_pixel_format_xrgb_8888; }
    auto stride() const -> geom::Stride override { return geom::Stride{size_.width.as_int() * 4}; }
    auto size() const -> geom::Size override { return size_; }

private:
    geom::Size const size_;
    mtd::StubDMABufBuffer const dmabuf;
    bool const exportable;
    std::shared_ptr<Allocations> const allocations;
    std::vector<std::byte> pixels;
};

/// A display framebuffer that, like those of the KMS platforms, can be presented by KMS
class FakeKMSMappableFB : public FakeMappableFB, public mg::FBHandle
{
public:
    FakeKMSMappableFB(geom::Size size, bool exportable, std::shared_ptr<Allocations> allocations, uint32_t fb_id) :
        FakeMappableFB{size, exportable, std::move(allocations)},
        fb_id{fb_id}
    {}

    auto size() const -> geom::Size override { return FakeMappableFB::size(); }
    operator uint32_t() const override { return fb_id; }

private:
    uint32_t const fb_id;
};

class MockCPUAddressableDisplayAllocator : public mg::CPUAddressableDisplayAllocator
{
public:
    MOCK_METHOD(std::vector<mg::DRMFormat>, supported_formats, (), (const, override));
    MOCK_METHOD(std::unique_ptr<MappableFB>, alloc_fb, (mg::DRMFormat), (override));
    MOCK_METHOD(geom::Size, output_size, (), (const, override));
};

/// Stands in for glBlitFramebuffer, which the surface looks up at runtime
class MockBlit
{
public:
    MOCK_METHOD(void, blit, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum));
};

MockBlit* global_mock_blit{nullptr};

void GL_APIENTRY fake_glBlitFramebuffer(
    GLint src_x0,
    GLint src_y0,
    GLint src_x1,
    GLint src_y1,
    GLint dst_x0,
    GLint dst_y0,
    GLint dst_x1,
    GLint dst_y1,
    GLbitfield mask,
    GLenum filter)
{
    if (global_mock_blit)
    {
        global_mock_blit->blit(src_x0, src_y0, src_x1, src_y1, dst_x0, dst_y0, dst_x1, dst_y1, mask, filter);
    }
}

/// A glGen* action that allocates sequential non-zero names
auto generate_names()
{
    return [next = GLuint{1}](GLsizei n, GLuint* out) mutable
    {
        for (auto i = 0; i < n; ++i)
        {
            out[i] = next++;
        }
    };
}

auto kms_id_of(mg::Framebuffer const& framebuffer) -> uint32_t
{
    return dynamic_cast<mg::FBHandle const&>(framebuffer).operator uint32_t();
}

class CPUCopyOutputSurfaceTest : public Test
{
public:
    CPUCopyOutputSurfaceTest()
    {
        global_mock_blit = &mock_blit;

        ON_CALL(mock_egl, eglQueryString(_, EGL_EXTENSIONS))
            .WillByDefault(Return(
                "EGL_KHR_no_config_context EGL_KHR_surfaceless_context EGL_KHR_image_base "
                "EGL_EXT_image_dma_buf_import EGL_EXT_image_dma_buf_import_modifiers"));
        ON_CALL(mock_egl, eglGetProcAddress(StrEq("glBlitFramebuffer")))
            .WillByDefault(Return(reinterpret_cast<mtd::MockEGL::generic_function_pointer_t>(&fake_glBlitFramebuffer)));

        use_gl_version("OpenGL ES 3.2 Mesa 25.2.8");
        ON_CALL(mock_gl, glGenTextures(_, _)).WillByDefault(generate_names());
        ON_CALL(mock_gl, glGenFramebuffers(_, _)).WillByDefault(generate_names());
        ON_CALL(mock_gl, glGenRenderbuffers(_, _)).WillByDefault(generate_names());

        ON_CALL(allocator, supported_formats()).WillByDefault(Return(std::vector{mg::DRMFormat{DRM_FORMAT_XRGB8888}}));
        ON_CALL(allocator, output_size()).WillByDefault(Return(default_output_size));
        allocate_kms_framebuffers(true);
    }

    ~CPUCopyOutputSurfaceTest() override { global_mock_blit = nullptr; }

    void use_gl_version(char const* version)
    {
        ON_CALL(mock_gl, glGetString(GL_VERSION)).WillByDefault(Return(reinterpret_cast<GLubyte const*>(version)));
    }

    /// Have the display hand out KMS framebuffers, with sequential IDs starting at 1
    void allocate_kms_framebuffers(bool exportable)
    {
        ON_CALL(allocator, alloc_fb(_))
            .WillByDefault(
                [this, exportable](auto) -> std::unique_ptr<mg::CPUAddressableDisplayAllocator::MappableFB>
                {
                    auto fb = std::make_unique<FakeKMSMappableFB>(
                        allocator.output_size(),
                        exportable,
                        allocations,
                        static_cast<uint32_t>(allocations->allocated + 1));
                    allocations->last_allocated = static_cast<mg::FBHandle const*>(fb.get());
                    return fb;
                });
    }

    /// Have the display hand out framebuffers that KMS knows nothing about
    void allocate_single_use_framebuffers()
    {
        ON_CALL(allocator, alloc_fb(_))
            .WillByDefault(
                [this](auto) -> std::unique_ptr<mg::CPUAddressableDisplayAllocator::MappableFB>
                {
                    auto fb = std::make_unique<FakeMappableFB>(allocator.output_size(), false, allocations);
                    allocations->last_allocated = fb.get();
                    return fb;
                });
    }

    auto make_surface() -> std::unique_ptr<mgc::CPUCopyOutputSurface>
    {
        return std::make_unique<mgc::CPUCopyOutputSurface>(display, EGL_NO_CONTEXT, allocator, gl_config);
    }

    static auto render_frame(mgc::CPUCopyOutputSurface& surface) -> std::unique_ptr<mg::Framebuffer>
    {
        surface.bind();
        return surface.commit();
    }

    NiceMock<mtd::MockEGL> mock_egl;
    NiceMock<mtd::MockGL> mock_gl;
    NiceMock<MockBlit> mock_blit;
    NiceMock<MockCPUAddressableDisplayAllocator> allocator;
    mtd::NullGLConfig gl_config;
    std::shared_ptr<Allocations> const allocations{std::make_shared<Allocations>()};
};
}

TEST_F(CPUCopyOutputSurfaceTest, presents_a_framebuffer_of_the_display)
{
    auto const surface = make_surface();

    auto const framebuffer = render_frame(*surface);

    ASSERT_THAT(dynamic_cast<mg::FBHandle const*>(framebuffer.get()), NotNull());
    EXPECT_THAT(kms_id_of(*framebuffer), Eq(1u));
    EXPECT_THAT(framebuffer->size(), Eq(default_output_size));
}

TEST_F(CPUCopyOutputSurfaceTest, recycles_framebuffers_once_the_display_has_finished_with_them)
{
    auto const surface = make_surface();

    // Like a display, hold on to the frame on screen until the next one has been presented
    auto on_screen = render_frame(*surface);
    for (auto i = 0; i < 10; ++i)
    {
        on_screen = render_frame(*surface);
    }

    EXPECT_THAT(allocations->allocated, Eq(2));
    EXPECT_THAT(allocations->destroyed, Eq(0));
}

TEST_F(CPUCopyOutputSurfaceTest, does_not_recycle_a_framebuffer_the_display_still_holds)
{
    auto const surface = make_surface();

    auto const first = render_frame(*surface);
    auto const second = render_frame(*surface);
    auto const third = render_frame(*surface);

    EXPECT_THAT(kms_id_of(*first), Ne(kms_id_of(*second)));
    EXPECT_THAT(kms_id_of(*first), Ne(kms_id_of(*third)));
    EXPECT_THAT(kms_id_of(*second), Ne(kms_id_of(*third)));
}

TEST_F(CPUCopyOutputSurfaceTest, recycles_the_framebuffer_that_was_released)
{
    auto const surface = make_surface();

    auto first = render_frame(*surface);
    auto const second = render_frame(*surface);
    auto const id_of_first = kms_id_of(*first);
    first.reset();

    auto const third = render_frame(*surface);

    EXPECT_THAT(kms_id_of(*third), Eq(id_of_first));
}

TEST_F(CPUCopyOutputSurfaceTest, still_presents_when_the_display_holds_on_to_every_frame)
{
    auto const surface = make_surface();

    std::vector<std::unique_ptr<mg::Framebuffer>> held;
    for (auto i = 0; i < 20; ++i)
    {
        held.push_back(render_frame(*surface));
        ASSERT_THAT(held.back(), NotNull());
    }

    EXPECT_THAT(allocations->allocated, Eq(20));
}

TEST_F(CPUCopyOutputSurfaceTest, destroys_the_framebuffers_it_holds_when_destroyed)
{
    auto surface = make_surface();
    render_frame(*surface);
    render_frame(*surface);

    surface.reset();

    EXPECT_THAT(allocations->destroyed, Eq(allocations->allocated));
}

TEST_F(CPUCopyOutputSurfaceTest, framebuffer_the_display_still_holds_outlives_the_surface)
{
    auto surface = make_surface();
    auto framebuffer = render_frame(*surface);

    surface.reset();

    EXPECT_THAT(allocations->destroyed, Eq(0));
    EXPECT_THAT(kms_id_of(*framebuffer), Eq(1u));

    framebuffer.reset();
    EXPECT_THAT(allocations->destroyed, Eq(1));
}

TEST_F(CPUCopyOutputSurfaceTest, replaces_framebuffers_when_the_output_changes_size)
{
    auto const surface = make_surface();
    render_frame(*surface);

    geom::Size const new_size{800, 600};
    ON_CALL(allocator, output_size()).WillByDefault(Return(new_size));
    auto const framebuffer = render_frame(*surface);

    EXPECT_THAT(framebuffer->size(), Eq(new_size));
    EXPECT_THAT(allocations->allocated, Eq(2));
    EXPECT_THAT(allocations->destroyed, Eq(1));
}

TEST_F(CPUCopyOutputSurfaceTest, hands_on_single_use_framebuffers_as_they_are)
{
    allocate_single_use_framebuffers();
    auto const surface = make_surface();

    for (auto i = 0; i < 3; ++i)
    {
        auto const framebuffer = render_frame(*surface);
        EXPECT_THAT(framebuffer.get(), Eq(allocations->last_allocated));
    }

    EXPECT_THAT(allocations->allocated, Eq(3));
    EXPECT_THAT(allocations->destroyed, Eq(3));
}

TEST_F(CPUCopyOutputSurfaceTest, reads_back_into_single_use_framebuffers)
{
    allocate_single_use_framebuffers();
    auto const surface = make_surface();

    EXPECT_CALL(mock_blit, blit(_, _, _, _, _, _, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_egl, eglCreateImageKHR(_, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_gl, glReadPixels(0, 0, 640, 480, _, _, NotNull())).Times(3);

    for (auto i = 0; i < 3; ++i)
    {
        render_frame(*surface);
    }
}

TEST_F(CPUCopyOutputSurfaceTest, copies_on_the_gpu_when_the_displays_framebuffers_can_be_imported)
{
    auto const surface = make_surface();

    EXPECT_CALL(mock_gl, glReadPixels(_, _, _, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_blit, blit(0, 0, 640, 480, 0, 0, 640, 480, GL_COLOR_BUFFER_BIT, GL_NEAREST)).Times(3);

    for (auto i = 0; i < 3; ++i)
    {
        render_frame(*surface);
    }
}

TEST_F(CPUCopyOutputSurfaceTest, gpu_copy_reads_from_the_rendered_frame_and_draws_to_the_displays_framebuffer)
{
    GLuint read_framebuffer{0};
    GLuint draw_framebuffer{0};
    GLuint rendered_to{0};
    ON_CALL(mock_gl, glBindFramebuffer(_, _))
        .WillByDefault(
            [&](GLenum target, GLuint framebuffer)
            {
                // GL_READ_FRAMEBUFFER and GL_DRAW_FRAMEBUFFER; absent from the GLES 2 headers
                if (target == 0x8CA8)
                    read_framebuffer = framebuffer;
                if (target == 0x8CA9)
                    draw_framebuffer = framebuffer;
                if (target == GL_FRAMEBUFFER)
                    rendered_to = framebuffer;
            });
    auto const surface = make_surface();
    surface->bind();
    auto const surface_framebuffer = rendered_to;

    EXPECT_CALL(mock_blit, blit(_, _, _, _, _, _, _, _, _, _))
        .WillOnce(
            [&](auto...)
            {
                EXPECT_THAT(read_framebuffer, Eq(surface_framebuffer));
                EXPECT_THAT(draw_framebuffer, Ne(surface_framebuffer));
                EXPECT_THAT(draw_framebuffer, Ne(0u));
            });

    surface->commit();

    // ...and whoever renders next still finds the surface bound
    EXPECT_THAT(rendered_to, Eq(surface_framebuffer));
}

TEST_F(CPUCopyOutputSurfaceTest, waits_for_the_gpu_copy_before_handing_the_frame_to_the_display)
{
    auto const surface = make_surface();

    InSequence sequence;
    EXPECT_CALL(mock_blit, blit(_, _, _, _, _, _, _, _, _, _));
    EXPECT_CALL(mock_gl, glFinish());

    render_frame(*surface);
}

TEST_F(CPUCopyOutputSurfaceTest, imports_each_of_the_displays_framebuffers_only_once)
{
    auto const surface = make_surface();

    EXPECT_CALL(mock_egl, eglCreateImageKHR(display, _, EGL_LINUX_DMA_BUF_EXT, _, _)).Times(2);

    auto on_screen = render_frame(*surface);
    for (auto i = 0; i < 10; ++i)
    {
        on_screen = render_frame(*surface);
    }
}

TEST_F(CPUCopyOutputSurfaceTest, gpu_copy_is_not_clipped_by_a_scissor_the_renderer_left_enabled)
{
    ON_CALL(mock_gl, glIsEnabled(GL_SCISSOR_TEST)).WillByDefault(Return(GL_TRUE));
    auto const surface = make_surface();

    InSequence sequence;
    EXPECT_CALL(mock_gl, glDisable(GL_SCISSOR_TEST));
    EXPECT_CALL(mock_blit, blit(_, _, _, _, _, _, _, _, _, _));
    EXPECT_CALL(mock_gl, glEnable(GL_SCISSOR_TEST));

    render_frame(*surface);
}

TEST_F(CPUCopyOutputSurfaceTest, reads_back_when_the_context_cannot_blit)
{
    use_gl_version("OpenGL ES 2.0 Mesa 25.2.8");
    auto const surface = make_surface();

    EXPECT_CALL(mock_egl, eglCreateImageKHR(_, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_blit, blit(_, _, _, _, _, _, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_gl, glReadPixels(0, 0, 640, 480, _, _, NotNull())).Times(3);

    for (auto i = 0; i < 3; ++i)
    {
        render_frame(*surface);
    }
}

TEST_F(CPUCopyOutputSurfaceTest, reads_back_when_dmabufs_cannot_be_imported)
{
    ON_CALL(mock_egl, eglQueryString(_, EGL_EXTENSIONS))
        .WillByDefault(Return("EGL_KHR_no_config_context EGL_KHR_surfaceless_context EGL_KHR_image_base"));
    auto const surface = make_surface();

    EXPECT_CALL(mock_egl, eglCreateImageKHR(_, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_blit, blit(_, _, _, _, _, _, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_gl, glReadPixels(_, _, _, _, _, _, NotNull())).Times(1);

    render_frame(*surface);
}

TEST_F(CPUCopyOutputSurfaceTest, reads_back_when_the_displays_framebuffers_cannot_be_exported)
{
    allocate_kms_framebuffers(false);
    auto const surface = make_surface();

    EXPECT_CALL(mock_egl, eglCreateImageKHR(_, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_blit, blit(_, _, _, _, _, _, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_gl, glReadPixels(_, _, _, _, _, _, NotNull())).Times(3);

    auto on_screen = render_frame(*surface);
    on_screen = render_frame(*surface);
    on_screen = render_frame(*surface);
}

TEST_F(CPUCopyOutputSurfaceTest, reads_back_without_trying_again_when_import_fails)
{
    auto const surface = make_surface();

    EXPECT_CALL(mock_egl, eglCreateImageKHR(_, _, _, _, _)).WillOnce(Return(EGL_NO_IMAGE_KHR));
    EXPECT_CALL(mock_blit, blit(_, _, _, _, _, _, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_gl, glReadPixels(_, _, _, _, _, _, NotNull())).Times(3);

    auto on_screen = render_frame(*surface);
    on_screen = render_frame(*surface);
    on_screen = render_frame(*surface);
}

TEST_F(CPUCopyOutputSurfaceTest, reads_back_when_the_imported_framebuffer_cannot_be_rendered_to)
{
    // The first check is of the surface's own framebuffer, the next of the import
    EXPECT_CALL(mock_gl, glCheckFramebufferStatus(_))
        .WillOnce(Return(GL_FRAMEBUFFER_COMPLETE))
        .WillRepeatedly(Return(GL_FRAMEBUFFER_UNSUPPORTED));
    auto const surface = make_surface();

    EXPECT_CALL(mock_blit, blit(_, _, _, _, _, _, _, _, _, _)).Times(0);
    EXPECT_CALL(mock_gl, glReadPixels(_, _, _, _, _, _, NotNull())).Times(2);

    auto on_screen = render_frame(*surface);
    on_screen = render_frame(*surface);
}

TEST_F(CPUCopyOutputSurfaceTest, maps_each_recycled_framebuffer_only_once_when_reading_back)
{
    allocate_kms_framebuffers(false);
    auto const surface = make_surface();

    auto on_screen = render_frame(*surface);
    for (auto i = 0; i < 10; ++i)
    {
        on_screen = render_frame(*surface);
    }

    EXPECT_THAT(allocations->allocated, Eq(2));
    EXPECT_THAT(allocations->mapped, Eq(2));
}
