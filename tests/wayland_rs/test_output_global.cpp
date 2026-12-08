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
#include "output_global_binder.h"
#include "protocol_error.h"
#include "wayland.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <wayland-client.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace mrs = mir::wayland_rs;

using namespace testing;
using namespace std::chrono_literals;

namespace
{
class TestOutput : public mrs::Output
{
public:
    TestOutput(rust::Box<mrs::OutputMiddleware> instance, uint32_t object_id) :
        Output{nullptr, std::move(instance), object_id}
    {
    }
};

using BindHandler = std::function<std::shared_ptr<mrs::Output>(rust::Box<mrs::OutputMiddleware>, uint32_t)>;

class TestOutputGlobalBinder : public mrs::OutputGlobalBinder
{
public:
    explicit TestOutputGlobalBinder(BindHandler on_bind) :
        on_bind{std::move(on_bind)}
    {
    }

    auto bind(rust::Box<mrs::WaylandClient>, rust::Box<mrs::OutputMiddleware> instance, uint32_t object_id)
        -> std::shared_ptr<mrs::Output> override
    {
        return on_bind(std::move(instance), object_id);
    }

    auto can_view(rust::Box<mrs::WaylandClientId>) -> bool override { return true; }

private:
    BindHandler const on_bind;
};

/// A Wayland client connected to the server under test.
class TestClient
{
public:
    explicit TestClient(std::string const& socket) :
        display{wl_display_connect(socket.c_str())}
    {
        if (!display)
            throw std::runtime_error{"Failed to connect to the Wayland server"};

        static wl_registry_listener const listener{
            [](void* data, wl_registry*, uint32_t name, char const* interface, uint32_t)
            {
                if (std::string{interface} == wl_output_interface.name)
                    *static_cast<std::optional<uint32_t>*>(data) = name;
            },
            [](void*, wl_registry*, uint32_t) {}};

        registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &listener, &output_name);
        roundtrip();
        if (!output_name)
            throw std::runtime_error{"The server did not advertise a wl_output"};
    }

    ~TestClient()
    {
        wl_registry_destroy(registry);
        wl_display_disconnect(display);
    }

    TestClient(TestClient const&) = delete;
    TestClient& operator=(TestClient const&) = delete;

    auto bind_output() -> wl_output*
    {
        return static_cast<wl_output*>(wl_registry_bind(registry, *output_name, &wl_output_interface, 3));
    }

    /// Round-trip with the server, returning false if the connection failed
    /// (as it does when the client is sent a protocol error).
    auto roundtrip() -> bool { return wl_display_roundtrip(display) >= 0; }

    struct ProtocolError
    {
        std::string interface;
        uint32_t object_id;
        uint32_t code;
    };

    auto protocol_error() -> std::optional<ProtocolError>
    {
        if (wl_display_get_error(display) != EPROTO)
            return std::nullopt;

        wl_interface const* interface{nullptr};
        uint32_t object_id{0};
        auto const code = wl_display_get_protocol_error(display, &interface, &object_id);
        return ProtocolError{interface ? interface->name : "", object_id, code};
    }

private:
    wl_display* const display;
    wl_registry* registry{nullptr};
    std::optional<uint32_t> output_name;
};

class OutputGlobalTest : public mrs::test::RunningWaylandServerTest
{
public:
    void TearDown() override
    {
        RunningWaylandServerTest::TearDown();
        output_global.reset();
    }

    /// Advertise a wl_output global whose binds are handled by `on_bind`.
    void create_output_global(BindHandler on_bind)
    {
        std::promise<void> created;
        executor->spawn(
            [&]
            {
                output_global.emplace((*server)->create_output_global(
                    std::make_unique<TestOutputGlobalBinder>(std::move(on_bind))));
                created.set_value();
            });
        if (created.get_future().wait_for(5s) != std::future_status::ready)
            throw std::runtime_error{"Failed to create the wl_output global"};
    }

    std::optional<rust::Box<mrs::OutputGlobal>> output_global;
};

auto make_output(rust::Box<mrs::OutputMiddleware> instance, uint32_t object_id) -> std::shared_ptr<mrs::Output>
{
    return std::make_shared<TestOutput>(std::move(instance), object_id);
}
}

TEST_F(OutputGlobalTest, client_can_bind_the_global)
{
    create_output_global(make_output);
    TestClient client{socket};

    client.bind_output();

    EXPECT_TRUE(client.roundtrip());
}

