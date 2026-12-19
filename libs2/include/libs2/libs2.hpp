/*
 * libs2 - independent Source 2 asset loading library
 * Optional C++ wrappers over the C ABI: RAII handles and small helpers.
 *
 * Errors throw s2::Exception (carrying the s2_result code) unless a
 * function documents otherwise. Handles are move-only.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_LIBS2_HPP
#define LIBS2_LIBS2_HPP

#include <libs2/s2_animation.h>
#include <libs2/s2_asset_source.h>
#include <libs2/s2_cache.h>
#include <libs2/s2_core.h>
#include <libs2/s2_kv3.h>
#include <libs2/s2_map.h>
#include <libs2/s2_material.h>
#include <libs2/s2_model.h>
#include <libs2/s2_resource.h>
#include <libs2/s2_texture.h>
#include <libs2/s2_vpk.h>

#include <cstdint>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace s2 {

//! Error raised by the wrappers; carries the underlying s2_result code.
class Exception : public std::runtime_error
{
public:
    Exception(s2_result code, const std::string& message)
        : std::runtime_error(message)
        , m_code(code)
    {
    }

    s2_result code() const noexcept { return m_code; }

private:
    s2_result m_code;
};

inline void throw_error(const s2_error& error)
{
    throw Exception(error.code, error.message[0] != '\0' ? error.message : "libs2 call failed");
}

inline std::string version_string()
{
    return s2_version_string();
}

//! Owned byte buffer returned by the library.
class Buffer
{
public:
    Buffer() = default;
    explicit Buffer(s2_buffer buffer) noexcept
        : m_buffer(buffer)
    {
    }
    Buffer(Buffer&& other) noexcept
        : m_buffer(other.m_buffer)
    {
        other.m_buffer = s2_buffer{};
    }
    Buffer& operator=(Buffer&& other) noexcept
    {
        if (this != &other)
        {
            s2_buffer_free(&m_buffer);
            m_buffer = other.m_buffer;
            other.m_buffer = s2_buffer{};
        }
        return *this;
    }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    ~Buffer() { s2_buffer_free(&m_buffer); }

    const uint8_t* data() const noexcept { return m_buffer.data; }
    size_t size() const noexcept { return m_buffer.size; }
    bool empty() const noexcept { return m_buffer.size == 0; }
    std::span<const uint8_t> span() const noexcept { return {m_buffer.data, m_buffer.size}; }
    std::string as_string() const
    {
        return m_buffer.data != nullptr ? std::string(reinterpret_cast<const char*>(m_buffer.data), m_buffer.size)
                                        : std::string();
    }
    std::vector<uint8_t> copy() const
    {
        return m_buffer.data != nullptr ? std::vector<uint8_t>(m_buffer.data, m_buffer.data + m_buffer.size)
                                        : std::vector<uint8_t>();
    }
    s2_buffer release() noexcept
    {
        s2_buffer result = m_buffer;
        m_buffer = s2_buffer{};
        return result;
    }

private:
    s2_buffer m_buffer{};
};

//! Owns a VPK archive handle.
class Vpk
{
public:
    Vpk() = default;
    explicit Vpk(s2_vpk* handle) noexcept
        : m_handle(handle)
    {
    }
    Vpk(Vpk&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    Vpk& operator=(Vpk&& other) noexcept
    {
        if (this != &other)
        {
            s2_vpk_close(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    Vpk(const Vpk&) = delete;
    Vpk& operator=(const Vpk&) = delete;
    ~Vpk() { s2_vpk_close(m_handle); }

    static Vpk open(const char* directory_vpk_path)
    {
        s2_vpk* handle = nullptr;
        s2_error error{};
        if (s2_vpk_open(directory_vpk_path, &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Vpk(handle);
    }

    uint32_t version() const { return s2_vpk_version(m_handle); }
    size_t entry_count() const { return s2_vpk_entry_count(m_handle); }

    bool contains(const char* path) const
    {
        s2_vpk_entry_info info{};
        s2_error error{};
        return s2_vpk_find_entry(m_handle, path, &info, &error) == S2_OK;
    }

    Buffer read(const char* path) const
    {
        s2_buffer buffer{};
        s2_error error{};
        if (s2_vpk_read_file(m_handle, path, &buffer, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Buffer(buffer);
    }

    std::vector<std::string> list(const char* prefix = nullptr) const
    {
        std::vector<std::string> result;
        s2_error error{};
        const auto callback = [](const char* path, uint64_t, void* user) {
            static_cast<std::vector<std::string>*>(user)->emplace_back(path);
        };
        if (s2_vpk_list(m_handle, prefix, callback, &result, &error) != S2_OK)
        {
            throw_error(error);
        }
        return result;
    }

    s2_vpk* get() const noexcept { return m_handle; }

private:
    s2_vpk* m_handle = nullptr;
};

//! Owns a compiled-resource handle.
class Resource
{
public:
    Resource() = default;
    explicit Resource(s2_resource* handle) noexcept
        : m_handle(handle)
    {
    }
    Resource(Resource&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    Resource& operator=(Resource&& other) noexcept
    {
        if (this != &other)
        {
            s2_resource_release(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    Resource(const Resource&) = delete;
    Resource& operator=(const Resource&) = delete;
    ~Resource() { s2_resource_release(m_handle); }

    static Resource from_memory(const void* data, size_t size, const char* name = nullptr)
    {
        s2_resource* handle = nullptr;
        s2_error error{};
        if (s2_resource_from_memory(data, size, name, &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Resource(handle);
    }

    uint16_t header_version() const { return s2_resource_header_version(m_handle); }
    uint16_t file_version() const { return s2_resource_file_version(m_handle); }
    uint32_t declared_size() const { return s2_resource_declared_size(m_handle); }
    size_t data_size() const { return s2_resource_data_size(m_handle); }
    uint32_t block_count() const { return s2_resource_block_count(m_handle); }
    size_t external_ref_count() const { return s2_resource_external_ref_count(m_handle); }

    bool has_block(uint32_t type) const
    {
        s2_block_view block{};
        s2_error error{};
        return s2_resource_find_block(m_handle, type, &block, &error) == S2_OK;
    }

    s2_block_view block_at(uint32_t index) const
    {
        s2_block_view block{};
        s2_error error{};
        if (s2_resource_block_at(m_handle, index, &block, &error) != S2_OK)
        {
            throw_error(error);
        }
        return block;
    }

    s2_block_view find_block(uint32_t type) const
    {
        s2_block_view block{};
        s2_error error{};
        if (s2_resource_find_block(m_handle, type, &block, &error) != S2_OK)
        {
            throw_error(error);
        }
        return block;
    }

    std::string external_ref(size_t index) const
    {
        s2_external_ref reference{};
        s2_error error{};
        if (s2_resource_external_ref_at(m_handle, index, &reference, &error) != S2_OK)
        {
            throw_error(error);
        }
        return reference.name != nullptr ? reference.name : "";
    }

    s2_resource* get() const noexcept { return m_handle; }

private:
    s2_resource* m_handle = nullptr;
};

class Kv3;

//! Borrowed view of one KV3 value; valid while its document lives.
class Kv3Value
{
public:
    Kv3Value() = default;
    Kv3Value(const s2_kv3* document, s2_kv3_value value) noexcept
        : m_document(document)
        , m_value(value)
    {
    }

    s2_kv3_type type() const noexcept { return m_value.type; }
    uint32_t flag() const noexcept { return m_value.flag; }
    size_t size() const noexcept { return m_value.size; }
    int64_t as_int() const noexcept { return m_value.int_value; }
    uint64_t as_uint() const noexcept { return m_value.uint_value; }
    double as_double() const noexcept { return m_value.double_value; }
    bool as_bool() const noexcept { return m_value.int_value != 0; }
    std::string as_string() const
    {
        return m_value.string != nullptr ? std::string(m_value.string, m_value.string_length) : std::string();
    }

    Kv3Value get(const char* key) const
    {
        s2_kv3_value value{};
        s2_error error{};
        if (s2_kv3_object_get(m_document, m_value, key, &value, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Kv3Value(m_document, value);
    }

    bool has(const char* key) const
    {
        s2_kv3_value value{};
        s2_error error{};
        return m_document != nullptr && s2_kv3_object_get(m_document, m_value, key, &value, &error) == S2_OK;
    }

    std::pair<std::string, Kv3Value> at(size_t index) const
    {
        if (m_value.type == S2_KV3_ARRAY)
        {
            s2_kv3_value value{};
            s2_error error{};
            if (s2_kv3_array_at(m_document, m_value, index, &value, &error) != S2_OK)
            {
                throw_error(error);
            }
            return {std::to_string(index), Kv3Value(m_document, value)};
        }
        const char* key = nullptr;
        s2_kv3_value value{};
        s2_error error{};
        if (s2_kv3_object_at(m_document, m_value, index, &key, &value, &error) != S2_OK)
        {
            throw_error(error);
        }
        return {key != nullptr ? key : std::string(), Kv3Value(m_document, value)};
    }

    std::vector<Kv3Value> children() const
    {
        std::vector<Kv3Value> result;
        if (m_document == nullptr)
        {
            return result;
        }
        for (size_t i = 0; i < m_value.size; ++i)
        {
            result.push_back(at(i).second);
        }
        return result;
    }

    const s2_kv3_value& raw() const noexcept { return m_value; }

private:
    const s2_kv3* m_document = nullptr;
    s2_kv3_value m_value{};
};

//! Owns a parsed KV3 document.
class Kv3
{
public:
    Kv3() = default;
    explicit Kv3(s2_kv3* handle) noexcept
        : m_handle(handle)
    {
    }
    Kv3(Kv3&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    Kv3& operator=(Kv3&& other) noexcept
    {
        if (this != &other)
        {
            s2_kv3_free(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    Kv3(const Kv3&) = delete;
    Kv3& operator=(const Kv3&) = delete;
    ~Kv3() { s2_kv3_free(m_handle); }

    static Kv3 parse_text(const char* text, size_t length)
    {
        s2_kv3* handle = nullptr;
        s2_error error{};
        if (s2_kv3_parse_text(text, length, &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Kv3(handle);
    }

    static Kv3 parse_text(const std::string& text) { return parse_text(text.c_str(), text.size()); }

    static Kv3 parse_binary(const void* data, size_t size)
    {
        s2_kv3* handle = nullptr;
        s2_error error{};
        if (s2_kv3_parse_binary(data, size, &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Kv3(handle);
    }

    static Kv3 parse_auto(const void* data, size_t size)
    {
        s2_kv3* handle = nullptr;
        s2_error error{};
        if (s2_kv3_parse_auto(data, size, &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Kv3(handle);
    }

    Kv3Value root() const
    {
        s2_kv3_value value{};
        s2_error error{};
        if (s2_kv3_root(m_handle, &value, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Kv3Value(m_handle, value);
    }

    s2_kv3* get() const noexcept { return m_handle; }

private:
    s2_kv3* m_handle = nullptr;
};

//! Owns a decoded texture handle.
class Texture
{
public:
    Texture() = default;
    explicit Texture(s2_texture* handle) noexcept
        : m_handle(handle)
    {
    }
    Texture(Texture&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    Texture& operator=(Texture&& other) noexcept
    {
        if (this != &other)
        {
            s2_texture_free(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    ~Texture() { s2_texture_free(m_handle); }

    static Texture from_resource(const Resource& resource)
    {
        s2_texture* handle = nullptr;
        s2_error error{};
        if (s2_texture_from_resource(resource.get(), &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Texture(handle);
    }

    uint32_t width() const { return s2_texture_width(m_handle); }
    uint32_t height() const { return s2_texture_height(m_handle); }
    uint32_t mip_count() const { return s2_texture_mip_count(m_handle); }
    uint32_t format() const { return s2_texture_format(m_handle); }

    Buffer decode_rgba8(uint32_t mip = 0) const
    {
        s2_buffer buffer{};
        s2_error error{};
        if (s2_texture_decode_rgba8(m_handle, mip, &buffer, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Buffer(buffer);
    }

    s2_texture* get() const noexcept { return m_handle; }

private:
    s2_texture* m_handle = nullptr;
};

//! Plain-view wrapper over one decoded draw-call mesh.
struct MeshView
{
    s2_mesh_view view{};

    std::span<const float> positions() const { return {view.positions, view.vertex_count * 3}; }
    std::span<const float> normals() const
    {
        return view.normals != nullptr ? std::span<const float>(view.normals, view.vertex_count * 3)
                                       : std::span<const float>();
    }
    std::span<const float> uvs() const
    {
        return view.uvs != nullptr ? std::span<const float>(view.uvs, view.vertex_count * 2)
                                   : std::span<const float>();
    }
    std::span<const uint32_t> indices() const { return {view.indices, view.index_count}; }
    std::string material_path() const { return view.material_path != nullptr ? view.material_path : ""; }
};

//! Owns a model handle.
class Model
{
public:
    Model() = default;
    explicit Model(s2_model* handle) noexcept
        : m_handle(handle)
    {
    }
    Model(Model&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    Model& operator=(Model&& other) noexcept
    {
        if (this != &other)
        {
            s2_model_free(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    Model(const Model&) = delete;
    Model& operator=(const Model&) = delete;
    ~Model() { s2_model_free(m_handle); }

    static Model from_resource(const Resource& resource)
    {
        s2_model* handle = nullptr;
        s2_error error{};
        if (s2_model_from_resource(resource.get(), &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Model(handle);
    }

    size_t mesh_count() const { return s2_model_mesh_count(m_handle); }

    MeshView mesh_at(size_t index) const
    {
        MeshView mesh;
        s2_error error{};
        if (s2_model_mesh_at(m_handle, index, &mesh.view, &error) != S2_OK)
        {
            throw_error(error);
        }
        return mesh;
    }

    size_t bone_count() const { return s2_model_bone_count(m_handle); }

    s2_bone_view bone_at(size_t index) const
    {
        s2_bone_view bone{};
        s2_error error{};
        if (s2_model_bone_at(m_handle, index, &bone, &error) != S2_OK)
        {
            throw_error(error);
        }
        return bone;
    }

    int32_t select_lod(float metric) const { return s2_model_select_lod(m_handle, metric); }
    bool mesh_in_lod(int32_t mesh_index, uint32_t level) const
    {
        return s2_model_mesh_in_lod(m_handle, mesh_index, level);
    }
    uint64_t default_mesh_group_mask() const { return s2_model_default_mesh_group_mask(m_handle); }

    s2_model* get() const noexcept { return m_handle; }

private:
    s2_model* m_handle = nullptr;
};

//! Owns a material handle.
class Material
{
public:
    Material() = default;
    explicit Material(s2_material* handle) noexcept
        : m_handle(handle)
    {
    }
    Material(Material&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    Material& operator=(Material&& other) noexcept
    {
        if (this != &other)
        {
            s2_material_free(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    Material(const Material&) = delete;
    Material& operator=(const Material&) = delete;
    ~Material() { s2_material_free(m_handle); }

    static Material from_resource(const Resource& resource)
    {
        s2_material* handle = nullptr;
        s2_error error{};
        if (s2_material_from_resource(resource.get(), &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Material(handle);
    }

    std::string shader_name() const { return s2_material_shader_name(m_handle); }
    size_t texture_param_count() const { return s2_material_texture_param_count(m_handle); }

    std::pair<std::string, std::string> texture_param_at(size_t index) const
    {
        const char* name = nullptr;
        const char* path = nullptr;
        s2_error error{};
        if (s2_material_texture_param_at(m_handle, index, &name, &path, &error) != S2_OK)
        {
            throw_error(error);
        }
        return {name != nullptr ? name : "", path != nullptr ? path : ""};
    }

    std::string find_texture(const char* name) const
    {
        const char* path = nullptr;
        s2_error error{};
        if (s2_material_find_texture_param(m_handle, name, &path, &error) != S2_OK)
        {
            throw_error(error);
        }
        return path != nullptr ? path : "";
    }

    s2_material* get() const noexcept { return m_handle; }

private:
    s2_material* m_handle = nullptr;
};

class Cache;

//! Owns an asset source (VPK or loose directory).
class AssetSource
{
public:
    AssetSource() = default;
    explicit AssetSource(s2_asset_source* handle) noexcept
        : m_handle(handle)
    {
    }
    AssetSource(AssetSource&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    AssetSource& operator=(AssetSource&& other) noexcept
    {
        if (this != &other)
        {
            s2_asset_source_free(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    AssetSource(const AssetSource&) = delete;
    AssetSource& operator=(const AssetSource&) = delete;
    ~AssetSource() { s2_asset_source_free(m_handle); }

    static AssetSource open_vpk(const char* directory_vpk_path)
    {
        s2_asset_source* handle = nullptr;
        s2_error error{};
        if (s2_asset_source_open_vpk(directory_vpk_path, &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return AssetSource(handle);
    }

    static AssetSource open_directory(const char* directory_path)
    {
        s2_asset_source* handle = nullptr;
        s2_error error{};
        if (s2_asset_source_open_directory(directory_path, &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return AssetSource(handle);
    }

    bool exists(const char* path) const { return s2_asset_source_exists(m_handle, path); }

    std::string resolve(const char* path) const
    {
        std::vector<char> buffer(1024);
        s2_error error{};
        if (s2_asset_source_resolve(m_handle, path, buffer.data(), buffer.size(), &error) != S2_OK)
        {
            throw_error(error);
        }
        return std::string(buffer.data());
    }

    Buffer read(const char* path) const
    {
        s2_buffer buffer{};
        s2_error error{};
        if (s2_asset_source_read(m_handle, path, &buffer, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Buffer(buffer);
    }

    //! Callback runs on a worker thread with ownership of the buffer.
    void read_async(const char* path, std::function<void(Buffer, s2_result)> callback) const
    {
        using Callback = std::function<void(Buffer, s2_result)>;
        auto* stored = new Callback(std::move(callback));
        const auto trampoline = [](s2_buffer buffer, s2_result result, void* user) {
            auto* fn = static_cast<Callback*>(user);
            try
            {
                (*fn)(Buffer(buffer), result);
            }
            catch (...)
            {
                // Never let an exception escape into the worker pool.
            }
            delete fn;
        };
        s2_error error{};
        if (s2_asset_source_read_async(m_handle, path, trampoline, stored, &error) != S2_OK)
        {
            delete stored;
            throw_error(error);
        }
    }

    void set_cache(Cache& cache);
    void clear_cache();

    s2_asset_source* get() const noexcept { return m_handle; }

private:
    s2_asset_source* m_handle = nullptr;
};

//! Owns an LRU byte cache.
class Cache
{
public:
    Cache() = default;
    explicit Cache(s2_cache* handle) noexcept
        : m_handle(handle)
    {
    }
    Cache(Cache&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    Cache& operator=(Cache&& other) noexcept
    {
        if (this != &other)
        {
            s2_cache_free(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    Cache(const Cache&) = delete;
    Cache& operator=(const Cache&) = delete;
    ~Cache() { s2_cache_free(m_handle); }

    static Cache create(size_t capacity_bytes)
    {
        s2_cache* handle = nullptr;
        s2_error error{};
        if (s2_cache_create(capacity_bytes, &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Cache(handle);
    }

    void put(const char* key, const void* data, size_t size)
    {
        s2_error error{};
        if (s2_cache_put(m_handle, key, data, size, &error) != S2_OK)
        {
            throw_error(error);
        }
    }

    void put(const char* key, const Buffer& buffer) { put(key, buffer.data(), buffer.size()); }

    Buffer get(const char* key) const
    {
        s2_buffer buffer{};
        s2_error error{};
        if (s2_cache_get(m_handle, key, &buffer, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Buffer(buffer);
    }

    bool contains(const char* key) const { return s2_cache_contains(m_handle, key); }
    void remove(const char* key)
    {
        s2_error error{};
        if (s2_cache_remove(m_handle, key, &error) != S2_OK)
        {
            throw_error(error);
        }
    }
    size_t entry_count() const { return s2_cache_entry_count(m_handle); }
    size_t total_bytes() const { return s2_cache_total_bytes(m_handle); }

    s2_cache* get() const noexcept { return m_handle; }

private:
    s2_cache* m_handle = nullptr;
};

inline void AssetSource::set_cache(Cache& cache)
{
    s2_error error{};
    if (s2_asset_source_set_cache(m_handle, cache.get(), &error) != S2_OK)
    {
        throw_error(error);
    }
}

inline void AssetSource::clear_cache()
{
    s2_error error{};
    if (s2_asset_source_set_cache(m_handle, nullptr, &error) != S2_OK)
    {
        throw_error(error);
    }
}

//! Owns a map handle.
class Map
{
public:
    Map() = default;
    explicit Map(s2_map* handle) noexcept
        : m_handle(handle)
    {
    }
    Map(Map&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    Map& operator=(Map&& other) noexcept
    {
        if (this != &other)
        {
            s2_map_free(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    Map(const Map&) = delete;
    Map& operator=(const Map&) = delete;
    ~Map() { s2_map_free(m_handle); }

    static Map open(AssetSource& source, const char* world_path)
    {
        s2_map* handle = nullptr;
        s2_error error{};
        if (s2_map_open(source.get(), world_path, &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Map(handle);
    }

    size_t instance_count() const { return s2_map_instance_count(m_handle); }
    size_t entity_count() const { return s2_map_entity_count(m_handle); }
    size_t mesh_count() const { return s2_map_mesh_count(m_handle); }

    struct Bounds
    {
        float min[3];
        float max[3];
    };

    Bounds bounds() const
    {
        Bounds result{};
        s2_error error{};
        if (s2_map_bounds(m_handle, result.min, result.max, &error) != S2_OK)
        {
            throw_error(error);
        }
        return result;
    }

    struct Entity
    {
        std::string classname;
        std::string targetname;
        float origin[3] = {0, 0, 0};
        float angles[3] = {0, 0, 0};
        uint32_t connection_count = 0;
    };

    Entity entity_at(size_t index) const
    {
        s2_entity_view view{};
        s2_error error{};
        if (s2_map_entity_at(m_handle, index, &view, &error) != S2_OK)
        {
            throw_error(error);
        }
        Entity entity;
        entity.classname = view.classname != nullptr ? view.classname : "";
        entity.targetname = view.targetname != nullptr ? view.targetname : "";
        for (int c = 0; c < 3; ++c)
        {
            entity.origin[c] = view.origin[c];
            entity.angles[c] = view.angles[c];
        }
        entity.connection_count = view.connection_count;
        return entity;
    }

    MeshView mesh_at(size_t index) const
    {
        MeshView mesh;
        uint32_t instance_index = 0;
        s2_error error{};
        if (s2_map_mesh_at(m_handle, index, &mesh.view, &instance_index, &error) != S2_OK)
        {
            throw_error(error);
        }
        return mesh;
    }

    s2_map* get() const noexcept { return m_handle; }

private:
    s2_map* m_handle = nullptr;
};

//! Owns an animation set handle.
class Animation
{
public:
    Animation() = default;
    explicit Animation(s2_animation* handle) noexcept
        : m_handle(handle)
    {
    }
    Animation(Animation&& other) noexcept
        : m_handle(std::exchange(other.m_handle, nullptr))
    {
    }
    Animation& operator=(Animation&& other) noexcept
    {
        if (this != &other)
        {
            s2_animation_free(m_handle);
            m_handle = std::exchange(other.m_handle, nullptr);
        }
        return *this;
    }
    Animation(const Animation&) = delete;
    Animation& operator=(const Animation&) = delete;
    ~Animation() { s2_animation_free(m_handle); }

    static Animation from_model(const Model& model)
    {
        s2_animation* handle = nullptr;
        s2_error error{};
        if (s2_animation_from_model(model.get(), &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Animation(handle);
    }

    static Animation from_ag2_clip(AssetSource& source, const char* clip_path, const Model& model)
    {
        s2_animation* handle = nullptr;
        s2_error error{};
        if (s2_animation_from_ag2_clip(source.get(), clip_path, model.get(), &handle, &error) != S2_OK)
        {
            throw_error(error);
        }
        return Animation(handle);
    }

    size_t clip_count() const { return s2_animation_clip_count(m_handle); }
    size_t bone_count() const { return s2_animation_bone_count(m_handle); }

    struct ClipInfo
    {
        std::string name;
        float fps = 0.0f;
        uint32_t frame_count = 0;
        float duration = 0.0f;
    };

    ClipInfo clip_info(size_t index) const
    {
        const char* name = nullptr;
        ClipInfo info;
        s2_error error{};
        if (s2_animation_clip_info(m_handle, index, &name, &info.fps, &info.frame_count, &info.duration,
                                   &error) != S2_OK)
        {
            throw_error(error);
        }
        info.name = name != nullptr ? name : "";
        return info;
    }

    std::vector<float> sample(size_t clip_index, float time) const
    {
        std::vector<float> pose(bone_count() * 16);
        s2_error error{};
        if (s2_animation_sample(m_handle, clip_index, time, pose.data(), pose.size(), &error) != S2_OK)
        {
            throw_error(error);
        }
        return pose;
    }

    std::vector<float> sample_sequence(size_t sequence_index, float time, float pose0, float pose1) const
    {
        std::vector<float> pose(bone_count() * 16);
        s2_error error{};
        if (s2_animation_sample_sequence(m_handle, sequence_index, time, pose0, pose1, pose.data(),
                                         pose.size(), &error) != S2_OK)
        {
            throw_error(error);
        }
        return pose;
    }

    s2_animation* get() const noexcept { return m_handle; }

private:
    s2_animation* m_handle = nullptr;
};

} // namespace s2

#endif // LIBS2_LIBS2_HPP
