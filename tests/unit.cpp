#include "alias_snapshot.h"
#include "byte_validation.h"

#include <barrier>
#include <chrono>
#include <iostream>
#include <latch>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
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

        void lock_shared()
        {
            if (held) {
                throw std::logic_error("recursive read acquisition");
            }
            held = true;
            ++acquisitions;
        }

        void unlock_shared() { held = false; }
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
        Test{ "byte validation accepts a match", TestByteMatch },
        Test{ "byte validation reports offset and both byte values", TestByteMismatch }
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
