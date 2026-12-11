#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace aldf
{
    struct ByteMismatch
    {
        std::size_t offset;
        std::uint8_t expected;
        std::uint8_t actual;
    };

    [[nodiscard]] constexpr std::optional<ByteMismatch> FindByteMismatch(
        std::span<const std::uint8_t> expected, std::span<const std::uint8_t> actual)
    {
        const auto [expectedByte, actualByte] = std::ranges::mismatch(expected, actual);
        if (expectedByte != expected.end() && actualByte != actual.end()) {
            return ByteMismatch{ static_cast<std::size_t>(expectedByte - expected.begin()), *expectedByte, *actualByte };
        }
        return std::nullopt;
    }

    enum class Opcode : std::uint8_t
    {
        Call = 0xE8,
        Jump = 0xE9,
    };

    inline constexpr std::size_t rel32Length = 5;

    enum class ValidationError
    {
        Length,
        Byte,
        Opcode,
        Target,
    };

    struct ValidationFailure
    {
        ValidationError error;
        std::size_t offset;
        std::uintptr_t expected;
        std::uintptr_t actual;
    };

    [[nodiscard]] inline std::optional<ValidationFailure> ValidateRel32(
        std::span<const std::uint8_t> bytes, std::uintptr_t address, Opcode opcode, std::uintptr_t expectedTarget)
    {
        if (bytes.size() < rel32Length) {
            return ValidationFailure{ ValidationError::Length, 0, rel32Length, bytes.size() };
        }
        const auto expectedOpcode = static_cast<std::uint8_t>(opcode);
        if (bytes.front() != expectedOpcode) {
            return ValidationFailure{ ValidationError::Opcode, 0, expectedOpcode, bytes.front() };
        }
        std::int32_t displacement;
        std::memcpy(&displacement, bytes.data() + 1, sizeof(displacement));
        const auto target = address + rel32Length + static_cast<std::uintptr_t>(displacement);
        if (expectedTarget == 0 || target != expectedTarget) {
            return ValidationFailure{ ValidationError::Target, 0, expectedTarget, target };
        }
        return std::nullopt;
    }

    template <class RelocationID>
    struct Rel32Call
    {
        std::size_t offset;
        RelocationID target;
    };

    template <class RelocationID>
    struct FunctionShape
    {
        RelocationID function;
        std::size_t length;
        std::span<const std::uint8_t> maskedSignature;
        std::span<const Rel32Call<RelocationID>> rel32Calls;
    };

    template <class RelocationID, class Resolve>
    [[nodiscard]] std::optional<ValidationFailure> ValidateFunctionShape(const FunctionShape<RelocationID>& shape,
        std::span<const std::uint8_t> bytes, std::uintptr_t address, Resolve resolve)
    {
        if (bytes.size() != shape.length) {
            return ValidationFailure{ ValidationError::Length, 0, shape.length, bytes.size() };
        }

        // Compare all bytes except the four displacement bytes of each listed instruction.
        std::size_t start = 0;
        for (const auto& call : shape.rel32Calls) {
            const auto length = call.offset + 1 - start;
            const auto mismatch = FindByteMismatch(shape.maskedSignature.subspan(start, length), bytes.subspan(start, length));
            if (mismatch) {
                return ValidationFailure{ ValidationError::Byte, start + mismatch->offset, mismatch->expected, mismatch->actual };
            }
            start = call.offset + rel32Length;
        }
        if (const auto mismatch = FindByteMismatch(shape.maskedSignature.subspan(start), bytes.subspan(start))) {
            return ValidationFailure{ ValidationError::Byte, start + mismatch->offset, mismatch->expected, mismatch->actual };
        }

        for (const auto& call : shape.rel32Calls) {
            const auto opcode = static_cast<Opcode>(shape.maskedSignature[call.offset]);
            auto failure = ValidateRel32(bytes.subspan(call.offset), address + call.offset, opcode, resolve(call.target));
            if (failure) {
                failure->offset += call.offset;
                return failure;
            }
        }
        return std::nullopt;
    }
}
