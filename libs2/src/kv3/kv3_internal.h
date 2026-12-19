// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace s2::kv3 {

enum class Type : uint8_t {
    Null = 0,
    Bool,
    Int,
    UInt,
    Double,
    String,
    Blob,
    Array,
    Object,
};

struct Value {
    Type type = Type::Null;
    uint32_t flag = 0;
    bool boolean = false;
    int64_t int_value = 0;
    uint64_t uint_value = 0;
    double double_value = 0.0;
    std::string string;
    std::vector<uint8_t> blob;
    std::vector<Value> array;
    // unique_ptr keeps this valid to instantiate while Value is incomplete
    // (required by Clang/MSVC; GCC tolerates the direct form).
    struct Member {
        std::string key;
        std::unique_ptr<Value> value;
    };
    std::vector<Member> object;

    static Value make_null()
    {
        return Value{};
    }

    static Value make_bool(bool value)
    {
        Value result;
        result.type = Type::Bool;
        result.boolean = value;
        return result;
    }

    static Value make_int(int64_t value)
    {
        Value result;
        result.type = Type::Int;
        result.int_value = value;
        return result;
    }

    static Value make_uint(uint64_t value)
    {
        Value result;
        result.type = Type::UInt;
        result.uint_value = value;
        return result;
    }

    static Value make_double(double value)
    {
        Value result;
        result.type = Type::Double;
        result.double_value = value;
        return result;
    }

    static Value make_string(std::string value)
    {
        Value result;
        result.type = Type::String;
        result.string = std::move(value);
        return result;
    }

    static Value make_blob(std::vector<uint8_t> value)
    {
        Value result;
        result.type = Type::Blob;
        result.blob = std::move(value);
        return result;
    }

    static Value make_array()
    {
        Value result;
        result.type = Type::Array;
        return result;
    }

    static Value make_object()
    {
        Value result;
        result.type = Type::Object;
        return result;
    }

    // Last assignment wins.
    void set_member(std::string key, Value value);

    [[nodiscard]] const Value* find(std::string_view key) const;
};

// Throws s2::Error on malformed input.
Value parse_text(std::string_view text);
Value parse_binary(const uint8_t* data, size_t size);

// True when the data looks like text KV3 (optional header or a value).
bool is_text(const uint8_t* data, size_t size);

} // namespace s2::kv3
