/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2 or 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "atomic_kms_output.h"
#include "atomic_update.h"
#include "plane_capabilities.h"
#include "presentation_state.h"
#include <mir/graphics/kms/drm_mode_resources.h>
#include <mir/graphics/kms_framebuffer.h>
#include <mir/graphics/display_configuration.h>
#include <mir/graphics/drm_formats.h>
#include <mir/graphics/gamma_curves.h>
#include <mir_toolkit/common.h>
#include <mir/graphics/kms/kms_connector.h>
#include <mir/geometry/rectangle.h>
#include <mir/errno_utils.h>
#include <mir/fatal.h>
#include <mir/log.h>
#include <drm_fourcc.h>
#include <drm_mode.h>
#include <algorithm>
#include <concepts>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

#include <boost/throw_exception.hpp>
#include <system_error>
#include <xf86drm.h>
#include <xf86drmMode.h>

namespace mg = mir::graphics;
namespace mga = mg::atomic;
namespace mgk = mg::kms;
namespace geom = mir::geometry;

namespace
{
bool kms_modes_are_equal(drmModeModeInfo const* info1, drmModeModeInfo const* info2)
{
    return (info1 && info2) &&
        std::tie(info1->clock, info1->hdisplay, info1->hsync_start, info1->hsync_end, info1->htotal, info1->hskew, info1->vdisplay, info1->vsync_start, info1->vsync_end, info1->vtotal) ==
        std::tie(info2->clock, info2->hdisplay, info2->hsync_start, info2->hsync_end, info2->htotal, info2->hskew, info2->vdisplay, info2->vsync_start, info2->vsync_end, info2->vtotal);
}

uint32_t create_blob_returning_handle(mir::Fd const& drm_fd, void const* data, size_t len)
{
    uint32_t handle;
    if (auto err = drmModeCreatePropertyBlob(drm_fd, data, len, &handle))
    {
        BOOST_THROW_EXCEPTION((
            std::system_error{
                -err,
                std::system_category(),
                "Failed to create DRM property blob"}));
    }
    return handle;
}

void add_plane_scanout(
    mga::AtomicUpdate& update,
    mgk::ObjectProperties const& plane_props,
    uint32_t crtc_id,
    mg::FBHandle const& fb,
    geom::Displacement const& source_offset,
    geom::Rectangle const& destination)
{
    update.add_property(plane_props, "CRTC_ID", crtc_id);
    update.add_property(plane_props, "FB_ID", fb);

    /* Source viewport. Coordinates are 16.16 fixed point format */
    update.add_property(plane_props, "SRC_X", source_offset.dx.as_uint32_t() << 16);
    update.add_property(plane_props, "SRC_Y", source_offset.dy.as_uint32_t() << 16);
    update.add_property(plane_props, "SRC_W", static_cast<uint64_t>(fb.size().width.as_uint32_t()) << 16);
    update.add_property(plane_props, "SRC_H", static_cast<uint64_t>(fb.size().height.as_uint32_t()) << 16);

    /* Destination viewport. Coordinates are *not* 16.16 */
    update.add_property(plane_props, "CRTC_X", destination.top_left.x.as_int());
    update.add_property(plane_props, "CRTC_Y", destination.top_left.y.as_int());
    update.add_property(plane_props, "CRTC_W", destination.size.width.as_uint32_t());
    update.add_property(plane_props, "CRTC_H", destination.size.height.as_uint32_t());
}

auto overlays_retired_by(
    std::span<mga::ClientPlaneAssignment const> current_overlays,
    mga::PresentationState const& next_state)
{
    return current_overlays
        | std::views::transform(&mga::ClientPlaneAssignment::plane)
        | std::views::filter([&next_state](mga::PlaneId const id) {
            return std::ranges::none_of(
                next_state.client_planes(),
                [id](mga::ClientPlaneAssignment const& assignment) { return assignment.plane == id; });
        });
}

template<std::ranges::view R>
    requires std::ranges::input_range<R> && std::same_as<std::ranges::range_value_t<R>, mga::PlaneId>
void add_overlay_disable_properties(
    mga::AtomicUpdate& update,
    mir::Fd const& drm_fd,
    R overlays)
{
    for (auto const id : overlays)
    {
        mgk::ObjectProperties plane_props{drm_fd, id, DRM_MODE_OBJECT_PLANE};
        update.add_property(plane_props, "FB_ID", 0);
        update.add_property(plane_props, "CRTC_ID", 0);
    }
}

auto matches_crtc_size(drmModeCrtc const& crtc, mg::FBHandle const& primary) -> bool
{
    return crtc.width == primary.size().width.as_uint32_t() &&
        crtc.height == primary.size().height.as_uint32_t();
}

class PropertyBlobData
{
public:
    PropertyBlobData(mir::Fd const& drm_fd, uint32_t handle)
        : ptr{drmModeGetPropertyBlob(drm_fd, handle)}
    {
        if (!ptr)
        {
            // drmModeGetPropertyBlob sets errno on failure, except on allocation failure
            auto const err = errno ? errno : ENOMEM;
            BOOST_THROW_EXCEPTION((
                std::system_error{
                    err,
                    std::system_category(),
                    "Failed to read DRM property blob"}));
        }
    }

    ~PropertyBlobData()
    {
        drmModeFreePropertyBlob(ptr);
    }

    template<typename T>
    auto data() const -> std::span<T const>
    {
        /* This is a precondition check, so technically unnecessary.
         * That said, there are a bunch of moving parts here, so
         * let's be nice and check what little we can.
         */
        if (ptr->length % sizeof(T) != 0)
        {
            BOOST_THROW_EXCEPTION((
                std::runtime_error{
                    std::format("DRM property size {} is not a multiple of expected object size {}",
                        ptr->length,
                        sizeof(T))}));
        }

        /* We don't have to care about alignment, at least; libdrm will
         * have copied the data into a suitably-aligned allocation
         */
        return std::span{static_cast<T const*>(ptr->data), ptr->length / sizeof(T)};
    }

    auto raw() const -> drmModePropertyBlobRes const*
    {
        return ptr;
    }
private:
    drmModePropertyBlobPtr const ptr;
};

}

