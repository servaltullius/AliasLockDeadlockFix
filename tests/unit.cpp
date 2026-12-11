#include "alias_snapshot.h"
#include "alias_patches.h"

#include <barrier>
#include <chrono>
#include <cstring>
#include <iostream>
#include <latch>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    using namespace std::chrono_literals;

    struct Entry
    {
        const int* alias;
    };

    struct FakeReadLock
    {
        bool held = false;
        int acquisitions = 0;
        int releases = 0;

        void lock_shared()
        {
            if (held) {
                throw std::logic_error("recursive read acquisition");
            }
            held = true;
            ++acquisitions;
        }

        void unlock_shared()
        {
            held = false;
            ++releases;
        }
    };

    using FakeReadGuard = std::shared_lock<FakeReadLock>;

    void Require(bool condition, const char* message)
    {
        if (!condition) {
            throw std::runtime_error(message);
        }
    }

    void UnexpectedFallback()
    {
        throw std::runtime_error("unexpected fallback");
    }

    void TestSmallSnapshot()
    {
        const std::array values{ 7, 2, 9 };
        const Entry first{ &values[0] };
        const Entry second{ &values[1] };
        const Entry third{ &values[2] };
        const Entry noAlias{ nullptr };
        const std::array<const Entry*, 5> entries{ nullptr, &first, &noAlias, &second, &third };
        FakeReadLock lock;
        std::vector<int> visited;

        aldf::ForEachAliasUnlocked<const int, FakeReadGuard>(entries, lock,
            [&](const int* alias) {
                Require(!lock.held, "callback ran with the alias lock held");
                visited.push_back(*alias);
                return *alias == values[1] ? -1 : 1;
            },
            UnexpectedFallback,
            [](std::size_t) -> std::unique_ptr<const int*[]> {
                throw std::runtime_error("small snapshot used heap storage");
            });

        Require(visited == std::vector{ 7, 2 }, "order, null filtering or early exit changed");
        Require(!lock.held && lock.acquisitions == 1, "read lock should be acquired and released once");
    }

    // The engine stops on any value other than 1 (cmp eax, 1; jne), not only on values below 1.
    void TestStopsOnTwo()
    {
        const std::array values{ 4, 5, 6 };
        const Entry first{ &values[0] };
        const Entry second{ &values[1] };
        const Entry third{ &values[2] };
        const std::array<const Entry*, 3> entries{ &first, &second, &third };
        FakeReadLock lock;
        std::vector<int> visited;
        aldf::ForEachAliasUnlocked<const int, FakeReadGuard>(entries, lock,
            [&](const int* alias) {
                visited.push_back(*alias);
                return *alias == values[0] ? 2 : 1;
            },
            UnexpectedFallback);
        Require(visited == std::vector{ 4 }, "a callback result of 2 did not stop the iteration");
    }

    // The entries are read only while the alias lock is held; only the callbacks run without it.
    template <std::size_t N>
    struct LockCheckedEntries
    {
        const FakeReadLock& lock;
        std::array<const Entry*, N> items;

        std::size_t size() const
        {
            Require(lock.held, "entry count read without the alias lock");
            return N;
        }
        auto begin() const
        {
            Require(lock.held, "entries read without the alias lock");
            return items.begin();
        }
        auto end() const
        {
            Require(lock.held, "entries read without the alias lock");
            return items.end();
        }
    };

    void TestCopiesUnderLock()
    {
        std::array<int, 80> values{};
        std::array<Entry, 80> instances{};
        FakeReadLock lock;
        LockCheckedEntries<80> entries{ lock, {} };
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = static_cast<int>(i);
            instances[i].alias = &values[i];
            entries.items[i] = &instances[i];
        }
        int visits = 0;
        aldf::ForEachAliasUnlocked<const int, FakeReadGuard>(entries, lock,
            [&](const int*) {
                Require(!lock.held, "callback ran with the alias lock held");
                ++visits;
                return 1;
            },
            UnexpectedFallback);
        Require(visits == 80, "not every alias was visited");
    }

    void TestLargeSnapshot()
    {
        std::array<int, 200> values{};
        std::array<Entry, values.size()> instances{};
        std::array<const Entry*, values.size()> entries{};
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = static_cast<int>(i);
            instances[i].alias = &values[i];
            entries[i] = &instances[i];
        }
        entries[66] = nullptr;
        instances[130].alias = nullptr;

        FakeReadLock lock;
        std::vector<int> visited;
        aldf::ForEachAliasUnlocked<const int, FakeReadGuard>(entries, lock,
            [&](const int* alias) {
                Require(!lock.held, "callback ran with the alias lock held");
                visited.push_back(*alias);
                return *alias == 195 ? 0 : 1;
            },
            UnexpectedFallback);

        std::vector<int> expected(values.begin(), values.begin() + 196);
        std::erase(expected, 66);
        std::erase(expected, 130);
        Require(visited == expected, "large snapshot changed order, null filtering or early exit");
        Require(!lock.held && lock.acquisitions == 1, "read lock should be acquired and released once");
    }

    void TestAllocationFailure()
    {
        const int value = 3;
        const Entry entry{ &value };
        std::array<const Entry*, 65> entries{};
        entries.fill(&entry);

        FakeReadLock lock;
        int calls = 0;
        int allocations = 0;
        aldf::ForEachAliasUnlocked<const int, FakeReadGuard>(entries, lock,
            [](const int*) -> int { throw std::runtime_error("snapshot visited an alias after allocation failed"); },
            [&] {
                Require(!lock.held, "fallback entered with the alias lock held");
                ++calls;
            },
            [&](std::size_t size) -> std::unique_ptr<const int*[]> {
                Require(size == entries.size(), "wrong heap snapshot size");
                ++allocations;
                return nullptr;
            });

        Require(calls == 1 && allocations == 1, "expected one allocation attempt and one fallback");
        Require(!lock.held && lock.acquisitions == 1, "read lock should be acquired and released once");
    }

    struct Rendezvous
    {
        std::shared_mutex aliases;
        std::latch aliasReadHeld{ 1 };
        std::latch listWriteHeld{ 1 };
    };

    struct RendezvousReadGuard
    {
        explicit RendezvousReadGuard(Rendezvous& rendezvous) : guard(rendezvous.aliases)
        {
            rendezvous.aliasReadHeld.count_down();
            rendezvous.listWriteHeld.wait();
        }

        std::shared_lock<std::shared_mutex> guard;
    };

    // Bound the second acquisitions so a lock cycle can be observed and the threads can still join.
    template <class Lock>
    bool TryUntil(Lock& lock, std::chrono::steady_clock::duration timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        do {
            if (lock.try_lock()) {
                return true;
            }
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

    void TestLockOrder(bool fixed)
    {
        std::shared_mutex list;
        Rendezvous rendezvous;
        std::barrier vanillaAttemptsFinished{ 2 };
        const auto timeout = fixed ? 2s : 100ms;
        bool acquiredAliasWrite = false;
        bool acquiredListRead = false;
        bool fellBack = false;

        std::jthread writer([&] {
            rendezvous.aliasReadHeld.wait();
            const std::unique_lock listWrite{ list };
            rendezvous.listWriteHeld.count_down();

            std::unique_lock aliasWrite{ rendezvous.aliases, std::defer_lock };
            acquiredAliasWrite = TryUntil(aliasWrite, timeout);
            if (!fixed) {
                vanillaAttemptsFinished.arrive_and_wait();
            }
        });

        std::jthread reader([&] {
            const int value = 1;
            const Entry entry{ &value };
            const std::array entries{ &entry };
            const auto visit = [&](const int*) {
                std::shared_lock listRead{ list, std::defer_lock };
                acquiredListRead = TryUntil(listRead, timeout);
                return 1;
            };

            if (fixed) {
                aldf::ForEachAliasUnlocked<const int, RendezvousReadGuard>(entries, rendezvous, visit,
                    [&] { fellBack = true; });
            } else {
                const RendezvousReadGuard aliasRead{ rendezvous };
                visit(entry.alias);
                // Keep both first locks held until both second-lock attempts finish.
                vanillaAttemptsFinished.arrive_and_wait();
            }
        });

        writer.join();
        reader.join();
        Require(!fellBack, "lock-order test did not use the snapshot path");
        if (fixed) {
            Require(acquiredAliasWrite && acquiredListRead, "snapshot still blocked the two threads");
        } else {
            Require(!acquiredAliasWrite && !acquiredListRead, "expected both sides of the vanilla cycle to time out");
        }
    }

    template <class Packages>
    struct PackageEntry
    {
        const Packages* instancedPackages;
    };

    template <class Item, std::size_t N>
    struct LockCheckedArray
    {
        const FakeReadLock& lock;
        std::array<Item, N> items;

        std::size_t size() const
        {
            Require(lock.held, "array size read without the alias lock");
            return N;
        }

        Item operator[](std::size_t index) const
        {
            Require(lock.held, "array element read without the alias lock");
            return items[index];
        }
    };

    const int* UnexpectedPackageFallback()
    {
        throw std::runtime_error("unexpected package search fallback");
    }

    void TestPackageSnapshot()
    {
        FakeReadLock lock;
        const std::array values{ 7, 8, 2, 2, 9 };
        using Packages = LockCheckedArray<const int*, 3>;
        using Alias = PackageEntry<Packages>;
        const Packages firstPackages{ lock, { &values[0], nullptr, &values[1] } };
        const Packages secondPackages{ lock, { &values[2], &values[3], &values[4] } };
        const Alias first{ &firstPackages };
        const Alias missingPackages{ nullptr };
        const Alias second{ &secondPackages };
        const LockCheckedArray<const Alias*, 4> entries{ lock, { &first, nullptr, &missingPackages, &second } };
        std::vector<int> checked;

        const auto find = [&](int target) {
            return aldf::FindAliasPackageUnlocked<const int, FakeReadGuard>(entries, lock,
                [&](const int* package) {
                    Require(!lock.held, "package check ran with the alias lock held");
                    checked.push_back(*package);
                    return *package == target;
                },
                UnexpectedPackageFallback,
                [](std::size_t) -> std::unique_ptr<const int*[]> {
                    throw std::runtime_error("small package snapshot used heap storage");
                });
        };

        Require(find(2) == &values[2], "package search did not return the first match");
        Require(checked == std::vector{ 7, 8, 2 }, "package order, null filtering or early exit changed");
        Require(!lock.held && lock.acquisitions == 1 && lock.releases == 1,
            "matching search should acquire and release the read lock once");

        checked.clear();
        Require(find(99) == nullptr, "package search without a match did not return null");
        Require(checked == std::vector{ 7, 8, 2, 2, 9 }, "search did not check all non-null packages in order");
        Require(!lock.held && lock.acquisitions == 2 && lock.releases == 2,
            "search without a match should acquire and release the read lock once");
    }

    void TestLargePackageSnapshot()
    {
        FakeReadLock lock;
        std::array<int, 80> values{};
        using Packages = LockCheckedArray<const int*, 40>;
        std::array packageArrays{ Packages{ lock, {} }, Packages{ lock, {} } };
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = static_cast<int>(i);
            packageArrays[i / 40].items[i % 40] = &values[i];
        }
        const PackageEntry first{ &packageArrays[0] };
        const PackageEntry second{ &packageArrays[1] };
        const LockCheckedArray<const PackageEntry<Packages>*, 2> entries{ lock, { &first, &second } };
        std::vector<int> checked;
        int allocations = 0;

        const auto* result = aldf::FindAliasPackageUnlocked<const int, FakeReadGuard>(entries, lock,
            [&](const int* package) {
                Require(!lock.held, "package check ran with the alias lock held");
                checked.push_back(*package);
                return *package == 75;
            },
            UnexpectedPackageFallback,
            [&](std::size_t capacity) {
                Require(lock.held && capacity == values.size(), "heap snapshot size should cover both arrays under lock");
                ++allocations;
                return aldf::AllocateSnapshot<const int>(capacity);
            });

        Require(result == &values[75], "heap package snapshot did not return the first match");
        Require(checked == std::vector<int>(values.begin(), values.begin() + 76), "heap package snapshot changed order");
        Require(allocations == 1 && !lock.held && lock.acquisitions == 1 && lock.releases == 1,
            "expected one heap allocation and one read lock acquisition and release");
    }

    void TestPackageAllocationFailure()
    {
        FakeReadLock lock;
        const int value = 3;
        const int fallbackValue = 5;
        std::array<const int*, 65> packages;
        packages.fill(&value);
        const PackageEntry entry{ &packages };
        const std::array entries{ &entry };
        int calls = 0;
        int allocations = 0;

        const auto* result = aldf::FindAliasPackageUnlocked<const int, FakeReadGuard>(entries, lock,
            [](const int*) -> bool { throw std::runtime_error("package checked after allocation failed"); },
            [&] {
                Require(!lock.held, "package search fallback entered with the alias lock held");
                ++calls;
                return &fallbackValue;
            },
            [&](std::size_t capacity) -> std::unique_ptr<const int*[]> {
                Require(capacity == packages.size(), "wrong package heap snapshot size");
                ++allocations;
                return nullptr;
            });

        Require(result == &fallbackValue && calls == 1 && allocations == 1,
            "package search did not return the result of exactly one fallback");
        Require(!lock.held && lock.acquisitions == 1 && lock.releases == 1,
            "read lock should be acquired and released once before fallback");
    }

    void TestPackageLockOrder(bool fixed)
    {
        std::shared_mutex list;
        Rendezvous rendezvous;
        std::barrier vanillaAttemptsFinished{ 2 };
        const auto timeout = fixed ? 2s : 100ms;
        bool acquiredAliasWrite = false;
        bool acquiredListRead = false;
        bool matched = false;

        std::jthread writer([&] {
            rendezvous.aliasReadHeld.wait();
            const std::unique_lock listWrite{ list };
            rendezvous.listWriteHeld.count_down();

            std::unique_lock aliasWrite{ rendezvous.aliases, std::defer_lock };
            acquiredAliasWrite = TryUntil(aliasWrite, timeout);
            if (!fixed) {
                vanillaAttemptsFinished.arrive_and_wait();
            }
        });

        std::jthread reader([&] {
            const int value = 1;
            const std::array packages{ &value };
            const PackageEntry entry{ &packages };
            const std::array entries{ &entry };
            const auto check = [&](const int*) {
                std::shared_lock listRead{ list, std::defer_lock };
                acquiredListRead = TryUntil(listRead, timeout);
                return acquiredListRead;
            };

            if (fixed) {
                matched = aldf::FindAliasPackageUnlocked<const int, RendezvousReadGuard>(
                    entries, rendezvous, check, UnexpectedPackageFallback) == &value;
            } else {
                const RendezvousReadGuard aliasRead{ rendezvous };
                matched = check(&value);
                vanillaAttemptsFinished.arrive_and_wait();
            }
        });

        writer.join();
        reader.join();
        if (fixed) {
            Require(acquiredAliasWrite && acquiredListRead && matched, "package search did not let both threads finish");
        } else {
            Require(!acquiredAliasWrite && !acquiredListRead && !matched,
                "expected both sides of the vanilla package-search cycle to time out");
        }
    }

    void TestByteMatch()
    {
        constexpr std::array<std::uint8_t, 4> expected{ 0x12, 0x34, 0x56, 0x78 };
        constexpr auto actual = expected;
        const auto mismatch = aldf::FindByteMismatch(std::span{ expected }, std::span{ actual });
        Require(!mismatch, "matching bytes were rejected");
    }

    void TestByteMismatch()
    {
        constexpr std::array<std::uint8_t, 4> expected{ 0x12, 0x34, 0x56, 0x78 };
        constexpr std::array<std::uint8_t, 4> actual{ 0x12, 0x34, 0xAB, 0x78 };
        const auto mismatch = aldf::FindByteMismatch(std::span{ expected }, std::span{ actual });
        Require(mismatch && mismatch->offset == 2 && mismatch->expected == 0x56 && mismatch->actual == 0xAB,
            "byte mismatch did not report its offset and values");
    }

    struct FakeRelocationID
    {
        std::uint64_t se;
        std::uint64_t ae;
    };

    struct FakeAddress
    {
        std::uint64_t id;
        std::ptrdiff_t offset;
    };

    struct FakeAddressLibrary
    {
        bool ae;
        std::uintptr_t base;
        std::span<const FakeAddress> targets;

        std::uintptr_t operator()(FakeRelocationID id) const
        {
            const auto entry = std::ranges::find(targets, ae ? id.ae : id.se, &FakeAddress::id);
            return entry == targets.end() ? 0 : base + entry->offset;
        }
    };

    constexpr std::uintptr_t fixtureBase = 0x140002000;
    constexpr auto iteratorIndex = std::to_underlying(aldf::ShapeKind::Iterator);
    constexpr auto packageIndex = std::to_underlying(aldf::ShapeKind::PackageSearch);
    constexpr const auto& ae = aldf::aePatches<FakeRelocationID>;
    constexpr const auto& se = aldf::sePatches<FakeRelocationID>;

    // Raw game code with its original displacements. The fake addresses below
    // give each original branch the same caller-to-callee distance as in the game.
    constexpr auto aeIteratorBytes = std::to_array<std::uint8_t>({
        0x41, 0x56, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE,
        0xFF, 0xFF, 0xFF, 0x48, 0x89, 0x5C, 0x24, 0x48, 0x48, 0x89, 0x74, 0x24,
        0x50, 0x48, 0x89, 0x7C, 0x24, 0x58, 0x4C, 0x8B, 0xF2, 0x48, 0x8B, 0xF9,
        0x48, 0x8D, 0x59, 0x28, 0x48, 0x89, 0x5C, 0x24, 0x40, 0x48, 0x8B, 0xCB,
        0xE8, 0xAB, 0x6D, 0xB4, 0x00, 0x90, 0x8B, 0x47, 0x20, 0x85, 0xC0, 0x74,
        0x3B, 0x48, 0x8B, 0x7F, 0x10, 0x48, 0x8D, 0x34, 0xC7, 0x48, 0x3B, 0xFE,
        0x74, 0x2E, 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00, 0x48, 0x8B, 0x07, 0x48,
        0x85, 0xC0, 0x74, 0x17, 0x48, 0x8B, 0x50, 0x08, 0x48, 0x85, 0xD2, 0x74,
        0x0E, 0x49, 0x8B, 0x06, 0x49, 0x8B, 0xCE, 0xFF, 0x50, 0x08, 0x83, 0xF8,
        0x01, 0x75, 0x09, 0x48, 0x83, 0xC7, 0x08, 0x48, 0x3B, 0xFE, 0x75, 0xD8,
        0x48, 0x85, 0xDB, 0x74, 0x09, 0x48, 0x8B, 0xCB, 0xE8, 0x1B, 0x70, 0xB4,
        0x00, 0x90, 0x48, 0x8B, 0x5C, 0x24, 0x48, 0x48, 0x8B, 0x74, 0x24, 0x50,
        0x48, 0x8B, 0x7C, 0x24, 0x58, 0x48, 0x83, 0xC4, 0x30, 0x41, 0x5E, 0xC3,
    });
    constexpr std::array aeIteratorTargets{
        FakeAddress{ 68233, 0xB46DE0 },
        FakeAddress{ 68239, 0xB470A0 },
    };
    constexpr FakeAddressLibrary aeIteratorLibrary{ true, fixtureBase, aeIteratorTargets };

    constexpr auto seIteratorBytes = std::to_array<std::uint8_t>({
        0x40, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44,
        0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0x5C, 0x24, 0x68, 0x4C,
        0x8B, 0xF2, 0x48, 0x8B, 0xD9, 0x48, 0x8D, 0x71, 0x28, 0x48, 0x89, 0x74,
        0x24, 0x60, 0x48, 0x8B, 0xCE, 0xE8, 0xA2, 0xC1, 0xAC, 0x00, 0x90, 0x48,
        0x8D, 0x54, 0x24, 0x50, 0x48, 0x8D, 0x4B, 0x10, 0xE8, 0x63, 0x80, 0x00,
        0x00, 0x48, 0x8D, 0x54, 0x24, 0x58, 0x48, 0x8D, 0x4B, 0x10, 0xE8, 0xF5,
        0x80, 0x00, 0x00, 0x48, 0x8B, 0x5C, 0x24, 0x50, 0x48, 0x8B, 0x7C, 0x24,
        0x58, 0x48, 0x3B, 0xDF, 0x74, 0x2E, 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00,
        0x48, 0x8B, 0x03, 0x48, 0x85, 0xC0, 0x74, 0x17, 0x48, 0x8B, 0x50, 0x08,
        0x48, 0x85, 0xD2, 0x74, 0x0E, 0x49, 0x8B, 0x06, 0x49, 0x8B, 0xCE, 0xFF,
        0x50, 0x08, 0x83, 0xF8, 0x01, 0x75, 0x09, 0x48, 0x83, 0xC3, 0x08, 0x48,
        0x3B, 0xDF, 0x75, 0xD8, 0x48, 0x85, 0xF6, 0x74, 0x09, 0x48, 0x8B, 0xCE,
        0xE8, 0xFB, 0xC3, 0xAC, 0x00, 0x90, 0x48, 0x8B, 0x5C, 0x24, 0x68, 0x48,
        0x83, 0xC4, 0x30, 0x41, 0x5E, 0x5F, 0x5E, 0xC3,
    });
    constexpr std::array seIteratorTargets{
        FakeAddress{ 66976, 0xACC1D0 },
        FakeAddress{ 12803, 0x80A0 },
        FakeAddress{ 12808, 0x8140 },
        FakeAddress{ 66982, 0xACC490 },
    };
    constexpr FakeAddressLibrary seIteratorLibrary{ false, fixtureBase, seIteratorTargets };

    constexpr auto aePackageSearchBytes = std::to_array<std::uint8_t>({
        0x40, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83,
        0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF, 0x48,
        0x89, 0x5C, 0x24, 0x68, 0x48, 0x89, 0x6C, 0x24, 0x70, 0x48, 0x89, 0x74,
        0x24, 0x78, 0x4C, 0x8B, 0xE2, 0x4C, 0x8B, 0xF9, 0x45, 0x33, 0xED, 0x48,
        0x8D, 0x59, 0x28, 0x48, 0x89, 0x5C, 0x24, 0x60, 0x48, 0x8B, 0xCB, 0xE8,
        0xF0, 0x6C, 0xB4, 0x00, 0x90, 0x45, 0x8B, 0xF5, 0x45, 0x39, 0x6F, 0x20,
        0x76, 0x5E, 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00, 0x49, 0x8B, 0x4F, 0x10,
        0x41, 0x8B, 0xC6, 0x48, 0x8B, 0x2C, 0xC1, 0x48, 0x85, 0xED, 0x74, 0x3A,
        0x48, 0x8B, 0x45, 0x10, 0x48, 0x85, 0xC0, 0x74, 0x31, 0x41, 0x8B, 0xFD,
        0x44, 0x39, 0x68, 0x10, 0x76, 0x28, 0x48, 0x8B, 0x08, 0x8B, 0xC7, 0x48,
        0x8B, 0x34, 0xC1, 0x48, 0x85, 0xF6, 0x74, 0x0F, 0x49, 0x8B, 0xD4, 0x48,
        0x8B, 0xCE, 0xE8, 0xC5, 0x3E, 0x31, 0x00, 0x84, 0xC0, 0x75, 0x16, 0xFF,
        0xC7, 0x48, 0x8B, 0x45, 0x10, 0x3B, 0x78, 0x10, 0x72, 0xD8, 0x41, 0xFF,
        0xC6, 0x45, 0x3B, 0x77, 0x20, 0x73, 0x05, 0xEB, 0xAB, 0x4C, 0x8B, 0xEE,
        0x48, 0x85, 0xDB, 0x74, 0x09, 0x48, 0x8B, 0xCB, 0xE8, 0x3B, 0x6F, 0xB4,
        0x00, 0x90, 0x49, 0x8B, 0xC5, 0x48, 0x8B, 0x5C, 0x24, 0x68, 0x48, 0x8B,
        0x6C, 0x24, 0x70, 0x48, 0x8B, 0x74, 0x24, 0x78, 0x48, 0x83, 0xC4, 0x30,
        0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C, 0x5F, 0xC3,
    });
    constexpr std::array aePackageSearchTargets{
        FakeAddress{ 68233, 0xB46D30 },
        FakeAddress{ 29619, 0x313F50 },
        FakeAddress{ 68239, 0xB46FF0 },
    };
    constexpr FakeAddressLibrary aePackageSearchLibrary{ true, fixtureBase, aePackageSearchTargets };

    constexpr auto sePackageSearchBytes = std::to_array<std::uint8_t>({
        0x40, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83,
        0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF, 0x48,
        0x89, 0x5C, 0x24, 0x68, 0x48, 0x89, 0x6C, 0x24, 0x70, 0x48, 0x89, 0x74,
        0x24, 0x78, 0x4C, 0x8B, 0xE2, 0x4C, 0x8B, 0xF9, 0x45, 0x33, 0xED, 0x48,
        0x8D, 0x59, 0x28, 0x48, 0x89, 0x5C, 0x24, 0x60, 0x48, 0x8B, 0xCB, 0xE8,
        0xE0, 0xC0, 0xAC, 0x00, 0x90, 0x45, 0x8B, 0xF5, 0x45, 0x39, 0x6F, 0x20,
        0x76, 0x5E, 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00, 0x49, 0x8B, 0x4F, 0x10,
        0x41, 0x8B, 0xC6, 0x48, 0x8B, 0x2C, 0xC1, 0x48, 0x85, 0xED, 0x74, 0x3A,
        0x48, 0x8B, 0x45, 0x10, 0x48, 0x85, 0xC0, 0x74, 0x31, 0x41, 0x8B, 0xFD,
        0x44, 0x39, 0x68, 0x10, 0x76, 0x28, 0x48, 0x8B, 0x08, 0x8B, 0xC7, 0x48,
        0x8B, 0x34, 0xC1, 0x48, 0x85, 0xF6, 0x74, 0x0F, 0x49, 0x8B, 0xD4, 0x48,
        0x8B, 0xCE, 0xE8, 0x05, 0xFC, 0x2F, 0x00, 0x84, 0xC0, 0x75, 0x16, 0xFF,
        0xC7, 0x48, 0x8B, 0x45, 0x10, 0x3B, 0x78, 0x10, 0x72, 0xD8, 0x41, 0xFF,
        0xC6, 0x45, 0x3B, 0x77, 0x20, 0x73, 0x05, 0xEB, 0xAB, 0x4C, 0x8B, 0xEE,
        0x48, 0x85, 0xDB, 0x74, 0x09, 0x48, 0x8B, 0xCB, 0xE8, 0x2B, 0xC3, 0xAC,
        0x00, 0x90, 0x49, 0x8B, 0xC5, 0x48, 0x8B, 0x5C, 0x24, 0x68, 0x48, 0x8B,
        0x6C, 0x24, 0x70, 0x48, 0x8B, 0x74, 0x24, 0x78, 0x48, 0x83, 0xC4, 0x30,
        0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C, 0x5F, 0xC3,
    });
    constexpr std::array sePackageSearchTargets{
        FakeAddress{ 66976, 0xACC120 },
        FakeAddress{ 28817, 0x2FFC90 },
        FakeAddress{ 66982, 0xACC3E0 },
    };
    constexpr FakeAddressLibrary sePackageSearchLibrary{ false, fixtureBase, sePackageSearchTargets };

    void TestAEIteratorShape()
    {
        const auto& shape = ae.shapes[iteratorIndex];
        Require(shape.function.ae == 12720, "wrong AEIterator function ID");
        Require(!aldf::ValidateFunctionShape(shape, aeIteratorBytes, fixtureBase, aeIteratorLibrary),
            "AEIterator shape rejected the original game bytes");
    }

    void TestSEIteratorShape()
    {
        const auto& shape = se.shapes[iteratorIndex];
        Require(shape.function.se == 12585, "wrong SEIterator function ID");
        Require(!aldf::ValidateFunctionShape(shape, seIteratorBytes, fixtureBase, seIteratorLibrary),
            "SEIterator shape rejected the original game bytes");
    }

    void TestAEPackageSearchShape()
    {
        const auto& shape = ae.shapes[packageIndex];
        Require(shape.function.ae == 12721, "wrong AEPackageSearch function ID");
        Require(!aldf::ValidateFunctionShape(shape, aePackageSearchBytes, fixtureBase, aePackageSearchLibrary),
            "AEPackageSearch shape rejected the original game bytes");
    }

    void TestSEPackageSearchShape()
    {
        const auto& shape = se.shapes[packageIndex];
        Require(shape.function.se == 12586, "wrong SEPackageSearch function ID");
        Require(!aldf::ValidateFunctionShape(shape, sePackageSearchBytes, fixtureBase, sePackageSearchLibrary),
            "SEPackageSearch shape rejected the original game bytes");
    }

    void WriteDisplacement(std::span<std::uint8_t> bytes, std::size_t offset,
        std::uintptr_t caller, std::uintptr_t target)
    {
        const auto displacement = static_cast<std::intptr_t>(target) -
                                  static_cast<std::intptr_t>(caller + offset + aldf::rel32Length);
        Require(std::in_range<std::int32_t>(displacement), "test displacement out of range");
        const auto encoded = static_cast<std::int32_t>(displacement);
        std::memcpy(bytes.data() + offset + 1, &encoded, sizeof(encoded));
    }

    void TestRelocatedAEShapes()
    {
        constexpr std::uintptr_t newBase = 0x180004000;
        constexpr std::array targets{
            FakeAddress{ 68233, -0x1000 },
            FakeAddress{ 68239, 0x4020 },
            FakeAddress{ 29619, 0x7000 },
        };
        const FakeAddressLibrary relocated{ true, newBase, targets };
        auto iterator = aeIteratorBytes;
        auto packageSearch = aePackageSearchBytes;
        WriteDisplacement(iterator, 0x30, newBase, newBase - 0x1000);
        WriteDisplacement(iterator, 0x80, newBase, newBase + 0x4020);
        WriteDisplacement(packageSearch, 0x3B, newBase, newBase - 0x1000);
        WriteDisplacement(packageSearch, 0x86, newBase, newBase + 0x7000);
        WriteDisplacement(packageSearch, 0xB0, newBase, newBase + 0x4020);
        Require(!aldf::ValidateFunctionShape(ae.shapes[iteratorIndex], iterator, newBase, relocated),
            "AE iterator rejected relocated branches");
        Require(!aldf::ValidateFunctionShape(ae.shapes[packageIndex], packageSearch, newBase, relocated),
            "AE package search rejected relocated branches");
    }

    void TestShapeByteMismatch()
    {
        auto bytes = seIteratorBytes;
        constexpr std::size_t offset = 0x55;
        bytes[offset] ^= 0x01;
        const auto failure = aldf::ValidateFunctionShape(se.shapes[iteratorIndex], bytes, fixtureBase, seIteratorLibrary);
        Require(failure && failure->error == aldf::ValidationError::Byte && failure->offset == offset &&
                    failure->expected == seIteratorBytes[offset] && failure->actual == bytes[offset],
            "shape validation did not report the changed byte and offset");
    }

    void TestShapeTargetMismatch()
    {
        auto bytes = aeIteratorBytes;
        constexpr auto wrongTarget = fixtureBase + aeIteratorTargets[0].offset;
        constexpr auto expectedTarget = fixtureBase + aeIteratorTargets[1].offset;
        WriteDisplacement(bytes, 0x80, fixtureBase, wrongTarget);
        const auto failure = aldf::ValidateFunctionShape(ae.shapes[iteratorIndex], bytes, fixtureBase, aeIteratorLibrary);
        Require(failure && failure->error == aldf::ValidationError::Target && failure->offset == 0x80 &&
                    failure->expected == expectedTarget && failure->actual == wrongTarget,
            "shape validation accepted a call to a different Address Library ID");
    }

    void TestPackageSiteOpcodes()
    {
        constexpr auto caller = fixtureBase + 0x1000;
        std::array<std::uint8_t, 5> bytes{ 0xE9 };
        WriteDisplacement(bytes, 0, caller, fixtureBase);
        Require(!aldf::ValidateRel32(bytes, caller, ae.sites.back().opcode, fixtureBase),
            "AE package search jump was rejected");
        bytes[0] = 0xE8;
        Require(!aldf::ValidateRel32(bytes, caller, se.sites.back().opcode, fixtureBase),
            "SE package search call was rejected");
    }

    void TestSiteOpcodeMismatch()
    {
        std::array<std::uint8_t, 5> bytes{ 0xE9 };
        constexpr auto target = fixtureBase + 0x1000;
        WriteDisplacement(bytes, 0, fixtureBase, target);
        const auto failure = aldf::ValidateRel32(bytes, fixtureBase, ae.sites.front().opcode, target);
        Require(failure && failure->error == aldf::ValidationError::Opcode && failure->offset == 0 &&
                    failure->expected == 0xE8 && failure->actual == 0xE9,
            "patch site accepted a jump in place of a call");
    }

    void TestSiteTargetMismatch()
    {
        std::array<std::uint8_t, 5> bytes{ 0xE8 };
        constexpr auto actual = fixtureBase + 0x1000;
        constexpr auto expected = fixtureBase + 0x2000;
        WriteDisplacement(bytes, 0, fixtureBase, actual);
        const auto failure = aldf::ValidateRel32(bytes, fixtureBase, ae.sites.front().opcode, expected);
        Require(failure && failure->error == aldf::ValidationError::Target &&
                    failure->expected == expected && failure->actual == actual,
            "patch site accepted a call to a different address");
    }
}

