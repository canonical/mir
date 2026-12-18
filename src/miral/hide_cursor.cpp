/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3 as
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

#include <miral/hide_cursor.h>
#include <miral/live_config.h>

#include <mir/input/cursor_hiding_policy.h>
#include <mir/log.h>
#include <mir/logging/tag.h>
#include <mir/server.h>
#include <mir/synchronised.h>

#include <optional>

namespace mi = mir::input;

namespace
{
auto const default_reveal_threshold = 10.0f;

mir::logging::Tag const& hide_cursor_tag{mir::logging::create_tag(mir::logging::input(), "hide-cursor")};
}

struct miral::HideCursor::Self
{
    struct State
    {
        bool on_touch{false};
        bool on_keyboard{false};
        std::optional<std::chrono::milliseconds> inactivity_timeout;
        float reveal_threshold{default_reveal_threshold};
        std::weak_ptr<mi::CursorHidingPolicy> policy;

        void apply() const
        {
            auto const policy = this->policy.lock();
            if (!policy)
                return;

            policy->hide_on_touch(on_touch);
            policy->hide_on_keyboard(on_keyboard);
            policy->hide_after_inactivity(inactivity_timeout);
            policy->reveal_threshold(reveal_threshold);
        }
    };

    template<typename Change>
    void update(Change const& change)
    {
        auto const s = state.lock();
        change(*s);
        s->apply();
    }

    mir::Synchronised<State> state;
};

miral::HideCursor::HideCursor()
    : self{std::make_shared<Self>()}
{
}

miral::HideCursor::HideCursor(live_config::Store& config_store) : HideCursor{}
{
    config_store.add_bool_attribute(
        {"cursor", "hide_on_touch"},
        "Hide the cursor on touch",
        [self=self](live_config::Key const&, std::optional<bool> value)
        {
            self->update([&](auto& s) { s.on_touch = value.value_or(false); });
        });

    config_store.add_bool_attribute(
        {"cursor", "hide_on_keyboard"},
        "Hide the cursor on keyboard input",
        [self=self](live_config::Key const&, std::optional<bool> value)
        {
            self->update([&](auto& s) { s.on_keyboard = value.value_or(false); });
        });

    config_store.add_int_attribute(
        {"cursor", "inactivity_timeout_ms"},
        "Hide the cursor after this many milliseconds of pointer inactivity (0 to disable)",
        [self=self](live_config::Key const& key, std::optional<int> value)
        {
            if (value && *value < 0)
            {
                mir::log_warning(
                    {hide_cursor_tag},
                    "Config value {} does not support negative values. Ignoring the supplied value ({})...",
                    key.to_string(), *value);
                return;
            }

            std::optional<std::chrono::milliseconds> timeout;
            if (value.value_or(0) > 0)
                timeout = std::chrono::milliseconds{*value};
            self->update([&](auto& s) { s.inactivity_timeout = timeout; });
        });

    config_store.add_float_attribute(
        {"cursor", "reveal_threshold"},
        "Pointer motion needed to reveal a hidden cursor",
        [self=self](live_config::Key const& key, std::optional<float> value)
        {
            if (value && *value < 0)
            {
                mir::log_warning(
                    {hide_cursor_tag},
                    "Config value {} does not support negative values. Ignoring the supplied value ({})...",
                    key.to_string(), *value);
                return;
            }

            auto const threshold = value.value_or(default_reveal_threshold);
            self->update([&](auto& s) { s.reveal_threshold = threshold; });
        });
}

miral::HideCursor::~HideCursor() = default;

auto miral::HideCursor::on_touch(bool enable) -> HideCursor&
{
    self->update([&](auto& s) { s.on_touch = enable; });
    return *this;
}

auto miral::HideCursor::on_keyboard(bool enable) -> HideCursor&
{
    self->update([&](auto& s) { s.on_keyboard = enable; });
    return *this;
}

auto miral::HideCursor::inactivity_timeout(std::optional<std::chrono::milliseconds> timeout) -> HideCursor&
{
    if (timeout && *timeout <= std::chrono::milliseconds::zero())
    {
        mir::log_warning(
            {hide_cursor_tag},
            "HideCursor inactivity timeout must be positive. Ignoring the supplied value ({})...",
            *timeout);
        return *this;
    }

    self->update([&](auto& s) { s.inactivity_timeout = timeout; });
    return *this;
}

auto miral::HideCursor::reveal_threshold(float logical_pixels) -> HideCursor&
{
    if (logical_pixels < 0)
    {
        mir::log_warning(
            {hide_cursor_tag},
            "HideCursor reveal threshold must be non-negative. Ignoring the supplied value ({})...",
            logical_pixels);
        return *this;
    }

    self->update([&](auto& s) { s.reveal_threshold = logical_pixels; });
    return *this;
}

void miral::HideCursor::operator()(mir::Server& server) const
{
    server.add_init_callback(
        [self=self, &server]
        {
            self->update([&](auto& s) { s.policy = server.the_cursor_hiding_policy(); });
        });
}
