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

#ifndef MIR_DETAIL_FORMAT_VA_H_
#define MIR_DETAIL_FORMAT_VA_H_

#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <string_view>

namespace mir::detail
{
template<std::size_t BufSize>
auto format_va(char const* fmt, va_list va) -> std::string
{
    constexpr std::string_view truncated_suffix{" [truncated]"};
    char message[BufSize + truncated_suffix.size()];
    // Keep std::vsnprintf: callers are part of the public C-variadic ABI (va_list + printf format).
    int const len = std::vsnprintf(message, BufSize, fmt, va);
    if (len < 0)
    {
        return std::format("formatting error: {}", fmt);
    }

    if (static_cast<std::size_t>(len) >= BufSize)
    {
        constexpr auto payload_len = BufSize - 1;
        std::memcpy(message + payload_len, truncated_suffix.data(), truncated_suffix.size());
        return std::string{message, payload_len + truncated_suffix.size()};
    }

    return std::string{message, static_cast<std::size_t>(len)};
}
} // namespace mir::detail

#endif // MIR_DETAIL_FORMAT_VA_H_
