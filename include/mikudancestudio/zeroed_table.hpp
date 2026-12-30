#pragma once

#include <cstddef>
#include <cstdlib>
#include <new>

namespace mikudancestudio::mdl {

// A zeroed table for ::operator delete (which is free() in the C++ runtimes used
// here).  Pages nobody touches cost nothing, unlike with new and memset.
template <class T> T* NewZeroed(std::size_t count) {
    void* const memory = std::calloc(count, sizeof(T));
    if (memory == nullptr)
        throw std::bad_alloc();
    return static_cast<T*>(memory);
}

} // namespace mikudancestudio::mdl
