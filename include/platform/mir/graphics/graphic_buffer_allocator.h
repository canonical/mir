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

#ifndef MIR_GRAPHICS_GRAPHIC_BUFFER_ALLOCATOR_H_
#define MIR_GRAPHICS_GRAPHIC_BUFFER_ALLOCATOR_H_

#include <mir/graphics/buffer.h>

#include <vector>
#include <memory>
#include <functional>

namespace mir
{
namespace renderer::software { class RWMappable; }

namespace graphics
{
class LinuxDmaBuf;

/**
 * Interface to graphic buffer allocation.
 */
class GraphicBufferAllocator
{
public:
    virtual ~GraphicBufferAllocator() = default;

    /**
     * The supported CPU-accessible buffer pixel formats.
     * \note: once the above is deprecated, this is really only (marginally) useful
     *        for the software allocation path.
     *        (and we could probably move software/cpu buffers up to libmirserver)
     */
    virtual std::vector<MirPixelFormat> supported_pixel_formats() = 0;

    /**
     * allocates a 'software' (cpu-accessible) buffer
     * note: gbm-kms uses ShmBuffer, android uses ANW with software usage bits.
     */
    virtual std::shared_ptr<Buffer> alloc_software_buffer(geometry::Size size, MirPixelFormat) = 0;

    virtual auto buffer_from_shm(
        std::shared_ptr<renderer::software::RWMappable> shm_data,
        std::function<void()>&& on_consumed,
        std::function<void()>&& on_release) -> std::shared_ptr<Buffer> = 0;

    /**
     * The linux-dmabuf client buffer support this allocator offers, if any.
     *
     * The platform decides which client buffer types it supports; the Wayland frontend
     * only offers zwp_linux_dmabuf_v1 to clients when this is non-null, and delegates the
     * protocol implementation to it.
     *
     * \return the platform's linux-dmabuf support, or nullptr if it has none
     */
    virtual auto linux_dmabuf() -> std::shared_ptr<LinuxDmaBuf> = 0;

protected:
    GraphicBufferAllocator() = default;
    GraphicBufferAllocator(GraphicBufferAllocator const&) = delete;
    GraphicBufferAllocator& operator=(GraphicBufferAllocator const&) = delete;
};

}
}
#endif // MIR_GRAPHICS_GRAPHIC_BUFFER_ALLOCATOR_H_
