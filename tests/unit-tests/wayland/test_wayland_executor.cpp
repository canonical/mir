/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or 3 as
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

#include "src/server/frontend_wayland/wayland_executor.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <wayland-server-core.h>

#include <mir/test/fd_utils.h>

#include <thread>

namespace mt = mir::test;
namespace mf = mir::frontend;

using namespace testing;

MATCHER(FdIsReadable, "")
{
    return mt::fd_is_readable(mir::Fd{mir::IntOwnedFd{arg}});
}

namespace
{
void dispatch_pending(wl_event_loop* loop)
{
    mir::Fd const loop_fd{mir::IntOwnedFd{wl_event_loop_get_fd(loop)}};
    while (mt::fd_is_readable(loop_fd))
    {
        wl_event_loop_dispatch(loop, 0);
    }
}
}

class WaylandExecutorTest : public Test {
public:
    WaylandExecutorTest()
        : the_event_loop{wl_event_loop_create()},
          event_loop_fd{mir::IntOwnedFd{wl_event_loop_get_fd(the_event_loop)}}
    {
    }

    ~WaylandExecutorTest()
    {
        wl_event_loop_destroy(the_event_loop);
    }

    wl_event_loop* const the_event_loop;
    mir::Fd const event_loop_fd;
};

TEST_F(WaylandExecutorTest, spawning_a_task_makes_event_loop_fd_dispatchable)
{
    mf::WaylandExecutor executor{the_event_loop};

    // Drain any initialization work
    while (mt::fd_is_readable(event_loop_fd))
    {
        wl_event_loop_dispatch(the_event_loop, 0);
        wl_event_loop_dispatch_idle(the_event_loop);
    }

    EXPECT_THAT(event_loop_fd, Not(FdIsReadable()));

    executor.spawn([](){});

    EXPECT_THAT(event_loop_fd, FdIsReadable());
}

TEST_F(WaylandExecutorTest, dispatching_the_event_loop_dispatches_spawned_task)
{
    using namespace std::literals::chrono_literals;

    mf::WaylandExecutor executor{the_event_loop};

    bool executed{false};
    executor.spawn([&executed]() { executed = true; });

    while (mt::fd_is_readable(event_loop_fd))
    {
        wl_event_loop_dispatch(the_event_loop, 0);
        wl_event_loop_dispatch_idle(the_event_loop);
    }

    EXPECT_TRUE(executed);
}

TEST_F(WaylandExecutorTest, can_spawn_more_tasks_from_a_task)
{
    using namespace std::literals::chrono_literals;

    mf::WaylandExecutor executor{the_event_loop};

    bool inner_executed{false};
    executor.spawn(
        [&executor, &inner_executed]()
        {
            executor.spawn([&inner_executed]() { inner_executed = true; });
        });

    while (mt::fd_is_readable(event_loop_fd))
    {
        wl_event_loop_dispatch(the_event_loop, 0);
    }

    EXPECT_TRUE(inner_executed);
}

TEST_F(WaylandExecutorTest, can_destroy_exectuor_from_spawned_task)
{
    using namespace std::literals::chrono_literals;

    auto executor = new mf::WaylandExecutor{the_event_loop};

    bool executed{false};
    executor->spawn(
        [executor, &executed]()
        {
            executed = true;
            delete executor;
        });

    while (mt::fd_is_readable(event_loop_fd))
    {
        wl_event_loop_dispatch(the_event_loop, 0);
    }

    EXPECT_TRUE(executed);
}

TEST_F(WaylandExecutorTest, spawning_is_threadsafe)
{
    using namespace std::literals::chrono_literals;

    auto executor = std::make_shared<mf::WaylandExecutor>(the_event_loop);

    int const thread_count{100};
    int counter{0};
    std::vector<std::jthread> threads;

    // Spawn the threads from the wayland loop, to ensure it's started…
    executor->spawn(
        [executor, &threads, &counter]()
        {
            for (auto i = 0u ; i < thread_count ; ++i)
            {
                threads.emplace_back(
                    std::jthread{
                        [executor, &counter]()
                        {
                            // These calls should all be serialised onto the wayland loop,
                            // so no need for atomics or mutexes…
                            executor->spawn([&counter]() { ++counter; });
                        }});
            }
        });

    while (mt::fd_becomes_readable(event_loop_fd, 1s))
    {
        wl_event_loop_dispatch(the_event_loop, 0);
    }

    EXPECT_THAT(counter, Eq(thread_count));
}

TEST_F(WaylandExecutorTest, task_spawned_from_another_executors_loop_is_run_on_its_own_loop)
{
    mf::WaylandExecutor executor{the_event_loop};
    dispatch_pending(the_event_loop);

    std::thread::id executed_on;
    std::jthread{
        [&executor, &executed_on]()
        {
            auto const other_loop = wl_event_loop_create();
            {
                mf::WaylandExecutor other_executor{other_loop};
                other_executor.spawn(
                    [&executor, &executed_on]()
                    {
                        executor.spawn([&executed_on]() { executed_on = std::this_thread::get_id(); });
                    });
                dispatch_pending(other_loop);
            }
            wl_event_loop_destroy(other_loop);
        }}.join();

    EXPECT_THAT(executed_on, Eq(std::thread::id{}));

    dispatch_pending(the_event_loop);

    EXPECT_THAT(executed_on, Eq(std::this_thread::get_id()));
}

TEST_F(WaylandExecutorTest, task_spawned_from_loop_thread_is_dropped_after_loop_is_destroyed_on_another_thread)
{
    auto const loop = wl_event_loop_create();
    mf::WaylandExecutor executor{loop};
    dispatch_pending(loop);

    std::jthread{[loop]() { wl_event_loop_destroy(loop); }}.join();

    bool executed{false};
    executor.spawn([&executed]() { executed = true; });

    EXPECT_FALSE(executed);
}

TEST_F(WaylandExecutorTest, task_spawned_from_new_thread_after_loop_thread_exits_is_not_run_on_that_thread)
{
    mf::WaylandExecutor executor{the_event_loop};
    std::jthread{[this]() { dispatch_pending(the_event_loop); }}.join();

    // The new thread is likely to be given the std::thread::id of the one that just exited
    bool executed{false};
    std::jthread{[&executor, &executed]() { executor.spawn([&executed]() { executed = true; }); }}.join();

    EXPECT_FALSE(executed);

    dispatch_pending(the_event_loop);

    EXPECT_TRUE(executed);
}

TEST_F(WaylandExecutorTest, task_spawned_from_loop_is_run_immediately_after_loop_moves_to_another_thread)
{
    mf::WaylandExecutor executor{the_event_loop};
    std::jthread{[this]() { dispatch_pending(the_event_loop); }}.join();

    bool executed_immediately{false};
    executor.spawn(
        [&executor, &executed_immediately]()
        {
            bool executed{false};
            executor.spawn([&executed]() { executed = true; });
            executed_immediately = executed;
        });
    dispatch_pending(the_event_loop);

    EXPECT_TRUE(executed_immediately);
}
