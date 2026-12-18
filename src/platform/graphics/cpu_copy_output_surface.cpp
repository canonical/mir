/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2 or 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <drm_fourcc.h>

#include <mir/graphics/egl_error.h>
#include <mir/graphics/platform.h>
#include <mir/graphics/gl_config.h>
#include <mir/log.h>

#include <mir/graphics/cpu_copy_output_surface.h>
#include <mir/graphics/dmabuf_buffer.h>
#include <mir/graphics/egl_dmabuf_import.h>
#include <mir/graphics/egl_extensions.h>
#include <mir/graphics/egl_helpers.h>
#include <mir/graphics/kms_framebuffer.h>
#include <mir/renderer/sw/pixel_source.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <vector>

namespace mg = mir::graphics;
namespace mgc = mg::common;
namespace mrs = mir::renderer::software;
namespace geom = mir::geometry;

/* glBlitFramebuffer is core from GLES 3.0, but we only build against the GLES 2 headers
 * and can find ourselves with a GLES 2 context; we look it up at runtime instead.
 */
#ifndef GL_READ_FRAMEBUFFER
  #define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
  #define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif

namespace
{
template<void (*allocator)(GLsizei, GLuint*), void (* deleter)(GLsizei, GLuint const*)>
class GLHandle
{
public:
    GLHandle()
    {
        (*allocator)(1, &id);
    }

    ~GLHandle()
    {
        if (id)
            (*deleter)(1, &id);
    }

    GLHandle(GLHandle const&) = delete;
    GLHandle& operator=(GLHandle const&) = delete;

    void reset()
    {
        if (id)
            (*deleter)(1, &id);
        id = 0;
    }

    GLHandle(GLHandle&& from)
        : id{from.id}
    {
        from.id = 0;
    }

    operator GLuint() const
    {
        return id;
    }

private:
    GLuint id{0};
};

using RenderbufferHandle = GLHandle<&glGenRenderbuffers, &glDeleteRenderbuffers>;
using FramebufferHandle = GLHandle<&glGenFramebuffers, &glDeleteFramebuffers>;
using TextureHandle = GLHandle<&glGenTextures, &glDeleteTextures>;

using MappableFB = mg::CPUAddressableDisplayAllocator::MappableFB;

typedef void(
    GL_APIENTRYP BlitFramebufferProc)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);

/// \returns glBlitFramebuffer, if the current context provides it
auto blit_framebuffer_if_supported() -> BlitFramebufferProc
{
    auto const version = reinterpret_cast<char const*>(glGetString(GL_VERSION));
    int major{0};
    if (!version || std::sscanf(version, "OpenGL ES %d", &major) != 1 || major < 3)
    {
        return nullptr;
    }
    return reinterpret_cast<BlitFramebufferProc>(eglGetProcAddress("glBlitFramebuffer"));
}

/// A framebuffer of the display that we hold on to, and present repeatedly.
///
/// Everything but \ref busy is only touched with the output surface's context current.
struct Target
{
    /// The GL view of the framebuffer, when it can be rendered to on the GPU
    struct GLImport
    {
        TextureHandle texture;
        FramebufferHandle fbo;
    };

    Target(uint64_t id, std::shared_ptr<MappableFB> fb, mg::FBHandle const& handle) :
        id{id},
        fb{std::move(fb)},
        handle{handle}
    {}

    uint64_t const id;
    std::shared_ptr<MappableFB> const fb;
    mg::FBHandle const& handle; ///< \ref fb, as the display sees it
    bool busy{true};            ///< Is the display (or are we) still using this?
    bool import_attempted{false};
    std::optional<GLImport> gl;
    std::unique_ptr<mrs::Mapping<std::byte>> mapping;
};

/// The display framebuffers we have allocated, and whether the display has finished with them.
///
/// Allocating a framebuffer, mapping it, and importing it into GL are all expensive enough
/// to be worth avoiding each frame.
class TargetPool
{
public:
    /// The display holds on to the visible and the pending frames; there is no good reason
    /// to ever need more than a handful of these.
    static constexpr size_t max_targets = 6;

    /// Claim a free target of \p size, if there is one.
    ///
    /// \note Free targets of any other size are destroyed; the output surface's context
    ///       must be current.
    auto acquire(geom::Size size) -> Target*
    {
        std::lock_guard lock{mutex};
        std::erase_if(targets, [&size](auto const& target) { return !target->busy && target->fb->size() != size; });

        auto const free_target = std::ranges::find_if(targets, [](auto const& target) { return !target->busy; });
        if (free_target == targets.end())
        {
            return nullptr;
        }
        (*free_target)->busy = true;
        return free_target->get();
    }

