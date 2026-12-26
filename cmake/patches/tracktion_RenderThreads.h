// Vibe DAW patch (T-213), see cmake/Dependencies.cmake: put in front of tracktion_NodeRenderContext.cpp and
// tracktion_graph's tracktion_Threads.cpp.
#ifndef VIBE_RENDER_THREADS
#define VIBE_RENDER_THREADS
namespace vibe
{
/** While one exists, the graph threads that this thread creates belong to a render. */
class ScopedRenderThreads final
{
public:
    ScopedRenderThreads() noexcept { ++count(); }
    ~ScopedRenderThreads() { --count(); }
    ScopedRenderThreads (const ScopedRenderThreads&) = delete;
    ScopedRenderThreads& operator= (const ScopedRenderThreads&) = delete;

    static bool isActive() noexcept { return count() > 0; }

private:
    static int& count() noexcept
    {
        thread_local int scopes = 0;
        return scopes;
    }
};
} // namespace vibe
#endif
