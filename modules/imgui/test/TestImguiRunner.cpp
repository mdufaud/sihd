#include <imgui.h>

#include <stdexcept>

#include <gtest/gtest.h>

#include <sihd/imgui/ImguiRunner.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/build.hpp>

namespace test
{
using namespace sihd::imgui;
using namespace sihd::util;

namespace
{

class FakeBackend: public IImguiBackend
{
    public:
        void new_frame() override {}
        bool should_close() override { return false; }
        void poll() override {}
        void pre_render() override {}
        void post_render() override {}
        void shutdown() override { ++shutdown_calls; }
        void terminate() override { ++terminate_calls; }

        int shutdown_calls = 0;
        int terminate_calls = 0;
};

class FakeRenderer: public IImguiRenderer
{
    public:
        void new_frame() override {}
        void render(ImDrawData *) override {}
        void shutdown() override { ++shutdown_calls; }
        void resize() override {}
        void set_clear_color(ImVec4 *) override {}
        ImVec4 *get_clear_color() override { return nullptr; }

        int shutdown_calls = 0;
};

} // namespace

class TestImguiRunner: public ::testing::Test
{
    protected:
        TestImguiRunner() { LoggerManager::stream(); }

        virtual ~TestImguiRunner() { LoggerManager::clear_loggers(); }

        void SetUp() override
        {
            if constexpr (build::is_emscripten)
                GTEST_SKIP() << "the browser runs the frames after run() unwinds the stack";
        }

        void setup_gui()
        {
            ASSERT_TRUE(_runner.init_imgui());
            ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            ImGui::GetIO().DisplaySize = ImVec2(100.0f, 100.0f);
            _runner.set_backend(&_backend);
            _runner.set_renderer(&_renderer);
        }

        // the gui closes itself on its third frame
        void run_until_the_gui_closes()
        {
            ASSERT_NO_FATAL_FAILURE(this->setup_gui());
            _runner.set_build_frame([this] { return ++_frames < 3; });
            ASSERT_TRUE(_runner.run());
        }

        FakeBackend _backend;
        FakeRenderer _renderer;
        ImguiRunner _runner {"imgui-runner"};
        int _frames = 0;
};

TEST_F(TestImguiRunner, test_runner_stops_when_the_gui_closes)
{
    ASSERT_NO_FATAL_FAILURE(run_until_the_gui_closes());

    EXPECT_EQ(_frames, 3);
    EXPECT_FALSE(_runner.is_running());
}

TEST_F(TestImguiRunner, test_runner_refuses_to_run_again_without_imgui)
{
    ASSERT_NO_FATAL_FAILURE(run_until_the_gui_closes());

    EXPECT_FALSE(_runner.run());
    EXPECT_EQ(_frames, 3);
}

TEST_F(TestImguiRunner, test_runner_shuts_the_gui_down_when_a_frame_throws)
{
    ASSERT_NO_FATAL_FAILURE(this->setup_gui());
    _runner.set_build_frame([]() -> bool { throw std::runtime_error("frame failed"); });

    try
    {
        (void)_runner.run();
    }
    catch (const std::runtime_error &)
    {
    }
    const bool context_left = ImGui::GetCurrentContext() != nullptr;
    if (context_left)
        ImGui::DestroyContext();

    EXPECT_EQ(_renderer.shutdown_calls, 1);
    EXPECT_EQ(_backend.shutdown_calls, 1);
    EXPECT_EQ(_backend.terminate_calls, 1);
    EXPECT_FALSE(context_left);
    EXPECT_FALSE(_runner.is_running());
}

} // namespace test
