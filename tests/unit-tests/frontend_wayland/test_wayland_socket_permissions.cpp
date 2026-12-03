/*
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 3,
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

#include <mir/frontend/connector.h>
#include <mir/raii.h>
#include <mir_test_framework/stubbed_server_configuration.h>
#include <mir_test_framework/temporary_environment_value.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <sys/stat.h>
#include <system_error>

namespace mtf = mir_test_framework;

namespace
{
thread_local bool fail_pinned_socket_chmod = false;
}

extern "C" int __real_chmod(char const* path, mode_t mode);

extern "C" int __wrap_chmod(char const* path, mode_t mode)
{
    if (fail_pinned_socket_chmod && std::string_view{path}.starts_with("/proc/self/fd/"))
    {
        errno = EACCES;
        return -1;
    }

    return __real_chmod(path, mode);
}

namespace
{
class WaylandSocketPermissions : public testing::Test
{
public:
    void SetUp() override
    {
        char path[] = "/tmp/mir-arw-XXXXXX";
        auto const directory = mkdtemp(path);
        ASSERT_NE(directory, nullptr);
        runtime_dir = directory;
    }

    void TearDown() override
    {
        if (!runtime_dir.empty())
            std::filesystem::remove_all(runtime_dir);
    }

    void expect_world_accessible(std::filesystem::path const& path)
    {
        struct stat info{};
        ASSERT_EQ(::lstat(path.c_str(), &info), 0);
        EXPECT_TRUE(S_ISSOCK(info.st_mode));
        EXPECT_EQ(info.st_mode & 0777, 0666u);
    }

    std::filesystem::path runtime_dir;
    mtf::TemporaryEnvironmentValue const enable_arw_file{"MIR_SERVER_ARW_FILE", "1"};
};
}

TEST_F(WaylandSocketPermissions, uses_absolute_display_independent_of_runtime_dir)
{
    auto const socket_path = runtime_dir / "wayland-test";
    mtf::TemporaryEnvironmentValue const display{"WAYLAND_DISPLAY", socket_path.c_str()};
    for (auto const* value : {static_cast<char const*>(nullptr), "", runtime_dir.c_str()})
    {
        mtf::TemporaryEnvironmentValue const runtime{"XDG_RUNTIME_DIR", value};
        mtf::StubbedServerConfiguration config;
        auto const main_loop = config.the_main_loop();
        auto const connector = config.the_wayland_connector();
        ASSERT_EQ(connector->socket_name(), socket_path.string());
        expect_world_accessible(socket_path);
    }
}

TEST_F(WaylandSocketPermissions, resolves_relative_display_in_runtime_dir)
{
    mtf::TemporaryEnvironmentValue const runtime{"XDG_RUNTIME_DIR", runtime_dir.c_str()};
    mtf::TemporaryEnvironmentValue const display{"WAYLAND_DISPLAY", "wayland-test"};
    mtf::StubbedServerConfiguration config;
    auto const main_loop = config.the_main_loop();
    auto const connector = config.the_wayland_connector();
    ASSERT_EQ(connector->socket_name(), "wayland-test");
    expect_world_accessible(runtime_dir / "wayland-test");
}

TEST_F(WaylandSocketPermissions, rejects_relative_display_without_runtime_dir)
{
    mtf::TemporaryEnvironmentValue const display{"WAYLAND_DISPLAY", "wayland-test"};
    for (auto const* value : {static_cast<char const*>(nullptr), ""})
    {
        mtf::TemporaryEnvironmentValue const runtime{"XDG_RUNTIME_DIR", value};
        mtf::StubbedServerConfiguration config;
        auto const main_loop = config.the_main_loop();
        EXPECT_THAT(
            [&] { (void)config.the_wayland_connector(); },
            testing::Throws<std::system_error>(
                testing::Property(&std::system_error::code, testing::Eq(std::errc::no_such_file_or_directory))));
    }
}

TEST_F(WaylandSocketPermissions, fails_if_socket_cannot_be_created)
{
    auto const socket_path = runtime_dir / "missing" / "wayland-test";
    mtf::TemporaryEnvironmentValue const display{"WAYLAND_DISPLAY", socket_path.c_str()};
    mtf::StubbedServerConfiguration config;
    auto const main_loop = config.the_main_loop();
    EXPECT_THROW(config.the_wayland_connector(), std::system_error);
    EXPECT_FALSE(std::filesystem::exists(socket_path));
}

TEST_F(WaylandSocketPermissions, fails_if_socket_permissions_cannot_be_changed)
{
    auto const socket_path = runtime_dir / "wayland-test";
    mtf::TemporaryEnvironmentValue const display{"WAYLAND_DISPLAY", socket_path.c_str()};
    mtf::StubbedServerConfiguration config;
    auto const main_loop = config.the_main_loop();
    auto const chmod_failure = mir::raii::paired_calls(
        [] { fail_pinned_socket_chmod = true; },
        [] { fail_pinned_socket_chmod = false; });

    try
    {
        (void)config.the_wayland_connector();
        FAIL() << "Expected Wayland socket permission setup to fail";
    }
    catch (std::system_error const& error)
    {
        EXPECT_EQ(error.code(), std::errc::permission_denied);
        EXPECT_THAT(error.what(), testing::HasSubstr(socket_path.string()));
    }

    EXPECT_FALSE(std::filesystem::exists(socket_path));
}
