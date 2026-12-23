#pragma once

// Counts heap allocations made through the global operator new on the current thread (T-045: the sampler's audio
// callback must not allocate). AllocationCounter.cpp replaces the global operator new/delete of the test binary
// with malloc/free plus a thread-local counter; nothing else changes.
//
// Only operator new/new[] (with their nothrow and sized forms, which forward here) are counted. Not counted:
// std::malloc/calloc/realloc called directly (JUCE containers such as juce::Array/HeapBlock, and
// juce::AudioBuffer::setSize, allocate this way) and the over-aligned operator new (std::align_val_t), which stays
// the library's. A zero count therefore proves "no operator new", not "no heap allocation at all".

namespace vibe::test
{
/** Counts operator new calls on the constructing thread while it is alive (not nestable). */
class ScopedAllocationCount final
{
public:
    ScopedAllocationCount() noexcept;
    ~ScopedAllocationCount();

    ScopedAllocationCount (const ScopedAllocationCount&) = delete;
    ScopedAllocationCount& operator= (const ScopedAllocationCount&) = delete;

    /** Allocations counted so far. */
    [[nodiscard]] long count() const noexcept { return allocations; }

private:
    long allocations = 0;
};
} // namespace vibe::test
