#include <algorithm>
#include <cstdlib>
#include <list>
#include <mutex>

#include <sihd/util/AtExit.hpp>
#include <sihd/util/Logger.hpp>

namespace sihd::util::atexit
{

namespace
{

bool g_installed = false;
std::mutex g_runnable_mutex;
std::list<IRunnable *> g_runnables;

IRunnable *pop_handler()
{
    std::lock_guard lock(g_runnable_mutex);
    if (g_runnables.empty())
        return nullptr;
    IRunnable *runnable = g_runnables.front();
    g_runnables.pop_front();
    return runnable;
}

} // namespace

void add_handler(IRunnable *ptr)
{
    std::lock_guard lock(g_runnable_mutex);
    if (std::ranges::contains(g_runnables, ptr) == false)
        g_runnables.push_back(ptr);
}

void remove_handler(IRunnable *ptr)
{
    std::lock_guard lock(g_runnable_mutex);
    std::erase(g_runnables, ptr);
}

void clear_handlers()
{
    std::lock_guard lock(g_runnable_mutex);
    for (IRunnable *runnable : g_runnables)
    {
        delete runnable;
    }
    g_runnables.clear();
}

// logger's fprintf not called because stream are flushed clean after exit
void exit_callback()
{
    if (g_installed == false)
        return;
    // popped one by one: a running handler may add or remove others, the lock is never held while it runs
    while (IRunnable *runnable = pop_handler())
    {
        try
        {
            runnable->run();
        }
        catch (const std::exception & e)
        {
            SIHD_CERR("AtExit: error while running exit handler: {}\n", e.what());
        }
        catch (...)
        {
            SIHD_CERR("AtExit: error while running exit handler - non standard exception\n");
        }
        // a handler adding itself back would stay listed after its deletion
        remove_handler(runnable);
        delete runnable;
    }
}

bool install()
{
    if (g_installed == false)
    {
        int ret = std::atexit(exit_callback);
        if (ret != 0)
            return false;
        g_installed = true;
    }
    return g_installed;
}

} // namespace sihd::util::atexit
