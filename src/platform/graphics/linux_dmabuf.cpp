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

#include <mir/graphics/linux_dmabuf.h>
#include <mir/graphics/egl_dmabuf_import.h>
#include <mir/anonymous_shm_file.h>
#include <mir/fd.h>
#include <mir/graphics/drm_formats.h>
#include "egl_buffer_copy.h"

#include <mir/synchronised.h>
#include <mir_toolkit/common.h>
#include <mir/errno_utils.h>
#include <mir/graphics/egl_extensions.h>
#include <mir/graphics/egl_error.h>
#include <mir/graphics/texture.h>
#include <mir/graphics/program_factory.h>
#include <mir/graphics/buffer.h>
#include <mir/graphics/buffer_basic.h>
#include <mir/graphics/dmabuf_buffer.h>
#include <mir/graphics/egl_context_executor.h>
#include <mir/raii.h>
#include <mir/renderer/gl/context.h>
#include <mir/renderer/sw/pixel_source.h>

#include "client.h"
#include "linux_dmabuf_v1.h"
#include "protocol_error.h"
#include "wayland.h"
#include "wayland_rs/src/ffi.rs.h"

#include <EGL/egl.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <future>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <system_error>
#include <linux/dma-buf.h>

#define MIR_LOG_COMPONENT "linux-dmabuf-import"
#include <mir/log.h>

#include <vector>
#include <optional>
#include <utility>
#include <algorithm>
#include <drm_fourcc.h>
#include <unistd.h>

namespace mg = mir::graphics;
namespace mgc = mg::common;
namespace geom = mir::geometry;
namespace mrs = mir::renderer::software;
namespace mw = mir::wayland;

class mg::DmaBufFormatDescriptors
{
public:
    DmaBufFormatDescriptors(
        EGLDisplay dpy,
        mg::EGLExtensions::EXTImageDmaBufImportModifiers const& dmabuf_ext)
    {
        EGLint num_formats;
        if (dmabuf_ext.eglQueryDmaBufFormatsExt(dpy, 0, nullptr, &num_formats) != EGL_TRUE)
        {
            BOOST_THROW_EXCEPTION((mg::egl_error("Failed to query number of dma-buf formats")));
        }
        if (num_formats < 1)
        {
            BOOST_THROW_EXCEPTION((std::runtime_error{"No dma-buf formats supported"}));
        }
        resize(num_formats);

        EGLint returned_formats;
        if (dmabuf_ext.eglQueryDmaBufFormatsExt(
            dpy, formats.size(), formats.data(), &returned_formats) != EGL_TRUE)
        {
            BOOST_THROW_EXCEPTION((mg::egl_error("Failed to list dma-buf formats")));
        }
        // Paranoia: what if the EGL returns a different number of formats in the second call?
        if (returned_formats != num_formats)
        {
            mir::log_warning(
                "eglQueryDmaBufFormats returned unexpected number of formats (got %i, expected %i)",
                returned_formats,
                num_formats);
            resize(returned_formats);
        }

        for (auto i = 0u; i < formats.size();)
        {
            auto [format, modifiers, external_only] = (*this)[i];

            EGLint num_modifiers;
            if (
                dmabuf_ext.eglQueryDmaBufModifiersExt(
                    dpy,
                    format,
                    0,
                    nullptr,
                    nullptr,
                    &num_modifiers) != EGL_TRUE)
            {
                mir::log_warning("eglQueryDmaBufModifiers failed for format %s: %s",
                    mg::drm_format_to_string(static_cast<uint32_t>(format)),
                    mg::egl_category().message(eglGetError()).c_str());

                // Remove that format and its modifiers from our list
                formats.erase(formats.begin() + i);
                modifiers_for_format.erase(modifiers_for_format.begin() + i);
                external_only_for_format.erase(external_only_for_format.begin() + i);
                // formats[i] is now the format *after* the one we've just removed,
                // so we can can continue iterating through the formats from here.
                continue;
            }
            modifiers.resize(num_modifiers);
            external_only.resize(num_modifiers);

            EGLint returned_modifiers;
            if (
                dmabuf_ext.eglQueryDmaBufModifiersExt(
                    dpy,
                    format,
                    modifiers.size(),
                    modifiers.data(),
                    external_only.data(),
                    &returned_modifiers) != EGL_TRUE)
            {
                BOOST_THROW_EXCEPTION((mg::egl_error("Failed to list modifiers")));
            }
            if (returned_modifiers != num_modifiers)
            {
                mir::log_warning(
                    "eglQueryDmaBufModifiers return unexpected number of modifiers for format 0x%ux"
                    " (expected %i, got %i)",
                    format,
                    returned_modifiers,
                    num_modifiers);
                modifiers.resize(returned_modifiers);
                external_only.resize(returned_modifiers);
            }

            if (num_modifiers == 0)
            {
                /* Special case: num_modifiers == 0 means that the driver doesn't support modifiers;
                 * instead, it will do the right thing if you publish DRM_FORMAT_MOD_INVALID.
                 */
                modifiers.push_back(DRM_FORMAT_MOD_INVALID);
                external_only.push_back(false);
            }

            // We've processed this format; move on to the next one
            ++i;
        }
        if (this->num_formats() == 0)
        {
            /* We can get here if the EGL implementation *claimed* to support some formats,
             * but querying the supported modifiers failed for *all* formats.
             */
            BOOST_THROW_EXCEPTION((std::runtime_error{"EGL claimed support for DMA-Buf import modifiers, but all queries failed"}));
        }
    }

    struct FormatDescriptor
    {
        EGLint format;
        std::vector<EGLuint64KHR> const& modifiers;
        std::vector<EGLBoolean> const& external_only;
    };

    auto num_formats() const -> size_t
    {
        return formats.size();
    }

    auto operator[](size_t idx) const -> FormatDescriptor
    {
        if (idx >= formats.size())
        {
            BOOST_THROW_EXCEPTION((std::out_of_range{
                std::string("Index ") + std::to_string(idx) + " out of bounds (num formats: " +
                std::to_string(formats.size()) + ")"}));
        }

        return FormatDescriptor{
            formats[idx],
            modifiers_for_format[idx],
            external_only_for_format[idx]};
    }


private:
    void resize(size_t size)
    {
        formats.resize(size);
        modifiers_for_format.resize(size);
        external_only_for_format.resize(size);
    }

