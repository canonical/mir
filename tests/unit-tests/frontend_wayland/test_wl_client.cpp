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

#include "src/server/frontend_wayland/wl_client.h"

#include <mir/fd.h>
#include <mir/frontend/session_authorizer.h>
#include <mir/frontend/session_credentials.h>
#include <mir/scene/session.h>
#include <mir/shell/shell.h>
#include <mir/test/doubles/stub_shell.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <wayland-server-core.h>

#include <sys/socket.h>
#include <unistd.h>

#include <memory>
#include <string>

namespace mf = mir::frontend;
namespace ms = mir::scene;
namespace mtd = mir::test::doubles;

using namespace testing;

namespace
{
struct MockShell : mtd::StubShell
{
    MOCK_METHOD((std::shared_ptr<ms::Session>), open_session, (mf::SessionCredentials&&, mir::Fd, std::string const&), (override));
};

struct MockSessionAuthorizer : mf::SessionAuthorizer
{
    MOCK_METHOD(bool, connection_is_allowed, (mf::SessionCredentials const&), (override));
};
}

TEST(WlClient, rejected_connection_invokes_rejection_callback)
{
    auto const display = std::unique_ptr<wl_display, decltype(&wl_display_destroy)>{
        wl_display_create(), &wl_display_destroy};
    ASSERT_THAT(display.get(), NotNull());

    auto const shell = std::make_shared<NiceMock<MockShell>>();
    auto const authorizer = std::make_shared<NiceMock<MockSessionAuthorizer>>();

    int rejected_fd = -1;
    bool client_created = false;
    mf::WlClient::setup_new_client_handler(
        display.get(),
        shell,
        authorizer,
        [&client_created](mf::WlClient&) { client_created = true; },
        [&rejected_fd](int fd) { rejected_fd = fd; });

    int sockets[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), 0);

    EXPECT_CALL(*authorizer, connection_is_allowed(_))
        .WillOnce(Return(false));

    (void)wl_client_create(display.get(), sockets[0]);

    EXPECT_EQ(rejected_fd, sockets[0]);
    EXPECT_FALSE(client_created);

    ::close(sockets[1]);
}
