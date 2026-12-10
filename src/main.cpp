#include "alias_snapshot.h"
#include "byte_validation.h"
#include "test_hooks.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <ShlObj.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <spdlog/sinks/base_sink.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace
{
    constexpr REL::Version supportedRuntime{ 1, 6, 1170, 0 };
    constexpr REL::ID originalIteratorID{ 12720 };
    constexpr REL::ID relayID{ 12050 };
    constexpr std::ptrdiff_t relayCallOffset = 0x86;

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
    constexpr std::array<std::uint8_t, 5> relayCallBytes{ 0xE8, 0x65, 0x4C, 0x01, 0x00 };
#ifdef ALDF_TEST_HOOKS
    constexpr REL::ID addAliasID{ 12046 };
    constexpr REL::ID removeAliasID{ 12047 };
    constexpr REL::ID relayVisitID{ 54030 };
    constexpr std::ptrdiff_t iteratorCallReturnOffset = 0x6A;
#endif

    using Iterator = void (*)(RE::ExtraAliasInstanceArray*, void*);
    using VisitAlias = std::int32_t (*)(void*, const RE::BGSBaseAlias*);
    REL::Relocation<Iterator> originalIterator;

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
        const REL::Relocation<Iterator> iterator{ originalIteratorID };
        const REL::Relocation<std::uintptr_t> relayCall{ relayID, relayCallOffset };
        const bool iteratorMatches = ValidateBytes("ID 12720", iterator.address(), iteratorBytes);
        const bool relayCallMatches = ValidateBytes("ID 12050+0x86", relayCall.address(), relayCallBytes);
        if (!iteratorMatches || !relayCallMatches) {
            spdlog::warn("Patch skipped because the engine bytes did not match.");
            return true;
        }

        originalIterator = iterator;
#ifdef ALDF_TEST_HOOKS
        if (iniPath) {
            aldf::test::LoadSettings(*iniPath);
        }
        SKSE::AllocTrampoline(14);
        SKSE::GetMessagingInterface()->RegisterListener([](SKSE::MessagingInterface::Message* message) {
            if (message->type == SKSE::MessagingInterface::kDataLoaded) {
                aldf::test::OnDataLoaded();
            }
        });
        // Everything that can throw runs before the first write, so a failure leaves the engine code untouched.
        aldf::test::Install(enabled, { iterator.address() + iteratorCallReturnOffset,
                                           REL::Relocation<std::uintptr_t>{ relayVisitID }.address(),
                                           REL::Relocation<std::uintptr_t>{ addAliasID }.address(),
                                           REL::Relocation<std::uintptr_t>{ removeAliasID }.address() });
        if (enabled) {
            SKSE::GetTrampoline().write_call<5>(relayCall.address(), ForEachAliasUnlocked);
            spdlog::info("Patched ID 12050+0x86 for alias iteration without the lock during callbacks.");
        }
#else
        SKSE::AllocTrampoline(14);
        SKSE::GetTrampoline().write_call<5>(relayCall.address(), ForEachAliasUnlocked);
        spdlog::info("Patched ID 12050+0x86 for alias iteration without the lock during callbacks.");
#endif
        return true;
    } catch (const std::exception& error) {
        spdlog::error("Plugin initialization failed. {}", error.what());
        return false;
    }
}