class mga::AtomicKMSOutput::PropertyBlob
{
public:
    PropertyBlob(mir::Fd drm_fd, void const* data, size_t size)
        : handle_{create_blob_returning_handle(drm_fd, data, size)},
          drm_fd{std::move(drm_fd)}
    {
    }

    ~PropertyBlob()
    {
        if (auto err = drmModeDestroyPropertyBlob(drm_fd, handle_))
        {
            mir::log_warning(
                "Failed to free DRM property blob: %s (%i)",
                mir::errno_to_cstr(-err),
                -err);
        }
    }

    uint32_t handle() const
    {
        return handle_;
    }
private:
    uint32_t const handle_;
    mir::Fd const drm_fd;
};

class mga::AtomicKMSOutput::CursorFramebuffer
{
public:
    CursorFramebuffer(mir::Fd fd, gbm_bo* buffer)
        : fd{std::move(fd)},
          width{gbm_bo_get_width(buffer)},
          height{gbm_bo_get_height(buffer)}
    {
        uint32_t handles[4]{gbm_bo_get_handle(buffer).u32};
        uint32_t strides[4]{gbm_bo_get_stride(buffer)};
        uint32_t offsets[4]{};
        if (drmModeAddFB2(this->fd, width, height, gbm_bo_get_format(buffer),
                         handles, strides, offsets, &id, 0))
        {
            BOOST_THROW_EXCEPTION((std::system_error{
                errno, std::system_category(), "Failed to create cursor framebuffer"}));
        }
    }

    ~CursorFramebuffer()
    {
        drmModeRmFB(fd, id);
    }

    mir::Fd const fd;
    uint32_t const width;
    uint32_t const height;
    uint32_t id{0};
};

/* Note:
 * (At least) Clang includes -Wmissing-designated-field-initializers to -Wextra
 * This (questionably?) warns when using designated field initialisers but
 * not explicitly initialising every field member.
 * (The standard says anything not specified is ~default-initialised)
 *
 * That's why the Configuration initialiser contains so many default values here
 */
mga::AtomicKMSOutput::AtomicKMSOutput(
    mir::Fd drm_master,
    kms::DRMModeConnectorUPtr connector)
    : drm_fd_{drm_master},
      output_id{connector->connector_id},
      configuration{
          Configuration {
          .connector = std::move(connector),
          .mode_index = 0,
          .fb_offset = {},
          .current_crtc = nullptr,
          .plane_capabilities = nullptr,
          .current_plane = nullptr,
          .mode = nullptr,
          .crtc_props = nullptr,
          .plane_props = nullptr,
          .connector_props = nullptr,
          .cursor_props = nullptr,
          .current_overlays = {},
          .using_saved_crtc = true
      }},
      saved_crtc()
{
    reset();

    kms::DRMModeResources resources{drm_fd_};

    if (auto conf = configuration.lock(); conf->connector->encoder_id)
    {
        auto encoder = resources.encoder(conf->connector->encoder_id);
        if (encoder->crtc_id)
        {
            saved_crtc = *resources.crtc(encoder->crtc_id);
        }
    }
}

mga::AtomicKMSOutput::~AtomicKMSOutput()
{
    restore_saved_crtc();
}

uint32_t mga::AtomicKMSOutput::id() const
{
    return output_id;
}

auto mga::AtomicKMSOutput::plane_capabilities() const -> std::shared_ptr<CrtcPlaneCapabilities const>
{
    return configuration.lock()->plane_capabilities;
}

void mga::AtomicKMSOutput::reset()
{
    kms::DRMModeResources resources{drm_fd_};

    /* Update the connector to ensure we have the latest information */
    auto conf = configuration.lock();
    try
    {
        conf->connector = resources.connector(conf->connector->connector_id);
        conf->connector_props = std::make_unique<mgk::ObjectProperties>(drm_fd_, conf->connector);

        if (conf->current_crtc && (conf->connector->connection != DRM_MODE_CONNECTED))
        {
            AtomicUpdate update;
            update.add_property(*conf->connector_props, "CRTC_ID", 0);
            update.add_property(*conf->crtc_props, "ACTIVE", 0);
            update.add_property(*conf->crtc_props, "MODE_ID", 0);
            update.add_property(*conf->plane_props, "FB_ID", 0);
            update.add_property(*conf->plane_props, "CRTC_ID", 0);
            add_cursor_clear(update, *conf);

            if (auto err = commit_disabling_overlays(update, *conf))
            {
                mir::log_warning("Failed to release resources for disconnected output: %s (%i)", mir::errno_to_cstr(-err), -err);
                /* The output still owns its CRTC and planes, so keep that state and stop promoting. */
                conf->plane_capabilities = nullptr;
                return;
            }
            else
            {
                cursor_state.lock()->visible_cursor.reset();
                conf->crtc_props = nullptr;
                conf->plane_props = nullptr;
            }
        }
        else if (!conf->current_crtc)
        {
            try_retire_overlays(*conf);
        }
    }
    catch (std::exception const& e)
    {
        MIR_FATAL_ERROR("{}", e.what());
    }

    /* Discard previously current crtc */
    conf->current_crtc = nullptr;
    conf->cursor_props.reset();
    update_cursor_configuration(*conf);
    conf->plane_capabilities = nullptr;
}

geom::Size mga::AtomicKMSOutput::size() const
{
    return cursor_state.lock()->output_size;
}

unsigned mga::AtomicKMSOutput::max_refresh_rate() const
{
    auto conf = configuration.lock();
    if (conf->connector->connection == DRM_MODE_DISCONNECTED)
        return 1;

    drmModeModeInfo const& current_mode = conf->connector->modes[conf->mode_index];
    return current_mode.vrefresh;
}

void mga::AtomicKMSOutput::configure(geom::Displacement offset, size_t kms_mode_index)
{
    auto conf = configuration.lock();
    conf->fb_offset = offset;
    conf->mode_index = kms_mode_index;
    conf->mode = std::make_unique<PropertyBlob>(
        drm_fd_,
        &conf->connector->modes[conf->mode_index],
        sizeof(conf->connector->modes[conf->mode_index]));
    ensure_crtc(*conf);
    update_cursor_configuration(*conf);
}