    /// Start pooling \p fb, which is claimed as if by \ref acquire
    auto add(std::shared_ptr<MappableFB> fb, mg::FBHandle const& handle) -> Target&
    {
        std::lock_guard lock{mutex};
        targets.push_back(std::make_unique<Target>(next_id++, std::move(fb), handle));
        return *targets.back();
    }

    auto full() const -> bool
    {
        std::lock_guard lock{mutex};
        return targets.size() >= max_targets;
    }

    /// The display has finished with a target; safe to call from any thread
    void release(uint64_t id)
    {
        std::lock_guard lock{mutex};
        auto const target = std::ranges::find_if(targets, [id](auto const& target) { return target->id == id; });
        if (target != targets.end())
        {
            (*target)->busy = false;
        }
    }

    /// \note The output surface's context must be current
    void clear()
    {
        std::lock_guard lock{mutex};
        targets.clear();
    }

private:
    std::mutex mutable mutex;
    std::vector<std::unique_ptr<Target>> targets;
    uint64_t next_id{0};
};

/// What we hand to the display in place of a pooled framebuffer.
///
/// The display destroys a framebuffer once it has finished with it; destroying this
/// instead tells the pool that the real framebuffer can be rendered to again.
class PooledFramebuffer : public mg::FBHandle
{
public:
    PooledFramebuffer(std::weak_ptr<TargetPool> pool, Target const& target) :
        pool{std::move(pool)},
        id{target.id},
        fb{target.fb},
        handle{target.handle}
    {}

    ~PooledFramebuffer() override
    {
        if (auto const live_pool = pool.lock())
        {
            live_pool->release(id);
        }
    }

    auto size() const -> geom::Size override { return handle.size(); }

    operator uint32_t() const override { return handle.operator uint32_t(); }

private:
    std::weak_ptr<TargetPool> const pool;
    uint64_t const id;
    /* The real framebuffer must outlive its time on screen, even if that is longer than
     * the output surface (and so the pool) lasts.
     */
    std::shared_ptr<MappableFB> const fb;
    mg::FBHandle const& handle;
};

auto create_current_context(EGLDisplay dpy, EGLContext share_ctx)
    -> EGLContext
{
    static const EGLint context_attr[] = {
        EGL_CONTEXT_CLIENT_VERSION, 2,
        EGL_NONE
    };

    auto egl_extensions = eglQueryString(dpy, EGL_EXTENSIONS);
    if (std::strstr(egl_extensions, "EGL_KHR_no_config_context") == nullptr)
    {
        // We do not *strictly* need this, but it means I don't need to thread a GLConfig all the way through to here.
        BOOST_THROW_EXCEPTION((std::runtime_error{"EGL implementation missing necessary EGL_KHR_no_config_context extension"}));
    }

    eglBindAPI(EGL_OPENGL_ES_API);
    auto ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, share_ctx, context_attr);

    if (eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx) != EGL_TRUE)
    {
        BOOST_THROW_EXCEPTION(mg::egl_error("Failed to make context current"));
    }
    return ctx;
}
}

auto mgc::select_format_from(mg::CPUAddressableDisplayAllocator const& provider) -> mg::DRMFormat
{
    std::optional<mg::DRMFormat> best_format;
    for (auto const format : provider.supported_formats())
    {
        switch(static_cast<uint32_t>(format))
        {
        case DRM_FORMAT_ARGB8888:
        case DRM_FORMAT_XRGB8888:
            // ?RGB8888 is the easiest for us
            return format;
        case DRM_FORMAT_RGBA8888:
        case DRM_FORMAT_RGBX8888:
            // RGB?8888 requires an EGL extension, but is OK
            best_format = format;
            break;
        default:
            // We only care about the above two; include a default case to
            // make this clear.
            break;
        }
    }
    if (best_format)
    {
        return *best_format;
    }
    BOOST_THROW_EXCEPTION((std::runtime_error{"Non-?RGB8888 formats not yet supported for display"}));
}

class mgc::CPUCopyOutputSurface::Impl
{
public:
    Impl(
        EGLDisplay dpy,
        EGLContext share_ctx,
        mg::CPUAddressableDisplayAllocator& allocator,
        GLConfig const& config);

