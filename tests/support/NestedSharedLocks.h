#pragma once

namespace vibe::test
{
#if defined(__linux__)
/** T-233: counts, in all threads while it exists, how often a thread takes a std::shared_mutex shared that it holds shared
    already. The standard forbids that. Linux lets it pass, but on Windows the second lock waits behind a thread that waits
    to take the mutex exclusively, which waits for the first: both wait forever. */
class NestedSharedLockCounter final
{
public:
    NestedSharedLockCounter();
    ~NestedSharedLockCounter();
    NestedSharedLockCounter (const NestedSharedLockCounter&) = delete;
    NestedSharedLockCounter& operator= (const NestedSharedLockCounter&) = delete;

    [[nodiscard]] int count() const;
    /** Of any mutex, nested or not: shows that the counter sees them. */
    [[nodiscard]] int sharedLocks() const;
};
#endif
} // namespace vibe::test
