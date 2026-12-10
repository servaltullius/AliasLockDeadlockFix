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

    template <class Package, class ReadGuard, class Entries, class Lock, class Check, class Fallback,
        class Allocate = decltype(&AllocateSnapshot<Package>)>
    Package* FindAliasPackageUnlocked(const Entries& entries, Lock& lock, Check check, Fallback fallback,
        Allocate allocate = AllocateSnapshot<Package>)
    {
        std::array<Package*, 64> local;
        std::unique_ptr<Package*[]> heap;
        auto* snapshot = local.data();
        std::size_t count = 0;

        {
            const ReadGuard guard{ lock };
            const auto entryCount = entries.size();
            std::size_t capacity = 0;
            for (std::size_t i = 0; i < entryCount; ++i) {
                const auto* entry = entries[i];
                if (entry && entry->instancedPackages) {
                    capacity += entry->instancedPackages->size();
                }
            }
            if (capacity > local.size()) {
                heap = allocate(capacity);
                snapshot = heap.get();
            }

            if (snapshot) {
                for (std::size_t i = 0; i < entryCount; ++i) {
                    const auto* entry = entries[i];
                    if (!entry || !entry->instancedPackages) {
                        continue;
                    }
                    const auto& packages = *entry->instancedPackages;
                    const auto packageCount = packages.size();
                    for (std::size_t j = 0; j < packageCount; ++j) {
                        if (auto* package = packages[j]) {
                            snapshot[count++] = package;
                        }
                    }
                }
            }
        }

        if (!snapshot) {
            return fallback();
        }

        for (std::size_t i = 0; i < count; ++i) {
            if (check(snapshot[i])) {
                return snapshot[i];
            }
        }
        return nullptr;
    }
}
