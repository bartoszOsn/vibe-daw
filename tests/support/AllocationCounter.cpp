#include "support/AllocationCounter.h"

#include <cstdlib>
#include <new>

namespace
{
thread_local long* currentCounter = nullptr;

void* allocate (std::size_t size)
{
    if (currentCounter != nullptr)
        ++*currentCounter;
    if (void* memory = std::malloc (size == 0 ? 1 : size))
        return memory;
    throw std::bad_alloc();
}
} // namespace

namespace vibe::test
{
ScopedAllocationCount::ScopedAllocationCount() noexcept
{
    currentCounter = &allocations;
}

ScopedAllocationCount::~ScopedAllocationCount()
{
    currentCounter = nullptr;
}
} // namespace vibe::test

// Replacement global allocation functions ([replacement.functions]). The nothrow and sized forms of the standard
// library forward to these; the over-aligned forms are left alone (their new/delete pair stays the library's).
// NOLINTBEGIN(misc-new-delete-overloads)
void* operator new (std::size_t size)
{
    return allocate (size);
}

void* operator new[] (std::size_t size)
{
    return allocate (size);
}

void operator delete (void* memory) noexcept
{
    std::free (memory);
}

void operator delete[] (void* memory) noexcept
{
    std::free (memory);
}

void operator delete (void* memory, std::size_t) noexcept
{
    std::free (memory);
}

void operator delete[] (void* memory, std::size_t) noexcept
{
    std::free (memory);
}
// NOLINTEND(misc-new-delete-overloads)
