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
#ifndef MIR_FRONTEND_WL_SEAT_LISTENER_LIST_H
#define MIR_FRONTEND_WL_SEAT_LISTENER_LIST_H

#include <algorithm>
#include <functional>
#include <unordered_map>
#include <vector>

namespace mir::wayland
{
class Client;
}

namespace mir::frontend
{
template<class T>
class WlSeatListenerList
{
public:
    WlSeatListenerList() = default;

    WlSeatListenerList(WlSeatListenerList&&) = delete;
    WlSeatListenerList(WlSeatListenerList const&) = delete;
    WlSeatListenerList& operator=(WlSeatListenerList const&) = delete;

    void register_listener(wayland::Client* client, T* listener)
    {
        listeners[client].push_back(listener);
    }

    void unregister_listener(wayland::Client* client, T const* listener)
    {
        std::vector<T*>& client_listeners = listeners[client];
        client_listeners.erase(
            std::remove(
                client_listeners.begin(),
                client_listeners.end(),
                listener),
            client_listeners.end());
        if (client_listeners.size() == 0)
            listeners.erase(client);
    }

    void for_each(wayland::Client* client, std::function<void(T*)> const& func) const
    {
        auto const client_listeners = listeners.find(client);
        if (client_listeners == listeners.end())
            return;

        for (auto listener : client_listeners->second)
            func(listener);
    }

    auto empty() const -> bool { return listeners.empty(); }

private:
    std::unordered_map<void*, std::vector<T*>> listeners;
};
}

#endif // MIR_FRONTEND_WL_SEAT_LISTENER_LIST_H