    auto operator[](size_t idx)
        -> std::tuple<EGLint, std::vector<EGLuint64KHR>&, std::vector<EGLBoolean>&>
    {
        if (idx >= formats.size())
        {
            BOOST_THROW_EXCEPTION((std::out_of_range{
                std::string("Index ") + std::to_string(idx) + " out of bounds (num formats: " +
                std::to_string(formats.size()) + ")"}));
        }
        return std::make_tuple(
            formats[idx],
            std::ref(modifiers_for_format[idx]),
            std::ref(external_only_for_format[idx]));
    }

    std::vector<EGLint> formats;
    std::vector<std::vector<EGLuint64KHR>> modifiers_for_format;
    std::vector<std::vector<EGLBoolean>> external_only_for_format;
};

namespace
{
using PlaneInfo = mg::DMABufBuffer::PlaneDescriptor;

struct BufferGLDescription
{
    GLenum target;
    char const* extension_fragment;
    char const* fragment_fragment;
};

BufferGLDescription const Tex2D = {
    GL_TEXTURE_2D,
    "",
    "uniform sampler2D tex;\n"
    "vec4 sample_to_rgba(in vec2 texcoord)\n"
    "{\n"
    "    return texture2D(tex, texcoord);\n"
    "}\n"
};

BufferGLDescription const ExternalOES = {
    GL_TEXTURE_EXTERNAL_OES,
    "#ifdef GL_ES\n"
    "#extension GL_OES_EGL_image_external : require\n"
    "#endif\n",
    "uniform samplerExternalOES tex;\n"
    "vec4 sample_to_rgba(in vec2 texcoord)\n"
    "{\n"
    "    return texture2D(tex, texcoord);\n"
    "}\n"
};

namespace
{
class DMABuf : public mg::DMABufBuffer
{
public:
    DMABuf(
        mg::DRMFormat format,
        std::optional<uint64_t> modifier,
        std::vector<PlaneDescriptor> planes,
        mg::gl::Texture::Layout layout,
        geom::Size size)
        : format_{format},
          modifier_{std::move(modifier)},
          planes_{std::move(planes)},
          layout_{layout},
          size_{size}
    {
    }

    auto format() const -> mg::DRMFormat override
    {
        return format_;
    }
    auto modifier() const -> std::optional<uint64_t> override
    {
        return modifier_;
    }
    auto planes() const -> std::vector<PlaneDescriptor> const& override
    {
        return planes_;
    }
    auto layout() const -> mg::gl::Texture::Layout override
    {
        return layout_;
    }
    auto size() const -> geom::Size override
    {
        return size_;
    }
private:
    mg::DRMFormat const format_;
    std::optional<uint64_t> const modifier_;
    std::vector<PlaneDescriptor> const planes_;
    mg::gl::Texture::Layout const layout_;
    geom::Size const size_;
};

#if !defined(__clang__) && (__GNUC__ == 16) && (__GNUC_MINOR__ == 2)
    __attribute__((noinline))  // g++16.2 has trouble inlining this correctly
#endif
auto export_egl_image(
    mg::EGLExtensions::MESADmaBufExport const& ext,
    EGLDisplay dpy,
    EGLImage image,
    geom::Size size) -> std::unique_ptr<mg::DMABufBuffer>
{
    constexpr int const max_planes = 4;

    int fourcc;
    int num_planes;
    std::array<uint64_t, max_planes> modifiers;
    if (ext.eglExportDMABUFImageQueryMESA(dpy, image, &fourcc, &num_planes, modifiers.data()) != EGL_TRUE)
    {
        BOOST_THROW_EXCEPTION((mg::egl_error("Failed to query EGLImage for dma-buf export")));
    }

    /* There's only a single modifier for a logical buffer. For some reason the EGL interface
     * decided to return one modifier per plane, but they are always the same.
     *
     * We handle DRM_FORMAT_MOD_INVALID as an empty modifier; fix that up here if we get it.
     */
    auto modifier =
        [](uint64_t egl_modifier) -> std::optional<uint64_t>
        {
            if (egl_modifier == DRM_FORMAT_MOD_INVALID)
            {
                return std::nullopt;
            }
            return egl_modifier;
        }(modifiers[0]);

    std::array<int, max_planes> fds;
    std::array<EGLint, max_planes> strides;
    std::array<EGLint, max_planes> offsets;

    if (ext.eglExportDMABUFImageMESA(dpy, image, fds.data(), strides.data(), offsets.data()) != EGL_TRUE)
    {
        BOOST_THROW_EXCEPTION((mg::egl_error("Failed to export EGLImage to dma-buf(s)")));
    }

    std::vector<PlaneInfo> planes;
    planes.reserve(num_planes);
    for (int i = 0; i < num_planes; ++i)
    {
        mir::Fd fd;
        // If multiple planes use the same buffer, the fds array will be filled with -1 for subsequent
        // planes.
        if (fds[i] == -1)
        {
            // Paranoia
            if (i == 0)
            {
                BOOST_THROW_EXCEPTION((std::runtime_error{"Driver has a broken EGL_MESA_image_dma_buf_export extension"}));
            }
            fds[i] = fds[i - 1];
            fd = mir::Fd{mir::IntOwnedFd{fds[i]}};
        }
        else
        {
            // We own these FDs now.
            fd = mir::Fd{fds[i]};
        }
        planes.push_back(
            PlaneInfo {
                .dma_buf = std::move(fd),
                .stride = static_cast<uint32_t>(strides[i]),
                .offset = static_cast<uint32_t>(offsets[i])
            });
    }

    return std::make_unique<DMABuf>(
        mg::DRMFormat{static_cast<uint32_t>(fourcc)},
        modifier,
        std::move(planes),
        mg::gl::Texture::Layout::TopRowFirst,
        size);
}

/**
 * Get a description of how to use a specified format/modifier pair in GL
 *
 * \return  A pointer to a statically-allocated descriptor, or nullptr if
 *          this format/modifier pair is invalid.
 */
BufferGLDescription const* descriptor_for_format_and_modifiers(
    mg::DRMFormat format,
    uint64_t modifier,
    mg::DMABufEGLProvider const& provider)
{
    auto const& formats = provider.supported_formats();
    for (auto i = 0u; i < formats.num_formats(); ++i)
    {
        auto const& [supported_format, modifiers, external_only] = formats[i];

        for (auto j = 0u ; j < modifiers.size(); ++j)
        {
            auto const supported_modifier = modifiers[j];

            if (static_cast<uint32_t>(supported_format) == format &&
                modifier == supported_modifier)
            {
                if (external_only[j])
                {
                    return &ExternalOES;
                }
                return &Tex2D;
            }
        }
    }

    /* The specification of zwp_linux_buffer_params_v1.add says:
     *
     *        Warning: It should be an error if the format/modifier pair was not
     *        advertised with the modifier event. This is not enforced yet because
     *        some implementations always accept `DRM_FORMAT_MOD_INVALID`. Also
     *        version 2 of this protocol does not have the modifier event.
     *
     * So don't enforce the error for this case
     */
    if (modifier == DRM_FORMAT_MOD_INVALID)
    {
        return &Tex2D;
    }
    return nullptr;
}

}

GLuint get_tex_id()
{
    GLuint tex;
    glGenTextures(1, &tex);
    return tex;
}

class DMABufTex : public mg::gl::Texture
{
public:
    DMABufTex(
        EGLDisplay dpy,
        mg::EGLExtensions const& extensions,
        mg::DMABufBuffer const& dma_buf,
        BufferGLDescription const& descriptor,
        std::shared_ptr<mgc::EGLContextExecutor> egl_delegate)
        : tex{get_tex_id()},
          desc{descriptor},
          layout_{dma_buf.layout()},
          egl_delegate{std::move(egl_delegate)}
    {
        eglBindAPI(EGL_OPENGL_ES_API);

        auto const target = descriptor.target;

        EGLImage image = mg::import_dmabuf_to_egl_image(dpy, extensions, dma_buf);

        glBindTexture(target, tex);
        extensions.base(dpy).glEGLImageTargetTexture2DOES(target, image);

        // tex is now an EGLImage sibling, so we can free the EGLImage without
        // freeing the backing data.
        extensions.base(dpy).eglDestroyImageKHR(dpy, image);

        glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }

