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

#include <mir/log.h>
#include <mir/logging/logger.h>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <format>

#include <boost/exception/diagnostic_information.hpp>

namespace mir {

void logv(logging::Severity sev, char const* component,
          char const* fmt, va_list va)
{
    char message[1024];
    // Keep std::vsnprintf: mir::logv is part of the public C-variadic ABI (va_list + printf format).
    int const len = std::vsnprintf(message, sizeof(message), fmt, va);
    if (len < 0)
    {
        logging::log(sev, std::format("formatting error: {}", fmt), component);
        return;
    }

    std::string formatted{message};
    if (static_cast<std::size_t>(len) >= sizeof(message))
    {
        formatted += " [truncated]";
    }

    logging::log(sev, formatted, component);
}

void log(logging::Severity sev, char const* component,
         char const* fmt, ...)
{
    va_list va;
    va_start(va, fmt);
    logv(sev, component, fmt, va);
    va_end(va);
}

void log(logging::Severity sev, char const* component,
         std::string const& message)
{
    logging::log(sev, message, component);
}


void log(
    logging::Severity severity,
    char const* component,
    std::exception_ptr const& ex,
    std::string const& message)
{
    try
    {
        std::rethrow_exception(ex);
    }
    catch(std::exception const& err)
    {
        // TODO: We can probably format this better by pulling out
        // the boost::errinfo's ourselves.
        mir::log(
            severity,
            component,
            std::format("{}: {}", message, boost::diagnostic_information(err)));
    }
    catch(...)
    {
        mir::log(
            severity,
            component,
            std::format("{}: unknown exception", message));
    }
}

void log(
    logging::Severity severity,
    logging::Tags tags,
    std::string_view message)
{
    logging::log(severity, tags, message);
}

void security_log(
    logging::Severity severity,
    std::string const& event,
    std::string const& description)
{
    auto const now = std::chrono::system_clock::now();
    auto const datetime = std::format("{:%FT%TZ}", now);

    auto message = std::format(
        "{{"
            "\"datetime\": \"{}\", "
            "\"appid\": \"{}\", "
            "\"event\": \"{}\", "
            "\"level\": \"{}\", "
            "\"description\": \"{}\" "
        "}}",
        datetime,
        program_invocation_short_name ? program_invocation_short_name : "<unknown>",
        event,
        (severity == logging::Severity::critical ? "CRITICAL" :
         severity == logging::Severity::error ? "ERROR" :
         severity == logging::Severity::warning ? "WARN" :
         severity == logging::Severity::informational ? "INFO" :
         severity == logging::Severity::debug ? "DEBUG" : "UNKNOWN"),
        description
    );
    logging::log(severity, message, "security");
}

} // namespace mir
