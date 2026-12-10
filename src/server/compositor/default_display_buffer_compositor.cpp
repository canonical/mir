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

#include "default_display_buffer_compositor.h"

#include <mir/compositor/compositor_report.h>
#include <mir/compositor/scene.h>
#include <mir/compositor/scene_element.h>
#include <mir/graphics/dmabuf_buffer.h>
#include <mir/graphics/renderable.h>
#include <mir/graphics/display_sink.h>
#include <mir/graphics/buffer.h>
#include <mir/graphics/output_filter.h>
#include <mir/graphics/platform.h>
#include <mir/graphics/rendering_providers.h>
#include <mir/compositor/buffer_stream.h>
#include <mir/renderer/renderer.h>
#include "occlusion.h"
#include <cstdlib>
#include <memory>
#include <string_view>

#define MIR_LOG_COMPONENT "compositor"
#include <mir/log.h>

namespace mc = mir::compositor;
namespace mg = mir::graphics;
namespace geom = mir::geometry;

namespace
{
auto direct_presentation_allowed(MirOutputFilter filter, glm::mat2 const& transform) -> bool
{
    return filter == mir_output_filter_none && transform == glm::mat2{1};
}

auto import_display_elements(
    mg::RenderableList const& renderable_list,
    mg::RenderingProvider::FramebufferProvider& fb_provider) -> std::vector<mg::DisplayElement>
{
    std::vector<mg::DisplayElement> framebuffers;
    framebuffers.reserve(renderable_list.size());

    for (auto const& renderable : renderable_list)
    {
        auto fb = fb_provider.buffer_to_framebuffer(renderable->buffer());
        if (!fb)
        {
            break;
        }
        geom::Rectangle clipped_dest;
        if (renderable->clip_area())
        {
            clipped_dest = intersection_of(renderable->screen_position(), *renderable->clip_area());
        }
        else
        {
            clipped_dest = renderable->screen_position();
        }
        geom::SizeF const source_size{
            clipped_dest.size.width.as_value(),
            clipped_dest.size.height.as_value()};
        geom::PointF const source_origin{
            clipped_dest.top_left.x.as_value() - renderable->screen_position().top_left.x.as_value(),
            clipped_dest.top_left.y.as_value() - renderable->screen_position().top_left.y.as_value()
        };

        framebuffers.emplace_back(mg::DisplayElement{
            renderable->screen_position(),
            geom::RectangleF{source_origin, source_size},
            std::move(fb)
        });
    }

    return framebuffers;
}

bool try_bypass(
    mg::RenderableList const& renderable_list,
    mg::RenderingProvider::FramebufferProvider& fb_provider,
    mg::DisplaySink& display_sink,
    geom::Rectangle const& view_area)
{
    // Only an empty scene or a single fullscreen renderable can bypass composition;
    // multi-renderable and non-fullscreen scenes fall through to try_present_mixed().
    if (renderable_list.size() > 1 ||
        (!renderable_list.empty() && renderable_list.front()->screen_position() != view_area))
        return false;

    auto const display_elements = import_display_elements(renderable_list, fb_provider);
    if (display_elements.size() != renderable_list.size())
        return false;
    return display_sink.overlay(display_elements);
}

/// Expects the renderer to be configured for this output already
bool try_present_mixed(
    mg::RenderableList const& renderable_list,
    mg::RenderingProvider::FramebufferProvider& fb_provider,
    mg::DisplaySink& display_sink,
    geom::Rectangle const& view_area,
    mir::renderer::Renderer const& renderer)
{
    auto const fallback = [](char const* reason)
    {
        mir::log_debug("%s; compositing the full scene", reason);
        return false;
    };

    auto const stacking = display_sink.plan_presentation(renderable_list);
    if (!stacking)
        return fallback("No mixed presentation plan");

    auto const has_two_layers = stacking->layers.size() == 2;
    auto const* const composited = has_two_layers ? std::get_if<mg::CompositingLayer>(&stacking->layers[0]) : nullptr;
    auto const* const direct = has_two_layers ? std::get_if<mg::DirectLayer>(&stacking->layers[1]) : nullptr;
    if (!composited || !direct || !direct->renderable)
        return fallback("Malformed mixed presentation plan");

    // Import the direct layer first, so an import failure does not waste a render.
    auto direct_elements = import_display_elements({direct->renderable}, fb_provider);
    if (direct_elements.empty())
        return fallback("Failed to import the direct layer");

    mg::DisplayElement primary_element{
        view_area,
        geom::RectangleF{{0, 0}, geom::SizeF{view_area.size}},
        renderer.render(composited->renderables)};

    if (!display_sink.overlay({std::move(primary_element), std::move(direct_elements.front())}))
        return fallback("Mixed presentation rejected");
    return true;
}
}