    ~DMABufTex() override
    {
        egl_delegate->spawn(
            [tex = tex]()
            {
                glDeleteTextures(1, &tex);
            });
    }

    mg::gl::Program const& shader(mg::gl::ProgramFactory& cache) const override
    {
        /* We rely on the fact that `desc` is a reference to a statically-allocated namespaced
         * variable, and so taking the address will give us the address of the static instance,
         * making the cache compile only once for each `desc`.
         */
        return cache.compile_fragment_shader(
            &desc,
            desc.extension_fragment,
            desc.fragment_fragment);
    }

    Layout layout() const override
    {
        return layout_;
    }

    void bind() override
    {
        glBindTexture(desc.target, tex);
    }

    auto tex_id() const -> GLuint override
    {
        return tex;
    }

    void add_syncpoint() override
    {
    }


private:
    GLuint const tex;
    BufferGLDescription const& desc;
    Layout const layout_;
    std::shared_ptr<mgc::EGLContextExecutor> const egl_delegate;
};

namespace
{
auto format_has_known_alpha(mg::DRMFormat format) -> std::optional<bool>
{
    return format.info().transform([](auto const& info) { return info.has_alpha(); });
}
}

class DmabufTexBuffer :
    public mg::BufferBasic,
    public mg::DMABufBuffer
{
public:
    // Note: Must be called with a current EGL context
    DmabufTexBuffer(
        EGLDisplay dpy,
        mg::EGLExtensions const& extensions,
        mg::DMABufBuffer const& dma_buf,
        BufferGLDescription const& descriptor,
        std::shared_ptr<mg::DMABufEGLProvider> provider,
        std::shared_ptr<mgc::EGLContextExecutor> egl_delegate,
        std::function<void()>&& on_consumed,
        std::function<void()>&& on_release)
        : dpy{dpy},
          tex{dpy, extensions, dma_buf, descriptor, egl_delegate},
          provider_{std::move(provider)},
          on_consumed_{std::move(on_consumed)},
          on_release{std::move(on_release)},
          size_{dma_buf.size()},
          has_alpha{format_has_known_alpha(dma_buf.format()).value_or(true)},  // Has-alpha is the safe default for unknown formats
          egl_executor{std::move(egl_delegate)},
          planes_{dma_buf.planes()},
          modifier_{dma_buf.modifier()},
          format_{dma_buf.format()}
    {
    }

    ~DmabufTexBuffer() override
    {
        on_release();
    }

    auto on_same_egl_display(EGLDisplay dpy) -> bool
    {
        return this->dpy == dpy;
    }

    mir::geometry::Size size() const override
    {
        return size_;
    }

    MirPixelFormat pixel_format() const override
    {
        if (auto mir_format = format_.as_mir_format())
        {
            return mir_format.value();
        }
        // There's no way to implement this corectly…
        if (has_alpha)
        {
            return mir_pixel_format_argb_8888;
        }
        else
        {
            return mir_pixel_format_xrgb_8888;
        }
    }

    NativeBufferBase* native_buffer_base() override
    {
        return this;
    }

    auto map_readable() const -> std::unique_ptr<mrs::Mapping<std::byte const>> override
    {
        auto consumed = on_consumed_.lock_mut();
        (*consumed)();
        *consumed = [](){};

        if (modifier().value_or(DRM_FORMAT_MOD_INVALID) == DRM_FORMAT_MOD_LINEAR &&
            format().as_mir_format().has_value())
        {
            // Fastpath; we can just mmap the memory
            return std::unique_ptr<DmaBufMapping>{new DmaBufMapping{*this}};
        }
        else if (auto const info = format().info())
        {
            if (info->components().has_value())
            {
                return std::unique_ptr<GLMapping>(new GLMapping{*this});
            }
        }
        BOOST_THROW_EXCEPTION((
            mg::UnmappableBuffer{"Unsupported buffer format for direct CPU access"}));
    }

    void on_consumed() override
    {
        auto consumed = on_consumed_.lock();
        (*consumed)();
        *consumed = [](){};
    }

    auto as_texture() -> DMABufTex*
    {
        /* We only get asked for a texture when the Renderer is about to
         * texture from this buffer; it's a good indication that the buffer
         * has been consumed.
         */
        on_consumed();

        return &tex;
    }

    auto format() const -> mg::DRMFormat override
    {
        return format_;
    }

    auto modifier() const -> std::optional<uint64_t> override
    {
        return modifier_;
    }

    auto planes() const -> std::vector<PlaneDescriptor> const& override
    {
        return planes_;
    }

    auto layout() const -> mg::gl::Texture::Layout override
    {
        return tex.layout();
    }

    auto provider() const -> std::shared_ptr<mg::DMABufEGLProvider>
    {
        return provider_;
    }
private:
    friend class DmaBufMapping;
    class DmaBufMapping : public mrs::Mapping<std::byte const>
    {
    public:
        DmaBufMapping(DmabufTexBuffer const& parent)
            : parent{parent}
        {
            if (!parent.format().as_mir_format().has_value())
            {
                BOOST_THROW_EXCEPTION((mg::UnmappableBuffer{"Format unrepresentable in mir_pixel_format"}));
            }
            if (parent.planes().size() != 1)
            {
                BOOST_THROW_EXCEPTION((mg::UnmappableBuffer{"Multiplanar formats not supported"}));
            }
            auto& info = parent.planes().front();
            data_ = ::mmap(
                nullptr,
                info.stride * parent.size().height.as<size_t>(),
                PROT_READ,
                MAP_SHARED_VALIDATE,
                info.dma_buf,
                info.offset);
            if (data_ == MAP_FAILED)
            {
                BOOST_THROW_EXCEPTION((
                    std::system_error{
                        errno,
                        std::system_category(),
                        "Failed to map DMABuf"}));
            }
            struct dma_buf_sync sync{.flags = DMA_BUF_SYNC_READ | DMA_BUF_SYNC_START};
            if (ioctl(info.dma_buf, DMA_BUF_IOCTL_SYNC, &sync) == -1)
            {
                // TODO: ioctl documentation says we should retry on EAGAIN and EINTR
                BOOST_THROW_EXCEPTION((
                    std::system_error{
                        errno,
                        std::system_category(),
                        "Failed to notify kernel of dma-buf CPU read"
                    }
                ));
            }
        }

        ~DmaBufMapping()
        {
            struct dma_buf_sync sync{.flags = DMA_BUF_SYNC_END};
            ioctl(parent.planes().front().dma_buf, DMA_BUF_IOCTL_SYNC, &sync);

            munmap(data_, len());
        }

        auto data() const -> std::byte const* override
        {
            return static_cast<std::byte const*>(data_);
        }

        auto len() const -> size_t override
        {
            return size().height.as<size_t>() * stride().as<size_t>();
        }

        auto format() const -> MirPixelFormat override
        {
           return parent.format_.as_mir_format().value_or(mir_pixel_format_invalid);
        }

        auto stride() const -> geom::Stride override
        {
            return geom::Stride{parent.planes().front().stride};
        }

        auto size() const -> geom::Size override
        {
            return parent.size();
        }
    private:
        DmabufTexBuffer const& parent;
        void* data_;
    };

    friend class GLMapping;
    class GLMapping : public mrs::Mapping<std::byte const>
    {
    public:
        GLMapping(DmabufTexBuffer const& parent)
            : parent{parent}
        {
            auto data_promise = std::make_shared<std::promise<std::unique_ptr<std::byte const[]>>>();
            parent.egl_executor->spawn(
                [data_promise, &parent]()
                {
                    GLuint fbo{0};

                    GLsizei width = parent.size_.width.as_int();
                    GLsizei height = parent.size_.height.as_int();

                    auto pixels = std::make_unique<std::byte[]>(static_cast<size_t>(geom::area(parent.size_).as_value()) * 4uz);

                    glGenFramebuffers(1, &fbo);
                    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, parent.tex.tex_id(), 0);

                    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.get());

                    glBindFramebuffer(GL_FRAMEBUFFER, 0);
                    glDeleteFramebuffers(1, &fbo);

                    data_promise->set_value(std::unique_ptr<std::byte const[]>(pixels.release()));
                });
            data_ = data_promise->get_future();
        }

