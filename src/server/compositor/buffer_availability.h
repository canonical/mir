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

#ifndef MIR_COMPOSITOR_BUFFER_AVAILABILITY_H_
#define MIR_COMPOSITOR_BUFFER_AVAILABILITY_H_

namespace mir::compositor
{
/// Carries the availability of a newer buffer when a submission or renderable was acquired.
struct BufferAvailability
{
    bool const newer_buffer_available;
};

inline auto has_newer_buffer_available(auto const& snapshot) -> bool
{
    auto const* availability = dynamic_cast<BufferAvailability const*>(&snapshot);
    return availability && availability->newer_buffer_available;
}
}

#endif // MIR_COMPOSITOR_BUFFER_AVAILABILITY_H_
