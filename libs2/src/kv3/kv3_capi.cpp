// SPDX-License-Identifier: MIT
#include <libs2/s2_kv3.h>

#include "core/core_internal.h"
#include "kv3_internal.h"

#include <cstring>
#include <memory>

struct s2_kv3 {
    uint32_t magic = 0x334B3253u; // "S2K3"
    s2::kv3::Value root;
};

namespace {

s2_kv3* check_handle(const s2_kv3* document)
{
    if (document == nullptr || document->magic != 0x334B3253u) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_kv3 handle");
    }
    return const_cast<s2_kv3*>(document);
}

s2_kv3_type map_type(s2::kv3::Type type)
{
    switch (type) {
    case s2::kv3::Type::Null:
        return S2_KV3_NULL;
    case s2::kv3::Type::Bool:
        return S2_KV3_BOOL;
    case s2::kv3::Type::Int:
        return S2_KV3_INT;
    case s2::kv3::Type::UInt:
        return S2_KV3_UINT;
    case s2::kv3::Type::Double:
        return S2_KV3_DOUBLE;
    case s2::kv3::Type::String:
        return S2_KV3_STRING;
    case s2::kv3::Type::Blob:
        return S2_KV3_BLOB;
    case s2::kv3::Type::Array:
        return S2_KV3_ARRAY;
    case s2::kv3::Type::Object:
        return S2_KV3_OBJECT;
    }
    return S2_KV3_NULL;
}

void fill_view(const s2::kv3::Value& value, s2_kv3_value& out)
{
    out = s2_kv3_value{};
    out.type = map_type(value.type);
    out.flag = value.flag;
    out.int_value = value.int_value;
    out.uint_value = value.uint_value;
    out.double_value = value.double_value;
    out.impl = &value;

    switch (value.type) {
    case s2::kv3::Type::Bool:
        out.int_value = value.boolean ? 1 : 0;
        break;
    case s2::kv3::Type::String:
        out.string = value.string.c_str();
        out.string_length = value.string.size();
        out.size = value.string.size();
        break;
    case s2::kv3::Type::Blob:
        out.size = value.blob.size();
        break;
    case s2::kv3::Type::Array:
        out.size = value.array.size();
        break;
    case s2::kv3::Type::Object:
        out.size = value.object.size();
        break;
    default:
        break;
    }
}

const s2::kv3::Value* view_impl(const s2_kv3_value& value, s2::kv3::Type expected)
{
    if (value.impl == nullptr || value.type != map_type(expected)) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "KV3 value has the wrong type for this operation");
    }
    return static_cast<const s2::kv3::Value*>(value.impl);
}

} // namespace

extern "C" {

s2_result s2_kv3_parse_text(const char* text, size_t length, s2_kv3** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (text == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_kv3_parse_text requires text and an output handle");
        }
        *out = nullptr;
        auto document = std::make_unique<s2_kv3>();
        document->root = s2::kv3::parse_text(std::string_view(text, length));
        *out = document.release();
    });
}

s2_result s2_kv3_parse_binary(const void* data, size_t size, s2_kv3** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (data == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_kv3_parse_binary requires data and an output handle");
        }
        *out = nullptr;
        auto document = std::make_unique<s2_kv3>();
        document->root = s2::kv3::parse_binary(static_cast<const uint8_t*>(data), size);
        *out = document.release();
    });
}

s2_result s2_kv3_parse_auto(const void* data, size_t size, s2_kv3** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (data == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_kv3_parse_auto requires data and an output handle");
        }
        *out = nullptr;
        const auto* bytes = static_cast<const uint8_t*>(data);
        auto document = std::make_unique<s2_kv3>();
        if (s2::kv3::is_text(bytes, size)) {
            document->root = s2::kv3::parse_text(
                std::string_view(reinterpret_cast<const char*>(bytes), size));
        } else {
            document->root = s2::kv3::parse_binary(bytes, size);
        }
        *out = document.release();
    });
}

void s2_kv3_free(s2_kv3* document)
{
    if (document == nullptr || document->magic != 0x334B3253u) {
        return;
    }
    document->magic = 0;
    delete document;
}

s2_result s2_kv3_root(const s2_kv3* document, s2_kv3_value* out, s2_error* error)
{
    return s2::guard(error, [&] {
        s2_kv3* handle = check_handle(document);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_kv3_root requires an output value");
        }
        fill_view(handle->root, *out);
    });
}

s2_result s2_kv3_object_get(const s2_kv3* document, s2_kv3_value object, const char* key, s2_kv3_value* out,
                            s2_error* error)
{
    return s2::guard(error, [&] {
        (void)check_handle(document);
        if (key == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_kv3_object_get requires a key and an output value");
        }
        const auto* value = view_impl(object, s2::kv3::Type::Object);
        const s2::kv3::Value* member = value->find(key);
        if (member == nullptr) {
            s2::fail(S2_ERR_NOT_FOUND, std::string("KV3 object has no member '") + key + "'");
        }
        fill_view(*member, *out);
    });
}

s2_result s2_kv3_object_at(const s2_kv3* document, s2_kv3_value object, size_t index, const char** key,
                           s2_kv3_value* out, s2_error* error)
{
    return s2::guard(error, [&] {
        (void)check_handle(document);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_kv3_object_at requires an output value");
        }
        const auto* value = view_impl(object, s2::kv3::Type::Object);
        if (index >= value->object.size()) {
            s2::fail(S2_ERR_BOUNDS, "KV3 object index out of range");
        }
        if (key != nullptr) {
            *key = value->object[index].key.c_str();
        }
        fill_view(*value->object[index].value, *out);
    });
}

s2_result s2_kv3_array_at(const s2_kv3* document, s2_kv3_value array, size_t index, s2_kv3_value* out,
                          s2_error* error)
{
    return s2::guard(error, [&] {
        (void)check_handle(document);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_kv3_array_at requires an output value");
        }
        const auto* value = view_impl(array, s2::kv3::Type::Array);
        if (index >= value->array.size()) {
            s2::fail(S2_ERR_BOUNDS, "KV3 array index out of range");
        }
        fill_view(value->array[index], *out);
    });
}

s2_result s2_kv3_blob_data(const s2_kv3* document, s2_kv3_value blob, const uint8_t** data, size_t* size,
                           s2_error* error)
{
    return s2::guard(error, [&] {
        (void)check_handle(document);
        if (data == nullptr || size == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_kv3_blob_data requires output pointers");
        }
        const auto* value = view_impl(blob, s2::kv3::Type::Blob);
        *data = value->blob.data();
        *size = value->blob.size();
    });
}

} // extern "C"