    ~Impl();

    void bind();

    void make_current();
    void release_current();

    auto commit() -> std::unique_ptr<mg::Framebuffer>;

    auto size() const -> geom::Size;
    auto layout() const -> Layout;

private:
    /* The size of the target buffer can change between commits (notably, the
     * screen shooter captures to whatever buffer the client provides), so
     * (re)specify our storage whenever it no longer matches.
     */
    void ensure_storage_for_size();

    /// Copy the rendered frame into \p target, and wrap it up for the display
    auto present(Target& target) -> std::unique_ptr<mg::Framebuffer>;

    /// Copy the rendered frame into \p target without leaving the GPU
    ///
    /// \returns false if that is not possible; the frame must then be copied by other means
    auto gpu_copy_to(Target& target) -> bool;
    void import_into_gl(Target& target);

    /// Copy the rendered frame into \p mapping by reading it back to the CPU
    void cpu_copy_to(mrs::Mapping<std::byte> const& mapping, geom::Size size);

    void announce_copy_path(bool on_gpu);

    mg::CPUAddressableDisplayAllocator& allocator;
    EGLDisplay const dpy;
    EGLContext ctx;
    DRMFormat const format;
    RenderbufferHandle colour_buffer;
    std::shared_ptr<RenderbufferHandle> depth_stencil_buffer;
    FramebufferHandle fbo;
    geom::Size allocated_size;

    mg::EGLExtensions const egl_extensions;
    BlitFramebufferProc const blit_framebuffer;
    bool const dmabuf_modifiers_supported;
    bool gpu_copy_possible;
    bool copy_path_announced{false};
    std::shared_ptr<TargetPool> const pool;
};

mgc::CPUCopyOutputSurface::CPUCopyOutputSurface(
        EGLDisplay dpy,
        EGLContext share_ctx,
        mg::CPUAddressableDisplayAllocator& allocator,
        GLConfig const& config)
        : impl{std::make_unique<Impl>(dpy, share_ctx, allocator, config)}
{
}

mgc::CPUCopyOutputSurface::~CPUCopyOutputSurface() = default;

void mgc::CPUCopyOutputSurface::bind()
{
    impl->bind();
}

void mgc::CPUCopyOutputSurface::make_current()
{
    impl->make_current();
}

void mgc::CPUCopyOutputSurface::release_current()
{
    impl->release_current();
}

auto mgc::CPUCopyOutputSurface::commit() -> std::unique_ptr<mg::Framebuffer>
{
    return impl->commit();
}

auto mgc::CPUCopyOutputSurface::size() const -> geom::Size
{
    return impl->size();
}

auto mgc::CPUCopyOutputSurface::layout() const -> Layout
{
    return impl->layout();
}

mgc::CPUCopyOutputSurface::Impl::Impl(
    EGLDisplay dpy,
    EGLContext share_ctx,
    mg::CPUAddressableDisplayAllocator& allocator,
    GLConfig const& config) :
    allocator{allocator},
    dpy{dpy},
    ctx{create_current_context(dpy, share_ctx)},
    format{select_format_from(allocator)},
    depth_stencil_buffer{
        (config.depth_buffer_bits() || config.stencil_buffer_bits()) ? std::make_shared<RenderbufferHandle>() :
                                                                       nullptr},
    blit_framebuffer{blit_framebuffer_if_supported()},
    dmabuf_modifiers_supported{mg::has_egl_extension(dpy, "EGL_EXT_image_dma_buf_import_modifiers")},
    gpu_copy_possible{blit_framebuffer && mg::has_egl_extension(dpy, "EGL_EXT_image_dma_buf_import")},
    pool{std::make_shared<TargetPool>()}
{
    ensure_storage_for_size();

    // Don't leave our context current on the constructing thread; the caller may
    // make_current() from another thread, which EGL forbids while it's bound here.
    release_current();
}

