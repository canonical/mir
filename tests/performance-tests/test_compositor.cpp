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

#include "performance_test_utils.h"
#include "report/logging/compositor_report.h"

#include <mir/synchronised.h>
#include <mir/time/steady_clock.h>
#include <mir_test_framework/async_server_runner.h>
#include <mir_test_framework/executable_path.h>
#include <mir_test_framework/process.h>
#include <miral/external_client.h>
#include <miral/floating_window_manager.h>
#include <miral/set_window_management_policy.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace std::literals::chrono_literals;
using namespace mir::test;
namespace mtf = mir_test_framework;
namespace mrl = mir::report::logging;

namespace
{
struct Distribution
{
    explicit Distribution(std::vector<double> values)
    {
        if (values.empty())
            throw std::invalid_argument{"Cannot summarise an empty set of performance measurements"};

        std::ranges::sort(values);
        mean = std::ranges::fold_left(values, 0.0, std::plus{}) / values.size();
        min = values.front();
        max = values.back();
        p99 = values[static_cast<std::size_t>(std::ceil(0.99 * values.size())) - 1];
        auto const squared_deviations = std::ranges::fold_left(
            values, 0.0, [this](double sum, double value)
            {
                auto const deviation = value - mean;
                return sum + deviation * deviation;
            });
        stddev = std::sqrt(squared_deviations / values.size());
    }

    double mean;
    double min;
    double max;
    double p99;
    double stddev;
};

struct Measurements
{
    mir::time::Duration elapsed{};
    std::vector<double> completed_at{};
    std::vector<double> frame_times{};
    std::vector<double> render_times{};
    std::vector<double> latencies{};

    auto framerates() const -> std::vector<double>
    {
        auto const seconds = std::chrono::duration<double>{elapsed}.count();
        // Equal, roughly one-second windows avoid an arbitrarily short final sample.
        auto const window_count = std::max(std::size_t{1}, static_cast<std::size_t>(seconds));
        auto const window_duration = seconds / window_count;
        std::vector<double> rates(window_count);
        for (auto const completion : completed_at)
        {
            auto const window = static_cast<std::size_t>(completion / window_duration);
            auto const index = std::min(window, window_count - 1);
            rates.at(index) += 1 / window_duration;
        }
        return rates;
    }
};

class CollectingCompositorReport : public mrl::CompositorReport
{
public:
    CollectingCompositorReport(
        std::shared_ptr<mir::logging::Logger> const& logger,
        std::shared_ptr<mir::time::Clock> const& clock) :
        mrl::CompositorReport{logger, clock},
        clock{clock}
    {
    }

    void start_collection()
    {
        auto const locked = state.lock();
        *locked = State{.collecting = true, .measurement_start = clock->now()};
    }

    auto stop_collection() -> Measurements
    {
        auto const locked = state.lock();
        locked->collecting = false;
        locked->measurements.elapsed = clock->now() - locked->measurement_start;
        return std::move(locked->measurements);
    }

    void scheduled() override
    {
        {
            auto const locked = state.lock();
            if (locked->collecting)
                locked->scheduled = clock->now();
        }
        mrl::CompositorReport::scheduled();
    }

    void began_frame(SubCompositorId id) override
    {
        {
            auto const locked = state.lock();
            if (locked->collecting)
            {
                auto& frame = locked->displays[id];
                frame.began = clock->now();
                frame.render_time.reset();
                frame.latency = locked->scheduled.transform(
                    [&](auto const scheduled) { return milliseconds(*frame.began - scheduled); });
            }
        }
        mrl::CompositorReport::began_frame(id);
    }

    void rendered_frame(SubCompositorId id) override
    {
        {
            auto const locked = state.lock();
            if (locked->collecting)
            {
                auto& frame = locked->displays[id];
                if (frame.began)
                    frame.render_time = milliseconds(clock->now() - *frame.began);
            }
        }
        mrl::CompositorReport::rendered_frame(id);
    }

    void finished_frame(SubCompositorId id) override
    {
        {
            auto const locked = state.lock();
            if (locked->collecting)
            {
                auto& frame = locked->displays[id];
                if (frame.began)
                {
                    auto const now = clock->now();
                    auto& measurements = locked->measurements;
                    measurements.completed_at.push_back(
                        std::chrono::duration<double>{now - locked->measurement_start}.count());
                    if (frame.previous_finish)
                        measurements.frame_times.push_back(milliseconds(now - *frame.previous_finish));
                    if (frame.render_time)
                        measurements.render_times.push_back(*frame.render_time);
                    if (frame.latency)
                        measurements.latencies.push_back(*frame.latency);
                    frame.previous_finish = now;
                    frame.began.reset();
                }
            }
        }
        mrl::CompositorReport::finished_frame(id);
    }

private:
    static auto milliseconds(mir::time::Duration duration) -> double
    {
        return std::chrono::duration<double, std::milli>{duration}.count();
    }

