#pragma once

// Shared text ownership for the Lua frontend.
//
// TextStore owns the original source string plus one contiguous arena of
// decoded escape sequences. TextRef is a compact
// offset/length reference into either side; its high offset bit selects the
// decoded arena. TokenStream and AstDocument both share the TextStore, so
// tokens and AST nodes carry no owning std::string payloads.

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ys
{
    namespace lua
    {
        struct TextRef {
            static constexpr std::uint32_t arena_bit = 0x80000000u;

            std::uint32_t offset{0};
            std::uint32_t length{0};

            [[nodiscard]] constexpr bool arena() const noexcept
            {
                return (offset & arena_bit) != 0;
            }
            [[nodiscard]] constexpr std::uint32_t index() const noexcept
            {
                return offset & ~arena_bit;
            }
            [[nodiscard]] static constexpr TextRef source(std::size_t off,
                                                           std::size_t len)
            {
                if (off >= arena_bit || len >= arena_bit) {
                    throw std::length_error("Lua source text exceeds 2 GiB");
                }
                return {static_cast<std::uint32_t>(off),
                        static_cast<std::uint32_t>(len)};
            }
            [[nodiscard]] static constexpr TextRef decoded(std::size_t off,
                                                           std::size_t len)
            {
                if (off >= arena_bit || len >= arena_bit) {
                    throw std::length_error("Lua decoded text exceeds 2 GiB");
                }
                return {static_cast<std::uint32_t>(off) | arena_bit,
                        static_cast<std::uint32_t>(len)};
            }
        };

        struct TextStore {
            std::string source;
            std::vector<char> decoded;

            [[nodiscard]] std::string_view resolve(TextRef ref) const noexcept
            {
                if (ref.length == 0) {
                    return {};
                }
                const char* base = ref.arena() ? decoded.data() : source.data();
                return {base + ref.index(), ref.length};
            }

            [[nodiscard]] TextRef add_decoded(std::string_view text)
            {
                if (text.empty()) {
                    return TextRef::decoded(0, 0);
                }
                if (decoded.size() + text.size() >= TextRef::arena_bit) {
                    throw std::length_error("Lua decoded text exceeds 2 GiB");
                }
                const auto offset = decoded.size();
                decoded.insert(decoded.end(), text.begin(), text.end());
                return TextRef::decoded(offset, text.size());
            }
        };
    } // namespace lua
} // namespace ys
