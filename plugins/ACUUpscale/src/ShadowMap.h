#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace ShadowMap
{
constexpr size_t kSlotCount = 64;
constexpr size_t kCapacity = 7040;

struct Slot
{
    void* real = nullptr;
    size_t bytes = 0;
    uint8_t data[kCapacity];
};

template <typename Context = const void*>
class Pool
{
public:
    Slot* Claim(Context context, const void* resource, void* real, size_t bytes)
    {
        if (!context || !resource || bytes > kCapacity)
        {
            return nullptr;
        }
        const size_t start = StartOf(context);
        for (size_t step = 0; step < kSlotCount; ++step)
        {
            const size_t index = (start + step) % kSlotCount;
            Context expected = nullptr;
            if (keys_[index].owner.compare_exchange_strong(expected, context, std::memory_order_acquire))
            {
                slots_[index].real = real;
                slots_[index].bytes = bytes;
                keys_[index].resource.store(resource, std::memory_order_release);
                return &slots_[index];
            }
        }
        return nullptr;
    }

    Slot* Find(Context context, const void* resource)
    {
        const size_t start = StartOf(context);
        for (size_t step = 0; step < kSlotCount; ++step)
        {
            const size_t index = (start + step) % kSlotCount;
            if (keys_[index].owner.load(std::memory_order_acquire) == context
                && keys_[index].resource.load(std::memory_order_acquire) == resource)
            {
                return &slots_[index];
            }
        }
        return nullptr;
    }

    void Release(Slot& slot)
    {
        Key& key = keys_[static_cast<size_t>(&slot - slots_.data())];
        key.resource.store(nullptr, std::memory_order_relaxed);
        key.owner.store(nullptr, std::memory_order_release);
    }

private:
    // Kept apart from the data: every Unmap of the game scans the keys.
    struct Key
    {
        std::atomic<Context> owner{nullptr};
        std::atomic<const void*> resource{nullptr};
    };

    static size_t StartOf(Context context)
    {
        return static_cast<size_t>((reinterpret_cast<uintptr_t>(context) * 0x9E3779B97F4A7C15ull) >> 58);
    }

    std::array<Key, kSlotCount> keys_;
    std::array<Slot, kSlotCount> slots_;
};
}
