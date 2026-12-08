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

#ifndef MIR_TEST_DOUBLES_MOCK_DMABUF_BUFFER_H_
#define MIR_TEST_DOUBLES_MOCK_DMABUF_BUFFER_H_

#include <mir/graphics/dmabuf_buffer.h>
#include <mir/graphics/drm_formats.h>
#include <mir/graphics/texture.h>
#include <mir/geometry/size.h>

#include <drm_fourcc.h>
#include <gmock/gmock.h>

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace mir
{
namespace test
{
namespace doubles
{

class StubDMABufBuffer : public graphics::DMABufBuffer
{
public:
    explicit StubDMABufBuffer(
        geometry::Size size,
        graphics::DRMFormat format,
        std::optional<uint64_t> modifier,
        graphics::gl::Texture::Layout layout,
        std::vector<PlaneDescriptor> planes = {}) :
        format_{format},
        modifier_{modifier},
        planes_{std::move(planes)},
        layout_{layout},
        size_{size}
    {
    }

    auto format() const -> graphics::DRMFormat override { return format_; }
    auto modifier() const -> std::optional<uint64_t> override { return modifier_; }
    auto planes() const -> std::vector<PlaneDescriptor> const& override { return planes_; }
    auto layout() const -> graphics::gl::Texture::Layout override { return layout_; }
    auto size() const -> geometry::Size override { return size_; }

private:
    graphics::DRMFormat format_;
    std::optional<uint64_t> modifier_;
    std::vector<PlaneDescriptor> planes_;
    graphics::gl::Texture::Layout layout_;
    geometry::Size size_;
};

class MockDMABufBuffer : public StubDMABufBuffer
{
public:
    using StubDMABufBuffer::StubDMABufBuffer;

    MOCK_METHOD(void, on_consumed, (), (override));
};

}
}
}

#endif // MIR_TEST_DOUBLES_MOCK_DMABUF_BUFFER_H_
