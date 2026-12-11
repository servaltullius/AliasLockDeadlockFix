#include "alias_patches.h"
#include "alias_snapshot.h"
#include "test_hooks.h"
#include "test_paths.h"

#include <REL/Offset2ID.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <ShlObj.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <spdlog/sinks/base_sink.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace
{
#ifdef ALDF_TEST_HOOKS
    // Reproduction harness sites, SE 1.5.97 ID first.
    constexpr REL::RelocationID addAliasID{ 11907, 12046 };
    constexpr REL::RelocationID removeAliasID{ 11908, 12047 };
    constexpr REL::RelocationID relayVisitID{ 53218, 54030 };
    constexpr REL::RelocationID castAliasSpellsID{ 37804, 38753 };
    constexpr REL::RelocationID dispelAliasSpellsID{ 37805, 38754 };
    constexpr REL::RelocationID packageSearchCallerID{ 11918, 12057 };
    // Same offset in SE 12586 and AE 12721: the package search's call of BSReadWriteLock::LockForRead.
    constexpr std::ptrdiff_t packageLockCallOffset = 0x3B;

    // The iterator's functor call returns here (SE 12585+0x7A, AE 12720+0x6A), and the iterator keeps
    // &array->lock at [rsp+0x60] (SE) or [rsp+0x40] (AE) during that call.
    std::ptrdiff_t IteratorCallReturnOffset() { return REL::Module::IsSE() ? 0x7A : 0x6A; }
    std::ptrdiff_t IteratorLockStackOffset() { return REL::Module::IsSE() ? 0x60 : 0x40; }
#endif

    using Iterator = void (*)(RE::ExtraAliasInstanceArray*, void*);
    using VisitAlias = std::int32_t (*)(void*, const RE::BGSBaseAlias*);
    using PackageSearch = RE::TESPackage* (*)(RE::ExtraAliasInstanceArray*, RE::Actor*);
    using CheckPackage = bool (*)(RE::TESPackage*, RE::Actor*);
    REL::Relocation<Iterator> originalIterator;
    REL::Relocation<PackageSearch> originalPackageSearch;
    REL::Relocation<CheckPackage> checkPackage;

    // The folder skse64.log is written to. Not SKSE::log::log_directory(): this CommonLibSSE-NG reads the folder name
    // through an Address Library ID that 1.6.1170 no longer has and ends up in My Games\Skyrim.INI\SKSE.
    std::optional<std::filesystem::path> LogDirectory()
    {
        wchar_t* buffer = nullptr;
        const HRESULT result = ::SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &buffer);
        const std::unique_ptr<wchar_t, decltype(&::CoTaskMemFree)> documents(buffer, &::CoTaskMemFree);
        if (FAILED(result) || !documents) {
            return std::nullopt;
        }
        const wchar_t* gameFolder = L"Skyrim Special Edition";
        wchar_t exe[MAX_PATH]{};
        const DWORD length = ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::error_code error;
        if (length > 0 && length < MAX_PATH &&
            !std::filesystem::exists(std::filesystem::path(exe).parent_path() / L"steam_api64.dll", error) && !error) {
            gameFolder = L"Skyrim Special Edition GOG";  // only the Steam game ships steam_api64.dll
        }
        return std::filesystem::path(documents.get()) / L"My Games" / gameFolder / L"SKSE";
    }

    // Opened by its wide path: spdlog's file sink takes an ANSI path, which fails for a Documents path outside the code page.
    class LogFileSink final : public spdlog::sinks::base_sink<std::mutex>
    {
    public:
        explicit LogFileSink(const std::filesystem::path& path) :
            _file(path, std::ios::binary | std::ios::trunc)
        {}

        [[nodiscard]] bool IsOpen() const { return _file.is_open(); }

    protected:
        void sink_it_(const spdlog::details::log_msg& message) override
        {
            spdlog::memory_buf_t line;
            formatter_->format(message, line);
            _file.write(line.data(), static_cast<std::streamsize>(line.size()));
        }

        void flush_() override { _file.flush(); }

    private:
        std::ofstream _file;
    };

    // Best effort: the patch does not depend on the log.
    void InitializeLogging()
    {
        try {
            auto directory = LogDirectory();
            if (!directory) {
                return;
            }
            std::error_code error;
            std::filesystem::create_directories(*directory, error);
            auto sink = std::make_shared<LogFileSink>(*directory / L"AliasLockDeadlockFix.log");
            if (!sink->IsOpen()) {
                return;
            }
            auto logger = std::make_shared<spdlog::logger>("AliasLockDeadlockFix", std::move(sink));
            logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] [t%t] %v");
            logger->set_level(spdlog::level::info);
            logger->flush_on(spdlog::level::info);
            spdlog::set_default_logger(std::move(logger));
        } catch (const std::exception&) {
        }
    }

    std::optional<std::filesystem::path> IniPath()
    {
        std::wstring dllPath(32768, L'\0');
        const auto length = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), dllPath.data(),
            static_cast<DWORD>(dllPath.size()));
        if (length == 0 || length >= dllPath.size()) {
            return std::nullopt;
        }
        dllPath.resize(length);
        auto iniPath = std::filesystem::path{ dllPath };
        iniPath.replace_extension(L".ini");
        return iniPath;
    }

    bool ReadEnableFix(const std::optional<std::filesystem::path>& iniPath)
    {
        if (!iniPath) {
            spdlog::warn("Cannot resolve the DLL path for its INI. Using EnableFix=true.");
            return true;
        }

        wchar_t raw[64]{};
        GetPrivateProfileStringW(L"General", L"EnableFix", L"true", raw, ARRAYSIZE(raw), iniPath->c_str());
        // GetPrivateProfileString keeps an end-of-line comment: "false ; off" arrives whole.
        std::wstring value{ raw };
        value = value.substr(0, value.find_first_of(L";#"));
        const auto last = value.find_last_not_of(L" \t");
        value = last == std::wstring::npos ? std::wstring{} : value.substr(0, last + 1);
        for (const auto* off : { L"false", L"0", L"off", L"no" }) {
            if (_wcsicmp(value.c_str(), off) == 0) {
                return false;
            }
        }
        for (const auto* on : { L"true", L"1", L"on", L"yes" }) {
            if (_wcsicmp(value.c_str(), on) == 0) {
                return true;
            }
        }
        spdlog::warn("Invalid [General] EnableFix value. Using EnableFix=true.");
        return true;
    }

    void ForEachAliasUnlocked(RE::ExtraAliasInstanceArray* array, void* functor)
    {
#ifdef ALDF_TEST_HOOKS
        aldf::test::RelayScope scope{ array, functor };
        using ReadGuard = aldf::test::HoldingReadGuard;
#else
        using ReadGuard = RE::BSReadLockGuard;
#endif
        aldf::ForEachAliasUnlocked<const RE::BGSBaseAlias, ReadGuard>(array->aliases, array->lock,
            [functor](const RE::BGSBaseAlias* alias) {
#ifdef ALDF_TEST_HOOKS
                aldf::test::RelayScope::CountVisit();
#endif
                // CommonLib does not expose this functor. The engine calls vtable slot 1.
                const std::byte* vtable;
                VisitAlias visit;
                std::memcpy(&vtable, functor, sizeof(vtable));
                std::memcpy(&visit, vtable + sizeof(VisitAlias), sizeof(visit));
                return visit(functor, alias);
            },
            [array, functor] {
                static std::atomic_flag warned;
                if (!warned.test_and_set(std::memory_order_relaxed)) {
                    spdlog::warn("Alias snapshot allocation failed. Falling back to the original engine iterator.");
                }
                originalIterator(array, functor);
            });
    }

    RE::TESPackage* FindAliasPackageUnlocked(RE::ExtraAliasInstanceArray* array, RE::Actor* actor)
    {
        // Package arrays live in an alias-keyed map until shutdown. Alias removal frees only the instance entry,
        // and the original search also returns the matching package after unlocking.
#ifdef ALDF_TEST_HOOKS
        using ReadGuard = aldf::test::paths::PackageReadGuard;
#else
        using ReadGuard = RE::BSReadLockGuard;
#endif
        return aldf::FindAliasPackageUnlocked<RE::TESPackage, ReadGuard>(array->aliases, array->lock,
            [actor](RE::TESPackage* package) { return checkPackage(package, actor); },
            [array, actor] { return originalPackageSearch(array, actor); });
    }

    std::span<const std::uint8_t> CodeBytes(const REL::Segment& text, std::uintptr_t address, std::size_t size)
    {
        if (address < text.address() || size > text.size() || address - text.address() > text.size() - size) {
            return {};
        }
        return { reinterpret_cast<const std::uint8_t*>(address), size };
    }

    void LogValidationFailure(std::string_view name, const aldf::ValidationFailure& failure)
    {
        const auto reason = [&] {
            switch (failure.error) {
            case aldf::ValidationError::Length: return "length mismatch";
            case aldf::ValidationError::Byte: return "byte mismatch";
            case aldf::ValidationError::Opcode: return "opcode mismatch";
            case aldf::ValidationError::Target: return "rel32 target mismatch";
            }
            return "validation failure";
        }();
        spdlog::warn("{} {} at +0x{:X} (expected 0x{:X}, actual 0x{:X}).",
            name, reason, failure.offset, failure.expected, failure.actual);
    }

    std::uintptr_t PrepareBranchTarget(SKSE::Trampoline& trampoline, std::uintptr_t target)
    {
        // Seed CommonLib's branch cache before changing engine code. It replaces the scratch call
        // in the next free slot with the 14-byte stub as it allocates that slot.
        auto* slot = trampoline.allocate(0);
        constexpr auto scratchCall = std::to_array<std::uint8_t>({ 0xE8, 0, 0, 0, 0 });
        std::memcpy(slot, scratchCall.data(), scratchCall.size());
        const auto address = reinterpret_cast<std::uintptr_t>(slot);
        trampoline.write_call<5>(address, target);
        return address;
    }

    void ValidateBranchRange(std::uintptr_t site, std::uintptr_t stub)
    {
        const auto displacement = static_cast<std::intptr_t>(stub) - static_cast<std::intptr_t>(site + 5);
        if (!std::in_range<std::int32_t>(displacement)) {
            throw std::runtime_error("Trampoline is out of range for a patch site.");
        }
    }

