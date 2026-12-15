/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef MIR_COMPOSITOR_NON_CLAIMING_BUFFER_PROVIDER_H_
#define MIR_COMPOSITOR_NON_CLAIMING_BUFFER_PROVIDER_H_

#include <memory>

namespace mir
{
namespace graphics
{
class Buffer;
}

namespace compositor
{

/**
 * Server-private mixin for renderables that can expose their buffer without
 * claiming/consuming it.
 *
 * This is deliberately kept out of the public graphics::Renderable interface so
 * that the ability to peek at a buffer is not part of the stable ABI.
 */
class NonClaimingBufferProvider
{
public:
    virtual ~NonClaimingBufferProvider() = default;

    virtual auto peek_buffer() const -> std::shared_ptr<graphics::Buffer> = 0;
};

}
}

#endif /* MIR_COMPOSITOR_NON_CLAIMING_BUFFER_PROVIDER_H_ */
