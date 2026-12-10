#pragma once

#include <cstddef>
#include <cstdint>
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

    template <std::size_t Size>
    [[nodiscard]] constexpr std::optional<ByteMismatch> FindByteMismatch(
        std::span<const std::uint8_t, Size> expected, std::span<const std::uint8_t, Size> actual)
    {
        for (std::size_t offset = 0; offset < Size; ++offset) {
            if (expected[offset] != actual[offset]) {
                return ByteMismatch{ offset, expected[offset], actual[offset] };
            }
        }
        return std::nullopt;
    }
}