bool mga::AtomicKMSOutput::set_crtc(FBHandle const& fb)
{
    auto conf = configuration.lock();
    if (!ensure_crtc(*conf))
    {
        mir::log_error("Output %s has no associated CRTC to set a framebuffer on",
                       mgk::connector_name(conf->connector).c_str());
        return false;
    }

    /* We use the *requested* mode rather than the current_crtc
     * because we might have been asked to perform a modeset
     */
    auto const width = conf->connector->modes[conf->mode_index].hdisplay;
    auto const height = conf->connector->modes[conf->mode_index].vdisplay;

    AtomicUpdate update;
    update.add_property(*conf->crtc_props, "MODE_ID", conf->mode->handle());
    update.add_property(*conf->connector_props, "CRTC_ID", conf->current_crtc->crtc_id);
    update.add_property(*conf->crtc_props, "ACTIVE", 1);

    /* Source viewport. Coordinates are 16.16 fixed point format */
    update.add_property(*conf->plane_props, "SRC_X", conf->fb_offset.dx.as_uint32_t() << 16);
    update.add_property(*conf->plane_props, "SRC_Y", conf->fb_offset.dy.as_uint32_t() << 16);
    update.add_property(*conf->plane_props, "SRC_W", static_cast<uint64_t>(width) << 16);
    update.add_property(*conf->plane_props, "SRC_H", static_cast<uint64_t>(height) << 16);

    /* Destination viewport. Coordinates are *not* 16.16 */
    update.add_property(*conf->plane_props, "CRTC_X", 0);
    update.add_property(*conf->plane_props, "CRTC_Y", 0);
    update.add_property(*conf->plane_props, "CRTC_W", width);
    update.add_property(*conf->plane_props, "CRTC_H", height);

    /* Set a surface for the plane */
    update.add_property(*conf->plane_props, "CRTC_ID", conf->current_crtc->crtc_id);
    update.add_property(*conf->plane_props, "FB_ID", fb);
    auto const cursor = snapshot_cursor();
    add_cursor_update(update, *conf, cursor);

    auto const ret = commit_disabling_overlays(update, *conf);
    if (ret)
    {
        mir::log_error("Failed to set CRTC: %s (%i)", mir::errno_to_cstr(-ret), -ret);
        conf->current_crtc = nullptr;
        conf->plane_capabilities = nullptr;
        return false;
    }

    // We might have performed a modeset; update our view of the hardware state accordingly!
    conf->current_crtc = mgk::get_crtc(drm_fd_, conf->current_crtc->crtc_id);

    conf->using_saved_crtc = false;
    cursor_update_committed(*conf, cursor);
    return true;
}

bool mga::AtomicKMSOutput::has_crtc_mismatch()
{
    auto conf = configuration.lock();
    if (!ensure_crtc(*conf))
    {
        mir::log_error("Output %s has no associated CRTC to get ", mgk::connector_name(conf->connector).c_str());
        return true;
    }

    return !kms_modes_are_equal(&conf->current_crtc->mode, &conf->connector->modes[conf->mode_index]);
}

void mga::AtomicKMSOutput::clear_crtc()
{
    auto conf = configuration.lock();
    bool ensured_crtc = false;
    try
    {
        ensured_crtc = ensure_crtc(*conf);
    }
    catch (...)
    {
        /*
         * In order to actually clear the output, we need to have a crtc
         * connected to the output/connector so that we can disconnect
         * it. An unconfigured output has nothing displaying; a previously
         * configured one retains its failure state and overlays below.
         */
        conf->plane_capabilities = nullptr;
    }

    /* An output without a usable CRTC has nothing to disable. A failed page flip or set_crtc may
     * still have left overlays programmed, so retire those first. */
    if (!ensured_crtc)
    {
        try_retire_overlays(*conf);
        return;
    }

    AtomicUpdate update;
    update.add_property(*conf->connector_props, "CRTC_ID", 0);
    update.add_property(*conf->crtc_props, "ACTIVE", 0);
    update.add_property(*conf->crtc_props, "MODE_ID", 0);
    update.add_property(*conf->plane_props, "FB_ID", 0);
    update.add_property(*conf->plane_props, "CRTC_ID", 0);
    add_cursor_clear(update, *conf);

    auto const result = commit_disabling_overlays(update, *conf);
    if (result)
    {
        if (result == -EACCES || result == -EPERM)
        {
            /* We don't have modesetting rights.
             *
             * This can happen during session switching if (eg) logind has already
             * revoked device access before notifying us.
             *
             * Whatever we're switching to can handle the CRTCs; this should not be fatal.
             * Losing DRM master does not prove that scanout stopped, so keep ownership of the
             * CRTC and planes and stop promoting.
             */
            mir::log_info("Couldn't clear output %s (drmModeSetCrtc: %s (%i))",
                mgk::connector_name(conf->connector).c_str(),
                mir::errno_to_cstr(-result),
                -result);
            conf->plane_capabilities = nullptr;
            return;
        }

        mir::log_warning("Couldn't clear output %s (drmModeSetCrtc: %s (%i))",
            mgk::connector_name(conf->connector).c_str(),
            mir::errno_to_cstr(-result),
            -result);
        conf->plane_capabilities = nullptr;
        return;
    }

    conf->current_crtc = nullptr;
    conf->crtc_props = nullptr;
    conf->plane_props = nullptr;
    conf->cursor_props.reset();
    if (!result)
        cursor_state.lock()->visible_cursor.reset();
    conf->plane_capabilities = nullptr;
    update_cursor_configuration(*conf);
}

bool mga::AtomicKMSOutput::page_flip(PresentationState const& state)
{
    auto conf = configuration.lock();
    if (!ensure_crtc(*conf))
    {
        mir::log_error("Output %s has no associated CRTC to set a framebuffer on",
                       mgk::connector_name(conf->connector).c_str());
        return false;
    }

    if (!matches_crtc_size(*conf->current_crtc, state.primary()))
    {
        /* If the submitted FB isn't the same size as the output, we need
         * a modeset, which can't be done as a pageflip.
         *
         * The calling code should detect a failure to pageflip, and fall back
         * on `set_crtc` if there are no client planes to present.
         */
        return false;
    }

    AtomicUpdate update;
    if (!try_add_plane_presentation_properties(update, *conf, state))
    {
        return false;
    }
    add_primary_properties(update, *conf, state.primary());
    auto const cursor = snapshot_cursor();
    add_cursor_update(update, *conf, cursor);

    auto ret = update.commit(drm_fd_, 0);
    if (ret)
    {
        mir::log_error("Failed to schedule page flip: %s (%i)", mir::errno_to_cstr(-ret), -ret);
        conf->current_crtc = nullptr;
        conf->plane_capabilities = nullptr;
        return false;
    }

    conf->current_overlays = std::ranges::to<std::vector>(state.client_planes());

    conf->using_saved_crtc = false;
    cursor_update_committed(*conf, cursor);
    return true;
}

