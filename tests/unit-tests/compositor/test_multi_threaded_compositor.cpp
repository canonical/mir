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

#include "src/server/compositor/multi_threaded_compositor.h"
#include "src/server/compositor/default_display_buffer_compositor.h"
#include "src/server/report/null_report_factory.h"

#include <mir/compositor/display_listener.h>
#include <mir/compositor/display_buffer_compositor.h>
#include <mir/compositor/scene.h>
#include <mir/compositor/display_buffer_compositor_factory.h>
#include <mir/scene/observer.h>
#include <mir/raii.h>

#include <mir/test/current_thread_name.h>
#include <mir/test/doubles/null_display.h>
#include <mir/test/doubles/null_display_sink.h>
#include <mir/test/doubles/mock_cursor.h>
#include <mir/test/doubles/mock_display_sink.h>
#include <mir/test/doubles/mock_compositor_report.h>
#include <mir/test/doubles/mock_scene.h>
#include <mir/test/doubles/stub_scene.h>
#include <mir/test/doubles/stub_display.h>
#include <mir/test/doubles/stub_renderable.h>
#include <mir/test/doubles/stub_scene_element.h>
#include <mir/test/doubles/null_display_buffer_compositor_factory.h>
#include <mir/test/doubles/stub_cursor.h>
#include <mir/test/doubles/mock_renderer.h>
#include <mir/test/doubles/stub_output_filter.h>
#include <mir/graphics/rendering_providers.h>

#include <boost/throw_exception.hpp>

#include <unordered_map>
#include <unordered_set>
#include <thread>
#include <mutex>
#include <chrono>
#include <condition_variable>
#include <future>
#include <utility>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

using namespace std::literals::chrono_literals;

namespace mc = mir::compositor;
namespace mg = mir::graphics;
namespace ms = mir::scene;
namespace mr = mir::report;
namespace geom = mir::geometry;
namespace mtd = mir::test::doubles;
namespace mt = mir::test;

class StubDisplayWithMockBuffers : public mtd::NullDisplay
{
public:
    StubDisplayWithMockBuffers(unsigned int nbuffers) : buffers{nbuffers} {}

    void for_each_display_sync_group(std::function<void(mg::DisplaySyncGroup&)> const& f) override
    {
        for (auto& db : buffers)
            f(db);
    }

    void for_each_mock_buffer(std::function<void(mtd::MockDisplaySink&)> const& f)
    {
        for (auto& db : buffers)
            f(db.buffer);
    }

private:
    struct StubDisplaySyncGroup : mg::DisplaySyncGroup
    {
        void for_each_display_sink(std::function<void(mg::DisplaySink&)> const& f) override
        {
            f(buffer);
        }
        bool post() override { return true; }
        std::chrono::milliseconds recommended_sleep() const override
        {
            return std::chrono::milliseconds::zero();
        }
        testing::NiceMock<mtd::MockDisplaySink> buffer;
    };

    std::vector<StubDisplaySyncGroup> buffers;
};

class StubScene : public mtd::StubScene
{
public:
    StubScene()
        : throw_on_add_observer_{false}
    {
    }

    void add_observer(std::shared_ptr<ms::Observer> const& observer_) override
    {
        std::lock_guard lock{observer_mutex};

        if (throw_on_add_observer_)
            BOOST_THROW_EXCEPTION(std::runtime_error(""));

        assert(!observer);
        observer = observer_;
    }

    void remove_observer(std::weak_ptr<ms::Observer> const& /* observer */) override
    {
        std::lock_guard lock{observer_mutex};
        observer.reset();
    }

    void emit_change_event()
    {
        {
            std::lock_guard lock{observer_mutex};

            // Any old event will do.
            if (observer)
                observer->surfaces_reordered({});
        }
        /* Reduce run-time under valgrind */
        std::this_thread::yield();
    }

    void throw_on_add_observer(bool flag)
    {
        throw_on_add_observer_ = flag;
    }

    mc::SceneElementSequence scene_elements_for(mc::CompositorID) override
    {
        ++snapshot_count;
        return {};
    }

    std::atomic<unsigned int> snapshot_count{0};

    private:
    std::mutex observer_mutex;
    std::shared_ptr<ms::Observer> observer;
    bool throw_on_add_observer_;
};

class RecordingDisplayBufferCompositor : public mc::DisplayBufferCompositor
{
public:
    RecordingDisplayBufferCompositor(std::function<void()> const& mark_render_buffer)
        : mark_render_buffer{mark_render_buffer}
    {
    }

    auto composite(mc::SceneElementSequence&&, mc::CompositionMode) -> std::pair<bool, mc::ContentStatus> override
    {
        mark_render_buffer();
        /* Reduce run-time under valgrind */
        std::this_thread::yield();
        return {true, mc::ContentStatus::LatestContentComposited};
    }

private:
    std::function<void()> const mark_render_buffer;
};


class RecordingDisplayBufferCompositorFactory : public mc::DisplayBufferCompositorFactory
{
public:
    std::unique_ptr<mc::DisplayBufferCompositor> create_compositor_for(mg::DisplaySink& display_sink)
    {
        auto raw = new RecordingDisplayBufferCompositor{
            [&display_sink,this]()
            {
                mark_render_buffer(display_sink);
            }};
        return std::unique_ptr<RecordingDisplayBufferCompositor>(raw);
    }

    void mark_render_buffer(mg::DisplaySink& sink)
    {
        std::lock_guard lk{m};

        if (records.find(&sink) == records.end())
            records[&sink] = Record(0, std::unordered_set<std::thread::id>());

        ++records[&sink].first;
        records[&sink].second.insert(std::this_thread::get_id());
    }

