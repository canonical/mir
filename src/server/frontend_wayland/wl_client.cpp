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

#include "wl_client.h"
#include "std_layout_uptr.h"

#include <mir/frontend/session_authorizer.h>
#include <mir/frontend/session_credentials.h>
#include <mir/shell/shell.h>
#include <mir/scene/session.h>
#include <mir/fatal.h>
#include <mir/log.h>

#include <wayland-server-core.h>

#include <exception>
#include <new>
#include <sys/socket.h>

namespace mf = mir::frontend;
namespace msh = mir::shell;

namespace
{
static const int max_serial_event_pairs = 100;

/// The context required for creating new WlClient's from wl_client*s
struct ConstructionCtx
{
    ConstructionCtx(
        std::shared_ptr<msh::Shell> const& shell,
        std::shared_ptr<mf::SessionAuthorizer> const& session_authorizer,
        std::function<void(mf::WlClient&)>&& client_created_callback,
        std::function<void(int)>&& client_rejected_callback)
        : shell{shell},
          session_authorizer{session_authorizer},
          client_created_callback{std::make_unique<std::function<void(mf::WlClient&)>>(std::move(client_created_callback))},
          client_rejected_callback{std::make_unique<std::function<void(int)>>(std::move(client_rejected_callback))}
    {
    }

    wl_listener client_construction_listener;
    wl_listener display_destruction_listener;
    std::shared_ptr<msh::Shell> const shell;
    std::shared_ptr<mf::SessionAuthorizer> const session_authorizer;
    /// Needs to be a pointer so std::is_standard_layout passes
    mir::StdLayoutUPtr<std::function<void(mf::WlClient&)>> const client_created_callback;
    mir::StdLayoutUPtr<std::function<void(int)>> const client_rejected_callback;
};

static_assert(
    std::is_standard_layout<ConstructionCtx>::value,
    "ConstructionCtx must be standard layout for wl_container_of to be defined behaviour.");

/// Intermediary between the wl_client* and WlClient
struct ClientCtx
{
    mf::WlClient* const client;
    wl_listener destroy_listener;
};

static_assert(
    std::is_standard_layout<ClientCtx>::value,
    "ClientCtx must be standard layout for wl_container_of to be defined behaviour");

struct DeferredClientDestruction
{
    wl_listener destroy_listener{};
    wl_event_source* idle_source{};
    wl_client* client;
};

void destroy_rejected_client(wl_client* client)
{
    // libwayland returns the client after notifying creation listeners.
    // Keep it alive for all listeners and until wl_client_create() has returned.
    auto pending = std::unique_ptr<DeferredClientDestruction>{
        new (std::nothrow) DeferredClientDestruction{.client = client}};
    if (pending)
    {
        auto const loop = wl_display_get_event_loop(wl_client_get_display(client));
        pending->idle_source = wl_event_loop_add_idle(
            loop,
            [](void* data)
            {
                auto const pending = static_cast<DeferredClientDestruction*>(data);
                pending->idle_source = nullptr;
                wl_client_destroy(pending->client);
            },
            pending.get());
        if (pending->idle_source)
        {
            pending->destroy_listener.notify = [](wl_listener* listener, void*)
            {
                DeferredClientDestruction* pending;
                pending = wl_container_of(listener, pending, destroy_listener);
                if (pending->idle_source)
                    wl_event_source_remove(pending->idle_source);
                delete pending;
            };
            wl_client_add_destroy_listener(client, &pending->destroy_listener);
            pending.release();
            return;
        }
    }

    // An idle source could not be allocated. Let libwayland handle the closed connection.
    shutdown(wl_client_get_fd(client), SHUT_RDWR);
}

void cleanup_construction_ctx(wl_listener* listener, void*)
{
    ConstructionCtx* construction_context;
    construction_context = wl_container_of(listener, construction_context, display_destruction_listener);
    delete construction_context;
}
}

