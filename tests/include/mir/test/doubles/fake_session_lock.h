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

#ifndef MIR_TEST_DOUBLES_FAKE_SESSION_LOCK_H
#define MIR_TEST_DOUBLES_FAKE_SESSION_LOCK_H

#include <mir/scene/session_lock.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace mir
{
namespace test
{
namespace doubles
{
/// Synchronously notifies a single registered observer on lock() and unlock()
class FakeSessionLock : public scene::SessionLock
{
public:
    void lock() override
    {
        auto config_observer = observer.lock();
        EXPECT_THAT(config_observer, testing::NotNull());
        config_observer->on_lock();
    }
    void unlock() override
    {
        auto config_observer = observer.lock();
        EXPECT_THAT(config_observer, testing::NotNull());
        config_observer->on_unlock();
    }
    void register_interest(std::weak_ptr<scene::SessionLockObserver> const& o) override
    {
        ASSERT_THAT(observer.lock(), testing::IsNull())
            << "FakeSessionLock does not support multiple observers";
        observer = o;
    }
    void register_interest(std::weak_ptr<scene::SessionLockObserver> const& o, Executor&) override
    {
        register_interest(o);
    }
    void register_early_observer(std::weak_ptr<scene::SessionLockObserver> const& o, Executor&) override
    {
        register_interest(o);
    }
    void unregister_interest(scene::SessionLockObserver const& o) override
    {
        ASSERT_THAT(observer.lock().get(), testing::Eq(&o));
        observer = std::weak_ptr<scene::SessionLockObserver>();
    }
private:
    std::weak_ptr<scene::SessionLockObserver> observer;
};
}
}
}

#endif // MIR_TEST_DOUBLES_FAKE_SESSION_LOCK_H