        auto data() const -> std::byte const* override
        {
            return data_.get().get();
        }

        auto len() const -> size_t override
        {
            return size().height.as<size_t>() * stride().as<size_t>();
        }

        auto format() const -> MirPixelFormat override
        {
            // Because we're reading through GL the underlying format doesn't matter
            return mir_pixel_format_argb_8888;
        }

        auto stride() const -> geom::Stride override
        {
            return geom::Stride{size().width.as_uint32_t() * 4};
        }

        auto size() const -> geom::Size override
        {
            return parent.size();
        }

    private:
        DmabufTexBuffer const& parent;
        std::shared_future<std::unique_ptr<std::byte const[]>> data_;
    };

    EGLDisplay const dpy;
    DMABufTex tex;

    std::shared_ptr<mg::DMABufEGLProvider> const provider_;

    mir::Synchronised<std::function<void()>> on_consumed_;
    std::function<void()> const on_release;

    geom::Size const size_;
    bool const has_alpha;

    std::shared_ptr<mgc::EGLContextExecutor> const egl_executor;
    std::vector<mg::DMABufBuffer::PlaneDescriptor> const planes_;
    std::optional<uint64_t> const modifier_;
    mg::DRMFormat const format_;
};

}

namespace
{
dev_t get_devnum(EGLDisplay dpy)
{
    try
    {
        mg::EGLExtensions::DeviceQuery device_query_ext;
        EGLDeviceEXT device;
        device_query_ext.eglQueryDisplayAttribEXT(dpy, EGL_DEVICE_EXT, reinterpret_cast<EGLAttrib*>(&device));
        const char *device_path = device_query_ext.eglQueryDeviceStringEXT(device, EGL_DRM_DEVICE_FILE_EXT);
        if (device_path == nullptr)
        {
            mir::log_info(
                "Unable to determine linux-dmabuf device: no device path returned from EGL");
            return 0;
        }
        struct stat device_stat = {};
        if (stat(device_path, &device_stat) == -1)
        {
            mir::log_info(
                "Unable to determine linux-dmabuf device: unable to stat device path: %s", mir::errno_to_cstr(errno));
            return 0;
        }

        return device_stat.st_rdev;
    }
    catch (std::runtime_error const& error)
    {
        mir::log_info(
            "Unable to determine linux-dmabuf device: %s", error.what());
        return 0;
    }
}
}

