/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 3,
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

#include "src/server/frontend_wayland/surface_registry.h"
#include "src/server/frontend_wayland/wl_seat.h"
#include "src/server/frontend_wayland/wl_seat_listener_list.h"
#include "src/server/frontend_wayland/wl_surface.h"

#include <mir/executor.h>
#include <mir/input/keyboard_observer.h>
#include <mir/test/doubles/mock_input_device_hub.h>
#include <mir/test/doubles/stub_observer_registrar.h>

#include <gmock/gmock.h>

namespace mf = mir::frontend;
namespace mi = mir::input;
namespace mtd = mir::test::doubles;
using namespace testing;

namespace
{
class KeyboardRegistrar : public mtd::StubObserverRegistrar<mi::KeyboardObserver>
{
public:
    void register_interest(std::weak_ptr<mi::KeyboardObserver> const& observer, mir::Executor&) override
    {
        keyboard_observer = observer;
    }

    std::weak_ptr<mi::KeyboardObserver> keyboard_observer;
};

class FocusListener : public mf::WlSeat::FocusListener
{
public:
    MOCK_METHOD(void, focus_on, (mf::WlSurface*), (override));
};

class WlSeatListeners : public Test
{
public:
    std::unique_ptr<wl_display, decltype(&wl_display_destroy)> const display{
        wl_display_create(), &wl_display_destroy};
    std::shared_ptr<KeyboardRegistrar> const registrar = std::make_shared<KeyboardRegistrar>();
    std::shared_ptr<mf::SurfaceRegistry> const surfaces = std::make_shared<mf::SurfaceRegistry>();
    std::shared_ptr<mtd::MockInputDeviceHub> const hub = std::make_shared<NiceMock<mtd::MockInputDeviceHub>>();
};
}

TEST(WlSeatListenerListTest, missing_client_lookup_leaves_the_list_empty)
{
    mf::WlSeatListenerList<int> listeners;
    MockFunction<void(int*)> callback;
    EXPECT_CALL(callback, Call(_)).Times(0);

    ASSERT_TRUE(listeners.empty());
    listeners.for_each(nullptr, callback.AsStdFunction());
    EXPECT_TRUE(listeners.empty());
}

TEST_F(WlSeatListeners, focus_notifications_stop_after_removing_the_listener)
{
    ASSERT_NE(display, nullptr);
    mf::WlSeat seat{display.get(), mir::immediate_executor, {}, hub, registrar, {}, {}, surfaces, {}, {}};
    auto const observer = registrar->keyboard_observer.lock();
    ASSERT_NE(observer, nullptr);

    StrictMock<FocusListener> listener;
    EXPECT_CALL(listener, focus_on(nullptr)).Times(2);
    seat.add_focus_listener(nullptr, &listener);
    observer->keyboard_focus_set({});
    seat.remove_focus_listener(nullptr, &listener);
    observer->keyboard_focus_set({});
}
