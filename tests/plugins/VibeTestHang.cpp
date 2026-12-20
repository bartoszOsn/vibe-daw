// VibeTestHang: a stand-in for a VST3 whose library hangs while it is loaded (T-039 review, finding 1). Linux only.
// It is not a real plugin: the bundle holds only this shared library, without moduleinfo.json, so a scanner must
// load it, and the library's constructor never returns. Only for plugin scan tests (in a scanner child process).

#include <unistd.h>

namespace
{
[[gnu::constructor]] void hangWhileLoading()
{
    for (;;)
        ::pause();
}
} // namespace