    bool enough_records_gathered(unsigned int nbuffers, unsigned int min_record_count = 1000)
    {
        std::lock_guard lk{m};

        if (records.size() < nbuffers)
            return false;

        for (auto const& e : records)
        {
            Record const& r = e.second;
            if (r.first < min_record_count)
                return false;
        }

        return true;
    }

    bool each_buffer_rendered_in_single_thread()
    {
        for (auto const& e : records)
        {
            Record const& r = e.second;
            if (r.second.size() != 1)
                return false;
        }

        return true;
    }

    bool buffers_rendered_in_different_threads()
    {
        std::unordered_set<std::thread::id> seen;
        seen.insert(std::this_thread::get_id());

        for (auto const& e : records)
        {
            Record const& r = e.second;
            auto iter = r.second.begin();
            if (seen.find(*iter) != seen.end())
                return false;
            seen.insert(*iter);
        }

        return true;
    }

    bool check_record_count_for_each_buffer(
            unsigned int nbuffers,
            unsigned int min,
            unsigned int max = ~0u)
    {
        std::lock_guard lk{m};

        if (records.size() < nbuffers)
            return (min == 0 && max == 0);

        for (auto const& e : records)
        {
            Record const& r = e.second;
            if (r.first < min || r.first > max)
                return false;
        }

        return true;
    }

private:
    std::mutex m;
    typedef std::pair<unsigned int, std::unordered_set<std::thread::id>> Record;
    std::unordered_map<mg::DisplaySink*,Record> records;
};

class SurfaceUpdatingDisplayBufferCompositor : public mc::DisplayBufferCompositor
{
public:
    SurfaceUpdatingDisplayBufferCompositor(std::function<void()> const& fake_surface_update)
        : fake_surface_update{fake_surface_update}
    {
    }

    auto composite(mc::SceneElementSequence&&, mc::CompositionMode) -> std::pair<bool, mc::ContentStatus> override
    {
        fake_surface_update();
        /* Reduce run-time under valgrind */
        std::this_thread::yield();
        return {true, mc::ContentStatus::LatestContentComposited};
    }

private:
    std::function<void()> const fake_surface_update;
};

class SurfaceUpdatingDisplayBufferCompositorFactory : public mc::DisplayBufferCompositorFactory
{
public:
    SurfaceUpdatingDisplayBufferCompositorFactory(std::shared_ptr<StubScene> const& scene)
        : scene{scene},
          render_count{0}
    {
    }

    std::unique_ptr<mc::DisplayBufferCompositor> create_compositor_for(mg::DisplaySink&)
    {
        auto raw = new SurfaceUpdatingDisplayBufferCompositor{[this]{fake_surface_update();}};
        return std::unique_ptr<SurfaceUpdatingDisplayBufferCompositor>(raw);
    }

    void fake_surface_update()
    {
        scene->emit_change_event();
        ++render_count;
    }

    bool enough_renders_happened()
    {
        unsigned int const enough_renders{1000};
        return render_count > enough_renders;
    }

private:
    std::shared_ptr<StubScene> const scene;
    std::atomic<unsigned int> render_count;
};

class ThreadNameDisplayBufferCompositorFactory : public mc::DisplayBufferCompositorFactory
{
public:
    std::unique_ptr<mc::DisplayBufferCompositor> create_compositor_for(mg::DisplaySink&)
    {
        auto raw = new RecordingDisplayBufferCompositor{
            [this]()
            {
                std::lock_guard lock{thread_names_mutex};
                thread_names.emplace_back(mt::current_thread_name());
            }};
        return std::unique_ptr<RecordingDisplayBufferCompositor>(raw);
    }

    size_t num_thread_names_gathered()
    {
        std::lock_guard lock{thread_names_mutex};
        return thread_names.size();
    }

    std::mutex thread_names_mutex;
    std::vector<std::string> thread_names;
};

class ModeRecordingDisplayBufferCompositorFactory : public mc::DisplayBufferCompositorFactory
{
public:
    std::unique_ptr<mc::DisplayBufferCompositor> create_compositor_for(mg::DisplaySink&) override
    {
        struct ModeRecordingCompositor : mc::DisplayBufferCompositor
        {
            explicit ModeRecordingCompositor(ModeRecordingDisplayBufferCompositorFactory& owner)
                : owner{owner}
            {
            }

            auto composite(mc::SceneElementSequence&&, mc::CompositionMode mode)
                -> std::pair<bool, mc::ContentStatus> override
            {
                return {owner.record_composite(mode), mc::ContentStatus::LatestContentComposited};
            }

            ModeRecordingDisplayBufferCompositorFactory& owner;
        };
        return std::make_unique<ModeRecordingCompositor>(*this);
    }

    bool record_composite(mc::CompositionMode mode)
    {
        {
            std::lock_guard lock{mutex};
            modes.push_back(mode);
        }
        return composite_result();
    }

    std::function<bool()> composite_result{[] { return true; }};

    std::vector<mc::CompositionMode> recorded_modes() const
    {
        std::lock_guard lock{mutex};
        return modes;
    }

private:
    mutable std::mutex mutex;
    std::vector<mc::CompositionMode> modes;
};

class DefaultDisplayBufferCompositorFactory : public mc::DisplayBufferCompositorFactory
{
public:
    auto create_compositor_for(mg::DisplaySink& sink) -> std::unique_ptr<mc::DisplayBufferCompositor> override
    {
        struct FramebufferProvider : mg::RenderingProvider::FramebufferProvider
        {
            auto buffer_to_framebuffer(std::shared_ptr<mg::Buffer>) -> std::unique_ptr<mg::Framebuffer> override
            {
                return {};
            }
        };
        return std::make_unique<mc::DefaultDisplayBufferCompositor>(
            sink, std::make_unique<FramebufferProvider>(), renderer,
            std::make_shared<mtd::StubOutputFilter>(), mr::null_compositor_report());
    }