    struct Frame
    {
        std::optional<mir::time::Timestamp> began;
        std::optional<mir::time::Timestamp> previous_finish;
        std::optional<double> render_time;
        std::optional<double> latency;
    };

    struct State
    {
        bool collecting{false};
        mir::time::Timestamp measurement_start{};
        std::optional<mir::time::Timestamp> scheduled{};
        std::unordered_map<SubCompositorId, Frame> displays{};
        Measurements measurements{};
    };

    std::shared_ptr<mir::time::Clock> const clock;
    mir::Synchronised<State> state;
};

struct CompositorPerformance : testing::Test, mtf::AsyncServerRunner
{
    void SetUp() override
    {
        window_management_policy(server);
        launcher(server);
        server.override_the_compositor_report(
            [this]
            {
                report = std::make_shared<CollectingCompositorReport>(
                    server.the_logger(), std::make_shared<mir::time::SteadyClock>());
                return report;
            });
        start_server();
    }

    void TearDown() override
    {
        clients.clear();
        stop_server();
        record_properties(output_filename, "server");
    }

    void spawn_clients(std::initializer_list<std::string> names)
    {
        for (auto const& name : names)
        {
            auto const pid = launcher.launch(std::vector<std::string>{mtf::executable_path() + "/" + name});
            ASSERT_GT(pid, 0);
            clients.push_back(std::make_unique<mtf::Process>(pid));
            std::this_thread::sleep_for(100ms);
        }
    }

    miral::SetWindowManagementPolicy const window_management_policy{
        miral::set_window_management_policy<miral::FloatingWindowManager>()};
    miral::ExternalClientLauncher launcher;
    std::shared_ptr<CollectingCompositorReport> report;
    std::vector<std::unique_ptr<mtf::Process>> clients;
};
} // anonymous namespace

TEST_F(CompositorPerformance, regression_test_1563287)
{
    spawn_clients({"mir_demo_client_wayland", "mir_demo_client_wayland_egl_spinner",
                   "mir_demo_client_wayland", "mir_demo_client_wayland_egl_spinner",
                   "mir_demo_client_wayland", "mir_demo_client_wayland_egl_spinner"});
    ASSERT_FALSE(HasFatalFailure());
    std::this_thread::sleep_for(2s);
    report->start_collection();
    std::this_thread::sleep_for(10s);

    auto const measurements = report->stop_collection();
    ASSERT_GT(measurements.elapsed, mir::time::Duration::zero()) << "Measurement duration must be positive";
    ASSERT_FALSE(measurements.completed_at.empty()) << "No compositor performance sample received";
    ASSERT_FALSE(measurements.frame_times.empty()) << "Not enough completed frames to measure frame times";
    ASSERT_FALSE(measurements.render_times.empty()) << "No rendered frames measured";
    ASSERT_FALSE(measurements.latencies.empty()) << "No scheduling latency measured";

    auto const rates = measurements.framerates();
    Distribution const framerate{rates};
    Distribution const frame_time{measurements.frame_times};
    Distribution const render_time{measurements.render_times};
    Distribution const latency{measurements.latencies};
    auto const seconds = std::chrono::duration<double>{measurements.elapsed}.count();
    auto const fps = measurements.completed_at.size() / seconds;

    RecordProperty("framerate", std::to_string(fps));
    RecordProperty("framerate_min", std::to_string(framerate.min));
    RecordProperty("framerate_max", std::to_string(framerate.max));
    RecordProperty("framerate_stddev", std::to_string(framerate.stddev));
    RecordProperty("frame_time_p99", std::to_string(frame_time.p99));
    RecordProperty("frame_time_max", std::to_string(frame_time.max));
    RecordProperty("frame_time_stddev", std::to_string(frame_time.stddev));
    RecordProperty("render_time", std::to_string(render_time.mean));
    RecordProperty("render_time_p99", std::to_string(render_time.p99));
    RecordProperty("render_time_max", std::to_string(render_time.max));
    RecordProperty("render_time_stddev", std::to_string(render_time.stddev));
    RecordProperty("latency", std::to_string(latency.mean));
    RecordProperty("frames", std::to_string(measurements.completed_at.size()));
    RecordProperty("samples", std::to_string(rates.size()));
    RecordProperty("measured_duration", std::to_string(seconds));
    EXPECT_GT(fps, 0);
    EXPECT_GT(render_time.mean, 0);
}