bool mga::AtomicKMSOutput::test_presentation(PresentationState const& state)
{
    auto conf = configuration.lock();
    if (!conf->plane_capabilities)
    {
        mir::log_debug("Output %s has no associated CRTC to test a presentation on",
                       mgk::connector_name(conf->connector).c_str());
        return false;
    }

    if (!matches_crtc_size(*conf->current_crtc, state.primary()))
    {
        return false;
    }

    AtomicUpdate update;
    if (!try_add_plane_presentation_properties(update, *conf, state))
    {
        return false;
    }
    add_primary_properties(update, *conf, state.primary());

    auto const ret = update.commit(drm_fd_, DRM_MODE_ATOMIC_TEST_ONLY);
    if (ret)
    {
        mir::log_debug(
            "Output %s rejected mixed presentation: %s (%i)",
            mgk::connector_name(conf->connector).c_str(),
            mir::errno_to_cstr(-ret),
            -ret);
        return false;
    }

    return true;
}

auto mga::AtomicKMSOutput::try_add_plane_presentation_properties(
    AtomicUpdate& update,
    Configuration const& conf,
    PresentationState const& state) const -> bool
{
    // Nullable when client planes are absent: ensure_crtc() may have failed to discover them.
    auto const* const caps = conf.plane_capabilities.get();
    if (!state.client_planes().empty() && !caps)
    {
        return false;
    }

    for (auto const& assignment : state.client_planes())
    {
        // configure_locked() may have rediscovered the capabilities since planning, so look the plane up again.
        auto const plane_iter = std::ranges::find_if(
            caps->overlays, [&assignment](auto const& candidate) { return candidate.id == assignment.plane; });
        if (plane_iter == caps->overlays.end())
        {
            return false;
        }
        // TICS cannot follow the optional checks through the iterator dereference.
        auto const& plane = *plane_iter;
        if (!plane.bt709_limited)
        {
            return false;
        }

        auto const& fb = *assignment.framebuffer;

        mgk::ObjectProperties plane_props{drm_fd_, plane.id, DRM_MODE_OBJECT_PLANE};

        add_plane_scanout(
            update, plane_props, conf.current_crtc->crtc_id, fb, {}, {assignment.destination, fb.size()});

        if (plane.alpha_max)
        {
            update.add_property(plane_props, "alpha", *plane.alpha_max);
        }
        if (plane.blend_none)
        {
            update.add_property(plane_props, "pixel blend mode", *plane.blend_none);
        }
        update.add_property(plane_props, "COLOR_ENCODING", plane.bt709_limited->encoding);
        update.add_property(plane_props, "COLOR_RANGE", plane.bt709_limited->range);
        if (!plane.zpos.immutable)
        {
            /* Equal zpos is broken by plane ID, with the higher ID above, matching
             * drm_atomic_normalize_zpos(). This is the lowest legal value that keeps
             * the overlay above the primary.
             */
            update.add_property(
                plane_props,
                "zpos",
                std::max(plane.zpos.min, caps->primary.zpos.current + (plane.id > caps->primary.id ? 0 : 1)));
        }
    }

    // KMS plane state persists across commits; detach any current overlays not reused by state.
    add_overlay_disable_properties(update, drm_fd_, overlays_retired_by(conf.current_overlays, state));
    return true;
}

auto mga::AtomicKMSOutput::commit_disabling_overlays(AtomicUpdate& update, Configuration& conf) -> int
{
    try
    {
        add_overlay_disable_properties(
            update, drm_fd_, conf.current_overlays | std::views::transform(&ClientPlaneAssignment::plane));
    }
    catch (std::system_error const& e)
    {
        mir::log_warning(
            "Failed to read overlay plane properties for output %s: %s",
            mgk::connector_name(conf.connector).c_str(),
            e.what());
        return -e.code().value();
    }

    auto const result = update.commit(drm_fd_, DRM_MODE_ATOMIC_ALLOW_MODESET);
    if (result == 0)
    {
        conf.current_overlays.clear();
    }
    return result;
}

auto mga::AtomicKMSOutput::try_retire_overlays(Configuration& conf) -> bool
{
    if (conf.current_overlays.empty())
    {
        return true;
    }

    AtomicUpdate update;
    if (auto const err = commit_disabling_overlays(update, conf))
    {
        mir::log_warning(
            "Failed to retire overlays for output %s: %s (%i)",
            mgk::connector_name(conf.connector).c_str(),
            mir::errno_to_cstr(-err),
            -err);
        return false;
    }
    return true;
}

void mga::AtomicKMSOutput::set_cursor_image(gbm_bo* buffer)
{
    {
        auto cursor = cursor_state.lock();
        if (!cursor->active || !cursor->available)
            return;
    }
    std::shared_ptr<CursorFramebuffer> image;
    try
    {
        // The DRM framebuffer pins the GEM storage even after Cursor destroys its GBM buffer.
        image = std::make_shared<CursorFramebuffer>(drm_fd_, buffer);
    }
    catch (std::exception const& error)
    {
        mir::log_warning("Failed to prepare cursor: %s", error.what());
        return;
    }
    bool refresh{false};
    {
        auto cursor = cursor_state.lock();
        if (!cursor->active || !cursor->available)
            return;
        cursor->cursor = std::move(image);
        refresh = request_cursor_refresh(*cursor);
    }
    if (refresh)
        notify_refresh();
}

