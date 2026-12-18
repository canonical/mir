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

#ifndef MIR_SHELL_DECORATION_BASIC_MANAGER_H_
#define MIR_SHELL_DECORATION_BASIC_MANAGER_H_

#include "manager.h"

#include <mir/observer_registrar.h>

#include <functional>
#include <unordered_map>
#include <mutex>

namespace mir::graphics { class DisplayConfigurationObserver; }

namespace mir
{
class Executor;
namespace graphics
{
class GraphicBufferAllocator;
}
namespace shell
{
class Shell;
namespace decoration
{
class Decoration;
class DecorationStrategy;
class DisplayConfigurationListener;

/// Facilitates decorating windows with Mir's built-in server size decorations
class BasicManager :
    public Manager
{
public:
    using DecorationBuilder = std::function<std::unique_ptr<Decoration>(
        std::shared_ptr<DecorationStrategy> const& decoration_strategy,
        std::shared_ptr<shell::Shell> const& shell,
        std::shared_ptr<scene::Surface> const& surface)>;

    BasicManager(
        std::shared_ptr<DecorationStrategy> const& decoration_strategy,
        mir::ObserverRegistrar<mir::graphics::DisplayConfigurationObserver>& display_configuration_observers,
        DecorationBuilder&& decoration_builder);
    ~BasicManager();

    void init(std::weak_ptr<shell::Shell> const& shell) override;
    void decorate(std::shared_ptr<scene::Surface> const& surface) override;
    void undecorate(std::shared_ptr<scene::Surface> const& surface) override;
    void undecorate_all() override;
    void redecorate_all() override;
    auto is_decorated(std::shared_ptr<scene::Surface> const& surface) -> bool override;
    auto compute_size_with_decorations(geometry::Size content_size, MirWindowType type,
        MirWindowState state) -> geometry::Size override;

private:
    std::shared_ptr<DecorationStrategy> const decoration_strategy;
    DecorationBuilder const decoration_builder;
    std::shared_ptr<DisplayConfigurationListener> const display_config_monitor;
    std::weak_ptr<shell::Shell> shell;

    struct BuildToken {};

    struct DecoratedSurface
    {
        std::weak_ptr<scene::Surface> surface;
        std::unique_ptr<Decoration> decoration;
        std::shared_ptr<BuildToken> building;
        bool restyle_pending{false};
    };

    std::mutex mutex;
    std::unordered_map<scene::Surface*, DecoratedSurface> decorations;
    float scale{1.0f};

    void build_decoration(
        std::shared_ptr<scene::Surface> const& surface,
        std::shared_ptr<shell::Shell> const& locked_shell,
        std::shared_ptr<BuildToken> const& token);
    void set_scale(float new_scale);
};
}
}
}

#endif // MIR_SHELL_DECORATION_BASIC_MANAGER_H_
