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

#include "wayland_rs_server_test.h"

#include <gtest/gtest.h>

#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

namespace mrs = mir::wayland_rs;

using namespace std::chrono_literals;

namespace
{
class WaylandExecutorTest : public mrs::test::RunningWaylandServerTest
{
public:
    auto wayland_executor() -> mrs::WaylandExecutor&
    {
        return static_cast<mrs::WaylandExecutor&>(*executor);
    }

    /// Spawn work on `executor` and wait for it to run, returning the thread it ran on.
    auto thread_work_runs_on() -> std::thread::id
    {
        std::mutex mutex;
        std::condition_variable cv;
        std::optional<std::thread::id> work_thread;

        executor->spawn(
            [&]
            {
                std::lock_guard<std::mutex> lock{mutex};
                work_thread = std::this_thread::get_id();
                cv.notify_one();
            });

        std::unique_lock<std::mutex> lock{mutex};
        if (!cv.wait_for(lock, 5s, [&] { return work_thread.has_value(); }))
            throw std::runtime_error{"Scheduled work was not executed"};
        return *work_thread;
    }
};
}

TEST_F(WaylandExecutorTest, runs_scheduled_work)
{
    std::mutex mutex;
    std::condition_variable cv;
    bool ran{false};

    executor->spawn(
        [&]
        {
            std::lock_guard<std::mutex> lock{mutex};
            ran = true;
            cv.notify_one();
        });

    std::unique_lock<std::mutex> lock{mutex};
    ASSERT_TRUE(cv.wait_for(lock, 5s, [&] { return ran; }))
        << "Scheduled work was not executed";
}

TEST_F(WaylandExecutorTest, runs_multiple_scheduled_work_in_order)
{
    int const num_work = 16;

    std::mutex mutex;
    std::condition_variable cv;
    std::vector<int> order;

    for (int i = 0; i < num_work; ++i)
    {
        executor->spawn(
            [&, i]
            {
                std::lock_guard<std::mutex> lock{mutex};
                order.push_back(i);
                cv.notify_one();
            });
    }

    std::unique_lock<std::mutex> lock{mutex};
    ASSERT_TRUE(cv.wait_for(lock, 5s, [&] { return order.size() == static_cast<size_t>(num_work); }))
        << "Not all scheduled work was executed";

    std::vector<int> expected(num_work);
    for (int i = 0; i < num_work; ++i)
        expected[i] = i;

    EXPECT_EQ(order, expected);
}

TEST_F(WaylandExecutorTest, runs_work_on_event_loop_thread_not_caller)
{
    std::mutex mutex;
    std::condition_variable cv;
    bool ran{false};
    std::thread::id work_thread;

    auto const caller_thread = std::this_thread::get_id();

    executor->spawn(
        [&]
        {
            std::lock_guard<std::mutex> lock{mutex};
            work_thread = std::this_thread::get_id();
            ran = true;
            cv.notify_one();
        });

    std::unique_lock<std::mutex> lock{mutex};
    ASSERT_TRUE(cv.wait_for(lock, 5s, [&] { return ran; }))
        << "Scheduled work was not executed";

    EXPECT_NE(work_thread, caller_thread);
}

TEST_F(WaylandExecutorTest, runs_work_inline_on_its_dispatch_thread)
{
    mrs::WaylandExecutor::DispatchThread const dispatch_thread{wayland_executor()};

    bool ran{false};
    executor->spawn([&] { ran = true; });

    EXPECT_TRUE(ran) << "Work spawned on the dispatch thread was not run before spawn() returned";
}

TEST_F(WaylandExecutorTest, queues_work_spawned_on_the_dispatch_thread_of_another_executor)
{
    mrs::WaylandExecutor other{**server};
    mrs::WaylandExecutor::DispatchThread const dispatch_thread{other};

    EXPECT_NE(thread_work_runs_on(), std::this_thread::get_id());
}

TEST_F(WaylandExecutorTest, dispatch_thread_guard_restores_the_previous_guard)
{
    mrs::WaylandExecutor::DispatchThread const outer{wayland_executor()};
    {
        mrs::WaylandExecutor other{**server};
        mrs::WaylandExecutor::DispatchThread const inner{other};
    }

    bool ran{false};
    executor->spawn([&] { ran = true; });

    EXPECT_TRUE(ran) << "The outer DispatchThread guard was not restored";
}

TEST_F(WaylandExecutorTest, queues_work_once_the_dispatch_thread_guard_is_gone)
{
    {
        mrs::WaylandExecutor::DispatchThread const dispatch_thread{wayland_executor()};
    }

    EXPECT_NE(thread_work_runs_on(), std::this_thread::get_id());
}