#ifdef ALDF_TEST_HOOKS
    void InstallTestHooks(bool enabled, bool packagePatchEnabled, const std::optional<std::filesystem::path>& iniPath,
        std::uintptr_t iterator, std::uintptr_t packageSearch)
    {
        if (iniPath) {
            aldf::test::LoadSettings(*iniPath);
            aldf::test::paths::LoadSettings(*iniPath);
        }
        SKSE::GetMessagingInterface()->RegisterListener([](SKSE::MessagingInterface::Message* message) {
            if (message->type == SKSE::MessagingInterface::kDataLoaded) {
                aldf::test::OnDataLoaded();
                aldf::test::paths::OnDataLoaded();
            }
        });
        aldf::test::Install(enabled, { iterator + IteratorCallReturnOffset(), IteratorLockStackOffset(),
                                        REL::Relocation<std::uintptr_t>{ relayVisitID }.address(),
                                        REL::Relocation<std::uintptr_t>{ addAliasID }.address(),
                                        REL::Relocation<std::uintptr_t>{ removeAliasID }.address() });
        aldf::test::paths::Install(enabled, packagePatchEnabled,
            { REL::Relocation<std::uintptr_t>{ RE::VTABLE___CastAliasSpellVisitor[0] }.address(),
                REL::Relocation<std::uintptr_t>{ RE::VTABLE___DispelAliasSpellVisitor[0] }.address(),
                REL::Relocation<std::uintptr_t>{ castAliasSpellsID }.address(),
                REL::Relocation<std::uintptr_t>{ dispelAliasSpellsID }.address(),
                REL::Relocation<std::uintptr_t>{ packageSearchCallerID }.address(),
                packageSearch ? packageSearch + packageLockCallOffset : 0,
                REL::Relocation<std::uintptr_t>{ addAliasID }.address(),
                REL::Relocation<std::uintptr_t>{ removeAliasID }.address() });
    }