void mga::AtomicKMSOutput::move_cursor(geometry::Point destination)
{
    bool refresh{false};
    {
        auto cursor = cursor_state.lock();
        if (cursor->cursor_position == destination)
            return;
        cursor->cursor_position = destination;
        if (cursor->cursor)
            refresh = request_cursor_refresh(*cursor);
    }
    if (refresh)
        notify_refresh();
}

bool mga::AtomicKMSOutput::clear_cursor()
{
    bool refresh{false};
    {
        auto cursor = cursor_state.lock();
        if (cursor->active && !cursor->available)
            return false;
        if (!cursor->cursor && !cursor->visible_cursor && !cursor->cursor_dirty)
            return true;
        cursor->cursor.reset();
        refresh = request_cursor_refresh(*cursor);
    }
    if (refresh)
        notify_refresh();
    return true;
}

bool mga::AtomicKMSOutput::request_cursor_refresh(CursorState& cursor)
{
    cursor.cursor_dirty = true;
    ++cursor.generation;
    if (cursor.refresh_pending)
        return false;
    cursor.refresh_pending = true;
    return true;
}

void mga::AtomicKMSOutput::notify_refresh()
{
    auto handler = refresh_handler.lock();
    if (*handler)
        (*handler)();
}

void mga::AtomicKMSOutput::register_refresh_handler(std::function<void()> const& handler)
{
    auto current_handler = refresh_handler.lock();
    *current_handler = handler;
    bool refresh{false};
    {
        auto cursor = cursor_state.lock();
        cursor->refresh_pending = false;
        if (cursor->cursor_dirty && handler)
            refresh = request_cursor_refresh(*cursor);
    }
    if (refresh)
        (*current_handler)();
}

void mga::AtomicKMSOutput::add_cursor_clear(AtomicUpdate& update, Configuration const& conf)
{
    if (!conf.cursor_props)
        return;
    update.add_property(*conf.cursor_props, "FB_ID", 0);
    update.add_property(*conf.cursor_props, "CRTC_ID", 0);
}

auto mga::AtomicKMSOutput::snapshot_cursor() -> CursorSnapshot
{
    auto cursor = cursor_state.lock();
    cursor->refresh_pending = false;
    return {cursor->cursor, cursor->cursor_position, cursor->generation, cursor->cursor_dirty};
}

void mga::AtomicKMSOutput::update_cursor_configuration(Configuration const& conf)
{
    auto cursor = cursor_state.lock();
    cursor->active = conf.current_crtc != nullptr;
    cursor->available = conf.cursor_props != nullptr;
    if (conf.connector->connection == DRM_MODE_CONNECTED &&
        conf.mode_index < static_cast<size_t>(conf.connector->count_modes))
    {
        auto const& mode = conf.connector->modes[conf.mode_index];
        cursor->output_size = {mode.hdisplay, mode.vdisplay};
    }
    else
    {
        cursor->output_size = {0, 0};
    }
    if (cursor->cursor_dirty || cursor->cursor || cursor->visible_cursor)
    {
        cursor->cursor_dirty = true;
        ++cursor->generation;
    }
    cursor->refresh_pending = false;
}

void mga::AtomicKMSOutput::add_cursor_update(
    AtomicUpdate& update, Configuration const& conf, CursorSnapshot const& cursor)
{
    if (!cursor.cursor_dirty || !conf.cursor_props)
        return;
    if (!cursor.cursor)
    {
        add_cursor_clear(update, conf);
        return;
    }
    auto const& props = *conf.cursor_props;
    update.add_property(props, "FB_ID", cursor.cursor->id);
    update.add_property(props, "CRTC_ID", conf.current_crtc->crtc_id);
    update.add_property(props, "SRC_X", 0);
    update.add_property(props, "SRC_Y", 0);
    update.add_property(props, "SRC_W", static_cast<uint64_t>(cursor.cursor->width) << 16);
    update.add_property(props, "SRC_H", static_cast<uint64_t>(cursor.cursor->height) << 16);
    update.add_property(props, "CRTC_X", cursor.cursor_position.x.as_int());
    update.add_property(props, "CRTC_Y", cursor.cursor_position.y.as_int());
    update.add_property(props, "CRTC_W", cursor.cursor->width);
    update.add_property(props, "CRTC_H", cursor.cursor->height);
}

void mga::AtomicKMSOutput::cursor_update_committed(Configuration const& conf, CursorSnapshot const& snapshot)
{
    if (snapshot.cursor_dirty && conf.cursor_props)
    {
        auto cursor = cursor_state.lock();
        cursor->visible_cursor = snapshot.cursor;
        // Input can replace the pending state while the DRM commit is blocked.
        if (cursor->generation == snapshot.generation)
            cursor->cursor_dirty = false;
    }
}

bool mga::AtomicKMSOutput::post_cursor()
{
    {
        auto cursor = cursor_state.lock();
        cursor->refresh_pending = false;
        if (!cursor->cursor_dirty)
            return true;
    }
    auto conf = configuration.lock();
    if (!ensure_crtc(*conf))
        return false;
    auto const cursor = snapshot_cursor();
    if (!cursor.cursor_dirty || !conf->cursor_props)
        return true;

    AtomicUpdate update;
    add_cursor_update(update, *conf, cursor);
    // Blocking, without PAGE_FLIP_EVENT: no outstanding events or framebuffer lifetimes to track.
    if (auto const error = update.commit(drm_fd_, 0))
    {
        mir::log_warning("Failed to post cursor: %s (%i)", mir::errno_to_cstr(-error), -error);
        return false;
    }
    cursor_update_committed(*conf, cursor);
    return true;
}