    std::shared_ptr<testing::NiceMock<mtd::MockRenderer>> renderer{
        std::make_shared<testing::NiceMock<mtd::MockRenderer>>()};
};

class ScriptedDisplaySyncGroup : public mtd::NullDisplaySyncGroup
{
public:
    ScriptedDisplaySyncGroup()
    {
        ON_CALL(*this, next_post_result()).WillByDefault(testing::Return(true));
    }

    bool post() override
    {
        auto const result = next_post_result();
        std::lock_guard lock{mutex};
        ++post_count_;
        cv.notify_all();
        return result;
    }

    MOCK_METHOD(bool, next_post_result, ());

    void register_refresh_handler(std::function<void()> const& handler) override
    {
        std::lock_guard lock{handler_mutex};
        refresh_handler = handler;
    }

    void refresh()
    {
        std::lock_guard lock{handler_mutex};
        if (refresh_handler)
            refresh_handler();
    }

    bool has_refresh_handler() const
    {
        std::lock_guard lock{handler_mutex};
        return static_cast<bool>(refresh_handler);
    }

    unsigned int count_posts() const
    {
        std::lock_guard lock{mutex};
        return post_count_;
    }

    bool wait_for_posts(unsigned int count, std::chrono::steady_clock::duration timeout)
    {
        std::unique_lock lock{mutex};
        return cv.wait_for(lock, timeout, [this, count]{ return post_count_ >= count; });
    }

private:
    mutable std::mutex mutex;
    std::condition_variable cv;
    unsigned int post_count_{0};
    mutable std::mutex handler_mutex;
    std::function<void()> refresh_handler;
};

class ScriptedDisplay : public mtd::NullDisplay
{
public:
    void for_each_display_sync_group(std::function<void(mg::DisplaySyncGroup&)> const& f) override
    {
        f(group);
    }

    testing::NiceMock<ScriptedDisplaySyncGroup> group;
};

namespace
{
struct StubDisplayListener : mc::DisplayListener
{
    virtual void add_display(geom::Rectangle const& /*area*/) override {}
    virtual void remove_display(geom::Rectangle const& /*area*/) override {}
};

struct MockDisplayListener : mc::DisplayListener
{
    MOCK_METHOD(void, add_display, (geom::Rectangle const& /*area*/), (override));
    MOCK_METHOD(void, remove_display, (geom::Rectangle const& /*area*/), (override));
};

auto const null_report = mr::null_compositor_report();
auto const stub_cursor = std::make_shared<mtd::StubCursor>();
unsigned int const composites_per_update{1};
auto const null_display_listener = std::make_shared<StubDisplayListener>();
std::chrono::milliseconds const default_delay{-1};

}

TEST(MultiThreadedCompositor, compositing_happens_in_different_threads)
{
    using namespace testing;

    unsigned int const nbuffers{3};

    auto display = std::make_shared<mtd::StubDisplay>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<RecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();

    while (!db_compositor_factory->enough_records_gathered(nbuffers))
        scene->emit_change_event();

    compositor.stop();

    EXPECT_TRUE(db_compositor_factory->each_buffer_rendered_in_single_thread());
    EXPECT_TRUE(db_compositor_factory->buffers_rendered_in_different_threads());
}

TEST(MultiThreadedCompositor, does_not_deadlock_itself)
{   // Regression test for LP: #1471909
    auto scene = std::make_shared<StubScene>();

    class ReentrantDisplayListener : public mc::DisplayListener
    {
    public:
        ReentrantDisplayListener(std::shared_ptr<StubScene> const& scene)
            : scene{scene}
        {
        }
        void add_display(geom::Rectangle const&) override
        {
            scene->emit_change_event();
        }
        void remove_display(geom::Rectangle const&) override
        {
        }
    private:
        std::shared_ptr<StubScene> const scene;
    };

    mc::MultiThreadedCompositor compositor{
        std::make_shared<mtd::StubDisplay>(3),
        std::make_shared<mtd::NullDisplayBufferCompositorFactory>(),
        scene,
        std::make_shared<ReentrantDisplayListener>(scene),
        null_report,
        stub_cursor,
        default_delay,
        true
    };

    for (int i = 0; i < 1000; ++i)
    {
        compositor.start();
        compositor.stop();
        std::this_thread::yield();
    }
}

TEST(MultiThreadedCompositor, reports_in_the_right_places)
{
    using namespace testing;

    auto display = std::make_shared<StubDisplayWithMockBuffers>(1);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory =
        std::make_shared<RecordingDisplayBufferCompositorFactory>();
    auto mock_report = std::make_shared<mtd::MockCompositorReport>();
    mc::MultiThreadedCompositor compositor{display,
                                           db_compositor_factory,
                                           scene,
                                           null_display_listener,
                                           mock_report,
                                           stub_cursor,
                                           default_delay,
                                           true};

    EXPECT_CALL(*mock_report, started())
        .Times(1);

    display->for_each_mock_buffer([](mtd::MockDisplaySink& mock_buf)
    {
        EXPECT_CALL(mock_buf, view_area()).Times(AtLeast(1))
            .WillRepeatedly(Return(geom::Rectangle()));
    });

    EXPECT_CALL(*mock_report, added_display(_,_,_,_,_))
        .Times(1);
    EXPECT_CALL(*mock_report, scheduled())
        .Times(2);

    EXPECT_CALL(*mock_report, stopped())
        .Times(AtLeast(1));

    compositor.start();
    scene->emit_change_event();
    while (!db_compositor_factory->check_record_count_for_each_buffer(1, composites_per_update))
        std::this_thread::yield();
    compositor.stop();
}

/*
 * It's difficult to test that a render won't happen, without some further
 * introspective capabilities that would complicate the code. This test will
 * catch a problem if it occurs, but can't ensure that a problem, even if
 * present, will occur in a determinstic manner.
 *
 * Nonetheless, the test is useful since it's very likely to fail if a problem
 * is present (and don't forget that it's usually run multiple times per day).
 */