TEST_F(OutputGlobalTest, protocol_error_thrown_by_bind_is_sent_to_the_client)
{
    uint32_t const code{7};
    create_output_global(
        [&](rust::Box<mrs::OutputMiddleware>, uint32_t object_id) -> std::shared_ptr<mrs::Output>
        {
            throw mrs::ProtocolError{object_id, code, "bind failed"};
        });
    TestClient client{socket};

    auto const output = client.bind_output();

    EXPECT_FALSE(client.roundtrip());
    auto const error = client.protocol_error();
    ASSERT_TRUE(error);
    EXPECT_THAT(error->interface, Eq("wl_output"));
    EXPECT_THAT(error->object_id, Eq(wl_proxy_get_id(reinterpret_cast<wl_proxy*>(output))));
    EXPECT_THAT(error->code, Eq(code));
}

TEST_F(OutputGlobalTest, other_exception_thrown_by_bind_is_sent_as_an_implementation_error)
{
    create_output_global(
        [](rust::Box<mrs::OutputMiddleware>, uint32_t) -> std::shared_ptr<mrs::Output>
        {
            throw std::runtime_error{"bind failed"};
        });
    TestClient client{socket};

    client.bind_output();

    EXPECT_FALSE(client.roundtrip());
    auto const error = client.protocol_error();
    ASSERT_TRUE(error);
    EXPECT_THAT(error->interface, Eq("wl_display"));
    EXPECT_THAT(error->code, Eq(WL_DISPLAY_ERROR_IMPLEMENTATION));
}

TEST_F(OutputGlobalTest, server_keeps_serving_other_clients_after_bind_throws)
{
    create_output_global(
        [](rust::Box<mrs::OutputMiddleware>, uint32_t) -> std::shared_ptr<mrs::Output>
        {
            throw std::runtime_error{"bind failed"};
        });
    TestClient failing_client{socket};
    failing_client.bind_output();
    ASSERT_FALSE(failing_client.roundtrip());

    TestClient other_client{socket};

    EXPECT_TRUE(other_client.roundtrip());
}

TEST_F(OutputGlobalTest, protocol_error_is_sent_to_the_object_of_the_client_that_caused_it)
{
    std::optional<uint32_t> fail_with_error_on;
    create_output_global(
        [&](rust::Box<mrs::OutputMiddleware> instance, uint32_t object_id) -> std::shared_ptr<mrs::Output>
        {
            if (fail_with_error_on)
                throw mrs::ProtocolError{*fail_with_error_on, 7, "bind failed"};
            return make_output(std::move(instance), object_id);
        });
    TestClient client_a{socket};
    TestClient client_b{socket};

    auto const output_a = client_a.bind_output();
    ASSERT_TRUE(client_a.roundtrip());
    auto const output_b = client_b.bind_output();
    ASSERT_TRUE(client_b.roundtrip());
    auto const output_a_id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(output_a));
    ASSERT_THAT(wl_proxy_get_id(reinterpret_cast<wl_proxy*>(output_b)), Eq(output_a_id))
        << "Test precondition: both clients' outputs should have the same protocol id";

    fail_with_error_on = output_a_id;
    client_a.bind_output();

    EXPECT_FALSE(client_a.roundtrip());
    auto const error = client_a.protocol_error();
    ASSERT_TRUE(error);
    EXPECT_THAT(error->object_id, Eq(output_a_id));
    EXPECT_TRUE(client_b.roundtrip());
}

TEST_F(OutputGlobalTest, destroy_listeners_run_when_the_client_destroys_the_resource)
{
    std::shared_ptr<mrs::Output> bound_output;
    std::atomic<bool> destroyed{false};
    create_output_global(
        [&](rust::Box<mrs::OutputMiddleware> instance, uint32_t object_id) -> std::shared_ptr<mrs::Output>
        {
            bound_output = make_output(std::move(instance), object_id);
            bound_output->add_destroy_listener([&] { destroyed = true; });
            return bound_output;
        });
    TestClient client{socket};
    auto const output = client.bind_output();
    ASSERT_TRUE(client.roundtrip());
    ASSERT_FALSE(destroyed);

    wl_output_release(output);
    ASSERT_TRUE(client.roundtrip());

    EXPECT_TRUE(destroyed) << "Destroy listeners should run even while the C++ object is still referenced";
}