bool mga::AtomicKMSOutput::ensure_crtc(Configuration& to_update)
{
    /* A hardware refresh may have found a CRTC without selecting its primary plane yet. */
    if (to_update.current_crtc && to_update.current_plane)
        return true;

    /* If the output is not connected there is nothing to do */
    if (to_update.connector->connection != DRM_MODE_CONNECTED)
        return false;

    // Update the connector as we may unexpectedly fail in find_crtc_and_index_for_connector()
    // https://github.com/canonical/mir/issues/2661
    auto connector = kms::get_connector(drm_fd_, to_update.connector->connector_id);

    if (connector->connection != DRM_MODE_CONNECTED)
    {
        return false;
    }

    auto [crtc, plane] = mgk::find_crtc_with_primary_plane(drm_fd_, connector);
    if (!crtc || !plane)
    {
        return false;
    }

    // Build every property object before publishing any of them, so a failure here leaves the
    // configuration untouched and a successful return guarantees all five pointers are non-null.
    auto connector_props = std::make_unique<mgk::ObjectProperties>(drm_fd_, connector);
    auto crtc_props = std::make_unique<mgk::ObjectProperties>(drm_fd_, crtc);
    auto plane_props = std::make_unique<mgk::ObjectProperties>(drm_fd_, plane);

    std::unique_ptr<mgk::ObjectProperties> cursor_props;
    {
        mgk::DRMModeResources resources{drm_fd_};
        uint32_t crtc_mask{1};
        for (auto const& candidate : resources.crtcs())
        {
            if (candidate->crtc_id == crtc->crtc_id)
                break;
            crtc_mask <<= 1;
        }
        mgk::PlaneResources planes{drm_fd_};
        for (auto const& candidate : planes.planes())
        {
            if (!(candidate->possible_crtcs & crtc_mask) ||
                (candidate->crtc_id && candidate->crtc_id != crtc->crtc_id))
                continue;
            auto const formats = std::span{candidate->formats, candidate->count_formats};
            if (std::ranges::find(formats, DRM_FORMAT_ARGB8888) == formats.end())
                continue;
            auto props = std::make_unique<mgk::ObjectProperties>(drm_fd_, candidate);
            if ((*props)["type"] == DRM_PLANE_TYPE_CURSOR)
            {
                auto const bound_crtc = (*props)["CRTC_ID"] ? (*props)["CRTC_ID"] : candidate->crtc_id;
                if (bound_crtc && bound_crtc != crtc->crtc_id)
                    continue;
                // Without a shared allocator, an unbound multi-CRTC plane could be claimed by two outputs.
                if (!bound_crtc && (candidate->possible_crtcs & (candidate->possible_crtcs - 1)))
                    continue;
                if (bound_crtc || !cursor_props)
                    cursor_props = std::move(props);
                if (bound_crtc)
                    break;
            }
        }
    }

    auto const crtc_id = crtc->crtc_id;
    std::shared_ptr<CrtcPlaneCapabilities const> plane_capabilities;
    try
    {
        plane_capabilities = std::make_shared<CrtcPlaneCapabilities const>(
            discover_crtc_plane_capabilities(drm_fd_, crtc_id));
    }
    catch (std::runtime_error const& error)
    {
        mir::log_warning(
            "Failed to discover plane capabilities for CRTC %u: %s", crtc_id, error.what());
    }

    to_update.connector = std::move(connector);
    to_update.current_crtc = std::move(crtc);
    to_update.current_plane = std::move(plane);
    to_update.connector_props = std::move(connector_props);
    to_update.crtc_props = std::move(crtc_props);
    to_update.plane_props = std::move(plane_props);
    to_update.plane_capabilities = std::move(plane_capabilities);
    to_update.cursor_props = std::move(cursor_props);

    if (to_update.cursor_props && (*to_update.cursor_props)["FB_ID"] &&
        (*to_update.cursor_props)["CRTC_ID"] == to_update.current_crtc->crtc_id)
    {
        auto cursor = cursor_state.lock();
        cursor->cursor_dirty = true;
        ++cursor->generation;
    }
    update_cursor_configuration(to_update);

    return true;
}

void mga::AtomicKMSOutput::add_primary_properties(
    AtomicUpdate& update,
    Configuration const& conf,
    FBHandle const& fb) const
{
    auto const crtc_width = conf.current_crtc->width;
    auto const crtc_height = conf.current_crtc->height;

    update.add_property(*conf.crtc_props, "MODE_ID", conf.mode->handle());
    update.add_property(*conf.connector_props, "CRTC_ID", conf.current_crtc->crtc_id);

    add_plane_scanout(
        update,
        *conf.plane_props,
        conf.current_crtc->crtc_id,
        fb,
        conf.fb_offset,
        {{}, geom::Size{geom::Width{static_cast<int>(crtc_width)}, geom::Height{static_cast<int>(crtc_height)}}});
}

void mga::AtomicKMSOutput::restore_saved_crtc()
{
    auto conf = configuration.lock();
    if (conf->using_saved_crtc)
        return;
    /* This can run on shutdown or unplug without a prior clear_crtc().
     * drmModeSetCrtc() only touches the primary plane, hence we try to disable any overlays first,
     * or else they would stay on screen or break the modeset.
     *
     * If retiring overlays fails, we skip the restore because destroying current_overlays removes
     * their framebuffers, and the kernel then disables any plane still using them. */
    if (!try_retire_overlays(*conf))
        return;

    drmModeSetCrtc(drm_fd_, saved_crtc.crtc_id, saved_crtc.buffer_id,
                   saved_crtc.x, saved_crtc.y,
                   &conf->connector->connector_id, 1, &saved_crtc.mode);
    conf->using_saved_crtc = true;
}

void mga::AtomicKMSOutput::set_power_mode(MirPowerMode mode)
{
    bool should_be_active = mode == mir_power_mode_on;

    if (auto conf = configuration.lock(); conf->current_crtc)
    {
        AtomicUpdate update;
        update.add_property(*conf->crtc_props, "ACTIVE", should_be_active);
        if (auto err = update.commit(drm_fd_, DRM_MODE_ATOMIC_ALLOW_MODESET))
        {
            mir::log_warning("Failed to set DPMS %s (%s [%i])", should_be_active ? "active" : "off", mir::errno_to_cstr(-err), -err);
        }
    }
    else if (should_be_active)
    {
        mir::log_error("Attempted to set mir_power_mode_on for unconfigured output");
    }
    // An output which doesn't have a CRTC configured is already off, so that's not an error.
}

