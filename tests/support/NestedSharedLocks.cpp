#include "support/NestedSharedLocks.h"

#if defined(__linux__)

    #include <dlfcn.h>
    #include <pthread.h>

    #include <algorithm>
    #include <array>
    #include <atomic>
    #include <cstddef>

namespace
{
std::atomic<bool> counting{false};
std::atomic<int> nested{0};
std::atomic<int> total{0};

/** The locks that this thread holds shared. No allocation: the audio thread takes locks, too. */
struct Held
{
    std::array<pthread_rwlock_t*, 32> locks{};
    std::size_t size = 0;
};
thread_local Held held;

using LockFunction = int (*) (pthread_rwlock_t*);

LockFunction original (const char* name)
{
    return reinterpret_cast<LockFunction> (dlsym (RTLD_NEXT, name));
}
} // namespace

// libstdc++'s std::shared_mutex calls these; the definitions of the executable come before those of the C library.
extern "C" int pthread_rwlock_rdlock (pthread_rwlock_t* lock) noexcept
{
    static const auto lockShared = original ("pthread_rwlock_rdlock");
    auto* const end = held.locks.data() + held.size;
    if (counting.load())
    {
        ++total;
        if (std::find (held.locks.data(), end, lock) != end)
            ++nested;
    }
    const int result = lockShared (lock);
    if (result == 0 && held.size < held.locks.size())
        held.locks[held.size++] = lock;
    return result;
}

extern "C" int pthread_rwlock_unlock (pthread_rwlock_t* lock) noexcept
{
    static const auto unlock = original ("pthread_rwlock_unlock");
    auto* const end = held.locks.data() + held.size;
    if (auto* const found = std::find (held.locks.data(), end, lock); found != end)
    {
        std::copy (found + 1, end, found);
        --held.size;
    }
    return unlock (lock);
}

namespace vibe::test
{
NestedSharedLockCounter::NestedSharedLockCounter()
{
    nested = 0;
    total = 0;
    counting = true;
}

NestedSharedLockCounter::~NestedSharedLockCounter()
{
    counting = false;
}

int NestedSharedLockCounter::count() const
{
    return nested.load();
}

int NestedSharedLockCounter::sharedLocks() const
{
    return total.load();
}
} // namespace vibe::test

#endif
