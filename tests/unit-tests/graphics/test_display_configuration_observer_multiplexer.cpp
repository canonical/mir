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

#include "src/server/graphics/display_configuration_observer_multiplexer.h"

#include <mir/graphics/null_display_configuration_observer.h>
#include <mir/test/doubles/stub_display_configuration.h>
#include <mir/executor.h>

#include <gtest/gtest.h>

#include <future>
#include <mutex>
#include <condition_variable>

namespace mg = mir::graphics;
namespace mtd = mir::test::doubles;

namespace
{
struct CountingObserver : mg::NullDisplayConfigurationObserver
{
    int initial = 0;
    int applied = 0;

    void initial_configuration(std::shared_ptr<mg::DisplayConfiguration const> const&) override
    {
        ++initial;
    }

    void configuration_applied(std::shared_ptr<mg::DisplayConfiguration const> const&) override
    {
        ++applied;
    }
};

struct BlockingExecutor : mir::Executor
{
    std::mutex m;
    std::condition_variable cv;
    bool entered = false;
    bool release = false;

    void spawn(std::function<void()>&& work) override
    {
        {
            std::unique_lock lk{m};
            entered = true;
            cv.notify_all();
            cv.wait(lk, [&] { return release; });
        }
        work();
    }

    void wait_entered()
    {
        std::unique_lock lk{m};
        cv.wait(lk, [&] { return entered; });
    }

    void do_release()
    {
        std::lock_guard lk{m};
        release = true;
        cv.notify_all();
    }

    void reset_gate()
    {
        std::lock_guard lk{m};
        entered = false;
        release = false;
    }
};

struct RegisteringObserver : CountingObserver
{
    mg::DisplayConfigurationObserverMultiplexer* mux = nullptr;
    std::shared_ptr<CountingObserver> fresh;
    bool early = false;

    void configuration_applied(std::shared_ptr<mg::DisplayConfiguration const> const&) override
    {
        ++applied;
        if (!mux || !fresh)
            return;
        if (early)
            mux->register_early_observer(fresh, mir::immediate_executor);
        else
            mux->register_interest(fresh, mir::immediate_executor);
    }
};
}

TEST(DisplayConfigurationObserverMultiplexer, late_registration_during_apply_receives_initial_configuration)
{
    std::shared_ptr<mir::Executor> executor{&mir::immediate_executor, [](mir::Executor*) {}};
    mg::DisplayConfigurationObserverMultiplexer mux{executor};

    BlockingExecutor blocking;
    auto existing = std::make_shared<CountingObserver>();
    mux.register_interest(existing, blocking);

    auto config = std::make_shared<mtd::StubDisplayConfig>(1);
    // BlockingExecutor waits inside spawn(), so the caller cannot release it.
    auto initial = std::async(std::launch::async, [&] { mux.initial_configuration(config); });
    blocking.wait_entered();
    blocking.do_release();
    initial.wait();
    blocking.reset_gate();

    auto applied = std::async(std::launch::async, [&] { mux.configuration_applied(config); });
    blocking.wait_entered();

    auto fresh = std::make_shared<CountingObserver>();
    mux.register_interest(fresh, mir::immediate_executor);
    EXPECT_EQ(fresh->initial, 1);

    blocking.do_release();
    applied.wait();
    EXPECT_EQ(fresh->applied, 0);
}

TEST(DisplayConfigurationObserverMultiplexer, reentrant_registration_during_apply_receives_initial_configuration)
{
    std::shared_ptr<mir::Executor> executor{&mir::immediate_executor, [](mir::Executor*) {}};
    mg::DisplayConfigurationObserverMultiplexer mux{executor};

    auto existing = std::make_shared<RegisteringObserver>();
    mux.register_interest(existing, mir::immediate_executor);

    auto config = std::make_shared<mtd::StubDisplayConfig>(1);
    mux.initial_configuration(config);

    auto fresh = std::make_shared<CountingObserver>();
    existing->mux = &mux;
    existing->fresh = fresh;

    mux.configuration_applied(config);

    EXPECT_EQ(fresh->initial, 1);
    EXPECT_EQ(fresh->applied, 0);
}

TEST(DisplayConfigurationObserverMultiplexer, early_registration_during_apply_receives_initial_configuration)
{
    std::shared_ptr<mir::Executor> executor{&mir::immediate_executor, [](mir::Executor*) {}};
    mg::DisplayConfigurationObserverMultiplexer mux{executor};

    auto existing = std::make_shared<RegisteringObserver>();
    mux.register_interest(existing, mir::immediate_executor);

    auto config = std::make_shared<mtd::StubDisplayConfig>(1);
    mux.initial_configuration(config);

    auto fresh = std::make_shared<CountingObserver>();
    existing->mux = &mux;
    existing->fresh = fresh;
    existing->early = true;

    mux.configuration_applied(config);

    EXPECT_EQ(fresh->initial, 1);
    EXPECT_EQ(fresh->applied, 0);
}

TEST(DisplayConfigurationObserverMultiplexer, concurrent_registration_and_apply_notifies_exactly_once)
{
    std::shared_ptr<mir::Executor> executor{&mir::immediate_executor, [](mir::Executor*) {}};

    for (int i = 0; i < 20000; ++i)
    {
        mg::DisplayConfigurationObserverMultiplexer mux{executor};
        auto observer = std::make_shared<CountingObserver>();
        auto config = std::make_shared<mtd::StubDisplayConfig>(1);

        auto applied = std::async(std::launch::async, [&] { mux.configuration_applied(config); });
        auto registered = std::async(std::launch::async, [&]
            {
                mux.register_interest(observer, mir::immediate_executor);
            });

        applied.wait();
        registered.wait();

        ASSERT_EQ(observer->initial + observer->applied, 1) << "round " << i;
    }
}

TEST(DisplayConfigurationObserverMultiplexer, concurrent_registration_and_initial_notifies_exactly_once)
{
    std::shared_ptr<mir::Executor> executor{&mir::immediate_executor, [](mir::Executor*) {}};

    for (int i = 0; i < 20000; ++i)
    {
        mg::DisplayConfigurationObserverMultiplexer mux{executor};
        auto observer = std::make_shared<CountingObserver>();
        auto config = std::make_shared<mtd::StubDisplayConfig>(1);

        auto initial = std::async(std::launch::async, [&] { mux.initial_configuration(config); });
        auto registered = std::async(std::launch::async, [&]
            {
                mux.register_interest(observer, mir::immediate_executor);
            });

        initial.wait();
        registered.wait();

        ASSERT_EQ(observer->initial, 1) << "round " << i;
        ASSERT_EQ(observer->applied, 0) << "round " << i;
    }
}