int main()
{
    struct Test
    {
        const char* name;
        void (*run)();
    };
    const std::array tests{
        Test{ "stack snapshot preserves order, skips nulls, stops early and unlocks before callbacks", TestSmallSnapshot },
        Test{ "heap snapshot preserves the same behavior for 200 entries", TestLargeSnapshot },
        Test{ "a callback result of 2 stops the iteration like the engine", TestStopsOnTwo },
        Test{ "entries are read under the alias lock, callbacks run without it", TestCopiesUnderLock },
        Test{ "allocation failure invokes unlocked fallback exactly once", TestAllocationFailure },
        Test{ "vanilla lock order reaches a two-thread timeout", [] { TestLockOrder(false); } },
        Test{ "snapshot lock order lets both threads finish", [] { TestLockOrder(true); } },
        Test{ "package snapshot checks both arrays under lock and returns the first match after unlocking", TestPackageSnapshot },
        Test{ "heap package snapshot preserves search order across arrays", TestLargePackageSnapshot },
        Test{ "package allocation failure returns the unlocked fallback result", TestPackageAllocationFailure },
        Test{ "vanilla package search reaches a two-thread timeout", [] { TestPackageLockOrder(false); } },
        Test{ "package snapshot lets both threads finish", [] { TestPackageLockOrder(true); } },
        Test{ "byte validation accepts a match", TestByteMatch },
        Test{ "byte validation reports offset and both byte values", TestByteMismatch },
        Test{ "AE 12720 matches the original iterator shape", TestAEIteratorShape },
        Test{ "SE 12585 matches the original iterator shape", TestSEIteratorShape },
        Test{ "AE 12721 matches the original package search shape", TestAEPackageSearchShape },
        Test{ "SE 12586 matches the original package search shape", TestSEPackageSearchShape },
        Test{ "AE shapes accept changed addresses and rel32 displacements", TestRelocatedAEShapes },
        Test{ "shape validation reports a changed byte and offset", TestShapeByteMismatch },
        Test{ "shape validation rejects a call to a different ID", TestShapeTargetMismatch },
        Test{ "package sites accept AE jump and SE call", TestPackageSiteOpcodes },
        Test{ "site validation rejects a jump in place of a call", TestSiteOpcodeMismatch },
        Test{ "site validation rejects a different rel32 target", TestSiteTargetMismatch },
    };

    std::size_t passed = 0;
    for (const auto& test : tests) {
        try {
            test.run();
            ++passed;
            std::cout << "PASS " << test.name << '\n';
        } catch (const std::exception& error) {
            std::cout << "FAIL " << test.name << " (" << error.what() << ")\n";
        }
    }
    std::cout << passed << '/' << tests.size() << " tests passed\n";
    return passed == tests.size() ? 0 : 1;
}
