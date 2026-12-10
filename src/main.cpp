#include "alias_snapshot.h"
#include "byte_validation.h"
#include "test_hooks.h"
#include "test_paths.h"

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
    constexpr REL::Version supportedRuntime{ 1, 6, 1170, 0 };
    constexpr REL::ID originalIteratorID{ 12720 };
    constexpr REL::ID originalPackageSearchID{ 12721 };
    constexpr REL::ID checkPackageID{ 29619 };

    constexpr auto iteratorBytes = std::to_array<std::uint8_t>({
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
    static_assert(iteratorBytes.size() == 0x9C);

    constexpr auto packageSearchBytes = std::to_array<std::uint8_t>({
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
    static_assert(packageSearchBytes.size() == 0xD6);

    struct PatchSite
    {
        REL::ID id;
        std::ptrdiff_t offset;
        std::string_view name;
        std::array<std::uint8_t, 5> expected;
    };

    constexpr std::array iteratorSites{
        PatchSite{ REL::ID{ 12050 }, 0x86, "ID 12050+0x86", { 0xE8, 0x65, 0x4C, 0x01, 0x00 } },
        PatchSite{ REL::ID{ 38753 }, 0x13D, "ID 38753+0x13D", { 0xE8, 0x3E, 0xEC, 0xAB, 0xFF } },
        PatchSite{ REL::ID{ 38754 }, 0x154, "ID 38754+0x154", { 0xE8, 0x67, 0xEA, 0xAB, 0xFF } },
    };
    constexpr PatchSite packageSite{ REL::ID{ 12057 }, 0x23, "ID 12057+0x23", { 0xE9, 0x98, 0x49, 0x01, 0x00 } };
#ifdef ALDF_TEST_HOOKS
    constexpr REL::ID addAliasID{ 12046 };
    constexpr REL::ID removeAliasID{ 12047 };
    constexpr REL::ID relayVisitID{ 54030 };
    constexpr std::ptrdiff_t iteratorCallReturnOffset = 0x6A;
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
                    spdlog::warn("Alias snapshot allocation failed. Falling back to engine ID 12720.");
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

    template <std::size_t Size>
    bool ValidateBytes(std::string_view site, std::uintptr_t address, const std::array<std::uint8_t, Size>& expected)
    {
        const auto bytes = reinterpret_cast<const std::uint8_t*>(address);
        const auto mismatch = aldf::FindByteMismatch(
            std::span<const std::uint8_t, Size>{ expected }, std::span<const std::uint8_t, Size>{ bytes, Size });
        if (mismatch) {
            spdlog::warn("{} mismatch at +0x{:X} (expected 0x{:02X}, actual 0x{:02X}).",
                site, mismatch->offset, mismatch->expected, mismatch->actual);
            return false;
        }
        return true;
    }

    std::uintptr_t ValidateSite(const PatchSite& site, std::string_view body, bool bodyMatches)
    {
        if (!bodyMatches) {
            spdlog::warn("{} skipped because the {} body did not match.", site.name, body);
            return 0;
        }

        const REL::Relocation<std::uintptr_t> target{ site.id, site.offset };
        return ValidateBytes(site.name, target.address(), site.expected) ? target.address() : 0;
    }

    template <class Function>
    std::uintptr_t PrepareBranchTarget(SKSE::Trampoline& trampoline, Function target)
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
    void InstallTestHooks(bool enabled, const std::optional<std::filesystem::path>& iniPath, std::uintptr_t iterator)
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
        aldf::test::Install(enabled, { iterator + iteratorCallReturnOffset,
                                        REL::Relocation<std::uintptr_t>{ relayVisitID }.address(),
                                        REL::Relocation<std::uintptr_t>{ addAliasID }.address(),
                                        REL::Relocation<std::uintptr_t>{ removeAliasID }.address() });
        aldf::test::paths::Install(enabled, { REL::Relocation<std::uintptr_t>{ REL::ID{ 207685 } }.address(),
                                              REL::Relocation<std::uintptr_t>{ REL::ID{ 207687 } }.address(),
                                              REL::Relocation<std::uintptr_t>{ REL::ID{ 38753 } }.address(),
                                              REL::Relocation<std::uintptr_t>{ REL::ID{ 38754 } }.address(),
                                              REL::Relocation<std::uintptr_t>{ REL::ID{ 12057 } }.address(),
                                              REL::Relocation<std::uintptr_t>{ originalPackageSearchID, 0x3B }.address(),
                                              REL::Relocation<std::uintptr_t>{ addAliasID }.address(),
                                              REL::Relocation<std::uintptr_t>{ removeAliasID }.address() });
    }
#endif

    void InstallPatches([[maybe_unused]] bool enabled, [[maybe_unused]] const std::optional<std::filesystem::path>& iniPath)
    {
        const REL::Relocation<Iterator> iterator{ originalIteratorID };
        const bool iteratorMatches = ValidateBytes("ID 12720", iterator.address(), iteratorBytes);
        const auto relayAddress = ValidateSite(iteratorSites.front(), "ID 12720", iteratorMatches);
#ifdef ALDF_TEST_HOOKS
        if (!enabled) {
            if (relayAddress) {
                SKSE::AllocTrampoline(aldf::test::paths::vanillaTrampolineBytes);
                InstallTestHooks(false, iniPath, iterator.address());
            }
            return;
        }
#endif
        const std::array iteratorAddresses{
            relayAddress,
            ValidateSite(iteratorSites[1], "ID 12720", iteratorMatches),
            ValidateSite(iteratorSites[2], "ID 12720", iteratorMatches),
        };
        const REL::Relocation<PackageSearch> packageSearch{ originalPackageSearchID };
        const bool packageSearchMatches = ValidateBytes("ID 12721", packageSearch.address(), packageSearchBytes);
        const auto packageAddress = ValidateSite(packageSite, "ID 12721", packageSearchMatches);

        const auto iteratorCount = std::ranges::count_if(iteratorAddresses, [](auto address) { return address != 0; });
        const auto patchCount = static_cast<std::size_t>(iteratorCount) + (packageAddress != 0);
        if (patchCount == 0) {
            return;
        }

        SKSE::AllocTrampoline(patchCount * 14);
        auto& trampoline = SKSE::GetTrampoline();
        if (iteratorCount) {
            originalIterator = iterator;
            const auto stub = PrepareBranchTarget(trampoline, ForEachAliasUnlocked);
            for (const auto address : iteratorAddresses) {
                if (address) {
                    ValidateBranchRange(address, stub);
                }
            }
        }
        if (packageAddress) {
            originalPackageSearch = packageSearch;
            checkPackage = REL::Relocation<CheckPackage>{ checkPackageID };
            const auto stub = PrepareBranchTarget(trampoline, FindAliasPackageUnlocked);
            ValidateBranchRange(packageAddress, stub);
        }
#ifdef ALDF_TEST_HOOKS
        if (relayAddress) {
            InstallTestHooks(true, iniPath, iterator.address());
        }
#endif

        for (const auto address : iteratorAddresses) {
            if (address) {
                trampoline.write_call<5>(address, ForEachAliasUnlocked);
            }
        }
        if (packageAddress) {
            trampoline.write_branch<5>(packageAddress, FindAliasPackageUnlocked);
        }

        // Logging is best effort once engine code points into the plugin.
        try {
            for (std::size_t i = 0; i < iteratorAddresses.size(); ++i) {
                if (iteratorAddresses[i]) {
                    spdlog::info("Patched {} for alias iteration without the lock during callbacks.", iteratorSites[i].name);
                }
            }
            if (packageAddress) {
                spdlog::info("Patched ID 12057+0x23 for alias package checks without the lock.");
            }
        } catch (...) {
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
    try {
        InitializeLogging();

        const auto runtime = skse->RuntimeVersion();
        spdlog::info("Runtime {}", runtime.string("."));
        const auto iniPath = IniPath();
        const bool enabled = ReadEnableFix(iniPath);
        spdlog::info("[General] EnableFix={}", enabled);
        if (runtime != supportedRuntime) {
            spdlog::warn("Patch skipped for unsupported runtime. Expected {}.", supportedRuntime.string("."));
            return true;
        }
#ifndef ALDF_TEST_HOOKS
        if (!enabled) {
            spdlog::info("Patch disabled by configuration.");
            return true;
        }
#endif

        SKSE::Init(skse);
        InstallPatches(enabled, iniPath);
        return true;
    } catch (const std::exception& error) {
        spdlog::error("Plugin initialization failed. {}", error.what());
        return false;
    }
}