mc::DefaultDisplayBufferCompositor::DefaultDisplayBufferCompositor(
    mg::DisplaySink& display_sink,
    std::unique_ptr<mg::RenderingProvider::FramebufferProvider> fb_provider,
    std::shared_ptr<mir::renderer::Renderer> const& renderer,
    std::shared_ptr<mir::graphics::OutputFilter> const& output_filter,
    std::shared_ptr<CompositorReport> const& report) :
    display_sink(display_sink),
    renderer(renderer),
    output_filter(output_filter),
    fb_provider{std::move(fb_provider)},
    report(report),
    overlay_composition_enabled{
        [] {
            auto const env_value = std::getenv("MIR_ENABLE_OVERLAY_COMPOSITION");
            return env_value && env_value[0] != '\0' && std::string_view{env_value} != "0";
        }()}
{
}

auto mc::DefaultDisplayBufferCompositor::composite(mc::SceneElementSequence&& scene_elements, CompositionMode mode)
    -> std::pair<bool, ContentStatus>
{
    if (scene_elements.size() == 0 && !completed_first_render)
        return {false, ContentStatus::LatestContentComposited};

    completed_first_render = true;
    report->began_frame(this);

    auto const& view_area = display_sink.view_area();
    auto [occluded_elements, visible_elements] = mc::split_occluded_and_visible(std::move(scene_elements), view_area);

    for (auto const& element : occluded_elements)
        element->occluded();

    mg::RenderableList renderable_list;
    renderable_list.reserve(visible_elements.size());
    auto content_status = ContentStatus::LatestContentComposited;
    for (auto const& element : visible_elements)
    {
        if (element->state() == SceneElement::SceneElementState::NewerBufferAvailable)
            content_status = ContentStatus::HasPendingContent;
        element->rendered();
        renderable_list.push_back(element->renderable());
    }

    /*
     * Note: Buffer lifetimes are ensured by the two objects holding
     *       references to them; visible_elements and renderable_list.
     *       So no buffer is going to be released back to the client till
     *       both of those containers get destroyed (end of the function).
     *       Actually, there's a third reference held by the texture cache
     *       in GLRenderer, but that gets released earlier in render().
     */
    visible_elements.clear();  // Those in use are still in renderable_list

    auto const filter = output_filter->filter();
    auto const transform = display_sink.transformation();
    if (mode == CompositionMode::recovery)
        mir::log_debug("Recovery composition mode; skipping direct and mixed presentation");

    bool const direct_allowed = mode == CompositionMode::normal && direct_presentation_allowed(filter, transform);
    if (direct_allowed && try_bypass(renderable_list, *fb_provider, display_sink, view_area))
    {
        report->renderables_in_frame(this, renderable_list);
        renderer->suspend();
    }
    else
    {
        renderer->set_output_transform(transform);
        renderer->set_viewport(view_area);
        renderer->set_output_filter(filter);

        bool const presented_mixed = direct_allowed &&
            !renderable_list.empty() &&
            overlay_composition_enabled &&
            try_present_mixed(renderable_list, *fb_provider, display_sink, view_area, *renderer);
        if (!presented_mixed)
        {
            display_sink.set_next_image(renderer->render(renderable_list));
        }

        report->renderables_in_frame(this, renderable_list);
        report->rendered_frame(this);

        /*
         * This is used for the 'early release' optimization to release buffers
         * we did use back to clients before starting on the potentially slow
         * post() call.
         * FIXME: This clear() call is blocking a little because we drive IPC
         *        here (LP: #1395421). However if the early release
         *        optimization is disabled or absent (LP: #1561418) then this
         *        clear() doesn't contribute anything. In that case the
         *        problematic IPC (LP: #1395421) will instead occur in buffer
         *        acquisition calls when we composite the next frame.
         */
        renderable_list.clear();
    }

    report->finished_frame(this);
    return {true, content_status};
}