TEST(MultiThreadedCompositor, composites_only_on_demand)
{
    using namespace testing;

    unsigned int const nbuffers = 3;

    auto display = std::make_shared<mtd::StubDisplay>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<RecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    // Verify we're actually starting at zero frames
    EXPECT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 0, 0));

    compositor.start();

    // Initial render: initial_composites frames should be composited at least
    while (!db_compositor_factory->check_record_count_for_each_buffer(nbuffers, composites_per_update))
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    // Now we have initial_composites redraws, pause for a while
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));

    // ... and make sure the number is still only 3
    EXPECT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, composites_per_update, composites_per_update));

    // Trigger more surface changes
    scene->emit_change_event();

    // Display buffers should be forced to render another 3, so that's 6
    while (!db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 2*composites_per_update))
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    // Now pause without any further surface changes
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));

    // Verify we never triggered more than 2*initial_composites compositions
    EXPECT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 2*composites_per_update, 2*composites_per_update));

    compositor.stop();  // Pause the compositor so we don't race

    // Now trigger many surfaces changes close together
    for (int i = 0; i < 10; i++)
        scene->emit_change_event();

    compositor.start();

    // Display buffers should be forced to render another 3, so that's 9
    while (!db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 3*composites_per_update))
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    // Now pause without any further surface changes
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));

    // Verify we never triggered more than 9 compositions
    EXPECT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 3*composites_per_update, 3*composites_per_update));

    compositor.stop();
}

TEST(MultiThreadedCompositor, an_occluded_surface_having_newer_buffers_does_not_trigger_recomposition)
{
    using namespace testing;
    using namespace std::chrono;

    std::shared_ptr<ms::Observer> compositor_observer;

    auto display = std::make_shared<ScriptedDisplay>();

    auto scene = std::make_shared<NiceMock<mtd::MockScene>>();
    EXPECT_CALL(*scene, add_observer(_))
        .WillOnce([&compositor_observer](auto const& observer) { compositor_observer = observer; });

    auto factory = std::make_shared<DefaultDisplayBufferCompositorFactory>();

    mc::MultiThreadedCompositor compositor{display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    /*
     * Although we can't directly inspect the compositor's state, we can tell when a composition pass is attempted
     * indirectly by counting the number of times `scene->scene_elements_for` is called
     *
     * We first start the compositor, get the initial composite out of the way by tracking the first `post()` to the display.
     * Then we set up a scene with two scene elements: the upper one fully occluding the lower one, the upper one with the
     * latest buffer, and the lower one with a not-latest buffer. Then we trigger a recomposition via the scene observer.
     *
     * This should result in the compositor making one, and only one, additional call to `scene->scene_elements_for`.
     */

    auto lower = std::make_shared<mtd::StubRenderable>(
        geom::Rectangle{{0, 0}, {100, 100}});
    auto upper = std::make_shared<mtd::StubRenderable>(
        geom::Rectangle{{0, 0}, {100, 100}});
    auto const latest = mc::SceneElement::SceneElementState::Latest;
    auto const pending = mc::SceneElement::SceneElementState::NewerBufferAvailable;
    ON_CALL(*scene, scene_elements_for(_))
        .WillByDefault(Return(mc::SceneElementSequence{std::make_shared<mtd::StubSceneElement>(upper, latest)}));

    compositor.start();
    ASSERT_TRUE(display->group.wait_for_posts(1, 1s));

    mc::SceneElementSequence const scene_elements{
        std::make_shared<mtd::StubSceneElement>(lower, pending),
        std::make_shared<mtd::StubSceneElement>(upper, latest)};

    EXPECT_CALL(*scene, scene_elements_for(_))
        .Times(1)
        .WillOnce(Return(scene_elements));

    ASSERT_NE(compositor_observer, nullptr);
    compositor_observer->surfaces_reordered({});

    ASSERT_TRUE(display->group.wait_for_posts(2, 1s));
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(display->group.count_posts(), 2);

    compositor.stop();
}

TEST(MultiThreadedCompositor, visible_surface_with_newer_buffer_triggers_recomposition)
{
    using namespace testing;
    using namespace std::chrono;

    std::shared_ptr<ms::Observer> compositor_observer;
    auto display = std::make_shared<ScriptedDisplay>();
    auto scene = std::make_shared<NiceMock<mtd::MockScene>>();
    EXPECT_CALL(*scene, add_observer(_))
        .WillOnce([&compositor_observer](auto const& observer) { compositor_observer = observer; });

    auto renderable = std::make_shared<mtd::StubRenderable>(geom::Rectangle{{0, 0}, {100, 100}});
    auto const latest = mc::SceneElementSequence{std::make_shared<mtd::StubSceneElement>(renderable)};
    auto const pending = mc::SceneElementSequence{std::make_shared<mtd::StubSceneElement>(
        renderable, mc::SceneElement::SceneElementState::NewerBufferAvailable)};
    ON_CALL(*scene, scene_elements_for(_)).WillByDefault(Return(latest));

    auto factory = std::make_shared<DefaultDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};
    compositor.start();
    ASSERT_TRUE(display->group.wait_for_posts(1, 1s));

    EXPECT_CALL(*scene, scene_elements_for(_))
        .WillOnce(Return(pending))
        .WillOnce(Return(latest));
    ASSERT_NE(compositor_observer, nullptr);
    compositor_observer->surfaces_reordered({});
    ASSERT_TRUE(display->group.wait_for_posts(3, 1s));
    compositor.stop();
    EXPECT_EQ(display->group.count_posts(), 3);
}

