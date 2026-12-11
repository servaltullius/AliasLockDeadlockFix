#pragma once

// Test build only (ALDF_TEST_HOOKS): reproduces the lock order cycle on the three engine paths other than the event
// relay that hold the alias array read lock while the same reference's ExtraDataList lock is requested:
//   cast   - ID 38753 calls ID 12720 with CastAliasSpellVisitor; casting an alias ability relays its apply event.
//   dispel - ID 38754 calls ID 12720 with DispelAliasSpellVisitor; dispelling a scripted effect packs OnEffectFinish.
//   package - ID 12057 jumps to ID 12721, which checks each alias package with ID 29619 under the lock.
// A plugin thread B calls the engine function for the player. At its hold point B starts thread A (the engine's alias
// add, ID 12046, for the test fill quest's alias on the player) and goes on once A is inside.
// Nothing happens unless the ALDF_PathArm global of the test plugin is 2 (cast), 3 (dispel) or 4 (package).

#ifdef ALDF_TEST_HOOKS

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace aldf::test::paths
{
    struct Sites
    {
        // IDs are SE 1.5.97 / AE.
        std::uintptr_t castVisitorVtable;    // 260834 / 207685, CastAliasSpellVisitor
        std::uintptr_t dispelVisitorVtable;  // 260835 / 207687, DispelAliasSpellVisitor
        std::uintptr_t castAliasSpells;      // 37804 / 38753
        std::uintptr_t dispelAliasSpells;    // 37805 / 38754
        std::uintptr_t packageSearch;        // 11918 / 12057
        std::uintptr_t packageLockCall;      // 12586+0x3B / 12721+0x3B, its call of LockForRead; 0 if the function did not match
        std::uintptr_t addAlias;             // 11907 / 12046
        std::uintptr_t removeAlias;          // 11908 / 12047
    };

    // Vanilla mode replaces the call at ID 12721+0x3B through the trampoline.
    inline constexpr std::size_t vanillaTrampolineBytes = 14;

    void LoadSettings(const std::filesystem::path& iniPath);

    // In fixed mode the package trial needs packagePatchEnabled and uses PackageReadGuard. Vanilla mode replaces
    // the call at ID 12721+0x3B (needs vanillaTrampolineBytes). Both modes wrap slot 1 of the two alias spell visitor
    // vtables. If a hook site does not match, logs a warning and returns without installing the hooks.
    void Install(bool fixEnabled, bool packagePatchEnabled, const Sites& sites);

    void OnDataLoaded();

    // Read guard for the plugin's alias package search: takes the alias array read lock, then holds there on thread B
    // of a package trial.
    class PackageReadGuard
    {
    public:
        explicit PackageReadGuard(RE::BSReadWriteLock& lock);
        ~PackageReadGuard();
        PackageReadGuard(const PackageReadGuard&) = delete;
        PackageReadGuard& operator=(const PackageReadGuard&) = delete;

    private:
        RE::BSReadWriteLock& _lock;
    };
}

#endif
