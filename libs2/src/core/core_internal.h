// SPDX-License-Identifier: MIT
#pragma once

#include <libs2/s2_core.h>

#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace s2 {

// Exception used internally for all recoverable library failures. It never
// escapes the C ABI: every extern "C" entry point catches it.
class Error : public std::runtime_error {
public:
    Error(s2_result code, std::string message)
        : std::runtime_error(std::move(message)), code_(code)
    {
    }

    [[nodiscard]] s2_result code() const noexcept { return code_; }

private:
    s2_result code_;
};

[[noreturn]] inline void fail(s2_result code, std::string message)
{
    throw Error(code, std::move(message));
}

[[noreturn]] inline void fail_parse(std::string message)
{
    throw Error(S2_ERR_PARSE, std::move(message));
}

[[noreturn]] inline void fail_bounds(std::string message)
{
    throw Error(S2_ERR_BOUNDS, std::move(message));
}

// Records an error for the current thread and, if non-null, for the caller.
void fill_error(s2_error* out, s2_result code, std::string_view message) noexcept;
void clear_last_error() noexcept;

// Allocates an owned buffer that must be released with free_buffer().
s2_buffer alloc_buffer(size_t size);
void free_buffer(s2_buffer* buffer) noexcept;

// Runs `fn`, translating every exception into an s2_result. `fn` must only
// throw exceptions; it cannot return an error code of its own.
template <typename Fn>
s2_result guard(s2_error* out, Fn&& fn) noexcept
{
    try {
        fn();
        clear_last_error();
        if (out != nullptr) {
            *out = s2_error{};
            out->code = S2_OK;
        }
        return S2_OK;
    } catch (const Error& error) {
        fill_error(out, error.code(), error.what());
        return error.code();
    } catch (const std::bad_alloc&) {
        fill_error(out, S2_ERR_OUT_OF_MEMORY, "out of memory");
        return S2_ERR_OUT_OF_MEMORY;
    } catch (const std::exception& error) {
        fill_error(out, S2_ERR_UNKNOWN, error.what());
        return S2_ERR_UNKNOWN;
    } catch (...) {
        fill_error(out, S2_ERR_UNKNOWN, "unknown error");
        return S2_ERR_UNKNOWN;
    }
}

// Opaque C handles carry a magic value so that invalid pointers are rejected
// instead of crashing. Each handle type has its own constant.
constexpr uint32_t kMagicVpk = 0x50325653u;  // "SV2P"

inline float half_to_float(uint16_t value)
{
    const uint32_t sign = (value & 0x8000u) << 16;
    uint32_t exponent = (value >> 10) & 0x1F;
    uint32_t mantissa = value & 0x3FF;

    uint32_t bits = 0;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            exponent = 127 - 15 + 1;
            while ((mantissa & 0x400) == 0) {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x3FF;
            bits = sign | (exponent << 23) | (mantissa << 13);
        }
    } else if (exponent == 0x1F) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + (127 - 15)) << 23) | (mantissa << 13);
    }
    float result = 0.0f;
    std::memcpy(&result, &bits, 4);
    return result;
}

} // namespace s2