TEST(MultiThreadedCompositor, recommended_sleep_throttles_compositor_loop)
{
    using namespace testing;
    using namespace std::chrono;

    unsigned int const nbuffers = 3;
    milliseconds const recommendation(10);

    auto display = std::make_shared<mtd::StubDisplay>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<RecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{display, factory, scene,
                                           null_display_listener, null_report, stub_cursor,
                                           recommendation, false};

    EXPECT_TRUE(factory->check_record_count_for_each_buffer(nbuffers, 0, 0));

    compositor.start();

    int const max_retries = 100;
    int const nframes = 10;
    auto start = system_clock::now();

    for (int frame = 1; frame <= nframes; ++frame)
    {
        scene->emit_change_event();

        int retry = 0;
        while (retry < max_retries &&
               !factory->check_record_count_for_each_buffer(nbuffers, frame))
        {
            std::this_thread::sleep_for(milliseconds(1));
            ++retry;
        }
        ASSERT_LT(retry, max_retries);
    }

    /*
     * Detecting the throttling from outside the compositor thread is actually
     * trickier than you think. Because the display buffer counter won't be
     * delayed by the sleep; only the subsequent frame will be delayed. So
     * that's why we measure overall duration here...
     */
    auto duration = system_clock::now() - start;
    // Minus 2 because the first won't be throttled, and the last not detected.
    int minimum = recommendation.count() * (nframes - 2);
    ASSERT_THAT(duration_cast<milliseconds>(duration).count(),
                Ge(minimum));

    compositor.stop();
}

TEST(MultiThreadedCompositor, when_no_initial_composite_is_needed_there_is_none)
{
    using namespace testing;

    unsigned int const nbuffers = 3;

    auto display = std::make_shared<mtd::StubDisplay>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<RecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, stub_cursor, default_delay, false};

    // Verify we're actually starting at zero frames
    ASSERT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 0, 0));

    compositor.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Verify we're still at zero frames
    EXPECT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 0, 0));

    compositor.stop();
}

TEST(MultiThreadedCompositor, initial_composite_is_requested_we_composite_exactly_once_on_start)
{
    using namespace testing;
    using namespace std::literals::chrono_literals;

    unsigned int const nbuffers = 3;

    auto display = std::make_shared<mtd::StubDisplay>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<RecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    // Verify we're actually starting at zero frames
    ASSERT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 0, 0));

    compositor.start();
    std::this_thread::sleep_for(100ms);

    // Verify we've composited exactly once
    EXPECT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 1, 1));

    compositor.stop();
}

TEST(MultiThreadedCompositor, when_no_initial_composite_is_needed_we_still_composite_on_restart)
{
    using namespace testing;

    unsigned int const nbuffers = 3;

    auto display = std::make_shared<mtd::StubDisplay>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<RecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, stub_cursor, default_delay, false};

    compositor.start();

    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Verify we're actually starting at zero frames
    ASSERT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, 0, 0));

    compositor.stop();
    compositor.start();

    for (int countdown = 100;
        countdown != 0 &&
        !db_compositor_factory->check_record_count_for_each_buffer(nbuffers, composites_per_update, composites_per_update);
        --countdown)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // Verify we composited the expected frame
    EXPECT_TRUE(db_compositor_factory->check_record_count_for_each_buffer(nbuffers, composites_per_update, composites_per_update));

    compositor.stop();
}

TEST(MultiThreadedCompositor, surface_update_from_render_doesnt_deadlock)
{
    using namespace testing;

    unsigned int const nbuffers{3};

    auto display = std::make_shared<mtd::StubDisplay>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<SurfaceUpdatingDisplayBufferCompositorFactory>(scene);
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();

    while (!db_compositor_factory->enough_renders_happened())
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    compositor.stop();
}

TEST(MultiThreadedCompositor, double_start_or_stop_ignored)
{
    using namespace testing;

    unsigned int const nbuffers{3};
    auto display = std::make_shared<StubDisplayWithMockBuffers>(nbuffers);
    auto mock_scene = std::make_shared<NiceMock<mtd::MockScene>>();
    auto db_compositor_factory = std::make_shared<mtd::NullDisplayBufferCompositorFactory>();
    auto mock_report = std::make_shared<testing::NiceMock<mtd::MockCompositorReport>>();

    EXPECT_CALL(*mock_report, started())
        .Times(1);
    EXPECT_CALL(*mock_report, stopped())
        .Times(1);
    EXPECT_CALL(*mock_scene, add_observer(_))
        .Times(1);
    EXPECT_CALL(*mock_scene, remove_observer(_))
        .Times(1);
    EXPECT_CALL(*mock_scene, scene_elements_for(_))
        .Times(AtLeast(0))
        .WillRepeatedly(Return(mc::SceneElementSequence{}));

    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, mock_scene, null_display_listener, mock_report, stub_cursor, default_delay, true};

    compositor.start();
    compositor.start();
    compositor.stop();
    compositor.stop();
}

TEST(MultiThreadedCompositor, cleans_up_after_throw_in_start)
{
    unsigned int const nbuffers{3};

    auto display = std::make_shared<StubDisplayWithMockBuffers>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<RecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    scene->throw_on_add_observer(true);

    EXPECT_THROW(compositor.start(), std::runtime_error);

    scene->throw_on_add_observer(false);

    /* No point in running the rest of the test if it throws again */
    ASSERT_NO_THROW(compositor.start());

    /* The minimum number of records here should be nbuffers *2, since we are checking for
     * presence of at least one additional rogue compositor thread per display buffer
     * However to avoid timing considerations like one good thread compositing the display buffer
     * twice before the rogue thread gets a chance to, an arbitrary number of records are gathered
     */
    unsigned int min_number_of_records = 100;

    /* Timeout here in case the exception from setting the scene callback put the compositor
     * in a bad state that did not allow it to composite (hence no records gathered)
     */
    auto time_out = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!db_compositor_factory->enough_records_gathered(nbuffers, min_number_of_records) &&
           std::chrono::steady_clock::now() <= time_out)
    {
        scene->emit_change_event();
        std::this_thread::yield();
    }

    /* Check expectation in case a timeout happened */
    EXPECT_TRUE(db_compositor_factory->enough_records_gathered(nbuffers, min_number_of_records));

    compositor.stop();

    /* Only one thread should be rendering each display buffer
     * If the compositor failed to cleanup correctly more than one thread could be
     * compositing the same display buffer
     */
    EXPECT_TRUE(db_compositor_factory->each_buffer_rendered_in_single_thread());
}

