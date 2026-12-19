// SPDX-License-Identifier: MIT
// Material parameter extraction from the vmat_c DATA block (binary KV3).
#include <libs2/s2_material.h>

#include "core/core_internal.h"
#include <libs2/s2_kv3.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kMagic = 0x4D323253u; // "S2M2"

struct s2_material_impl {
    std::string shader_name;
    std::vector<std::pair<std::string, std::string>> textures;
};

std::optional<s2_kv3_value> object_get(s2_kv3* document, const s2_kv3_value& object, const char* key)
{
    if (object.type != S2_KV3_OBJECT) {
        return std::nullopt;
    }
    s2_kv3_value value{};
    s2_error error{};
    if (s2_kv3_object_get(document, object, key, &value, &error) != S2_OK) {
        return std::nullopt;
    }
    return value;
}

std::string value_string(const s2_kv3_value& value)
{
    if (value.type != S2_KV3_STRING || value.string == nullptr) {
        return {};
    }
    return std::string(value.string, value.string_length);
}

} // namespace

struct s2_material {
    uint32_t magic = kMagic;
    s2_resource* resource = nullptr;
    s2_material_impl impl;
};

namespace {

s2_material* check_handle(const s2_material* material)
{
    if (material == nullptr || material->magic != kMagic) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_material handle");
    }
    return const_cast<s2_material*>(material);
}

} // namespace

extern "C" {

s2_result s2_material_from_resource(const s2_resource* resource, s2_material** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (resource == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_material_from_resource requires a resource and output");
        }
        *out = nullptr;

        s2_kv3* document_ptr = nullptr;
        const s2_result result = s2_resource_data_kv3(resource, &document_ptr, error);
        if (result != S2_OK) {
            s2::fail(S2_ERR_PARSE, "material DATA block is not KV3");
        }
        struct DocumentGuard {
            s2_kv3* document;
            ~DocumentGuard() { s2_kv3_free(document); }
        } guard{document_ptr};
        s2_kv3* document = guard.document;

        s2_kv3_value root{};
        if (s2_kv3_root(document, &root, error) != S2_OK || root.type != S2_KV3_OBJECT) {
            s2::fail_parse("material DATA block is not an object");
        }

        auto material = std::make_unique<s2_material>();
        if (auto shader = object_get(document, root, "m_shaderName")) {
            material->impl.shader_name = value_string(*shader);
        }

        if (auto params = object_get(document, root, "m_textureParams")) {
            if (params->type == S2_KV3_ARRAY) {
                for (size_t i = 0; i < params->size; ++i) {
                    s2_kv3_value param{};
                    if (s2_kv3_array_at(document, *params, i, &param, error) != S2_OK ||
                        param.type != S2_KV3_OBJECT) {
                        continue;
                    }
                    auto name = object_get(document, param, "m_name");
                    auto path = object_get(document, param, "m_pValue");
                    if (name && path) {
                        material->impl.textures.emplace_back(value_string(*name), value_string(*path));
                    }
                }
            }
        }

        material->resource = const_cast<s2_resource*>(resource);
        s2_resource_retain(material->resource);
        *out = material.release();
    });
}

void s2_material_free(s2_material* material)
{
    if (material == nullptr || material->magic != kMagic) {
        return;
    }
    material->magic = 0;
    if (material->resource != nullptr) {
        s2_resource_release(material->resource);
    }
    delete material;
}

const char* s2_material_shader_name(const s2_material* material)
{
    try {
        return check_handle(material)->impl.shader_name.c_str();
    } catch (...) {
        return "";
    }
}

size_t s2_material_texture_param_count(const s2_material* material)
{
    try {
        return check_handle(material)->impl.textures.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_material_texture_param_at(const s2_material* material, size_t index, const char** name,
                                       const char** path, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_material* handle = check_handle(material);
        if (name == nullptr || path == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "texture param access requires name and path outputs");
        }
        if (index >= handle->impl.textures.size()) {
            s2::fail(S2_ERR_BOUNDS, "texture parameter index out of range");
        }
        *name = handle->impl.textures[index].first.c_str();
        *path = handle->impl.textures[index].second.c_str();
    });
}

s2_result s2_material_find_texture_param(const s2_material* material, const char* name, const char** path,
                                         s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_material* handle = check_handle(material);
        if (name == nullptr || path == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "texture param lookup requires a name and path output");
        }
        for (const auto& [param_name, param_path] : handle->impl.textures) {
            if (param_name == name) {
                *path = param_path.c_str();
                return;
            }
        }
        s2::fail(S2_ERR_NOT_FOUND, std::string("material has no texture parameter '") + name + "'");
    });
}

} // extern "C"