void mga::AtomicKMSOutput::set_gamma(mg::GammaCurves const& gamma)
{
    if (!gamma.red.size())
    {
        mir::log_warning("Ignoring attempt to set zero length gamma");
        return;
    }

    auto conf = configuration.lock();
    if (!ensure_crtc(*conf))
    {
        mir::log_warning("Output %s has no associated CRTC to set gamma on",
                         mgk::connector_name(conf->connector).c_str());
        return;
    }

    if (gamma.red.size() != gamma.green.size() ||
        gamma.green.size() != gamma.blue.size())
    {
        BOOST_THROW_EXCEPTION(
            std::invalid_argument("set_gamma: mismatch gamma LUT sizes"));
    }

    if (!conf->crtc_props->has_property("GAMMA_LUT"))
    {
        mir::log_warning("Output %s has no GAMMA_LUT property to set gamma on",
                         mgk::connector_name(conf->connector).c_str());
        return;
    }

    auto drm_lut = std::make_unique<struct drm_color_lut[]>(gamma.red.size());
    for (size_t i = 0; i < gamma.red.size(); ++i)
    {
        drm_lut[i].red = gamma.red[i];
        drm_lut[i].green = gamma.green[i];
        drm_lut[i].blue = gamma.blue[i];
    }
    PropertyBlob lut{drm_fd_, drm_lut.get(), sizeof(struct drm_color_lut) * gamma.red.size()};
    AtomicUpdate update;

    update.add_property(*conf->crtc_props, "GAMMA_LUT", lut.handle());
    update.commit(drm_fd(), DRM_MODE_ATOMIC_ALLOW_MODESET);
}

void mga::AtomicKMSOutput::refresh_hardware_state()
{
    auto conf = configuration.lock();
    conf->plane_capabilities = nullptr;
    conf->connector = kms::get_connector(drm_fd_, conf->connector->connector_id);

    if (conf->current_crtc && (conf->connector->connection != DRM_MODE_CONNECTED))
    {
        AtomicUpdate update;
        update.add_property(*conf->connector_props, "CRTC_ID", 0);
        update.add_property(*conf->crtc_props, "ACTIVE", 0);
        update.add_property(*conf->crtc_props, "MODE_ID", 0);
        update.add_property(*conf->plane_props, "FB_ID", 0);
        update.add_property(*conf->plane_props, "CRTC_ID", 0);
        add_cursor_clear(update, *conf);

        if (auto err = commit_disabling_overlays(update, *conf))
        {
            mir::log_warning("Failed to release resources for disconnected output: %s (%i)", mir::errno_to_cstr(-err), -err);
            /* The output still owns its CRTC and planes, so keep that state. */
            return;
        }
        else
        {
            cursor_state.lock()->visible_cursor.reset();
            conf->connector_props = nullptr;
            conf->crtc_props = nullptr;
            conf->plane_props = nullptr;
        }
    }

    conf->current_plane = nullptr;
    conf->current_crtc = nullptr;
    conf->cursor_props.reset();
    update_cursor_configuration(*conf);
    ensure_crtc(*conf);
}

namespace
{
double calculate_vrefresh_hz(drmModeModeInfo const& mode)
{
    if (mode.htotal == 0 || mode.vtotal == 0)
        return 0.0;

    /* mode.clock is in KHz */
    double hz = (mode.clock * 100000LL /
                 ((long)mode.htotal * (long)mode.vtotal)
                ) / 100.0;

    // Actually we don't need floating point at all for this...
    // TODO: Consider converting our structs to fixed-point ints
    return hz;
}

mg::DisplayConfigurationOutputType
kms_connector_type_to_output_type(uint32_t connector_type)
{
    return static_cast<mg::DisplayConfigurationOutputType>(connector_type);
}

MirSubpixelArrangement kms_subpixel_to_mir_subpixel(uint32_t subpixel)
{
    switch (subpixel)
    {
        case DRM_MODE_SUBPIXEL_UNKNOWN:
            return mir_subpixel_arrangement_unknown;
        case DRM_MODE_SUBPIXEL_HORIZONTAL_RGB:
            return mir_subpixel_arrangement_horizontal_rgb;
        case DRM_MODE_SUBPIXEL_HORIZONTAL_BGR:
            return mir_subpixel_arrangement_horizontal_bgr;
        case DRM_MODE_SUBPIXEL_VERTICAL_RGB:
            return mir_subpixel_arrangement_vertical_rgb;
        case DRM_MODE_SUBPIXEL_VERTICAL_BGR:
            return mir_subpixel_arrangement_vertical_bgr;
        case DRM_MODE_SUBPIXEL_NONE:
            return mir_subpixel_arrangement_none;
        default:
            return mir_subpixel_arrangement_unknown;
    }
}

std::vector<uint8_t> edid_for_connector(mir::Fd const& drm_fd, uint32_t connector_id)
{
    std::vector<uint8_t> edid;

    mgk::ObjectProperties connector_props{
        drm_fd, connector_id, DRM_MODE_OBJECT_CONNECTOR};

    if (connector_props.has_property("EDID"))
    {
        /*
         * We don't technically need the property information here, but query it
         * anyway so we can detect if our assumptions about DRM behaviour
         * become invalid.
         */
        auto property = mgk::DRMModePropertyUPtr{
            drmModeGetProperty(drm_fd, connector_props.id_for("EDID")),
            &drmModeFreeProperty};

        if (!property)
        {
            mir::log_warning(
                "Failed to get EDID property for connector %u: %i (%s)",
                connector_id,
                errno,
                mir::errno_to_cstr(errno));
            return edid;
        }

        if (!drm_property_type_is(property.get(), DRM_MODE_PROP_BLOB))
        {
            mir::log_warning(
                "EDID property on connector %u has unexpected type %u",
                connector_id,
                property->flags);
            return edid;
        }

        // A property value of 0 means invalid.
        if (connector_props["EDID"] == 0)
        {
            /*
             * Log a debug message only. This will trigger for broken monitors which
             * don't provide an EDID, which is not as unusual as you might think...
             */
            mir::log_debug("No EDID data available on connector %u", connector_id);
            return edid;
        }

        try
        {
            PropertyBlobData edid_blob{drm_fd, static_cast<uint32_t>(connector_props["EDID"])};
            edid.reserve(edid_blob.data<uint8_t>().size_bytes());
            edid.assign(edid_blob.data<uint8_t>().begin(), edid_blob.data<uint8_t>().end());

            edid.shrink_to_fit();
        }
        catch (std::system_error const& err)
        {
            // Failing to read the EDID property is weird, but shouldn't be fatal
            mir::log_warning(
                "Failed to get EDID property blob for connector %u: %i (%s)",
                connector_id,
                err.code().value(),
                err.what());

            return edid;
        }
    }

    return edid;
}

auto formats_for_output(mir::Fd const& drm_fd, mgk::DRMModeConnectorUPtr const& connector) -> std::vector<mg::DRMFormat>
{
    auto [_, plane] = mgk::find_crtc_with_primary_plane(drm_fd, connector);

    mgk::ObjectProperties plane_props{drm_fd, plane->plane_id, DRM_MODE_OBJECT_PLANE};

    if (!plane_props.has_property("IN_FORMATS"))
    {
        return {mg::DRMFormat{DRM_FORMAT_ARGB8888}, mg::DRMFormat{DRM_FORMAT_XRGB8888} };
    }

    PropertyBlobData format_blob{drm_fd, static_cast<uint32_t>(plane_props["IN_FORMATS"])};
    drmModeFormatModifierIterator iter{};

    std::vector<mg::DRMFormat> supported_formats;
    while (drmModeFormatModifierBlobIterNext(format_blob.raw(), &iter))
    {
        /* This will iterate over {format, modifier} pairs, with all the modifiers for a single
         * format in a block. For example:
         * {fmt1, mod1}
         * {fmt1, mod2}
         * {fmt1, mod3}
         * {fmt2, mod2}
         * {fmt2, mod4}
         * ...
         *
         * We only care about the format, so we only add when we see a new format
         */
        if (supported_formats.empty() || supported_formats.back() != iter.fmt)
        {
            supported_formats.emplace_back(iter.fmt);
        }
    }
    return supported_formats;
}
}

