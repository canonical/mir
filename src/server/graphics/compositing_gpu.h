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

#ifndef MIR_GRAPHICS_COMPOSITING_GPU_H_
#define MIR_GRAPHICS_COMPOSITING_GPU_H_

#include <filesystem>

namespace mir::graphics
{
/// What we can tell about a GPU, for choosing which one composites when there are several.
struct CompositingGpuTraits
{
    /// Is this a discrete GPU, as opposed to one integrated with the CPU?
    ///
    /// \note This is a guess from where the device sits on the PCI bus: a device on the root
    ///       bus is taken to be integrated, anything behind a bridge to be discrete. Some
    ///       integrated GPUs (AMD APUs, notably) sit behind an internal bridge and are
    ///       mistaken for discrete ones.
    bool discrete{false};
    /// Is this the GPU the firmware brought the system up on?
    bool boot_vga{false};
};

/// Find out what we can about the GPU with device node \p devnode (e.g. `/dev/dri/renderD128`).
///
/// \param sysfs  where sysfs is mounted; only for tests to say otherwise
/// \returns  the traits of the GPU. A device we cannot find anything out about is neither
///           discrete nor the boot GPU.
auto compositing_gpu_traits(std::filesystem::path const& devnode, std::filesystem::path const& sysfs = "/sys")
    -> CompositingGpuTraits;

/// Is \p candidate a better choice than \p incumbent for compositing every output?
///
/// A discrete GPU is preferred to an integrated one; between two of a kind, the boot GPU
/// is preferred. Otherwise the incumbent stands.
auto better_for_compositing(CompositingGpuTraits const& candidate, CompositingGpuTraits const& incumbent) -> bool;
}

#endif // MIR_GRAPHICS_COMPOSITING_GPU_H_
