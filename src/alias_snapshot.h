#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <new>

namespace aldf
{
    template <class Alias>
    std::unique_ptr<Alias*[]> AllocateSnapshot(std::size_t size)
    {
        return std::unique_ptr<Alias*[]>{ new (std::nothrow) Alias*[size] };
    }

    template <class Alias, class ReadGuard, class Entries, class Lock, class Visit, class Fallback,
        class Allocate = decltype(&AllocateSnapshot<Alias>)>
    void ForEachAliasUnlocked(const Entries& entries, Lock& lock, Visit visit, Fallback fallback,
        Allocate allocate = AllocateSnapshot<Alias>)
    {
        std::array<Alias*, 64> local;
        std::unique_ptr<Alias*[]> heap;
        auto* snapshot = local.data();
        std::size_t count = 0;

        {
            const ReadGuard guard{ lock };
            const auto size = entries.size();
            if (size > local.size()) {
                heap = allocate(size);
                snapshot = heap.get();
            }

            if (snapshot) {
                for (const auto* entry : entries) {
                    if (entry && entry->alias) {
                        snapshot[count++] = entry->alias;
                    }
                }
            }
        }

        if (!snapshot) {
            fallback();
            return;
        }

        for (std::size_t i = 0; i < count; ++i) {
            if (visit(snapshot[i]) != 1) {
                break;
            }
        }
    }
}
