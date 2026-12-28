#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>

namespace {

constexpr std::size_t kDefaultAlignment = alignof(std::max_align_t);
constexpr std::size_t kPointerHeader = sizeof(void*);

void* allocate_process_heap(
    std::size_t size,
    std::size_t alignment) noexcept {
    if (alignment < kPointerHeader) {
        alignment = kPointerHeader;
    }
    if ((alignment & (alignment - 1)) != 0) {
        return nullptr;
    }
    const std::size_t payload_size = size == 0 ? 1 : size;
    const std::size_t overhead = alignment - 1 + kPointerHeader;
    if (payload_size >
        (std::numeric_limits<std::size_t>::max)() - overhead) {
        return nullptr;
    }
    void* block = HeapAlloc(
        GetProcessHeap(), 0, payload_size + overhead);
    if (block == nullptr) {
        return nullptr;
    }
    const std::uintptr_t begin =
        reinterpret_cast<std::uintptr_t>(block) + kPointerHeader;
    const std::uintptr_t aligned =
        (begin + (alignment - 1)) &
        ~static_cast<std::uintptr_t>(alignment - 1);
    reinterpret_cast<void**>(aligned)[-1] = block;
    return reinterpret_cast<void*>(aligned);
}

void free_process_heap(void* pointer) noexcept {
    if (pointer == nullptr) {
        return;
    }
    void* block = reinterpret_cast<void**>(pointer)[-1];
    (void)HeapFree(GetProcessHeap(), 0, block);
}

void* allocate_or_throw(
    std::size_t size,
    std::size_t alignment) {
    void* pointer = allocate_process_heap(size, alignment);
    if (pointer == nullptr) {
        throw std::bad_alloc();
    }
    return pointer;
}

}  // namespace

// The fixture deliberately puts the real service in a DLL and its consumer in
// an EXE, each with the repository's static MSVC CRT. Route replaceable
// allocation through the process heap so STL values returned through the
// public ResourceServicePort seam can be destroyed in the other module.
void* operator new(std::size_t size) {
    return allocate_or_throw(size, kDefaultAlignment);
}

void* operator new[](std::size_t size) {
    return allocate_or_throw(size, kDefaultAlignment);
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return allocate_process_heap(size, kDefaultAlignment);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return allocate_process_heap(size, kDefaultAlignment);
}

void* operator new(std::size_t size, std::align_val_t alignment) {
    return allocate_or_throw(
        size, static_cast<std::size_t>(alignment));
}

void* operator new[](std::size_t size, std::align_val_t alignment) {
    return allocate_or_throw(
        size, static_cast<std::size_t>(alignment));
}

void* operator new(
    std::size_t size,
    std::align_val_t alignment,
    const std::nothrow_t&) noexcept {
    return allocate_process_heap(
        size, static_cast<std::size_t>(alignment));
}

void* operator new[](
    std::size_t size,
    std::align_val_t alignment,
    const std::nothrow_t&) noexcept {
    return allocate_process_heap(
        size, static_cast<std::size_t>(alignment));
}

void operator delete(void* pointer) noexcept {
    free_process_heap(pointer);
}

void operator delete[](void* pointer) noexcept {
    free_process_heap(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
    free_process_heap(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
    free_process_heap(pointer);
}

void operator delete(
    void* pointer,
    std::align_val_t) noexcept {
    free_process_heap(pointer);
}

void operator delete[](
    void* pointer,
    std::align_val_t) noexcept {
    free_process_heap(pointer);
}

void operator delete(
    void* pointer,
    std::size_t,
    std::align_val_t) noexcept {
    free_process_heap(pointer);
}

void operator delete[](
    void* pointer,
    std::size_t,
    std::align_val_t) noexcept {
    free_process_heap(pointer);
}