mg::DMABufEGLProvider::DMABufEGLProvider(
    EGLDisplay dpy,
    std::shared_ptr<EGLExtensions> egl_extensions,
    mg::EGLExtensions::EXTImageDmaBufImportModifiers const& dmabuf_ext,
    std::shared_ptr<mgc::EGLContextExecutor> egl_delegate,
    EGLImageAllocator allocate_importable_image)
    : dpy{dpy},
      egl_extensions{std::move(egl_extensions)},
      dmabuf_export_ext{mg::EGLExtensions::MESADmaBufExport::extension_if_supported(dpy)},
      devnum_{get_devnum(dpy)},
      formats{std::make_unique<DmaBufFormatDescriptors>(dpy, dmabuf_ext)},
      egl_delegate{std::move(egl_delegate)},
      allocate_importable_image{std::move(allocate_importable_image)},
      blitter{std::make_unique<mg::EGLBufferCopier>(this->egl_delegate)}
{
}

mg::DMABufEGLProvider::~DMABufEGLProvider() = default;

auto mg::DMABufEGLProvider::devnum() const -> dev_t
{
    return devnum_;
}

auto mg::DMABufEGLProvider::supported_formats() const -> mg::DmaBufFormatDescriptors const&
{
    return *formats;
}

auto mg::DMABufEGLProvider::import_dma_buf(
    mg::DMABufBuffer const& dma_buf,
    std::function<void()>&& on_consumed,
    std::function<void()>&& on_release) -> std::shared_ptr<Buffer>
{
    // This will have been pre-validated at point the Wayland client created the buffer
    auto descriptor = descriptor_for_format_and_modifiers(
        dma_buf.format(),
        dma_buf.modifier().value_or(DRM_FORMAT_MOD_INVALID),
        *this);
    return std::make_shared<DmabufTexBuffer>(
        dpy,
        *egl_extensions,
        dma_buf,
        *descriptor,
        shared_from_this(),
        egl_delegate,
        std::move(on_consumed),
        std::move(on_release));
}

void mg::DMABufEGLProvider::validate_import(DMABufBuffer const& dma_buf)
{
    auto image = import_dmabuf_to_egl_image(dpy, *egl_extensions, dma_buf);
    if (image != EGL_NO_IMAGE_KHR)
    {
        // We can throw this image away immediately
        egl_extensions->base(dpy).eglDestroyImageKHR(dpy, image);
    }
}

auto mg::DMABufEGLProvider::as_texture(std::shared_ptr<NativeBufferBase> buffer)
    -> std::shared_ptr<gl::Texture>
{
    if (auto dmabuf_tex = std::dynamic_pointer_cast<DmabufTexBuffer>(buffer))
    {
        if (dmabuf_tex->on_same_egl_display(dpy))
        {
            auto tex = dmabuf_tex->as_texture();
            return std::shared_ptr<gl::Texture>(std::move(dmabuf_tex), tex);
        }
        else if (auto descriptor = descriptor_for_format_and_modifiers(
                    dmabuf_tex->format(),
                    dmabuf_tex->modifier().value_or(DRM_FORMAT_MOD_INVALID),
                    *this))
        {
            // Cross-GPU import requires explicit modifiers; MOD_INVALID will not work
            if (dmabuf_tex->modifier().value_or(DRM_FORMAT_MOD_INVALID) != DRM_FORMAT_MOD_INVALID)
            {
                /* We're being naughty here and using the fact that `as_texture()` has a side-effect
                 * of invoking the buffer's `on_consumed()` callback.
                 */
                dmabuf_tex->as_texture();
                return std::make_shared<DMABufTex>(
                    dpy,
                    *egl_extensions,
                    *dmabuf_tex,
                    *descriptor,
                    egl_delegate);
            }
        }
        /* Oh, no. We've got a dma-buf in a format that our rendering GPU can't handle.
         *
         * In this case we'll need to get the *importing* GPU to blit to a format
         * we *can* handle.
         */
        auto importing_provider = dmabuf_tex->provider();

        if (!importing_provider->dmabuf_export_ext)
        {
            mir::log_warning("EGL implementation does not handle cross-GPU buffer export");
            return nullptr;
        }

        /* TODO: Be smarter about finding a shared pixel format; everything *should* do
         * ARGB8888, but if the buffer is in a higher bitdepth this will lose colour information
         */
        auto const& supported_formats = *formats;
        auto const& modifiers =
            [&supported_formats]() -> std::vector<uint64_t> const&
            {
                for (size_t i = 0; i < supported_formats.num_formats(); ++i)
                {
                    if (supported_formats[i].format == DRM_FORMAT_ARGB8888)
                    {
                        return supported_formats[i].modifiers;
                    }
                }
                BOOST_THROW_EXCEPTION((std::runtime_error{"Platform doesn't support ARGB8888?!"}));
            }();

        auto importable_buf = importing_provider->allocate_importable_image(
            mg::DRMFormat{DRM_FORMAT_ARGB8888},
            std::span<uint64_t const>{modifiers.data(), modifiers.size()},
            dmabuf_tex->size());

        if (!importable_buf)
        {
            mir::log_warning("Failed to allocate common-format buffer for cross-GPU buffer import");
            return nullptr;
        }

        auto src_image = mg::import_dmabuf_to_egl_image(
            importing_provider->dpy,
            *importing_provider->egl_extensions,
            *dmabuf_tex);
        auto importable_image = mg::import_dmabuf_to_egl_image(
            importing_provider->dpy,
            *importing_provider->egl_extensions,
            *importable_buf);
        auto sync = importing_provider->blitter->blit(src_image, importable_image, dmabuf_tex->size());
        if (sync)
        {
            BOOST_THROW_EXCEPTION((std::logic_error{"EGL_ANDROID_native_fence_sync support not implemented yet"}));
        }
        auto importable_dmabuf = export_egl_image(*importing_provider->dmabuf_export_ext, importing_provider->dpy, importable_image, dmabuf_tex->size());

        auto base_extension = importing_provider->egl_extensions->base(importing_provider->dpy);
        base_extension.eglDestroyImageKHR(importing_provider->dpy, src_image);
        base_extension.eglDestroyImageKHR(importing_provider->dpy, importable_image);

        if (auto descriptor = descriptor_for_format_and_modifiers(
                    importable_dmabuf->format(),
                    importable_dmabuf->modifier().value_or(DRM_FORMAT_MOD_INVALID),
                    *this))
        {
            /* We're being naughty here and using the fact that `as_texture()` has a side-effect
             * of invoking the buffer's `on_consumed()` callback.
             */
            dmabuf_tex->as_texture();
            return std::make_shared<DMABufTex>(
                dpy,
                *egl_extensions,
                *importable_dmabuf,
                *descriptor,
                egl_delegate);
        }

        /* To get here we have to have failed to find the format/modifier descriptor for a
         * buffer that we've explicitly allocated to be importable by us.
         *
         * This is a logic bug, so go noisily.
         */
        BOOST_THROW_EXCEPTION((std::logic_error{"Failed to find import parameterns for buffer we explicitly allocated for import"}));
    } else if (auto dmabuf = std::dynamic_pointer_cast<DMABufBuffer>(buffer)) {
        auto const imported_buffer = import_dma_buf(*dmabuf, []() {}, [](){});
        std::shared_ptr<NativeBufferBase> native_buffer_base {imported_buffer, imported_buffer->native_buffer_base()};
        return as_texture(native_buffer_base);
    }
    return nullptr;
}

