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

#ifndef MIR_GRAPHICS_GBM_ATOMIC_KMS_ATOMIC_OUTPUT_H_
#define MIR_GRAPHICS_GBM_ATOMIC_KMS_ATOMIC_OUTPUT_H_

#include "kms_output.h"
#include "presentation_state.h"
#include <mir/graphics/kms/drm_mode_resources.h>
#include <mir/fd.h>
#include <mir/synchronised.h>

#include <future>
#include <memory>
#include <optional>
#include <vector>

namespace mir
{
namespace graphics
{
namespace atomic
{

class AtomicUpdate;
class PageFlipper;
class AtomicUpdate;

class AtomicKMSOutput : public KMSOutput
{
public:
    AtomicKMSOutput(
        mir::Fd drm_master,
        kms::DRMModeConnectorUPtr connector);
    ~AtomicKMSOutput();

    uint32_t id() const override;
    auto plane_capabilities() const -> std::shared_ptr<CrtcPlaneCapabilities const> override;

    void reset() override;
    void configure(
        geometry::Displacement fb_offset,
        size_t kms_mode_index,
        kms::DRMModeCrtcUPtr crtc,
        kms::DRMModePlaneUPtr plane) override;
    geometry::Size size() const override;
    unsigned max_refresh_rate() const override;

    bool set_crtc(FBHandle const& fb) override;
    bool has_crtc_mismatch() override;
    void clear_crtc() override;
    std::optional<uint32_t> current_crtc_id() const override;
    std::optional<uint32_t> current_plane_id() const override;
    size_t current_mode_index() const override;
    bool page_flip(PresentationState const& state) override;
    bool post_cursor() override;
    void register_refresh_handler(std::function<void()> const& handler) override;
    bool test_presentation(PresentationState const& state) override;

    void set_cursor_image(gbm_bo* buffer) override;
    void move_cursor(geometry::Point destination) override;
    bool clear_cursor() override;
    bool has_cursor_image() const override;

    void set_power_mode(MirPowerMode mode) override;
    void set_gamma(GammaCurves const& gamma) override;

    void refresh_hardware_state() override;
    void update_from_hardware_state(DisplayConfigurationOutput& output) const override;

    int drm_fd() const override;

private:
    class PropertyBlob;
    class CursorFramebuffer;

    struct Configuration
    {
        kms::DRMModeConnectorUPtr connector;
        size_t mode_index;
        geometry::Displacement fb_offset;
        kms::DRMModeCrtcUPtr current_crtc;
        std::shared_ptr<CrtcPlaneCapabilities const> plane_capabilities;
        kms::DRMModePlaneUPtr current_plane;
        std::unique_ptr<PropertyBlob> mode;
        std::unique_ptr<kms::ObjectProperties> crtc_props;
        std::unique_ptr<kms::ObjectProperties> plane_props;
        std::unique_ptr<kms::ObjectProperties> connector_props;
        std::unique_ptr<kms::ObjectProperties> cursor_props;
        // Holds each enabled overlay's framebuffer until a commit disables the overlay
        std::vector<ClientPlaneAssignment> current_overlays;
        bool using_saved_crtc;
    };

    struct CursorState
    {
        std::shared_ptr<CursorFramebuffer> cursor;
        std::shared_ptr<CursorFramebuffer> visible_cursor;
        geometry::Point cursor_position;
        geometry::Size output_size;
        uint64_t generation{0};
        bool cursor_dirty{false};
        bool refresh_pending{false};
        bool active{false};
        bool available{false};
    };

    struct CursorSnapshot
    {
        std::shared_ptr<CursorFramebuffer> cursor;
        geometry::Point cursor_position;
        uint64_t generation;
        bool cursor_dirty;
    };

    void discover_cursor_plane(Configuration& conf);
    auto snapshot_cursor() -> CursorSnapshot;
    void update_cursor_configuration(Configuration const& conf);
    void add_cursor_update(AtomicUpdate& update, Configuration const& conf, CursorSnapshot const& cursor);
    void add_cursor_clear(AtomicUpdate& update, Configuration const& conf);
    void cursor_update_committed(Configuration const& conf, CursorSnapshot const& cursor);
    bool request_cursor_refresh(CursorState& cursor);
    void notify_refresh();
    void update_plane_capabilities(Configuration& conf);
    void add_primary_properties(AtomicUpdate& update, Configuration const& conf, FBHandle const& fb) const;
    auto try_add_plane_presentation_properties(
        AtomicUpdate& update, Configuration const& conf, PresentationState const& state) const -> bool;
    /// Returns 0 on success, or a negative errno from the overlay property query or the atomic commit.
    auto commit_disabling_overlays(AtomicUpdate& update, Configuration& conf) -> int;
    auto try_retire_overlays(Configuration& conf) -> bool;
    void restore_saved_crtc();

    mir::Fd const drm_fd_;
    uint32_t const output_id;

    std::future<void> pending_page_flip;

    mir::Synchronised<Configuration> configuration;
    mir::Synchronised<CursorState> cursor_state;
    mir::Synchronised<std::function<void()>> refresh_handler;
    drmModeCrtc saved_crtc;
};

}
}
}

#endif /* MIR_GRAPHICS_GBM_ATOMIC_KMS_ATOMIC_OUTPUT_H_ */