#endif

    void InstallPatches(const SKSE::LoadInterface* skse, const aldf::RuntimePatchTable<REL::RelocationID>& patches,
        [[maybe_unused]] bool enabled, [[maybe_unused]] const std::optional<std::filesystem::path>& iniPath)
    {
        const auto& module = REL::Module::get();
        const auto text = module.segment(REL::Segment::textx);
        // The direct ID lookup terminates the game if an ID is absent. Iterate the public
        // mapping so an unrecognized ID can skip just the shapes and sites that need it.
        const REL::Offset2ID addressLibrary;
        const auto resolve = [&](REL::RelocationID relocation) -> std::uintptr_t {
            const auto id = relocation.id();
            const auto entry = std::ranges::find(addressLibrary, id, &REL::IDDB::mapping_t::id);
            if (entry == addressLibrary.end()) {
                spdlog::warn("Address Library ID {} is missing.", id);
                return 0;
            }
            const auto address = module.base() + entry->offset;
            if (CodeBytes(text, address, 1).empty()) {
                spdlog::warn("Address Library ID {} points outside the executable code section.", id);
                return 0;
            }
            return address;
        };

        constexpr auto iteratorIndex = std::to_underlying(aldf::ShapeKind::Iterator);
        constexpr auto packageIndex = std::to_underlying(aldf::ShapeKind::PackageSearch);
        std::array<std::uintptr_t, std::tuple_size_v<decltype(patches.shapes)>> targets{};
        for (std::size_t index = 0; index < patches.shapes.size(); ++index) {
            const auto& shape = patches.shapes[index];
            const auto address = resolve(shape.function);
            if (!address) {
                continue;
            }
            const auto failure = aldf::ValidateFunctionShape(shape, CodeBytes(text, address, shape.length), address, resolve);
            if (failure) {
                LogValidationFailure(fmt::format("ID {}", shape.function.id()), *failure);
                continue;
            }
            targets[index] = address;
        }

        std::array<std::uintptr_t, std::tuple_size_v<decltype(patches.sites)>> addresses{};
        for (std::size_t index = 0; index < patches.sites.size(); ++index) {
            const auto& site = patches.sites[index];
            const auto targetIndex = std::to_underlying(site.target);
            if (!targets[targetIndex]) {
                spdlog::warn("ID {}+0x{:X} skipped because the ID {} body did not match.",
                    site.function.id(), site.offset, patches.shapes[targetIndex].function.id());
                continue;
            }
            const auto caller = resolve(site.function);
            if (!caller) {
                continue;
            }
            const auto address = caller + site.offset;
            const auto failure = aldf::ValidateRel32(CodeBytes(text, address, aldf::rel32Length),
                address, site.opcode, targets[targetIndex]);
            if (failure) {
                LogValidationFailure(fmt::format("ID {}+0x{:X}", site.function.id(), site.offset), *failure);
                continue;
            }
            addresses[index] = address;
        }

#ifdef ALDF_TEST_HOOKS
        const bool installTestHooks = addresses.front() != 0;
        if (!enabled) {
            if (installTestHooks) {
                SKSE::Init(skse, { .log = false, .trampoline = true, .trampolineSize = aldf::test::paths::vanillaTrampolineBytes });
                InstallTestHooks(false, false, iniPath, targets[iteratorIndex], targets[packageIndex]);
            }
            return;
        }
#endif
        const auto patchCount = std::ranges::count_if(addresses, [](auto address) { return address != 0; });
        if (patchCount == 0) {
            return;
        }

        constexpr std::size_t branchStubSize = 14;
        const auto trampolineSize = static_cast<std::size_t>(patchCount) * branchStubSize;
        SKSE::Init(skse, { .log = false, .trampoline = true, .trampolineSize = trampolineSize });
        auto& trampoline = SKSE::GetTrampoline();
        if (targets[iteratorIndex]) {
            originalIterator = REL::Relocation<Iterator>{ targets[iteratorIndex] };
        }
        if (targets[packageIndex]) {
            originalPackageSearch = REL::Relocation<PackageSearch>{ targets[packageIndex] };
            checkPackage = REL::Relocation<CheckPackage>{ aldf::checkPackageID<REL::RelocationID> };
        }

        const std::array replacements{ reinterpret_cast<std::uintptr_t>(ForEachAliasUnlocked),
            reinterpret_cast<std::uintptr_t>(FindAliasPackageUnlocked) };
        std::array<std::uintptr_t, replacements.size()> stubs{};
        for (std::size_t index = 0; index < addresses.size(); ++index) {
            if (!addresses[index]) {
                continue;
            }
            const auto targetIndex = std::to_underlying(patches.sites[index].target);
            auto& stub = stubs[targetIndex];
            if (!stub) {
                stub = PrepareBranchTarget(trampoline, replacements[targetIndex]);
            }
            ValidateBranchRange(addresses[index], stub);
        }
#ifdef ALDF_TEST_HOOKS
        if (installTestHooks) {
            InstallTestHooks(true, addresses.back() != 0, iniPath, targets[iteratorIndex], targets[packageIndex]);
        }
#endif

        for (std::size_t index = 0; index < addresses.size(); ++index) {
            const auto address = addresses[index];
            if (!address) {
                continue;
            }
            const auto& site = patches.sites[index];
            const auto replacement = replacements[std::to_underlying(site.target)];
            if (site.opcode == aldf::Opcode::Call) {
                trampoline.write_call<5>(address, replacement);
            } else {
                trampoline.write_branch<5>(address, replacement);
            }
        }

        // Logging is best effort once engine code points into the plugin.
        try {
            for (std::size_t index = 0; index < addresses.size(); ++index) {
                if (addresses[index]) {
                    const auto& site = patches.sites[index];
                    spdlog::info("Patched ID {}+0x{:X} for {}.", site.function.id(), site.offset,
                        site.target == aldf::ShapeKind::Iterator ?
                            "alias iteration without the lock during callbacks" : "alias package checks without the lock");
                }
            }
        } catch (...) {
        }
    }
}

SKSE_PLUGIN_LOAD(const SKSE::LoadInterface* skse)
{
    try {
        InitializeLogging();

        const auto runtime = skse->RuntimeVersion();
        spdlog::info("Runtime {}", runtime.string("."));
        const auto iniPath = IniPath();
        const bool enabled = ReadEnableFix(iniPath);
        spdlog::info("[General] EnableFix={}", enabled);
#ifndef ALDF_TEST_HOOKS
        if (!enabled) {
            spdlog::info("Patch disabled by configuration.");
            return true;
        }
#endif

        if (REL::Module::IsSE()) {
            InstallPatches(skse, aldf::sePatches<REL::RelocationID>, enabled, iniPath);
        } else if (REL::Module::IsAE()) {
            InstallPatches(skse, aldf::aePatches<REL::RelocationID>, enabled, iniPath);
        } else {
            spdlog::warn("Patch skipped for unsupported runtime {}.", runtime.string("."));
        }
        return true;
    } catch (const std::exception& error) {
        spdlog::error("Plugin initialization failed. {}", error.what());
        return false;
    }
}
