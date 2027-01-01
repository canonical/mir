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

#include <mir/wayland/protocol_error.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>

namespace mw = mir::wayland;

using namespace testing;

TEST(ProtocolError, formats_message)
{
    mw::ProtocolError const error{nullptr, 1, "bad value %d", 42};

    EXPECT_THAT(error.message(), StrEq("bad value 42"));
}

TEST(ProtocolError, marks_truncated_long_message)
{
    std::string const long_message(1500, 'z');
    mw::ProtocolError const error{nullptr, 1, "%s", long_message.c_str()};

    EXPECT_THAT(error.message(), StrEq(std::string(1023, 'z') + " [truncated]"));
}

TEST(ProtocolError, handles_formatting_error)
{
    wchar_t const invalid_wide[] = {static_cast<wchar_t>(0x110000), 0};
    mw::ProtocolError const error{nullptr, 1, "%ls", invalid_wide};

    EXPECT_THAT(error.message(), StrEq("formatting error: %ls"));
}