void mf::WlClient::setup_new_client_handler(
    wl_display* display,
    std::shared_ptr<shell::Shell> const& shell,
    std::shared_ptr<SessionAuthorizer> const& session_authorizer,
    std::function<void(WlClient&)>&& client_created_callback,
    std::function<void(int)>&& client_rejected_callback)
{
    auto context = new ConstructionCtx{
        shell,
        session_authorizer,
        std::move(client_created_callback),
        std::move(client_rejected_callback)};

    context->client_construction_listener.notify = &handle_client_created;
    wl_display_add_client_created_listener(display, &context->client_construction_listener);

    // This handles deleting the ConstructionCtx we just created when the display is destoryed
    context->display_destruction_listener.notify = &cleanup_construction_ctx;
    wl_display_add_destroy_listener(display, &context->display_destruction_listener);
}

mf::WlClient::~WlClient()
{
    if (session)
    {
        try
        {
            shell->close_session(session);
        }
        catch (...)
        {
            mir::log(
                mir::logging::Severity::error, MIR_LOG_COMPONENT, std::current_exception(),
                "Failed to close Wayland client session");
        }
    }
    unregister_client(client);
}

auto mf::WlClient::next_serial(std::shared_ptr<MirEvent const> event) -> uint32_t
{
    auto const serial = wl_display_next_serial(display);
    serial_event_pairs.push_front({serial, event});
    while (serial_event_pairs.size() > max_serial_event_pairs)
    {
        serial_event_pairs.pop_back();
    }
    return serial;
}

auto mf::WlClient::event_for(uint32_t serial) -> std::optional<std::shared_ptr<MirEvent const>>
{
    for (auto const& pair : serial_event_pairs)
    {
        if (pair.first == serial)
        {
            return pair.second;
        }
    }
    return std::nullopt;
}

mf::WlClient::WlClient(wl_client* client, msh::Shell* shell)
    : shell{shell},
      client{client},
      display{wl_client_get_display(client)}
{
}

void mf::WlClient::handle_client_created(wl_listener* listener, void* data)
{
    auto client = reinterpret_cast<wl_client*>(data);

    ConstructionCtx* construction_context;
    construction_context = wl_container_of(listener, construction_context, client_construction_listener);

    std::shared_ptr<WlClient> accepted;
    try
    {
        Fd const client_sock{IntOwnedFd{wl_client_get_fd(client)}};
        SessionCredentials creds{client_sock};
        if (construction_context->session_authorizer->connection_is_allowed(creds))
        {
            // Allocate the client and listener before opening a session that needs cleanup.
            auto shared = std::shared_ptr<WlClient>{
                new WlClient{client, construction_context->shell.get()}};
            auto client_context = std::make_unique<ClientCtx>(shared.get(), wl_listener{});
            shared->session = construction_context->shell->open_session(std::move(creds), client_sock, "");
            register_client(client, shared);

            client_context->destroy_listener.notify = &handle_client_destroyed;
            wl_client_add_destroy_listener(client, &client_context->destroy_listener);
            client_context.release();
            shared->owned_self = shared;
            accepted = std::move(shared);
        }
    }
    catch (...)
    {
        // Keep exceptions inside the listener so wl_client_create() can return with FD ownership intact.
        mir::log(
            mir::logging::Severity::error, MIR_LOG_COMPONENT, std::current_exception(),
            "Failed to initialize Wayland client");
    }

    if (!accepted)
        destroy_rejected_client(client);

    try
    {
        if (accepted)
            (*construction_context->client_created_callback)(*accepted);
        else
            (*construction_context->client_rejected_callback)(wl_client_get_fd(client));
    }
    catch (...)
    {
        mir::log(
            mir::logging::Severity::error, MIR_LOG_COMPONENT, std::current_exception(),
            "Failed to notify Wayland client creation handler");
    }
}

auto mf::WlClient::has_session(wl_client* client) -> bool
{
    return client && wl_client_get_destroy_listener(client, &handle_client_destroyed);
}

void mf::WlClient::handle_client_destroyed(wl_listener* listener, void* /*data*/)
{
    ClientCtx* ctx = wl_container_of(listener, ctx, destroy_listener);
    ctx->client->owned_self.reset();
    delete ctx;
}
