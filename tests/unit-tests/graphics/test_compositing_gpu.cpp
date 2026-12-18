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

#include "src/server/graphics/compositing_gpu.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace mg = mir::graphics;
namespace fs = std::filesystem;

using namespace testing;

namespace
{
/// A sysfs with just enough in it to describe some GPUs
class FakeSysfs
{
public:
    FakeSysfs()
    {
        std::string name_template = (fs::temp_directory_path() / "mir-fake-sysfs-XXXXXX").string();
        if (!mkdtemp(name_template.data()))
        {
            throw std::runtime_error{"Failed to create temporary directory"};
        }
        root = name_template;
    }

    ~FakeSysfs()
    {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    /// Add a PCI GPU at \p bus_path (relative to /sys/devices), with DRM node \p node
    void add_pci_gpu(std::string const& node, fs::path const& bus_path, char const* boot_vga)
    {
        auto const device = add_device(node, bus_path);
        std::ofstream{device / "vendor"} << "0x1002\n";
        std::ofstream{device / "class"} << "0x030000\n";
        if (boot_vga)
        {
            std::ofstream{device / "boot_vga"} << boot_vga << "\n";
        }
    }

    /// Add a GPU that is not on a PCI bus, as those of an SoC are not
    void add_platform_gpu(std::string const& node, fs::path const& bus_path) { add_device(node, bus_path); }

    fs::path root;

private:
    auto add_device(std::string const& node, fs::path const& bus_path) -> fs::path
    {
        auto const device = root / "devices" / bus_path;
        fs::create_directories(device);
        fs::create_directories(root / "class" / "drm" / node);
        fs::create_directory_symlink(device, root / "class" / "drm" / node / "device");
        return device;
    }
};

mg::CompositingGpuTraits const integrated{.discrete = false, .boot_vga = false};
mg::CompositingGpuTraits const integrated_boot{.discrete = false, .boot_vga = true};
mg::CompositingGpuTraits const discrete{.discrete = true, .boot_vga = false};
mg::CompositingGpuTraits const discrete_boot{.discrete = true, .boot_vga = true};
}

TEST(CompositingGpu, gpu_on_the_pci_root_bus_is_integrated)
{
    FakeSysfs sysfs;
    sysfs.add_pci_gpu("renderD128", "pci0000:00/0000:00:02.0", nullptr);

    auto const traits = mg::compositing_gpu_traits("/dev/dri/renderD128", sysfs.root);

    EXPECT_FALSE(traits.discrete);
    EXPECT_FALSE(traits.boot_vga);
}

TEST(CompositingGpu, gpu_behind_a_pci_bridge_is_discrete)
{
    FakeSysfs sysfs;
    sysfs.add_pci_gpu("renderD129", "pci0000:00/0000:00:01.0/0000:01:00.0/0000:02:00.0/0000:03:00.0", "1");

    auto const traits = mg::compositing_gpu_traits("/dev/dri/renderD129", sysfs.root);

    EXPECT_TRUE(traits.discrete);
    EXPECT_TRUE(traits.boot_vga);
}

TEST(CompositingGpu, gpu_the_system_did_not_boot_on_is_not_boot_vga)
{
    FakeSysfs sysfs;
    sysfs.add_pci_gpu("renderD129", "pci0000:00/0000:00:01.0/0000:01:00.0", "0");

    EXPECT_FALSE(mg::compositing_gpu_traits("/dev/dri/renderD129", sysfs.root).boot_vga);
}

TEST(CompositingGpu, gpu_that_is_not_a_pci_device_is_integrated)
{
    FakeSysfs sysfs;
    sysfs.add_platform_gpu("renderD128", "platform/soc/fe9b0000.gpu");

    auto const traits = mg::compositing_gpu_traits("/dev/dri/renderD128", sysfs.root);

    EXPECT_FALSE(traits.discrete);
    EXPECT_FALSE(traits.boot_vga);
}

TEST(CompositingGpu, unknown_device_is_neither_discrete_nor_boot_vga)
{
    FakeSysfs sysfs;

    auto const traits = mg::compositing_gpu_traits("/dev/dri/renderD200", sysfs.root);

    EXPECT_FALSE(traits.discrete);
    EXPECT_FALSE(traits.boot_vga);
}

TEST(CompositingGpu, discrete_gpu_is_preferred_to_integrated)
{
    EXPECT_TRUE(mg::better_for_compositing(discrete, integrated));
    EXPECT_FALSE(mg::better_for_compositing(integrated, discrete));
}

TEST(CompositingGpu, discrete_gpu_is_preferred_even_to_the_integrated_gpu_we_booted_on)
{
    EXPECT_TRUE(mg::better_for_compositing(discrete, integrated_boot));
    EXPECT_FALSE(mg::better_for_compositing(integrated_boot, discrete));
}

TEST(CompositingGpu, boot_gpu_is_preferred_between_two_of_a_kind)
{
    EXPECT_TRUE(mg::better_for_compositing(discrete_boot, discrete));
    EXPECT_FALSE(mg::better_for_compositing(discrete, discrete_boot));
    EXPECT_TRUE(mg::better_for_compositing(integrated_boot, integrated));
    EXPECT_FALSE(mg::better_for_compositing(integrated, integrated_boot));
}

TEST(CompositingGpu, incumbent_stands_when_nothing_sets_gpus_apart)
{
    EXPECT_FALSE(mg::better_for_compositing(discrete, discrete));
    EXPECT_FALSE(mg::better_for_compositing(integrated, integrated));
    EXPECT_FALSE(mg::better_for_compositing(discrete_boot, discrete_boot));
}