void mga::AtomicKMSOutput::update_from_hardware_state(
    DisplayConfigurationOutput& output) const
{
    auto conf = configuration.lock();

    auto const& connector = conf->connector;
    auto const& current_crtc = conf->current_crtc;
    auto const& crtc_props = conf->crtc_props;

    DisplayConfigurationOutputType const type{
        kms_connector_type_to_output_type(connector->connector_type)};
    geom::Size physical_size{connector->mmWidth, connector->mmHeight};
    bool connected{connector->connection == DRM_MODE_CONNECTED};
    uint32_t const invalid_mode_index = std::numeric_limits<uint32_t>::max();
    uint32_t current_mode_index{invalid_mode_index};
    uint32_t preferred_mode_index{invalid_mode_index};
    std::vector<DisplayConfigurationMode> modes;
    std::vector<MirPixelFormat> formats;

    auto supported_formats = formats_for_output(drm_fd_, connector);
    formats.reserve(supported_formats.size());
    for (auto const& format : supported_formats)
    {
        if (auto mir_format = format.as_mir_format())
        {
            formats.push_back(*mir_format);
        }
    }

    std::vector<uint8_t> edid;
    if (connected)
    {
        /* Only ask for the EDID on connected outputs. There's obviously no monitor EDID
         * when there is no monitor connected!
         */
        edid = edid_for_connector(drm_fd_, connector->connector_id);
    }

    auto const current_mode_info =
        [&]() -> drmModeModeInfo const*
        {
            if (current_crtc)
            {
                return &current_crtc->mode;
            }
            return nullptr;
        }();

    GammaCurves gamma;
    if (connected && current_crtc && crtc_props->has_property("GAMMA_LUT") && crtc_props->has_property("GAMMA_LUT_SIZE"))
    {
        try
        {
            PropertyBlobData gamma_lut{drm_fd_, static_cast<uint32_t>((*crtc_props)["GAMMA_LUT"])};
            auto const gamma_size = gamma_lut.data<struct drm_color_lut>().size();
            gamma.red.reserve(gamma_size);
            gamma.green.reserve(gamma_size);
            gamma.blue.reserve(gamma_size);
            for (auto const& entry : gamma_lut.data<struct drm_color_lut>())
            {
                gamma.red.push_back(entry.red);
                gamma.green.push_back(entry.green);
                gamma.blue.push_back(entry.blue);
            }
        }
        catch (...)
        {
            log(logging::Severity::warning, MIR_LOG_COMPONENT, std::current_exception(), "Failed to get gamma curves");
        }
    }

    /* Add all the available modes and find the current and preferred one */
    for (int m = 0; m < connector->count_modes; m++) {
        drmModeModeInfo const& mode_info = connector->modes[m];

        geom::Size size{mode_info.hdisplay, mode_info.vdisplay};

        double vrefresh_hz = calculate_vrefresh_hz(mode_info);

        modes.push_back({size, vrefresh_hz});

        if (kms_modes_are_equal(&mode_info, current_mode_info))
            current_mode_index = static_cast<uint32_t>(m);

        if ((mode_info.type & DRM_MODE_TYPE_PREFERRED) == DRM_MODE_TYPE_PREFERRED)
            preferred_mode_index = static_cast<uint32_t>(m);
    }

    /* Fallback for VMWare which fails to specify a matching current mode (bug:1661295) */
    if (current_mode_index == invalid_mode_index) {
        for (int m = 0; m != connector->count_modes; ++m) {
            drmModeModeInfo &mode_info = connector->modes[m];

            if (std::string_view(mode_info.name) == "preferred")
                current_mode_index = static_cast<uint32_t>(m);
        }
    }

    // There's no need to warn about failing to find a current display mode on a disconnected display.
    if (connected && (current_mode_index == invalid_mode_index)) {
        mir::log_warning(
            "Unable to determine the current display mode.");
    }

    output.type = type;
    output.modes = modes;
    output.preferred_mode_index = preferred_mode_index;
    output.physical_size_mm = physical_size;
    output.connected = connected;
    output.current_format = mir_pixel_format_xrgb_8888;
    output.current_mode_index = current_mode_index;
    output.subpixel_arrangement = kms_subpixel_to_mir_subpixel(connector->subpixel);
    output.gamma = gamma;
    output.display_info = DisplayInfo{edid};
}

int mga::AtomicKMSOutput::drm_fd() const
{
    return drm_fd_;
}

bool mga::AtomicKMSOutput::has_cursor_image() const
{
    auto cursor = cursor_state.lock();
    return cursor->cursor && cursor->active && cursor->available;
}