namespace
{
auto format_modifiers_for(mg::DmaBufFormatDescriptors const& descriptors)
    -> std::vector<mg::LinuxDmaBuf::FormatModifiers>
{
    std::vector<mg::LinuxDmaBuf::FormatModifiers> result;
    result.reserve(descriptors.num_formats());
    for (auto i = 0u; i < descriptors.num_formats(); ++i)
    {
        auto const& [format, modifiers, external_only] = descriptors[i];
        result.push_back({
            mg::DRMFormat{static_cast<uint32_t>(format)},
            std::vector<uint64_t>{modifiers.begin(), modifiers.end()}});
    }
    return result;
}
}

mg::LinuxDmaBuf::LinuxDmaBuf(
    std::shared_ptr<DMABufEGLProvider> provider,
    std::unique_ptr<renderer::gl::Context> import_context)
    : provider{std::move(provider)},
      import_context{std::move(import_context)},
      formats_{format_modifiers_for(this->provider->supported_formats())}
{
}

mg::LinuxDmaBuf::~LinuxDmaBuf() = default;

auto mg::LinuxDmaBuf::main_device() const -> dev_t
{
    return provider->devnum();
}

auto mg::LinuxDmaBuf::formats() const -> std::vector<FormatModifiers> const&
{
    return formats_;
}

auto mg::LinuxDmaBuf::supports(DRMFormat format, uint64_t modifier) const -> bool
{
    return descriptor_for_format_and_modifiers(format, modifier, *provider) != nullptr;
}

void mg::LinuxDmaBuf::validate_import(DMABufBuffer const& dma_buf)
{
    provider->validate_import(dma_buf);
}

auto mg::LinuxDmaBuf::import(
    DMABufBuffer const& dma_buf,
    std::function<void()>&& on_consumed,
    std::function<void()>&& on_release) -> std::shared_ptr<Buffer>
{
    // Importing binds a GL texture to the imported EGLImage, which needs a current context
    auto const context_guard = mir::raii::paired_calls(
        [this]() { import_context->make_current(); },
        [this]() { import_context->release_current(); });

    return provider->import_dma_buf(dma_buf, std::move(on_consumed), std::move(on_release));
}

namespace
{
/* EGL_EXT_image_dma_buf_import allows up to 3 planes, and
 * EGL_EXT_image_dma_buf_import_modifiers adds an extra plane.
 */
auto constexpr max_planes = 4;

/// A wl_buffer created through zwp_linux_buffer_params_v1, describing the client's dma-buf planes
class LinuxDmaBufBuffer : public mw::Buffer, public mg::DMABufBuffer
{
public:
    LinuxDmaBufBuffer(
        std::shared_ptr<mw::Client> client,
        rust::Box<mw::BufferMiddleware> instance,
        uint32_t object_id,
        std::shared_ptr<mg::LinuxDmaBuf> dmabuf,
        geom::Size size,
        mg::DRMFormat format,
        uint32_t flags,
        uint64_t modifier,
        std::vector<PlaneInfo> planes)
        : mw::Buffer(std::move(client), std::move(instance), object_id),
          dmabuf_{std::move(dmabuf)},
          size_{size},
          format_{format},
          flags{flags},
          modifier_{modifier},
          planes_{std::move(planes)}
    {
    }

    auto dmabuf() const -> mg::LinuxDmaBuf const*
    {
        return dmabuf_.get();
    }

    auto size() const -> geom::Size override
    {
        return size_;
    }

    auto layout() const -> mg::gl::Texture::Layout override
    {
        if (flags & mw::LinuxBufferParamsV1::Flags::y_invert)
            return mg::gl::Texture::Layout::TopRowFirst;
        return mg::gl::Texture::Layout::GL;
    }

    auto format() const -> mg::DRMFormat override
    {
        return format_;
    }

    auto modifier() const -> std::optional<uint64_t> override
    {
        return modifier_;
    }

