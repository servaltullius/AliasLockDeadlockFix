#include "test_paths.h"

#include "byte_validation.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <system_error>
#include <thread>

namespace aldf::test::paths
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using VisitAlias = std::int32_t (*)(void*, const RE::BGSBaseAlias*);
        using AddAlias = void (*)(RE::ExtraDataList*, RE::TESQuest*, const RE::BGSBaseAlias*, void*);
        using RemoveAlias = void (*)(RE::ExtraDataList*, const RE::BGSBaseAlias*);
        // ID 38753/38754: (actor, base NPC spells, race spells, default object spell, worn enchantments).
        // All flags false leaves only the alias spells.
        using AliasSpells = void (*)(RE::Actor*, bool, bool, bool, bool);
        using PackageSearch = RE::TESPackage* (*)(RE::ExtraDataList*, RE::Actor*);

        enum class Kind : int
        {
            none = 0,
            cast = 2,
            dispel = 3,
            package = 4
        };

        const char* Name(Kind kind)
        {
            switch (kind) {
            case Kind::cast:
                return "cast (ID 38753)";
            case Kind::dispel:
                return "dispel (ID 38754)";
            case Kind::package:
                return "package (ID 12057 -> 12721)";
            default:
                return "none";
            }
        }

        struct Settings
        {
            std::string plugin{ "AliasLockDeadlockFixTest.esp" };
            RE::FormID armLocalID{ 0x806 };
            RE::FormID fillQuestLocalID{ 0x804 };
            int rendezvousTimeoutMs{ 10000 };
            int afterEnterHoldMs{ 300 };
            int watchdogMs{ 5000 };
        };

        Settings settings;
        std::atomic<RE::TESGlobal*> armGlobal{ nullptr };
        std::atomic<RE::TESQuest*> fillQuest{ nullptr };
        AddAlias addAlias{ nullptr };
        RemoveAlias removeAlias{ nullptr };
        AliasSpells castAliasSpells{ nullptr };
        AliasSpells dispelAliasSpells{ nullptr };
        PackageSearch packageSearch{ nullptr };
        VisitAlias originalCastVisit{ nullptr };
        VisitAlias originalDispelVisit{ nullptr };

        std::atomic_bool trialActive{ false };
        std::atomic_bool aEntered{ false };
        std::atomic<std::int64_t> aEnteredAt{ 0 };  // Clock ticks; 0 = A not inside ID 12046
        std::atomic_bool aReturned{ true };
        std::atomic<std::uint32_t> aThread{ 0 };
        std::atomic<std::int64_t> bResumedAt{ 0 };  // Clock ticks; 0 = B not past a hold
        std::atomic_bool bReturned{ true };
        std::atomic<std::uint32_t> bThread{ 0 };

        thread_local Kind bKind{ Kind::none };  // set on thread B for the length of its trial
        thread_local bool bHeld{ false };

        std::int64_t Now() { return Clock::now().time_since_epoch().count(); }

        std::int64_t MsSince(std::int64_t ticks)
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::duration{ Now() - ticks }).count();
        }

        std::int64_t MsSince(Clock::time_point start)
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        }

        template <class Predicate>
        bool WaitFor(Predicate done, int timeoutMs)
        {
            const auto deadline = Clock::now() + std::chrono::milliseconds{ timeoutMs };
            while (!done()) {
                if (Clock::now() >= deadline) {
                    return false;
                }
                ::Sleep(2);
            }
            return true;
        }

        // Thread A: the engine's alias add for the fill quest's alias on the player, the function that held the list
        // write lock in both hang dumps, then the matching remove.
        void RunFill()
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* quest = fillQuest.load(std::memory_order_acquire);
            if (!player || !quest || quest->aliases.empty() || !quest->aliases[0]) {
                spdlog::warn("[test-path] A cannot run: no player or no test fill quest alias");
                return;
            }
            const RE::BGSBaseAlias* alias = quest->aliases[0];
            aThread = ::GetCurrentThreadId();
            aReturned = false;
            aEnteredAt = Now();
            aEntered = true;
            spdlog::info("[test-path] A enters ID 12046 (B is holding): list write lock, then alias array write lock");
            const auto start = Clock::now();
            addAlias(&player->extraList, quest, alias, nullptr);
            aReturned = true;
            spdlog::info("[test-path] A fill returned after {} ms", MsSince(start));
            removeAlias(&player->extraList, alias);
            spdlog::info("[test-path] A removed the test alias instance (ID 12047)");
        }

        // Called at each hold point. Holds only on thread B of a trial of this kind, and only once: start A, wait until A
        // is inside ID 12046, wait a little longer so A reaches the alias array write lock, then go on.
        void HoldOnB(Kind kind, const char* where)
        {
            if (bKind != kind || bHeld) {
                return;
            }
            bHeld = true;
            const auto heldAt = Clock::now();
            aEntered = false;
            spdlog::info("[test-path] B ({}) holds at {}, starting A", Name(kind), where);
            bool started = false;
            try {
                std::thread{ RunFill }.detach();
                started = true;
            } catch (const std::system_error& error) {
                spdlog::error("[test-path] cannot start thread A: {}", error.what());
            }
            const bool met = started && WaitFor([] { return aEntered.load(); }, settings.rendezvousTimeoutMs);
            if (met) {
                ::Sleep(static_cast<DWORD>(settings.afterEnterHoldMs));
            }
            bResumedAt = Now();
            spdlog::info("[test-path] B resumes after {} ms ({})", MsSince(heldAt),
                met ? "A entered" : (started ? "A never came, rendezvous timed out" : "A not started"));
        }

        std::int32_t CastVisit(void* functor, const RE::BGSBaseAlias* alias)
        {
            HoldOnB(Kind::cast, "its first CastAliasSpellVisitor call");
            return originalCastVisit(functor, alias);
        }

        std::int32_t DispelVisit(void* functor, const RE::BGSBaseAlias* alias)
        {
            HoldOnB(Kind::dispel, "its first DispelAliasSpellVisitor call");
            return originalDispelVisit(functor, alias);
        }

        // Vanilla mode: replaces ID 12721's call of LockForRead, so B holds with the engine's own read lock taken.
        void PackageLockThenHold(RE::BSReadWriteLock* lock)
        {
            lock->LockForRead();
            HoldOnB(Kind::package, "ID 12721 with the alias array read lock");
        }

        void RunTrial(Kind kind)
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            bKind = kind;
            bHeld = false;
            bThread = ::GetCurrentThreadId();
            bResumedAt = 0;
            bReturned = false;
            spdlog::info("[test-path] B starts a {} trial", Name(kind));
            const auto start = Clock::now();
            switch (kind) {
            case Kind::cast:
                castAliasSpells(player, false, false, false, false);
                break;
            case Kind::dispel:
                dispelAliasSpells(player, false, false, false, false);
                break;
            case Kind::package:
                {
                    const auto* package = packageSearch(&player->extraList, player);
                    spdlog::info("[test-path] B package search result {:08X}", package ? package->GetFormID() : 0);
                    break;
                }
            default:
                break;
            }
            bReturned = true;
            spdlog::info("[test-path] B {} returned after {} ms ({})", Name(kind), MsSince(start),
                bHeld ? "held once" : "no hold point reached, A not started");
            bKind = Kind::none;
            trialActive = false;
        }

        void PollArm(bool packageTrialEnabled)
        {
            for (;;) {
                ::Sleep(50);
                auto* global = armGlobal.load(std::memory_order_acquire);
                if (!global) {
                    continue;
                }
                const auto value = static_cast<int>(global->value + 0.5f);
                if (value < static_cast<int>(Kind::cast) || value > static_cast<int>(Kind::package)) {
                    continue;
                }
                global->value = 0.0f;
                if (value == static_cast<int>(Kind::package) && !packageTrialEnabled) {
                    spdlog::warn("[test-path] arm {} ignored: the plugin's package search patch was skipped", value);
                    continue;
                }
                if (trialActive.exchange(true)) {
                    spdlog::warn("[test-path] arm {} ignored: a trial is still running", value);
                    continue;
                }
                if (!RE::PlayerCharacter::GetSingleton() || !fillQuest.load(std::memory_order_acquire)) {
                    spdlog::warn("[test-path] arm {} ignored: no player or no fill quest", value);
                    trialActive = false;
                    continue;
                }
                try {
                    std::thread{ RunTrial, static_cast<Kind>(value) }.detach();
                } catch (const std::system_error& error) {
                    spdlog::error("[test-path] cannot start thread B: {}", error.what());
                    trialActive = false;
                }
            }
        }

        void Watchdog()
        {
            bool reportedB = false;
            bool reportedA = false;
            std::int64_t lastB = 0;
            std::int64_t lastA = 0;
            for (;;) {
                ::Sleep(200);
                const auto resumed = bResumedAt.load();
                if (resumed != lastB) {
                    lastB = resumed;
                    reportedB = false;
                }
                if (resumed && !bReturned && !reportedB && MsSince(resumed) > settings.watchdogMs) {
                    reportedB = true;
                    spdlog::error("[test-path] DEADLOCK suspected: B (thread {}) has not returned {} ms after its hold ended",
                        bThread.load(), MsSince(resumed));
                }
                const auto entered = aEnteredAt.load();
                if (entered != lastA) {
                    lastA = entered;
                    reportedA = false;
                }
                if (entered && !aReturned && !reportedA && MsSince(entered) > settings.watchdogMs + settings.afterEnterHoldMs) {
                    reportedA = true;
                    spdlog::error("[test-path] DEADLOCK suspected: A (thread {}) has been inside ID 12046 for {} ms",
                        aThread.load(), MsSince(entered));
                }
            }
        }

        RE::FormID ReadFormID(const std::filesystem::path& ini, const wchar_t* key, RE::FormID fallback)
        {
            wchar_t text[32]{};
            ::GetPrivateProfileStringW(L"Test", key, L"", text, 32, ini.c_str());
            return text[0] ? static_cast<RE::FormID>(std::wcstoul(text, nullptr, 0)) : fallback;
        }

        int ReadInt(const std::filesystem::path& ini, const wchar_t* key, int fallback)
        {
            return static_cast<int>(::GetPrivateProfileIntW(L"Test", key, fallback, ini.c_str()));
        }

        std::uintptr_t Slot1(std::uintptr_t vtable)
        {
            std::uintptr_t slot = 0;
            std::memcpy(&slot, reinterpret_cast<const void*>(vtable + sizeof(void*)), sizeof(slot));
            return slot;
        }
    }

    void LoadSettings(const std::filesystem::path& iniPath)
    {
        wchar_t plugin[260]{};
        ::GetPrivateProfileStringW(L"Test", L"ArmPlugin", L"AliasLockDeadlockFixTest.esp", plugin, 260, iniPath.c_str());
        settings.plugin = std::filesystem::path{ plugin }.string();
        settings.armLocalID = ReadFormID(iniPath, L"PathArmLocalFormID", settings.armLocalID);
        settings.fillQuestLocalID = ReadFormID(iniPath, L"FillQuestLocalFormID", settings.fillQuestLocalID);
        settings.rendezvousTimeoutMs = ReadInt(iniPath, L"RendezvousTimeoutMs", settings.rendezvousTimeoutMs);
        settings.afterEnterHoldMs = ReadInt(iniPath, L"AfterEnterHoldMs", settings.afterEnterHoldMs);
        settings.watchdogMs = ReadInt(iniPath, L"WatchdogMs", settings.watchdogMs);
        spdlog::info("[test-path] PathArmLocalFormID=0x{:X} FillQuestLocalFormID=0x{:X} in {}", settings.armLocalID,
            settings.fillQuestLocalID, settings.plugin);
    }

    void Install(bool fixEnabled, bool packagePatchEnabled, const Sites& sites)
    {
        // SE 1.5.97 ID first.
        const auto castVisit = REL::Relocation<std::uintptr_t>{ REL::RelocationID{ 37879, 38846 } }.address();
        const auto dispelVisit = REL::Relocation<std::uintptr_t>{ REL::RelocationID{ 37881, 38848 } }.address();
        if (Slot1(sites.castVisitorVtable) != castVisit || Slot1(sites.dispelVisitorVtable) != dispelVisit) {
            spdlog::warn("[test-path] alias spell visitor vtable slot 1 is not the engine's cast/dispel visitor; the path reproduction stays off");
            return;
        }
        if (!fixEnabled) {
            const auto lockForRead = REL::Relocation<std::uintptr_t>{ REL::RelocationID{ 66976, 68233 } }.address();
            const auto failure = sites.packageLockCall ?
                aldf::ValidateRel32({ reinterpret_cast<const std::uint8_t*>(sites.packageLockCall), aldf::rel32Length },
                    sites.packageLockCall, aldf::Opcode::Call, lockForRead) :
                std::optional<aldf::ValidationFailure>{ aldf::ValidationFailure{ aldf::ValidationError::Target, 0, lockForRead, 0 } };
            if (failure) {
                spdlog::warn("[test-path] the package search's +0x3B is not its LockForRead call; the path reproduction stays off");
                return;
            }
        }
        addAlias = reinterpret_cast<AddAlias>(sites.addAlias);
        removeAlias = reinterpret_cast<RemoveAlias>(sites.removeAlias);
        castAliasSpells = reinterpret_cast<AliasSpells>(sites.castAliasSpells);
        dispelAliasSpells = reinterpret_cast<AliasSpells>(sites.dispelAliasSpells);
        packageSearch = reinterpret_cast<PackageSearch>(sites.packageSearch);
        const bool packageTrialEnabled = !fixEnabled || packagePatchEnabled;
        try {
            std::thread{ Watchdog }.detach();
            std::thread{ PollArm, packageTrialEnabled }.detach();
        } catch (const std::system_error& error) {
            spdlog::error("[test-path] cannot start the watchdog or the arm poll: {}; the path reproduction stays off", error.what());
            return;
        }

        originalCastVisit = reinterpret_cast<VisitAlias>(castVisit);
        originalDispelVisit = reinterpret_cast<VisitAlias>(dispelVisit);
        REL::Relocation<std::uintptr_t>{ sites.castVisitorVtable }.write_vfunc(1, CastVisit);
        REL::Relocation<std::uintptr_t>{ sites.dispelVisitorVtable }.write_vfunc(1, DispelVisit);
        if (!fixEnabled) {
            SKSE::GetTrampoline().write_call<5>(sites.packageLockCall, PackageLockThenHold);
        }
        spdlog::info("[test-path] path reproduction installed ({} mode): visitor vtables (ID 207685/207687) slot 1 wrapped{}",
            fixEnabled ? "fixed" : "vanilla", fixEnabled ? "" : ", ID 12721+0x3B LockForRead call wrapped");
        if (!packageTrialEnabled) {
            spdlog::warn("[test-path] package trial disabled: the plugin's package search patch was skipped");
        }
    }

    void OnDataLoaded()
    {
        auto* handler = RE::TESDataHandler::GetSingleton();
        auto* global = handler ? handler->LookupForm<RE::TESGlobal>(settings.armLocalID, settings.plugin) : nullptr;
        auto* quest = handler ? handler->LookupForm<RE::TESQuest>(settings.fillQuestLocalID, settings.plugin) : nullptr;
        const bool ready = global && quest && !quest->aliases.empty();
        fillQuest.store(ready ? quest : nullptr, std::memory_order_release);
        armGlobal.store(ready ? global : nullptr, std::memory_order_release);
        if (ready) {
            spdlog::info("[test-path] path arm global {:08X}, fill quest {:08X}", global->GetFormID(), quest->GetFormID());
        } else {
            spdlog::warn("[test-path] path arm global 0x{:X} or fill quest 0x{:X} not found in {}; the path reproduction stays off",
                settings.armLocalID, settings.fillQuestLocalID, settings.plugin);
        }
    }

    PackageReadGuard::PackageReadGuard(RE::BSReadWriteLock& lock) :
        _lock(lock)
    {
        _lock.LockForRead();
        try {
            HoldOnB(Kind::package, "the plugin's package search with the alias array read lock");
        } catch (...) {
            _lock.UnlockForRead();
            throw;
        }
    }

    PackageReadGuard::~PackageReadGuard()
    {
        _lock.UnlockForRead();
    }
}