#ifndef MIR_DONT_USE_PTHREAD_GETNAME_NP
TEST(MultiThreadedCompositor, names_compositor_threads)
#else
TEST(MultiThreadedCompositor, DISABLED_names_compositor_threads)
#endif
{
    using namespace testing;

    unsigned int const nbuffers{3};

    auto display = std::make_shared<StubDisplayWithMockBuffers>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<ThreadNameDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();

    unsigned int const min_number_of_thread_names = 10;

    while (db_compositor_factory->num_thread_names_gathered() < min_number_of_thread_names)
        scene->emit_change_event();

    compositor.stop();

    auto const& thread_names = db_compositor_factory->thread_names;

    for (size_t i = 0; i < thread_names.size(); ++i)
        EXPECT_THAT(thread_names[i], Eq("Mir/Comp")) << "i=" << i;
}

TEST(MultiThreadedCompositor, registers_and_unregisters_with_scene)
{
    using namespace testing;
    unsigned int const nbuffers{3};
    auto display = std::make_shared<StubDisplayWithMockBuffers>(nbuffers);
    auto mock_scene = std::make_shared<NiceMock<mtd::MockScene>>();
    auto db_compositor_factory = std::make_shared<mtd::NullDisplayBufferCompositorFactory>();
    auto mock_report = std::make_shared<testing::NiceMock<mtd::MockCompositorReport>>();

    EXPECT_CALL(*mock_scene, register_compositor(_))
        .Times(nbuffers);
    mc::MultiThreadedCompositor compositor{
        display, db_compositor_factory, mock_scene, null_display_listener, mock_report, stub_cursor, default_delay, true};

    compositor.start();

    Mock::VerifyAndClearExpectations(mock_scene.get());

    EXPECT_CALL(*mock_scene, unregister_compositor(_))
        .Times(nbuffers);

    compositor.stop();
}

TEST(MultiThreadedCompositor, notifies_about_display_additions_and_removals)
{
    using namespace testing;
    unsigned int const nbuffers{3};
    auto display = std::make_shared<StubDisplayWithMockBuffers>(nbuffers);
    auto stub_scene = std::make_shared<NiceMock<StubScene>>();
    auto mock_display_listener = std::make_shared<MockDisplayListener>();
    auto db_compositor_factory = std::make_shared<mtd::NullDisplayBufferCompositorFactory>();
    auto mock_report = std::make_shared<testing::NiceMock<mtd::MockCompositorReport>>();

    mc::MultiThreadedCompositor compositor{
        display, db_compositor_factory, stub_scene, mock_display_listener, mock_report, stub_cursor, default_delay, true};

    EXPECT_CALL(*mock_display_listener, add_display(_)).Times(nbuffers);

    compositor.start();
    Mock::VerifyAndClearExpectations(mock_display_listener.get());

    EXPECT_CALL(*mock_display_listener, remove_display(_)).Times(nbuffers);
    compositor.stop();
}

TEST(MultiThreadedCompositor, when_compositor_thread_fails_start_reports_error)
{
    using namespace testing;
    unsigned int const nbuffers{3};
    auto display = std::make_shared<StubDisplayWithMockBuffers>(nbuffers);
    auto stub_scene = std::make_shared<NiceMock<StubScene>>();
    auto mock_display_listener = std::make_shared<MockDisplayListener>();
    auto db_compositor_factory = std::make_shared<mtd::NullDisplayBufferCompositorFactory>();
    auto mock_report = std::make_shared<testing::NiceMock<mtd::MockCompositorReport>>();

    mc::MultiThreadedCompositor compositor{
        display, db_compositor_factory, stub_scene, mock_display_listener, mock_report, stub_cursor, default_delay, true};

    EXPECT_CALL(*mock_display_listener, add_display(_))
        .WillRepeatedly(Throw(std::runtime_error("Failed to add display")));

    EXPECT_THROW(compositor.start(), std::runtime_error);
}

//LP: 1481418
TEST(MultiThreadedCompositor, can_schedule_from_display_observer_when_adding_display)
{
    using namespace testing;
    unsigned int const nbuffers{3};
    auto display = std::make_shared<StubDisplayWithMockBuffers>(nbuffers);
    auto stub_scene = std::make_shared<NiceMock<StubScene>>();
    auto mock_display_listener = std::make_shared<NiceMock<MockDisplayListener>>();
    auto db_compositor_factory = std::make_shared<mtd::NullDisplayBufferCompositorFactory>();
    auto mock_report = std::make_shared<testing::NiceMock<mtd::MockCompositorReport>>();

    ON_CALL(*mock_display_listener, add_display(_))
        .WillByDefault([&]{ stub_scene->emit_change_event(); });

    mc::MultiThreadedCompositor compositor{
        display, db_compositor_factory, stub_scene, mock_display_listener, mock_report, stub_cursor, default_delay, true};
    compositor.start();
}

