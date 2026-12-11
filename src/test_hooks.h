#pragma once

// Test build only (ALDF_TEST_HOOKS): reproduces the hang deterministically for before/after comparison.
// The two threads from the hang dumps meet in the recorded order: B (the engine relaying the test effect's
// OnMagicEffectApply to the player's aliases) holds the alias array read lock; A (a plugin thread calling the
// engine's alias add, ID 12046) takes the player's ExtraDataList write lock and asks for the alias array write lock;
// then B continues to its callbacks, which ask for the list read lock.
// Nothing happens unless the ALDF_TestArm global of the test plugin is above zero.

#ifdef ALDF_TEST_HOOKS

#include <cstdint>
#include <filesystem>

namespace aldf::test
{
    struct Sites
    {
        // IDs are SE 1.5.97 / AE.
        std::uintptr_t iteratorCallReturn;      // 12585+0x7A / 12720+0x6A, return address of its functor call (vtbl[1])
        std::ptrdiff_t iteratorLockStackOffset; // 0x60 / 0x40: the iterator keeps &array->lock at [its rsp+offset]
        std::uintptr_t relayVisit;              // 53218 / 54030, slot 1 of the EventRelayFunctor vtable
        std::uintptr_t addAlias;                // 11907 / 12046, ExtraDataList alias instance add
        std::uintptr_t removeAlias;             // 11908 / 12047, ExtraDataList alias instance remove
    };

    void LoadSettings(const std::filesystem::path& iniPath);

    // fixEnabled: the plugin's own relay replacement is installed at ID 12050+0x86 and calls RelayScope/HoldingReadGuard.
    // Otherwise no engine code changes: slot 1 of the EventRelayFunctor vtable, which ID 12720 calls for each alias
    // while it holds the alias array read lock, is replaced by a wrapper that holds B there.
    // Returns false when the vtable slot is not ID 54030; the reproduction then stays off.
    bool Install(bool fixEnabled, const Sites& sites);

    void OnDataLoaded();

    // Marks one relay call (one call of the alias iterator from ID 12050) on this thread.
    class RelayScope
    {
    public:
        RelayScope(RE::ExtraAliasInstanceArray* array, void* functor);
        ~RelayScope();
        RelayScope(const RelayScope&) = delete;
        RelayScope& operator=(const RelayScope&) = delete;

        static void CountVisit();
    };

    // Read guard for the plugin's iterator: takes the alias array read lock, then holds there when this
    // thread's relay is the armed one.
    class HoldingReadGuard
    {
    public:
        explicit HoldingReadGuard(RE::BSReadWriteLock& lock);
        ~HoldingReadGuard();
        HoldingReadGuard(const HoldingReadGuard&) = delete;
        HoldingReadGuard& operator=(const HoldingReadGuard&) = delete;

    private:
        RE::BSReadWriteLock& _lock;
    };
}

#endif
