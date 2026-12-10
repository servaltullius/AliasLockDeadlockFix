#include "test_hooks.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <system_error>
#include <thread>

namespace aldf::test
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using Iterator = void (*)(RE::ExtraAliasInstanceArray*, void*);
        using AddAlias = void (*)(RE::ExtraDataList*, RE::TESQuest*, const RE::BGSBaseAlias*, void*);
        using RemoveAlias = void (*)(RE::ExtraDataList*, const RE::BGSBaseAlias*);

        struct Settings
        {
            std::string armPlugin{ "AliasLockDeadlockFixTest.esp" };
            RE::FormID armLocalID{ 0x800 };
            RE::FormID effectLocalID{ 0x802 };
            RE::FormID fillQuestLocalID{ 0x804 };
            int rendezvousTimeoutMs{ 10000 };
            int afterEnterHoldMs{ 300 };
            int watchdogMs{ 5000 };
        };

        Settings settings;
        std::atomic<RE::TESGlobal*> armGlobal{ nullptr };
        std::atomic<RE::FormID> testEffect{ 0 };
        bool fixMode{ false };
        Iterator originalIterator{ nullptr };
        AddAlias addAlias{ nullptr };
        RemoveAlias removeAlias{ nullptr };
        std::atomic<RE::TESQuest*> fillQuest{ nullptr };
        std::uintptr_t eventRelayFunctorVtable{ 0 };

        // One trial: B announces it holds the alias array read lock, A announces it is about to take the list lock.
        std::atomic_bool trialActive{ false };  // one armed relay at a time
        std::atomic_bool bHolding{ false };
        std::atomic_bool aEntered{ false };
        std::atomic<std::int64_t> bResumedAt{ 0 };  // Clock ticks; 0 = no relay waiting to return
        std::atomic_bool bReturned{ true };
        std::atomic<std::uint32_t> bThread{ 0 };
        std::atomic<std::int64_t> aEnteredAt{ 0 };
        std::atomic_bool aReturned{ true };
        std::atomic<std::uint32_t> aThread{ 0 };

        struct RelayState
        {
            RE::ExtraAliasInstanceArray* array{ nullptr };
            bool armed{ false };
            bool held{ false };
            int visits{ 0 };
            Clock::time_point heldAt{};
        };
        thread_local RelayState relay;
        thread_local int relayDepth{ 0 };

        std::int64_t Now() { return Clock::now().time_since_epoch().count(); }

        std::int64_t MsSince(std::int64_t ticks)
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::duration{ Now() - ticks }).count();
        }

        RE::TESGlobal* ArmGlobal()
        {
            return armGlobal.load(std::memory_order_acquire);
        }

        bool Armed()
        {
            auto* global = ArmGlobal();
            return global && global->value > 0.5f;
        }

        void Disarm()
        {
            if (auto* global = ArmGlobal()) {
                global->value = 0.0f;
            }
        }

        bool IsMagicEffectApplyRelay(void* functor)
        {
            std::uintptr_t vtable = 0;
            std::memcpy(&vtable, functor, sizeof(vtable));
            if (vtable != eventRelayFunctorVtable) {
                return false;
            }
            // SkyrimVM::EventRelayFunctor: +0x08 BSFixedString event name, +0x10 the event's arguments
            // (SkyrimVM::RelayEvent, ID 54033). MagicEffectApplyArguments: +0x08 the TESMagicEffectApplyEvent
            // (BSTEventSink<TESMagicEffectApplyEvent>::ProcessEvent, ID 53978). Only the test effect's event counts,
            // so effects other mods put on the player do not start a trial.
            const auto* bytes = static_cast<const std::byte*>(functor);
            const auto* name = reinterpret_cast<const RE::BSFixedString*>(bytes + 0x8);
            const char* text = name->c_str();
            if (!text || _stricmp(text, "OnMagicEffectApply") != 0) {
                return false;
            }
            const void* args = nullptr;
            std::memcpy(&args, bytes + 0x10, sizeof(args));
            if (!args) {
                return false;
            }
            const RE::TESMagicEffectApplyEvent* event = nullptr;
            std::memcpy(&event, static_cast<const std::byte*>(args) + 0x8, sizeof(event));
            const auto effect = testEffect.load(std::memory_order_acquire);
            return event && effect != 0 && event->magicEffect == effect;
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

        void RunFill();

        void OnAliasReadHeld(const RE::BSReadWriteLock* lock)
        {
            if (!relay.armed || relay.held || !relay.array || lock != &relay.array->lock) {
                return;
            }
            if (trialActive.exchange(true)) {
                return;  // another relay of the test effect already took this arming
            }
            Disarm();
            relay.held = true;
            relay.heldAt = Clock::now();
            bThread = ::GetCurrentThreadId();
            bReturned = false;
            bResumedAt = 0;
            aEntered = false;
            bHolding = true;
            spdlog::info("[test] B holds the player's alias array read lock (array {}), starting A",
                static_cast<const void*>(relay.array));
            bool started = false;
            try {
                std::thread{ RunFill }.detach();
                started = true;
            } catch (const std::system_error& error) {
                spdlog::error("[test] cannot start thread A: {}", error.what());
            }
            const bool met = started && WaitFor([] { return aEntered.load(); }, settings.rendezvousTimeoutMs);
            if (met) {
                ::Sleep(static_cast<DWORD>(settings.afterEnterHoldMs));
            }
            bHolding = false;
            bResumedAt = Now();
            trialActive = false;
            spdlog::info("[test] B resumes after {} ms ({}); calling the alias callbacks next",
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - relay.heldAt).count(),
                met ? "A entered" : (started ? "A never came, rendezvous timed out" : "A not started"));
        }

        void VanillaRelay(RE::ExtraAliasInstanceArray* array, void* functor)
        {
            RelayScope scope{ array, functor };
            originalIterator(array, functor);
        }

        void LockForReadThenHold(RE::BSReadWriteLock* lock)
        {
            lock->LockForRead();
            OnAliasReadHeld(lock);
        }

        // Thread A. The engine's own triggers for A (a quest start) and for B (a spell cast) both wait on the main
        // thread's frame, and a held job thread stalls that frame, so one held trigger keeps the other from starting.
        // A therefore runs on a thread of its own and calls the engine's alias add (ID 12046) directly, the function
        // that held the list lock in both hang dumps. Afterwards it removes the instance again (ID 12047).
        void RunFill()
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* quest = fillQuest.load(std::memory_order_acquire);
            if (!player || !quest || quest->aliases.empty() || !quest->aliases[0]) {
                spdlog::warn("[test] A cannot run: no player or no test fill quest alias");
                return;
            }
            const RE::BGSBaseAlias* alias = quest->aliases[0];
            aThread = ::GetCurrentThreadId();
            aReturned = false;
            aEnteredAt = Now();
            aEntered = true;
            spdlog::info("[test] A enters ID 12046 (B is holding): list write lock, then alias array write lock");
            const auto start = Clock::now();
            addAlias(&player->extraList, quest, alias, nullptr);
            aReturned = true;
            spdlog::info("[test] A fill returned after {} ms",
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
            removeAlias(&player->extraList, alias);
            spdlog::info("[test] A removed the test alias instance (ID 12047)");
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
                    spdlog::error("[test] DEADLOCK suspected: B (thread {}) has not returned from the alias relay {} ms after its hold ended",
                        bThread.load(), MsSince(resumed));
                }
                const auto entered = aEnteredAt.load();
                if (entered != lastA) {
                    lastA = entered;
                    reportedA = false;
                }
                if (entered && !aReturned && !reportedA &&
                    MsSince(entered) > settings.watchdogMs + settings.afterEnterHoldMs) {
                    reportedA = true;
                    spdlog::error("[test] DEADLOCK suspected: A (thread {}) has been inside ID 12046 for {} ms",
                        aThread.load(), MsSince(entered));
                }
            }
        }

        int ReadInt(const std::filesystem::path& ini, const wchar_t* key, int fallback)
        {
            return static_cast<int>(::GetPrivateProfileIntW(L"Test", key, fallback, ini.c_str()));
        }
    }

    void LoadSettings(const std::filesystem::path& iniPath)
    {
        wchar_t plugin[260]{};
        ::GetPrivateProfileStringW(L"Test", L"ArmPlugin", L"AliasLockDeadlockFixTest.esp", plugin, 260, iniPath.c_str());
        settings.armPlugin = std::filesystem::path{ plugin }.string();
        wchar_t id[32]{};
        ::GetPrivateProfileStringW(L"Test", L"ArmLocalFormID", L"0x800", id, 32, iniPath.c_str());
        settings.armLocalID = static_cast<RE::FormID>(std::wcstoul(id, nullptr, 0));
        ::GetPrivateProfileStringW(L"Test", L"EffectLocalFormID", L"0x802", id, 32, iniPath.c_str());
        settings.effectLocalID = static_cast<RE::FormID>(std::wcstoul(id, nullptr, 0));
        ::GetPrivateProfileStringW(L"Test", L"FillQuestLocalFormID", L"0x804", id, 32, iniPath.c_str());
        settings.fillQuestLocalID = static_cast<RE::FormID>(std::wcstoul(id, nullptr, 0));
        settings.rendezvousTimeoutMs = ReadInt(iniPath, L"RendezvousTimeoutMs", settings.rendezvousTimeoutMs);
        settings.afterEnterHoldMs = ReadInt(iniPath, L"AfterEnterHoldMs", settings.afterEnterHoldMs);
        settings.watchdogMs = ReadInt(iniPath, L"WatchdogMs", settings.watchdogMs);
        spdlog::info("[test] TEST BUILD. ArmPlugin={} ArmLocalFormID=0x{:X} EffectLocalFormID=0x{:X} FillQuestLocalFormID=0x{:X} RendezvousTimeoutMs={} AfterEnterHoldMs={} WatchdogMs={}",
            settings.armPlugin, settings.armLocalID, settings.effectLocalID, settings.fillQuestLocalID,
            settings.rendezvousTimeoutMs, settings.afterEnterHoldMs, settings.watchdogMs);
    }

    bool Install(bool fixEnabled, const Sites& sites)
    {
        fixMode = fixEnabled;
        eventRelayFunctorVtable = REL::Relocation<std::uintptr_t>{ RE::VTABLE_SkyrimVM__EventRelayFunctor[0] }.address();
        originalIterator = reinterpret_cast<Iterator>(sites.originalIterator);
        addAlias = reinterpret_cast<AddAlias>(sites.addAlias);
        removeAlias = reinterpret_cast<RemoveAlias>(sites.removeAlias);
        std::thread{ Watchdog }.detach();  // before any write: if it throws, nothing is patched
        auto& trampoline = SKSE::GetTrampoline();
        if (!fixEnabled) {
            trampoline.write_call<5>(sites.relayCall, VanillaRelay);
            trampoline.write_call<5>(sites.iteratorLockCall, LockForReadThenHold);
            spdlog::info("[test] vanilla mode: ID 12050+0x86 passes through to the unchanged ID 12720, whose LockForRead call at +0x30 is wrapped");
        }
        spdlog::info("[test] reproduction hooks installed (thread A calls ID 12046/12047, watchdog {} ms)", settings.watchdogMs);
        return true;
    }

    void OnDataLoaded()
    {
        auto* handler = RE::TESDataHandler::GetSingleton();
        auto* global = handler ? handler->LookupForm<RE::TESGlobal>(settings.armLocalID, settings.armPlugin) : nullptr;
        auto* effect = handler ? handler->LookupForm<RE::EffectSetting>(settings.effectLocalID, settings.armPlugin) : nullptr;
        auto* quest = handler ? handler->LookupForm<RE::TESQuest>(settings.fillQuestLocalID, settings.armPlugin) : nullptr;
        testEffect.store(effect ? effect->GetFormID() : 0, std::memory_order_release);
        fillQuest.store(quest, std::memory_order_release);
        const bool ready = global && effect && quest && !quest->aliases.empty();
        armGlobal.store(ready ? global : nullptr, std::memory_order_release);
        if (ready) {
            spdlog::info("[test] arm global {:08X}, test effect {:08X}, fill quest {:08X} from {}", global->GetFormID(),
                effect->GetFormID(), quest->GetFormID(), settings.armPlugin);
        } else {
            spdlog::warn("[test] arm global 0x{:X}, test effect 0x{:X} or fill quest 0x{:X} not found in {}; the reproduction stays off",
                settings.armLocalID, settings.effectLocalID, settings.fillQuestLocalID, settings.armPlugin);
        }
    }

    RelayScope::RelayScope(RE::ExtraAliasInstanceArray* array, void* functor)
    {
        if (relayDepth++ > 0) {
            return;  // a relay nested inside a callback keeps the outer relay's state
        }
        relay = {};
        if (!Armed() || !IsMagicEffectApplyRelay(functor)) {
            return;
        }
        // Read the player's alias array before taking the alias array lock: this takes the list read lock briefly.
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || player->extraList.GetByType<RE::ExtraAliasInstanceArray>() != array) {
            return;
        }
        relay.array = array;
        relay.armed = true;
    }

    RelayScope::~RelayScope()
    {
        if (--relayDepth > 0) {
            return;
        }
        if (relay.held) {
            bReturned = true;
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - relay.heldAt).count();
            if (fixMode) {
                spdlog::info("[test] B relay returned after {} ms (callbacks={})", ms, relay.visits);
            } else {
                spdlog::info("[test] B relay returned after {} ms (engine iterator; callbacks not counted)", ms);
            }
        }
        relay = {};
    }

    void RelayScope::CountVisit()
    {
        ++relay.visits;
    }

    HoldingReadGuard::HoldingReadGuard(RE::BSReadWriteLock& lock) :
        _lock(lock)
    {
        _lock.LockForRead();
        OnAliasReadHeld(&_lock);
    }

    HoldingReadGuard::~HoldingReadGuard()
    {
        _lock.UnlockForRead();
    }
}
