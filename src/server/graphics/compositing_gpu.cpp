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

#include "compositing_gpu.h"

#include <fstream>
#include <string>
#include <system_error>

namespace mg = mir::graphics;

auto mg::compositing_gpu_traits(std::filesystem::path const& devnode, std::filesystem::path const& sysfs)
    -> CompositingGpuTraits
{
    CompositingGpuTraits traits;

    // /sys/class/drm/<node>/device is a symlink to the device, at its place in the bus topology
    std::error_code error;
    auto const device = std::filesystem::canonical(sysfs / "class" / "drm" / devnode.filename() / "device", error);
    if (error)
    {
        return traits;
    }

    /* A PCI device is found at …/pci<domain>:<bus>/<address>[/<address>…]; one directly below
     * the pci<domain>:<bus> directory is on the root bus, as integrated GPUs generally are.
     * Each bridge on the way to the device adds a level.
     *
     * Devices that are not on a PCI bus at all (those of an SoC) are integrated by nature.
     */
    auto const is_pci = (std::ifstream{device / "vendor"}).good() && (std::ifstream{device / "class"}).good();
    auto const on_root_bus = device.parent_path().filename().string().starts_with("pci");
    traits.discrete = is_pci && !on_root_bus;

    std::string boot_vga;
    if (std::ifstream{device / "boot_vga"} >> boot_vga)
    {
        traits.boot_vga = boot_vga == "1";
    }

    return traits;
}

auto mg::better_for_compositing(CompositingGpuTraits const& candidate, CompositingGpuTraits const& incumbent) -> bool
{
    if (candidate.discrete != incumbent.discrete)
    {
        return candidate.discrete;
    }
    return candidate.boot_vga && !incumbent.boot_vga;
}
