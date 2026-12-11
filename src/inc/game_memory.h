#pragma once
#include <cstddef>
#include <cstdint>
#include <utility>

// Use Vagante's allocator for objects its destructor will delete
template<class T, class Constructor, class... Args>
T* ConstructGameObject(uintptr_t base, Constructor construct, Args&&... args) {
    auto allocate = reinterpret_cast<void*(__cdecl*)(size_t)>(base + 0x4CCFA2);
    auto release = reinterpret_cast<void(__cdecl*)(void*, size_t)>(base + 0x4CCF94);
    auto memory = static_cast<T*>(allocate(sizeof(T)));
    try {
        construct(memory, std::forward<Args>(args)...);
        return memory;
    }
    catch (...) {
        release(memory, sizeof(T));
        throw;
    }
}