void mgc::CPUCopyOutputSurface::Impl::ensure_storage_for_size()
{
    auto const next_size = size();
    if (next_size == allocated_size)
    {
        return;
    }

    glBindRenderbuffer(GL_RENDERBUFFER, colour_buffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, next_size.width.as_int(), next_size.height.as_int());

    if (depth_stencil_buffer)
    {
        glBindRenderbuffer(GL_RENDERBUFFER, depth_stencil_buffer->operator GLuint());
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8_OES, next_size.width.as_int(), next_size.height.as_int());
    }

    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colour_buffer);
    if (depth_stencil_buffer)
    {
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth_stencil_buffer->operator GLuint());
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth_stencil_buffer->operator GLuint());
    }

    auto status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE)
    {
        switch (status)
        {
            case GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT:
                BOOST_THROW_EXCEPTION((
                    std::runtime_error{"FBO is incomplete: GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT"}
                    ));
            case GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS:
                // Somehow we've managed to attach buffers with mismatched sizes?
                BOOST_THROW_EXCEPTION((
                    std::logic_error{"FBO is incomplete: GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS"}
                    ));
            case GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT:
                BOOST_THROW_EXCEPTION((
                    std::logic_error{"FBO is incomplete: GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT"}
                    ));
            case GL_FRAMEBUFFER_UNSUPPORTED:
                // This is the only one that isn't necessarily a programming error
                BOOST_THROW_EXCEPTION((
                    std::runtime_error{"FBO is incomplete: formats selected are not supported by this GL driver"}
                    ));
            case 0:
                BOOST_THROW_EXCEPTION((
                    mg::gl_error("Failed to verify GL Framebuffer completeness")));
            default:
                BOOST_THROW_EXCEPTION((
                    std::runtime_error{
                        std::string{"Unknown GL framebuffer error code: "} + std::to_string(status)}));
        }
    }

    allocated_size = next_size;
}

mgc::CPUCopyOutputSurface::Impl::~Impl()
{
    // Capture current EGL state to restore, if the current context is not the one we're destroying
    auto const egl_restore =
        [this]() -> std::optional<mgc::CacheEglState>
        {
            if (ctx != eglGetCurrentContext())
            {
                // We're not current; capture the current state...
                auto current_state = mgc::CacheEglState{};
                // ...then *make* us current, so we can release our resources
                make_current();
                return current_state;
            }

            // We *are* the current context; we don't need to restore EGL state
            return std::nullopt;
        }();

    // We're the current EGL context; destroy our GL resources...
    pool->clear();
    fbo.reset();
    colour_buffer.reset();
    depth_stencil_buffer.reset();

    // Now release our context, and delete it.
    release_current();
    eglDestroyContext(dpy, ctx);
}

void mgc::CPUCopyOutputSurface::Impl::bind()
{
    ensure_storage_for_size();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
}

void mgc::CPUCopyOutputSurface::Impl::make_current()
{
    if (eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx) != EGL_TRUE)
    {
        mir::log_debug("Failed to make EGL context current");
    }
}

void mgc::CPUCopyOutputSurface::Impl::release_current()
{
    if (eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) != EGL_TRUE)
    {
        mir::log_debug("Failed to release current EGL context");
    }
}

auto mgc::CPUCopyOutputSurface::Impl::commit() -> std::unique_ptr<mg::Framebuffer>
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);

    if (auto const target = pool->acquire(size()))
    {
        return present(*target);
    }

    auto fb = allocator.alloc_fb(format);

    /* A framebuffer with a KMS handle is ours to keep presenting for as long as we like.
     * Anything else (the screen shooter's client-provided buffers, notably) is good for
     * exactly one frame.
     */
    if (auto const handle = dynamic_cast<mg::FBHandle const*>(fb.get()); handle && !pool->full())
    {
        return present(pool->add(std::move(fb), *handle));
    }

    cpu_copy_to(*fb->map_writeable(), fb->size());
    return fb;
}

auto mgc::CPUCopyOutputSurface::Impl::present(Target& target) -> std::unique_ptr<mg::Framebuffer>
{
    // From here on the target finds its way back to the pool, even if we throw.
    auto framebuffer = std::make_unique<PooledFramebuffer>(pool, target);

    auto const on_gpu = gpu_copy_to(target);
    if (!on_gpu)
    {
        if (!target.mapping)
        {
            target.mapping = target.fb->map_writeable();
        }
        cpu_copy_to(*target.mapping, target.fb->size());
    }
    announce_copy_path(on_gpu);

    return framebuffer;
}

