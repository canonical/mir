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

#include "display_configuration_observer_multiplexer.h"

namespace mg = mir::graphics;
namespace ms = mir::scene;

mg::DisplayConfigurationObserverMultiplexer::DisplayConfigurationObserverMultiplexer(
    std::shared_ptr<Executor> const& default_executor)
    : ObserverMultiplexer(*default_executor),
      executor{default_executor}
{
}

void mg::DisplayConfigurationObserverMultiplexer::register_interest(
    std::weak_ptr<DisplayConfigurationObserver> const& observer,
    Executor& executor)
{
    std::shared_ptr<DisplayConfiguration const> config_to_send;
    {
        std::lock_guard lock{mutex};
        ObserverMultiplexer::register_interest(observer, executor);
        if (observer.lock() && current_config)
            config_to_send = current_config;
    }

    // Do not hold mutex across observer callbacks: re-entrant registration
    // from an immediate executor would otherwise deadlock.
    auto const shared = observer.lock();
    if (shared && config_to_send)
    {
        for_single_observer(
            *shared,
            &mg::DisplayConfigurationObserver::initial_configuration,
            config_to_send);
    }
}

void mg::DisplayConfigurationObserverMultiplexer::register_early_observer(
    std::weak_ptr<DisplayConfigurationObserver> const& observer,
    Executor& executor)
{
    std::shared_ptr<DisplayConfiguration const> config_to_send;
    {
        std::lock_guard lock{mutex};
        ObserverMultiplexer::register_early_observer(observer, executor);
        if (observer.lock() && current_config)
            config_to_send = current_config;
    }

    auto const shared = observer.lock();
    if (shared && config_to_send)
    {
        for_single_observer(
            *shared,
            &mg::DisplayConfigurationObserver::initial_configuration,
            config_to_send);
    }
}

void mg::DisplayConfigurationObserverMultiplexer::initial_configuration(
    std::shared_ptr<mg::DisplayConfiguration const> const& config)
{
    auto const snapshot = [this, &config]
    {
        std::lock_guard lock{mutex};
        current_config = config;
        return observers_snapshot();
    }();

    for_each_in_snapshot(
        snapshot,
        &mg::DisplayConfigurationObserver::initial_configuration,
        config);
}

void mg::DisplayConfigurationObserverMultiplexer::configuration_applied(
    std::shared_ptr<mg::DisplayConfiguration const> const& config)
{
    auto const snapshot = [this, &config]
    {
        std::lock_guard lock{mutex};
        current_config = config;
        return observers_snapshot();
    }();

    for_each_in_snapshot(
        snapshot,
        &mg::DisplayConfigurationObserver::configuration_applied,
        config);
}

void mg::DisplayConfigurationObserverMultiplexer::base_configuration_updated(
    std::shared_ptr<DisplayConfiguration const> const& base_config)
{
    for_each_observer(&mg::DisplayConfigurationObserver::base_configuration_updated, base_config);
}

void mg::DisplayConfigurationObserverMultiplexer::session_configuration_applied(
    std::shared_ptr<ms::Session> const& session,
    std::shared_ptr<DisplayConfiguration> const& config)
{
    for_each_observer(&mg::DisplayConfigurationObserver::session_configuration_applied, session, config);
}

void mg::DisplayConfigurationObserverMultiplexer::session_configuration_removed(
    std::shared_ptr<ms::Session> const& session)
{
    for_each_observer(&mg::DisplayConfigurationObserver::session_configuration_removed, session);
}

void mg::DisplayConfigurationObserverMultiplexer::configuration_failed(
    std::shared_ptr<mg::DisplayConfiguration const> const& attempted,
    std::exception const& error)
{
    for_each_observer(&mg::DisplayConfigurationObserver::configuration_failed, attempted, error);
}

void mg::DisplayConfigurationObserverMultiplexer::catastrophic_configuration_error(
    std::shared_ptr<mg::DisplayConfiguration const> const& failed_fallback,
    std::exception const& error)
{
    for_each_observer(&mg::DisplayConfigurationObserver::catastrophic_configuration_error, failed_fallback, error);
}

void mg::DisplayConfigurationObserverMultiplexer::configuration_updated_for_session(
    std::shared_ptr<scene::Session> const& session,
    std::shared_ptr<DisplayConfiguration const> const& config)
{
    for_each_observer(&mg::DisplayConfigurationObserver::configuration_updated_for_session, session, config);
}
