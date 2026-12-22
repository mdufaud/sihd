#include <sihd/imgui/ImguiRunner.hpp>
#include <sihd/sys/platform.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/NamedFactory.hpp>

#if defined(__SIHD_EMSCRIPTEN__)
# include <emscripten.h>
#endif

using namespace sihd::util;

namespace sihd::imgui
{

SIHD_REGISTER_FACTORY(ImguiRunner)

SIHD_NEW_LOGGER("sihd::imgui");

ImguiRunner::ImguiRunner(const std::string & name, Node *parent):
    Named(name, parent),
    _running(false),
    _gui_running(false),
    _imgui_renderer_ptr(nullptr),
    _imgui_backend_ptr(nullptr)
{
}

ImguiRunner::~ImguiRunner()
{
#if defined(__SIHD_EMSCRIPTEN__)
    // no frame may run on a destroyed runner
    emscripten_cancel_main_loop();
#endif
    this->stop();
}

void ImguiRunner::_emscripten_loop(void *arg)
{
    if (arg != nullptr)
    {
        ImguiRunner *imgui = (ImguiRunner *)arg;
        imgui->_loop_once();
    }
}

bool ImguiRunner::run()
{
    if (_imgui_backend_ptr == nullptr || _imgui_renderer_ptr == nullptr)
    {
        SIHD_LOG(error, "ImguiRunner: backend and renderer must be set before run()");
        return false;
    }
    // the shutdown of a previous run destroyed the imgui context
    if (ImGui::GetCurrentContext() == nullptr)
    {
        SIHD_LOG(error, "ImguiRunner: init_imgui() must be called before run()");
        return false;
    }
    {
        std::lock_guard guard(_mutex);
        if (_running)
            return true;
        _running = true;
    }
    if constexpr (util::build::is_emscripten)
    {
#if defined(__SIHD_EMSCRIPTEN__)
        constexpr int emscripten_fps = 0;
        constexpr bool infinite_loop = true;
        emscripten_set_main_loop_arg(ImguiRunner::_emscripten_loop, this, emscripten_fps, infinite_loop);
#endif
    }
    else
    {
        const Defer done([this] {
            std::lock_guard guard(_mutex);
            _running = false;
        });
        this->_loop();
    }
    return true;
}

bool ImguiRunner::stop()
{
    std::lock_guard guard(_mutex);
    // on the web the next frame sees it, shuts the gui down and cancels the browser loop
    _running = false;
    return true;
}

bool ImguiRunner::is_running() const
{
    return _running;
}

bool ImguiRunner::init_imgui()
{
    IMGUI_CHECKVERSION();
    ImGuiContext *ctx = ImGui::CreateContext();
    if (ctx == nullptr)
        return false;
    ImGuiIO & io = ImGui::GetIO();
    (void)io;

    ImGui::StyleColorsDark();
    return true;
}

void ImguiRunner::_loop_once()
{
    _imgui_backend_ptr->poll();
    _gui_running = _imgui_backend_ptr->should_close() == false;
    if (_running && _gui_running)
    {
        this->_new_frame();
        // _render() must always follow _new_frame(): every ImGui::NewFrame() needs ImGui::Render() or
        // imgui's internal state (frame counter, draw lists) gets corrupted
        _gui_running = this->_build_frame();
        this->_render();
    }
    if constexpr (util::build::is_emscripten)
    {
        if (!_running || !_gui_running)
        {
            this->_shutdown();
            {
                std::lock_guard guard(_mutex);
                _running = false;
            }
            // the browser calls this frame until the loop is cancelled: a shut down gui must not run again
#if defined(__SIHD_EMSCRIPTEN__)
            emscripten_cancel_main_loop();
#endif
        }
    }
}

void ImguiRunner::_loop()
{
    _gui_running = true;
    try
    {
        while (_running && _gui_running)
            this->_loop_once();
    }
    catch (...)
    {
        // the terminal or the window is given back before the exception goes on
        this->_shutdown();
        throw;
    }
    this->_shutdown();
}

bool ImguiRunner::_new_frame()
{
    _imgui_renderer_ptr->new_frame();
    _imgui_backend_ptr->new_frame();
    ImGui::NewFrame();
    return true;
}

bool ImguiRunner::_build_frame()
{
    if (_build_frame_method)
        return _build_frame_method();
    return false;
}

bool ImguiRunner::_render()
{
    ImGui::Render();
    _imgui_backend_ptr->pre_render();
    _imgui_renderer_ptr->render(ImGui::GetDrawData());
    _imgui_backend_ptr->post_render();
    return true;
}

void ImguiRunner::_shutdown()
{
    // Official ImGui order: renderer first, then backend
    _imgui_renderer_ptr->shutdown();
    _imgui_backend_ptr->shutdown();
    ImGui::DestroyContext();
    _imgui_backend_ptr->terminate();
}

void ImguiRunner::set_renderer(IImguiRenderer *renderer)
{
    _imgui_renderer_ptr = renderer;
}

void ImguiRunner::set_backend(IImguiBackend *backend)
{
    _imgui_backend_ptr = backend;
}

void ImguiRunner::set_build_frame(std::function<bool()> method)
{
    _build_frame_method = std::move(method);
}

} // namespace sihd::imgui