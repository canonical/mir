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

#include <mir/input/cursor_observer_multiplexer.h>
#include <mir/frontend/session_credentials.h>
#include <mir/shell/shell_wrapper.h>
#include <mir/shell/surface_stack_wrapper.h>

#include <mir/geometry/point.h>
#include <mir/main_loop.h>
#include <mir/test/doubles/mock_cursor_observer.h>

#include <mir_test_framework/headless_test.h>

#include <mir_test_framework/executable_path.h>
#include <mir/test/doubles/mock_window_manager.h>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <unistd.h>

namespace mi = mir::input;
namespace ms = mir::scene;
namespace msh = mir::shell;
namespace mtf = mir_test_framework;
namespace mtd = mir::test::doubles;

using namespace testing;

namespace
{
struct WindowManagerConfiguration : mtf::HeadlessTest
{
};

struct MyShell : msh::ShellWrapper
{
    using msh::ShellWrapper::ShellWrapper;
    MOCK_METHOD(void, focus_next_session, (), (override));
};

struct MyCursorObserverMultiplexer : mi::CursorObserverMultiplexer
{
    MyCursorObserverMultiplexer(
        std::shared_ptr<mi::CursorObserverMultiplexer> const& wrapped, mir::Executor& default_executor) :
        mi::CursorObserverMultiplexer{default_executor},
        wrapped{wrapped}
    {
    }

    MOCK_METHOD(void, cursor_moved_to, (float abs_x, float abs_y), (override));

    void pointer_usable() override
    {
        mi::CursorObserverMultiplexer::pointer_usable();
        wrapped->pointer_usable();
    }
    void pointer_unusable() override
    {
        mi::CursorObserverMultiplexer::pointer_unusable();
        wrapped->pointer_unusable();
    }

    std::shared_ptr<mi::CursorObserverMultiplexer> const wrapped;
};

struct MySurfaceStack : msh::SurfaceStackWrapper
{
    using msh::SurfaceStackWrapper::SurfaceStackWrapper;
};

struct ServerConfigurationWrapping : mir_test_framework::HeadlessTest
{
    void SetUp() override
    {
        server.wrap_shell([]
            (std::shared_ptr<msh::Shell> const& wrapped)
            {
                return std::make_shared<MyShell>(wrapped);
            });

        server.wrap_cursor_observer_multiplexer([this]
            (std::shared_ptr<mi::CursorObserverMultiplexer> const& wrapped)
            {
                return std::make_shared<MyCursorObserverMultiplexer>(wrapped, *server.the_main_loop());
            });

        server.wrap_surface_stack([]
            (std::shared_ptr<msh::SurfaceStack> const& wrapped)
            {
                return std::make_shared<MySurfaceStack>(wrapped);
            });

        server.apply_settings();

        shell = server.the_shell();
        cursor_observer_multiplexer = server.the_cursor_observer_multiplexer();
        surface_stack = server.the_surface_stack();
    }

    std::shared_ptr<msh::Shell> shell;
    std::shared_ptr<mi::CursorObserverMultiplexer> cursor_observer_multiplexer;
    std::shared_ptr<msh::SurfaceStack> surface_stack;
};

struct ServerConfigurationRepeatedWrapping : mir_test_framework::HeadlessTest
{
    struct TheWrappingShell : msh::ShellWrapper
    {
        explicit TheWrappingShell(std::shared_ptr<msh::Shell> const& wrapped) :
            msh::ShellWrapper{wrapped},
            wrapped{wrapped}
        {
        }

        std::shared_ptr<msh::Shell> const wrapped;
    };

    void SetUp() override
    {
        server.wrap_shell([]
            (std::shared_ptr<msh::Shell> const& wrapped)
            {
                return std::make_shared<MyShell>(wrapped);
            });

        server.wrap_shell([]
            (std::shared_ptr<msh::Shell> const& wrapped)
            {
                return std::make_shared<TheWrappingShell>(wrapped);
            });

        server.apply_settings();

        shell = server.the_shell();
    }

    std::shared_ptr<msh::Shell> shell;
};
}

TEST_F(WindowManagerConfiguration, requires_explicit_window_manager)
{
    server.set_window_manager_builder({});
    server.apply_settings();

    EXPECT_THAT(
        [&] { server.the_shell(); },
        ThrowsMessage<std::logic_error>(StrEq("A window manager must be explicitly configured")));
}