auto mgc::CPUCopyOutputSurface::Impl::gpu_copy_to(Target& target) -> bool
{
    if (!gpu_copy_possible)
    {
        return false;
    }

    if (!target.import_attempted)
    {
        target.import_attempted = true;
        try
        {
            import_into_gl(target);
        }
        catch (std::exception const& error)
        {
            /* If one of the display's framebuffers can't be used, none of them can.
             * Don't keep trying; the failure is not free.
             */
            mir::log_info("Cannot render into the display's framebuffers on the GPU: %s", error.what());
            gpu_copy_possible = false;
            return false;
        }
    }

    if (!target.gl)
    {
        return false;
    }

    auto const width = target.fb->size().width.as<GLint>();
    auto const height = target.fb->size().height.as<GLint>();

    // A blit ignores almost all GL state, but it *is* clipped by the scissor
    auto const scissor_enabled = glIsEnabled(GL_SCISSOR_TEST);
    if (scissor_enabled)
    {
        glDisable(GL_SCISSOR_TEST);
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.gl->fbo);
    /* Both framebuffers have their first row at y = 0 (see layout()), so this is a
     * straight copy; no flip is needed.
     */
    blit_framebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);

    if (scissor_enabled)
    {
        glEnable(GL_SCISSOR_TEST);
    }

    /* The display is about to scan out of this buffer, on another device; the copy must
     * have landed first.
     *
     * TODO: Drivers with implicit sync only need a glFlush() here, and with a fence
     * we could let the display wait rather than blocking ourselves.
     */
    glFinish();
    return true;
}

void mgc::CPUCopyOutputSurface::Impl::import_into_gl(Target& target)
{
    auto const dmabuf = target.fb->as_dmabuf();
    if (!dmabuf)
    {
        BOOST_THROW_EXCEPTION((std::runtime_error{"framebuffer cannot be exported as a dma-buf"}));
    }

    auto const image = mg::import_dmabuf_to_egl_image(
        dpy,
        egl_extensions,
        dmabuf->size(),
        dmabuf->format(),
        dmabuf_modifiers_supported ? dmabuf->modifier() : std::nullopt,
        dmabuf->planes());
    auto const& egl = egl_extensions.base(dpy);

    // We are called in the middle of someone else's rendering; put back what we disturb.
    GLint previous_texture{0};
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture);

    Target::GLImport import;
    glBindTexture(GL_TEXTURE_2D, import.texture);
    egl.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, image);
    // The texture keeps the buffer alive; the image has done its job.
    egl.eglDestroyImageKHR(dpy, image);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture));

    glBindFramebuffer(GL_FRAMEBUFFER, import.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, import.texture, 0);
    auto const status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);

    if (status != GL_FRAMEBUFFER_COMPLETE)
    {
        BOOST_THROW_EXCEPTION((std::runtime_error{
            "imported framebuffer is not a usable GL render target (status: " + std::to_string(status) + ")"}));
    }

    target.gl.emplace(std::move(import));
}

void mgc::CPUCopyOutputSurface::Impl::cpu_copy_to(mrs::Mapping<std::byte> const& mapping, geom::Size size)
{
    /* TODO: We can usefully put this *into* DRMFormat */
    GLenum pixel_layout = GL_INVALID_ENUM;
    if (format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888)
    {
        pixel_layout = GL_BGRA_EXT;
    }
    else if (format == DRM_FORMAT_RGBA8888 || format == DRM_FORMAT_RGBX8888)
    {
        pixel_layout = GL_RGBA;
    }
    /*
     * TODO: This introduces a pipeline stall; GL must wait for all previous rendering commands
     * to complete before glReadPixels returns. We could instead do something fancy with
     * pixel buffer objects to defer this cost.
     */
    /*
     * TODO: We are assuming that the framebuffer pixel format is RGBX
     */
    glReadPixels(
        0, 0, size.width.as<GLsizei>(), size.height.as<GLsizei>(), pixel_layout, GL_UNSIGNED_BYTE, mapping.data());
}

void mgc::CPUCopyOutputSurface::Impl::announce_copy_path(bool on_gpu)
{
    if (!copy_path_announced)
    {
        copy_path_announced = true;
        mir::log_info(
            "Output is not driven by the device rendering it; frames are copied to it %s",
            on_gpu ? "on the GPU" : "via the CPU (expect this to be slow)");
    }
}

auto mgc::CPUCopyOutputSurface::Impl::size() const -> geom::Size
{
    return allocator.output_size();
}

auto mgc::CPUCopyOutputSurface::Impl::layout() const -> Layout
{
    return Layout::TopRowFirst;
}