    auto planes() const -> std::vector<PlaneInfo> const& override
    {
        return planes_;
    }

private:
    std::shared_ptr<mg::LinuxDmaBuf> const dmabuf_;
    geom::Size const size_;
    mg::DRMFormat const format_;
    uint32_t const flags;
    uint64_t const modifier_;
    std::vector<PlaneInfo> const planes_;
};

/// Accumulates plane parameters and mints wl_buffers (zwp_linux_buffer_params_v1)
class LinuxBufferParamsV1 : public mw::LinuxBufferParamsV1
{
public:
    LinuxBufferParamsV1(
        std::shared_ptr<mw::Client> client,
        rust::Box<mw::LinuxBufferParamsV1Middleware> instance,
        uint32_t object_id,
        std::shared_ptr<mg::LinuxDmaBuf> dmabuf)
        : mw::LinuxBufferParamsV1(std::move(client), std::move(instance), object_id),
          planes{},
          consumed{false},
          dmabuf{std::move(dmabuf)}
    {
    }

    void add(
        int32_t fd,
        uint32_t plane_idx,
        uint32_t offset,
        uint32_t stride,
        uint32_t modifier_hi,
        uint32_t modifier_lo) override
    {
        // The fd is borrowed for the duration of this call; take our own copy.
        mir::Fd owned_fd{::dup(fd)};

        if (consumed)
            throw mw::ProtocolError{
                object_id(), Error::already_used, "Params already used to create a buffer"};

        if (plane_idx >= planes.size())
            throw mw::ProtocolError{
                object_id(), Error::plane_idx,
                "Plane index %u higher than maximum number of planes, %zu",
                plane_idx, planes.size()};

        if (planes[plane_idx].dma_buf != mir::Fd::invalid)
            throw mw::ProtocolError{
                object_id(), Error::plane_set, "Plane %u already has a dmabuf", plane_idx};

        planes[plane_idx].dma_buf = std::move(owned_fd);
        planes[plane_idx].offset = offset;
        planes[plane_idx].stride = stride;

        auto const new_modifier = (static_cast<uint64_t>(modifier_hi) << 32) | modifier_lo;
        if (modifier)
        {
            if (*modifier != new_modifier)
                throw mw::ProtocolError{
                    object_id(), Error::invalid_format,
                    "Modifier for plane %u doesn't match previously set modifier -"
                    " all planes must use the same modifier", plane_idx};
        }
        else
        {
            modifier = new_modifier;
        }
    }

    void create(int32_t width, int32_t height, uint32_t format, uint32_t flags) override
    {
        auto plane_infos = validate_and_collect_planes();
        validate_params(width, height, format, flags);
        consumed = true;

        mg::DRMFormat const drm_format{format};
        std::shared_ptr<LinuxDmaBufBuffer> created;
        // Ownership of the newly-created wl_buffer passes to the Rust server.
        mw::create_wl_buffer(
            *client->raw_client(), 1,
            [&](rust::Box<mw::BufferMiddleware> box, uint32_t buffer_object_id)
                -> std::shared_ptr<mw::Buffer>
            {
                created = std::make_shared<LinuxDmaBufBuffer>(
                    client, std::move(box), buffer_object_id, dmabuf,
                    geom::Size{width, height}, drm_format, flags, modifier.value(), plane_infos);
                return created;
            });

        try
        {
            // We don't need to keep it around, but we do need to ensure that we *can*
            // create a Buffer from this dma-buf.
            dmabuf->validate_import(*created);
            send_created_event(created->get_box());
        }
        catch (std::system_error const& err)
        {
            if (err.code().category() != mg::egl_category())
                throw;
            mir::log_debug("Failed to import client dmabufs: %s", err.what());
            send_failed_event();
        }
    }

    auto create_immed(
        int32_t width, int32_t height, uint32_t format, uint32_t flags,
        rust::Box<mw::BufferMiddleware> child_instance,
        uint32_t child_object_id) -> std::shared_ptr<mw::Buffer> override
    {
        auto plane_infos = validate_and_collect_planes();
        validate_params(width, height, format, flags);
        consumed = true;

        mg::DRMFormat const drm_format{format};
        auto buffer = std::make_shared<LinuxDmaBufBuffer>(
            client, std::move(child_instance), child_object_id, dmabuf,
            geom::Size{width, height}, drm_format, flags, modifier.value(), std::move(plane_infos));

        try
        {
            // We don't need to keep it around, but we do need to ensure that we *can*
            // create a Buffer from this dma-buf.
            dmabuf->validate_import(*buffer);
        }
        catch (std::system_error const& err)
        {
            if (err.code().category() != mg::egl_category())
                throw;
            /* The protocol gives implementations the choice of sending an invalid_wl_buffer
             * protocol error and disconnecting the client here, or sending a failed() event
             * and not disconnecting the client. Both Weston and GNOME Shell choose to
             * disconnect; follow their lead.
             */
            throw mw::ProtocolError{
                object_id(), Error::invalid_wl_buffer, "Failed to import dmabuf: %s", err.what()};
        }

        return buffer;
    }

private:
    std::array<PlaneInfo, max_planes> planes;
    std::optional<uint64_t> modifier;
    bool consumed;
    std::shared_ptr<mg::LinuxDmaBuf> const dmabuf;

    void validate_params(int32_t width, int32_t height, uint32_t format, uint32_t /*flags*/)
    {
        if (width < 1 || height < 1)
            throw mw::ProtocolError{
                object_id(), Error::invalid_dimensions,
                "Width %i or height %i invalid; both must be >= 1!", width, height};

        if (!dmabuf->supports(mg::DRMFormat{format}, modifier.value()))
            throw mw::ProtocolError{
                object_id(), Error::invalid_format,
                "Client requested unsupported format/modifier combination %s/%s",
                mg::DRMFormat{format}.name(),
                mg::drm_modifier_to_string(modifier.value()).c_str()};
    }

