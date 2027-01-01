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

#include <mir/fatal.h>
#include <mir/test/death.h>
#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <csignal>

using namespace testing;

TEST(FatalErrorDeathTest, fatal_error_formats_message_to_stderr)
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    MIR_EXPECT_DEATH(mir::fatal_error("%s had %d %s %s",
                                      "Mary", 1, "little", "lamb"),
                     "Mary had 1 little lamb");
#pragma GCC diagnostic pop
}

TEST(FatalErrorDeathTest, fatal_error_raises_sigabrt)
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    MIR_EXPECT_EXIT(mir::fatal_error("Hello world"),
                    KilledBySignal(SIGABRT),
                    "Hello world");
#pragma GCC diagnostic pop
}

TEST(FatalErrorDeathTest, mir_fatal_error_formats_message_and_source_location)
{
    MIR_EXPECT_EXIT(MIR_FATAL_ERROR("{} had {} {} {}", "Mary", 1, "little", "lamb"),
                    KilledBySignal(SIGABRT),
                    "Mary had 1 little lamb .*test_fatal.cpp:[0-9]+ in .*mir_fatal_error_formats_message_and_source_location");
}

TEST(FatalErrorDeathTest, mir_fatal_error_marks_truncated_long_message)
{
    MIR_EXPECT_EXIT(MIR_FATAL_ERROR("{}", std::string(5000, 'x')),
                    KilledBySignal(SIGABRT),
                    " \\[truncated\\] \\(.*test_fatal.cpp:[0-9]+ in .*mir_fatal_error_marks_truncated_long_message.*\\)");
}