TEST_F(WindowManagerConfiguration, uses_explicit_window_manager)
{
    auto const window_manager = std::make_shared<NiceMock<mir::test::doubles::MockWindowManager>>();
    server.set_window_manager_builder(
        [window_manager](msh::FocusController* focus_controller)
        {
            EXPECT_THAT(focus_controller, NotNull());
            return window_manager;
        });
    server.apply_settings();
    auto const shell = server.the_shell();

    EXPECT_CALL(*window_manager, add_session(_));
    auto const session = shell->open_session(mir::frontend::SessionCredentials{getpid()}, mir::Fd{}, "Test session");

    EXPECT_CALL(*window_manager, remove_session(session));
    shell->close_session(session);
}

TEST_F(ServerConfigurationWrapping, shell_is_of_wrapper_type)
{
    auto const my_shell = std::dynamic_pointer_cast<MyShell>(shell);

    EXPECT_THAT(my_shell, Ne(nullptr));
}

TEST_F(ServerConfigurationWrapping, can_override_shell_methods)
{
    auto const my_shell = std::dynamic_pointer_cast<MyShell>(shell);

    EXPECT_CALL(*my_shell, focus_next_session()).Times(1);
    shell->focus_next_session();
}

TEST_F(ServerConfigurationWrapping, returns_same_shell_from_cache)
{
    ASSERT_THAT(server.the_shell(), Eq(shell));
}

TEST_F(ServerConfigurationWrapping, cursor_observer_multiplexer_is_of_wrapper_type)
{
    auto const my_cursor_observer_multiplexer = std::dynamic_pointer_cast<MyCursorObserverMultiplexer>(cursor_observer_multiplexer);

    EXPECT_THAT(my_cursor_observer_multiplexer, Ne(nullptr));
}

TEST_F(ServerConfigurationWrapping, can_override_cursor_observer_methods)
{
    float const abs_x{1};
    float const abs_y(2);

    auto const my_cursor_observer_multiplexer = std::dynamic_pointer_cast<MyCursorObserverMultiplexer>(cursor_observer_multiplexer);

    EXPECT_CALL(*my_cursor_observer_multiplexer, cursor_moved_to(abs_x, abs_y)).Times(1);
    cursor_observer_multiplexer->cursor_moved_to(abs_x, abs_y);
}

TEST_F(ServerConfigurationWrapping, cursor_visibility_notifications_reach_wrapper_observers)
{
    auto observer = std::make_shared<NiceMock<mtd::MockCursorObserver>>();
    cursor_observer_multiplexer->register_early_observer(observer, mir::immediate_executor);

    EXPECT_CALL(*observer, pointer_usable()).Times(1);
    EXPECT_CALL(*observer, pointer_unusable()).Times(1);
    cursor_observer_multiplexer->pointer_usable();
    cursor_observer_multiplexer->pointer_unusable();
}

TEST_F(ServerConfigurationWrapping, returns_same_cursor_observer_multiplexer_from_cache)
{
    ASSERT_THAT(server.the_cursor_observer_multiplexer(), Eq(cursor_observer_multiplexer));
}

TEST_F(ServerConfigurationWrapping, surface_stack_is_of_wrapper_type)
{
    auto const my_surface_stack = std::dynamic_pointer_cast<MySurfaceStack>(surface_stack);

    EXPECT_THAT(my_surface_stack, Ne(nullptr));
}

TEST_F(ServerConfigurationRepeatedWrapping, outermost_wrapper_is_the_last_registered)
{
    EXPECT_THAT(std::dynamic_pointer_cast<TheWrappingShell>(shell), Ne(nullptr));
}

TEST_F(ServerConfigurationRepeatedWrapping, all_registered_wrappers_are_applied)
{
    auto const outer = std::dynamic_pointer_cast<TheWrappingShell>(shell);
    ASSERT_THAT(outer, Ne(nullptr));

    EXPECT_THAT(std::dynamic_pointer_cast<MyShell>(outer->wrapped), Ne(nullptr));
}

TEST_F(ServerConfigurationRepeatedWrapping, calls_are_forwarded_through_all_wrappers)
{
    auto const outer = std::dynamic_pointer_cast<TheWrappingShell>(shell);
    ASSERT_THAT(outer, Ne(nullptr));
    auto const inner = std::dynamic_pointer_cast<MyShell>(outer->wrapped);
    ASSERT_THAT(inner, Ne(nullptr));

    EXPECT_CALL(*inner, focus_next_session()).Times(1);
    shell->focus_next_session();
}