    auto validate_and_collect_planes() -> std::vector<PlaneInfo>
    {
        if (consumed)
            throw mw::ProtocolError{
                object_id(), Error::already_used, "Params already used to create a buffer"};

        auto const plane_count = std::count_if(
            planes.begin(), planes.end(),
            [](auto const& plane) { return plane.dma_buf != mir::Fd::invalid; });

        if (plane_count == 0)
            throw mw::ProtocolError{
                object_id(), Error::incomplete, "No dmabuf has been added to the params"};

        for (auto i = 0; i != plane_count; ++i)
        {
            if (planes[i].dma_buf == mir::Fd::invalid)
                throw mw::ProtocolError{
                    object_id(), Error::incomplete, "Missing dmabuf for plane %u", i};
        }

        return {planes.cbegin(), planes.cbegin() + plane_count};
    }
};

/// Sends the format/modifier feedback table (zwp_linux_dmabuf_feedback_v1)
class LinuxDmabufFeedbackV1 : public mw::LinuxDmabufFeedbackV1
{
public:
    LinuxDmabufFeedbackV1(
        std::shared_ptr<mw::Client> client,
        rust::Box<mw::LinuxDmabufFeedbackV1Middleware> instance,
        uint32_t object_id,
        mg::LinuxDmaBuf const& dmabuf)
        : mw::LinuxDmabufFeedbackV1(std::move(client), std::move(instance), object_id)
    {
        struct FormatTableEntry
        {
            uint32_t format;
            uint32_t padding; /* unused */
            uint64_t modifier;
        };

        auto const& format_modifiers = dmabuf.formats();
        size_t format_table_length = 0;
        for (auto const& [format, modifiers] : format_modifiers)
            format_table_length += modifiers.size();

        mir::AnonymousShmFile shm_buffer{format_table_length * sizeof(FormatTableEntry)};
        auto* const data = static_cast<FormatTableEntry*>(shm_buffer.base_ptr());
        size_t k = 0;
        for (auto const& [format, modifiers] : format_modifiers)
        {
            for (auto const modifier : modifiers)
            {
                data[k].format = static_cast<uint32_t>(format);
                data[k].padding = 0;
                data[k].modifier = modifier;
                ++k;
            }
        }

        // The fd is only borrowed for the duration of the send; the AnonymousShmFile
        // stays alive for the whole constructor.
        send_format_table_event(shm_buffer.fd(), format_table_length * sizeof(FormatTableEntry));

        auto const devnum = dmabuf.main_device();
        std::vector<uint8_t> device_bytes(sizeof(devnum));
        std::memcpy(device_bytes.data(), &devnum, sizeof(devnum));
        send_main_device_event(device_bytes);

        // We only currently support one device, which accesses all formats.
        send_tranche_target_device_event(device_bytes);
        send_tranche_flags_event(0);

        std::vector<uint8_t> indices;
        indices.reserve(format_table_length * sizeof(uint16_t));
        for (uint16_t i = 0; i < static_cast<uint16_t>(format_table_length); ++i)
        {
            auto const* const bytes = reinterpret_cast<uint8_t const*>(&i);
            indices.insert(indices.end(), bytes, bytes + sizeof(uint16_t));
        }
        send_tranche_formats_event(indices);
        send_tranche_done_event();

        send_done_event();
    }
};

/// A client's zwp_linux_dmabuf_v1 instance (one per bind)
class LinuxDmabufV1 : public mw::LinuxDmabufV1
{
public:
    LinuxDmabufV1(
        std::shared_ptr<mw::Client> client,
        rust::Box<mw::LinuxDmabufV1Middleware> instance,
        uint32_t object_id,
        std::shared_ptr<mg::LinuxDmaBuf> dmabuf)
        : mw::LinuxDmabufV1(std::move(client), std::move(instance), object_id),
          dmabuf{std::move(dmabuf)}
    {
        if (get_box()->version() < 4)
            send_formats();
    }

    auto create_params(
        rust::Box<mw::LinuxBufferParamsV1Middleware> child_instance,
        uint32_t child_object_id) -> std::shared_ptr<mw::LinuxBufferParamsV1> override
    {
        return std::make_shared<LinuxBufferParamsV1>(
            client, std::move(child_instance), child_object_id, dmabuf);
    }

    auto get_default_feedback(
        rust::Box<mw::LinuxDmabufFeedbackV1Middleware> child_instance,
        uint32_t child_object_id) -> std::shared_ptr<mw::LinuxDmabufFeedbackV1> override
    {
        return std::make_shared<LinuxDmabufFeedbackV1>(
            client, std::move(child_instance), child_object_id, *dmabuf);
    }

    auto get_surface_feedback(
        mw::Weak<mw::Surface> const& /*surface*/,
        rust::Box<mw::LinuxDmabufFeedbackV1Middleware> child_instance,
        uint32_t child_object_id) -> std::shared_ptr<mw::LinuxDmabufFeedbackV1> override
    {
        // We have the same feedback regardless of surface.
        return std::make_shared<LinuxDmabufFeedbackV1>(
            client, std::move(child_instance), child_object_id, *dmabuf);
    }

private:
    void send_formats()
    {
        for (auto const& [format, modifiers] : dmabuf->formats())
        {
            send_format_event(static_cast<uint32_t>(format));
            for (auto const modifier : modifiers)
            {
                send_modifier_event_if_supported(
                    static_cast<uint32_t>(format),
                    static_cast<uint32_t>(modifier >> 32),
                    static_cast<uint32_t>(modifier & 0xFFFFFFFF));
            }
        }
    }

    std::shared_ptr<mg::LinuxDmaBuf> const dmabuf;
};
}

auto mg::LinuxDmaBuf::create_instance(
    std::shared_ptr<wayland::Client> client,
    rust::Box<wayland::LinuxDmabufV1Middleware> instance,
    uint32_t object_id) -> std::shared_ptr<wayland::LinuxDmabufV1>
{
    return std::make_shared<LinuxDmabufV1>(std::move(client), std::move(instance), object_id, shared_from_this());
}

auto mg::LinuxDmaBuf::buffer_from_wayland_buffer(
    wayland::Weak<wayland::Buffer> const& buffer,
    std::function<void()>&& on_consumed,
    std::function<void()>&& on_release) -> std::shared_ptr<Buffer>
{
    auto const dmabuf_buffer = mw::Buffer::from<LinuxDmaBufBuffer>(buffer);
    if (!dmabuf_buffer || dmabuf_buffer->dmabuf() != this)
    {
        return nullptr;
    }

    return import(*dmabuf_buffer, std::move(on_consumed), std::move(on_release));
}