TEST(MultiThreadedCompositor, can_schedule_from_display_observer_when_removing_display)
{
    using namespace testing;
    unsigned int const nbuffers{3};
    auto display = std::make_shared<StubDisplayWithMockBuffers>(nbuffers);
    auto stub_scene = std::make_shared<NiceMock<StubScene>>();
    auto mock_display_listener = std::make_shared<NiceMock<MockDisplayListener>>();
    auto db_compositor_factory = std::make_shared<mtd::NullDisplayBufferCompositorFactory>();
    auto mock_report = std::make_shared<testing::NiceMock<mtd::MockCompositorReport>>();

    ON_CALL(*mock_display_listener, remove_display(_))
        .WillByDefault([&]{ stub_scene->emit_change_event(); });

    mc::MultiThreadedCompositor compositor{
        display, db_compositor_factory, stub_scene, mock_display_listener, mock_report, stub_cursor, default_delay, true};
    compositor.start();
}

TEST(MultiThreadedCompositor, checks_if_cursor_needs_compositing)
{
    using namespace testing;
    using namespace std::literals::chrono_literals;

    unsigned int const nbuffers = 1;

    auto display = std::make_shared<mtd::StubDisplay>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<RecordingDisplayBufferCompositorFactory>();
    auto const mock_cursor = std::make_shared<mtd::MockCursor>();
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, mock_cursor, default_delay, true};

    EXPECT_CALL(*mock_cursor, needs_compositing()).Times(1).WillOnce(Return(false));
    compositor.start();
    std::this_thread::sleep_for(100ms);

    compositor.stop();
}

TEST(MultiThreadedCompositor, gets_renderable_if_cursor_needs_compositing)
{
    using namespace testing;
    using namespace std::literals::chrono_literals;

    unsigned int const nbuffers = 1;

    auto display = std::make_shared<mtd::StubDisplay>(nbuffers);
    auto scene = std::make_shared<StubScene>();
    auto db_compositor_factory = std::make_shared<RecordingDisplayBufferCompositorFactory>();
    auto const mock_cursor = std::make_shared<mtd::MockCursor>();
    mc::MultiThreadedCompositor compositor{display, db_compositor_factory, scene, null_display_listener, null_report, mock_cursor, default_delay, true};

    EXPECT_CALL(*mock_cursor, needs_compositing()).Times(1).WillOnce(Return(true));
    EXPECT_CALL(*mock_cursor, renderable()).Times(1).WillOnce(Return(std::make_shared<mtd::StubRenderable>()));
    compositor.start();
    std::this_thread::sleep_for(100ms);

    compositor.stop();
}

TEST(MultiThreadedCompositor, failed_posts_schedule_recovery_frames_until_post_succeeds)
{
    using namespace testing;

    auto display = std::make_shared<ScriptedDisplay>();
    auto& group = display->group;
    EXPECT_CALL(group, next_post_result())
        .WillOnce(Return(false))
        .WillOnce(Return(false))
        .WillRepeatedly(Return(true));
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();

    /* Each failed post schedules a recovery frame without any client damage,
     * and repeated failures keep recovery active */
    ASSERT_TRUE(group.wait_for_posts(3, 2s));
    EXPECT_THAT(
        factory->recorded_modes(),
        ElementsAre(
            mc::CompositionMode::normal,
            mc::CompositionMode::recovery,
            mc::CompositionMode::recovery));

    /* Recovery ended after the recovery frame was posted successfully;
     * no further frames without damage
     */
    EXPECT_FALSE(group.wait_for_posts(4, 100ms));

    /* The next frame (triggered by damage) is composed normally again */
    scene->emit_change_event();
    ASSERT_TRUE(group.wait_for_posts(4, 2s));
    EXPECT_THAT(
        factory->recorded_modes(),
        ElementsAre(
            mc::CompositionMode::normal,
            mc::CompositionMode::recovery,
            mc::CompositionMode::recovery,
            mc::CompositionMode::normal));

    compositor.stop();
}

TEST(MultiThreadedCompositor, hardware_refresh_posts_only_its_group_without_sampling_or_rendering)
{
    using namespace testing;
    struct TwoGroupDisplay : ScriptedDisplay
    {
        void for_each_display_sync_group(std::function<void(mg::DisplaySyncGroup&)> const& f) override
        {
            f(group);
            f(other_group);
        }
        NiceMock<ScriptedDisplaySyncGroup> other_group;
    };

    auto display = std::make_shared<TwoGroupDisplay>();
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, false};

    EXPECT_CALL(display->other_group, next_post_result()).Times(0);
    compositor.start();
    display->group.refresh();
    ASSERT_TRUE(display->group.wait_for_posts(1, 2s));
    compositor.stop();

    EXPECT_THAT(factory->recorded_modes(), IsEmpty());
    EXPECT_THAT(scene->snapshot_count.load(), Eq(2u)); // One startup snapshot per group.
    EXPECT_THAT(display->group.count_posts(), Eq(1u));
}

TEST(MultiThreadedCompositor, hardware_refresh_during_rendering_shares_the_scene_post)
{
    using namespace testing;
    auto display = std::make_shared<ScriptedDisplay>();
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    factory->composite_result = [&] { display->group.refresh(); return true; };
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();
    ASSERT_TRUE(display->group.wait_for_posts(1, 2s));
    EXPECT_FALSE(display->group.wait_for_posts(2, 100ms));
    compositor.stop();

    EXPECT_THAT(factory->recorded_modes(), ElementsAre(mc::CompositionMode::normal));
    EXPECT_THAT(scene->snapshot_count.load(), Eq(2u));
}

TEST(MultiThreadedCompositor, hardware_refresh_posts_even_if_composite_produces_no_frame)
{
    using namespace testing;
    auto display = std::make_shared<ScriptedDisplay>();
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    factory->composite_result = [&] { display->group.refresh(); return false; };
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();
    ASSERT_TRUE(display->group.wait_for_posts(1, 2s));
    EXPECT_FALSE(display->group.wait_for_posts(2, 100ms));
    compositor.stop();
    EXPECT_THAT(factory->recorded_modes(), ElementsAre(mc::CompositionMode::normal));
}

