/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2 or 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <mir/fatal.h>

#include <cstdlib>
#include <cstdio>
#include <cstdarg>
#include <cstddef>
#include <cstring>
#include <format>

namespace
{
void write_formatted_to_stderr(
    char* buffer,
    std::size_t max_len,
    std::format_to_n_result<char*> result,
    std::string_view truncated_suffix) noexcept
{
    auto written = static_cast<std::size_t>(result.out - buffer);
    if (result.size > static_cast<std::ptrdiff_t>(max_len))
    {
        std::memcpy(buffer + written, truncated_suffix.data(), truncated_suffix.size());
        written += truncated_suffix.size();
    }

    static_cast<void>(std::fwrite(buffer, 1, written, stderr));
}
}

[[noreturn]]
void mir::fatal_error(char const* reason, ...) noexcept
{
    va_list args;

    // Keep this as simple as possible, avoiding any object construction and
    // minimizing the potential for heap operations between the error location
    // and the abort().
    // Keep std::vfprintf: this deprecated C-variadic overload is retained for ABI compatibility.
    va_start(args, reason);
    std::fprintf(stderr, "Mir fatal error: ");
    std::vfprintf(stderr, reason, args);
    std::fprintf(stderr, "\n");
    va_end(args);

    std::abort();
}

[[noreturn]]
void mir::fatal_error(std::source_location const loc, std::string_view message) noexcept
{
    // Format into stack buffers to avoid object construction and minimize the
    // potential for heap operations between the error location and the abort().
    // Write message and source location separately so a truncated message never
    // drops the file/line/function information.
    constexpr std::string_view message_truncated_suffix{" [truncated]"};
    char message_buf[4096];
    constexpr auto max_message_len = sizeof(message_buf) - message_truncated_suffix.size();
    write_formatted_to_stderr(
        message_buf,
        max_message_len,
        std::format_to_n(message_buf, max_message_len, "Mir fatal error: {}", message),
        message_truncated_suffix);

    constexpr std::string_view loc_truncated_suffix{" [truncated])\n"};
    char loc_buf[1024];
    constexpr auto max_loc_len = sizeof(loc_buf) - loc_truncated_suffix.size();
    write_formatted_to_stderr(
        loc_buf,
        max_loc_len,
        std::format_to_n(
            loc_buf,
            max_loc_len,
            " ({}:{} in {})\n",
            loc.file_name(),
            loc.line(),
            loc.function_name()),
        loc_truncated_suffix);

    std::fflush(stderr);
    std::abort();
}

[[noreturn]]
void mir::fatal_error(std::string_view fmt, std::format_args args, std::source_location const loc) noexcept
{
    try
    {
        fatal_error(loc, std::vformat(fmt, args));
    }
    catch (...)
    {
        // Formatting failed with an exception! Just report what we can
        fatal_error(loc, fmt);
    }
}