TEST(MultiThreadedCompositor, no_post_if_composite_produces_no_frame_without_hardware_refresh)
{
    using namespace testing;
    auto display = std::make_shared<ScriptedDisplay>();
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    std::promise<void> rendered;
    auto rendered_future = rendered.get_future();
    factory->composite_result = [&] { rendered.set_value(); return false; };
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();
    ASSERT_THAT(rendered_future.wait_for(2s), Eq(std::future_status::ready));
    compositor.stop();
    EXPECT_THAT(display->group.count_posts(), Eq(0u));
}

TEST(MultiThreadedCompositor, scene_damage_during_scene_snapshot_is_not_lost)
{
    using namespace testing;
    struct DamagingScene : StubScene
    {
        mc::SceneElementSequence scene_elements_for(mc::CompositorID id) override
        {
            auto elements = StubScene::scene_elements_for(id);
            if (snapshot_count == 2)
                emit_change_event();
            return elements;
        }
    };
    auto display = std::make_shared<ScriptedDisplay>();
    auto scene = std::make_shared<DamagingScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();
    ASSERT_TRUE(display->group.wait_for_posts(2, 2s));
    compositor.stop();
    EXPECT_THAT(
        factory->recorded_modes(), ElementsAre(mc::CompositionMode::normal, mc::CompositionMode::normal));
}

TEST(MultiThreadedCompositor, hardware_refresh_during_post_is_not_lost)
{
    using namespace testing;
    auto display = std::make_shared<ScriptedDisplay>();
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    EXPECT_CALL(display->group, next_post_result())
        .WillOnce([&] { display->group.refresh(); return true; })
        .WillRepeatedly(Return(true));
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, false};

    compositor.start();
    display->group.refresh();
    ASSERT_TRUE(display->group.wait_for_posts(2, 2s));
    compositor.stop();
    EXPECT_THAT(factory->recorded_modes(), IsEmpty());
    EXPECT_THAT(display->group.count_posts(), Eq(2u));
}

TEST(MultiThreadedCompositor, failed_hardware_refresh_renders_scene_and_keeps_retrying_without_new_frames)
{
    using namespace testing;
    auto display = std::make_shared<ScriptedDisplay>();
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    bool first_frame = true;
    factory->composite_result = [&] { return !std::exchange(first_frame, false); };
    EXPECT_CALL(display->group, next_post_result())
        .WillOnce(Return(false))
        .WillRepeatedly(Return(true));
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, false};

    compositor.start();
    display->group.refresh();
    ASSERT_TRUE(display->group.wait_for_posts(2, 2s));
    EXPECT_FALSE(display->group.wait_for_posts(3, 100ms));
    scene->emit_change_event();
    ASSERT_TRUE(display->group.wait_for_posts(3, 2s));
    compositor.stop();
    EXPECT_THAT(
        factory->recorded_modes(),
        ElementsAre(mc::CompositionMode::recovery, mc::CompositionMode::recovery, mc::CompositionMode::normal));
}

TEST(MultiThreadedCompositor, hardware_refresh_handler_is_scoped_to_compositor_thread_lifetime)
{
    auto display = std::make_shared<ScriptedDisplay>();
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    {
        mc::MultiThreadedCompositor compositor{
            display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, false};
        for (int i = 0; i != 2; ++i)
        {
            compositor.start();
            EXPECT_TRUE(display->group.has_refresh_handler());
            compositor.stop();
            EXPECT_FALSE(display->group.has_refresh_handler());
            display->group.refresh();
        }
    }
    EXPECT_FALSE(display->group.has_refresh_handler());
    display->group.refresh();
}

TEST(MultiThreadedCompositor, hardware_refresh_handler_is_cleared_if_start_fails)
{
    auto display = std::make_shared<ScriptedDisplay>();
    auto scene = std::make_shared<StubScene>();
    scene->throw_on_add_observer(true);
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, false};

    EXPECT_THROW(compositor.start(), std::runtime_error);
    EXPECT_FALSE(display->group.has_refresh_handler());
    display->group.refresh();
}

TEST(MultiThreadedCompositor, stop_during_recovery_stops_compositing)
{
    using namespace testing;

    auto display = std::make_shared<ScriptedDisplay>();
    auto& group = display->group;
    ON_CALL(group, next_post_result()).WillByDefault(Return(false));
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();

    ASSERT_TRUE(group.wait_for_posts(3, 2s));

    compositor.stop();

    /* No further compositing after stop */
    auto const posts_at_stop = group.count_posts();
    EXPECT_FALSE(group.wait_for_posts(posts_at_stop + 1, 100ms));
}

TEST(MultiThreadedCompositor, recovery_retries_are_paced)
{
    using namespace testing;
    constexpr auto minimum_retry_interval = 16ms;

    auto display = std::make_shared<ScriptedDisplay>();
    auto& group = display->group;
    ON_CALL(group, next_post_result()).WillByDefault(Return(false));
    auto scene = std::make_shared<StubScene>();
    auto factory = std::make_shared<ModeRecordingDisplayBufferCompositorFactory>();
    mc::MultiThreadedCompositor compositor{
        display, factory, scene, null_display_listener, null_report, stub_cursor, default_delay, true};

    compositor.start();

    ASSERT_TRUE(group.wait_for_posts(1, 2s));
    auto const sample_start = std::chrono::steady_clock::now();
    auto const posts_at_start = group.count_posts();
    std::this_thread::sleep_for(100ms);
    auto const posts_after = group.count_posts();
    auto const elapsed = std::chrono::steady_clock::now() - sample_start;

    // Allow one post at the sampling boundary.
    auto const max_posts = elapsed / minimum_retry_interval + 1;
    EXPECT_LE(posts_after - posts_at_start, max_posts);

    compositor.stop();
}
