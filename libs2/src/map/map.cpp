// SPDX-License-Identifier: MIT
// Source 2 map loading. Layout follows the compiled world resources as
// documented by ValveResourceFormat's World/WorldNode handling (MIT).
#include <libs2/s2_map.h>

#include "core/core_internal.h"
#include <libs2/s2_kv3.h>

#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kMagic = 0x4D415253u; // "S2MR"

std::optional<s2_kv3_value> kv_get(s2_kv3* document, const s2_kv3_value& object, const char* key)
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

std::vector<s2_kv3_value> kv_array(s2_kv3* document, const std::optional<s2_kv3_value>& array)
{
    std::vector<s2_kv3_value> items;
    if (!array || array->type != S2_KV3_ARRAY) {
        return items;
    }
    items.reserve(array->size);
    s2_error error{};
    for (size_t i = 0; i < array->size; ++i) {
        s2_kv3_value item{};
        if (s2_kv3_array_at(document, *array, i, &item, &error) != S2_OK) {
            s2::fail_parse("cannot read map KV3 array element");
        }
        items.push_back(item);
    }
    return items;
}

std::string kv_string(const s2_kv3_value& value)
{
    if (value.type != S2_KV3_STRING || value.string == nullptr) {
        return {};
    }
    return std::string(value.string, value.string_length);
}

int64_t kv_int(const s2_kv3_value& value)
{
    switch (value.type) {
    case S2_KV3_INT:
        return value.int_value;
    case S2_KV3_UINT:
        return static_cast<int64_t>(value.uint_value);
    case S2_KV3_DOUBLE:
        return static_cast<int64_t>(value.double_value);
    case S2_KV3_BOOL:
        return value.int_value != 0 ? 1 : 0;
    default:
        return 0;
    }
}

float kv_float(const s2_kv3_value& value)
{
    switch (value.type) {
    case S2_KV3_DOUBLE:
        return static_cast<float>(value.double_value);
    case S2_KV3_INT:
        return static_cast<float>(value.int_value);
    case S2_KV3_UINT:
        return static_cast<float>(value.uint_value);
    default:
        return 0.0f;
    }
}

std::array<float, 3> kv_vec3(s2_kv3* document, const std::optional<s2_kv3_value>& value)
{
    std::array<float, 3> result = {0, 0, 0};
    const auto items = kv_array(document, value);
    for (size_t i = 0; i < items.size() && i < 3; ++i) {
        result[i] = kv_float(items[i]);
    }
    return result;
}

std::array<float, 12> kv_mat3x4(s2_kv3* document, const std::optional<s2_kv3_value>& value)
{
    std::array<float, 12> result = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    const auto rows = kv_array(document, value);
    for (size_t r = 0; r < rows.size() && r < 3; ++r) {
        const auto cols = kv_array(document, rows[r]);
        for (size_t c = 0; c < cols.size() && c < 4; ++c) {
            result[r * 4 + c] = kv_float(cols[c]);
        }
    }
    return result;
}

struct KvDocument {
    s2_kv3* document = nullptr;
    ~KvDocument() { s2_kv3_free(document); }
    KvDocument(const KvDocument&) = delete;
    KvDocument& operator=(const KvDocument&) = delete;
    KvDocument() = default;
};

s2_kv3_value load_resource_kv3(s2_asset_source* source, const std::string& path, KvDocument& holder)
{
    s2_buffer buffer{};
    s2_error error{};
    if (s2_asset_source_read(source, path.c_str(), &buffer, &error) != S2_OK) {
        s2::fail(error.code, std::string("cannot read map resource '") + path + "': " + error.message);
    }
    s2_resource* resource = nullptr;
    const s2_result result = s2_resource_from_memory(buffer.data, buffer.size, path.c_str(), &resource, &error);
    s2_buffer_free(&buffer);
    if (result != S2_OK) {
        s2::fail(result, std::string("cannot parse map resource '") + path + "': " + error.message);
    }
    struct ResourceGuard {
        s2_resource* resource;
        ~ResourceGuard() { s2_resource_release(resource); }
    } guard{resource};
    if (s2_resource_data_kv3(resource, &holder.document, &error) != S2_OK) {
        s2::fail(error.code, std::string("map resource '") + path + "' DATA is not KV3: " + error.message);
    }
    s2_kv3_value root{};
    if (s2_kv3_root(holder.document, &root, &error) != S2_OK) {
        s2::fail_parse("cannot read map resource root");
    }
    return root;
}

s2_resource* load_resource(s2_asset_source* source, const std::string& path)
{
    s2_buffer buffer{};
    s2_error error{};
    if (s2_asset_source_read(source, path.c_str(), &buffer, &error) != S2_OK) {
        s2::fail(error.code, std::string("cannot read map resource '") + path + "': " + error.message);
    }
    s2_resource* resource = nullptr;
    const s2_result result = s2_resource_from_memory(buffer.data, buffer.size, path.c_str(), &resource, &error);
    s2_buffer_free(&buffer);
    if (result != S2_OK) {
        s2::fail(result, std::string("cannot parse map resource '") + path + "': " + error.message);
    }
    return resource;
}

std::string normalize_separators(std::string path)
{
    for (char& c : path) {
        if (c == '\\') {
            c = '/';
        }
    }
    return path;
}

} // namespace

struct s2_map {
    uint32_t magic = kMagic;
    s2_asset_source* source = nullptr;

    struct Instance {
        std::string model_path;
        std::array<float, 12> transform{};
        s2_model* model = nullptr;
        bool load_attempted = false;
        s2_result load_error_code = S2_OK;
        std::string load_error_message;
    };
    std::vector<Instance> instances;
    mutable std::mutex load_mutex; // serializes lazy instance loading

    struct Connection {
        std::string output_name;
        std::string target_name;
        std::string input_name;
        std::string override_param;
        float delay = 0.0f;
        int32_t times_to_fire = 0;
        uint32_t target_type = 0;
    };

    struct Entity {
        std::string classname;
        std::string targetname;
        float origin[3] = {0, 0, 0};
        float angles[3] = {0, 0, 0};
        std::vector<Connection> connections;
    };
    std::vector<Entity> entities;

    float bounds_min[3] = {0, 0, 0};
    float bounds_max[3] = {0, 0, 0};
    bool has_bounds = false;
    bool entity_lump_found = false;

    ~s2_map()
    {
        for (Instance& instance : instances) {
            s2_model_free(instance.model);
        }
        s2_asset_source_free(source);
    }
};

namespace {

s2_map* check_handle(const s2_map* map)
{
    if (map == nullptr || map->magic != kMagic) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_map handle");
    }
    return const_cast<s2_map*>(map);
}

void ensure_instance_loaded(s2_map* handle, size_t index)
{
    std::lock_guard lock(handle->load_mutex);
    s2_map::Instance& instance = handle->instances[index];
    if (instance.model != nullptr) {
        return;
    }
    if (instance.load_attempted) {
        s2::fail(instance.load_error_code, instance.load_error_message);
    }
    instance.load_attempted = true;
    try {
        s2_resource* model_resource = load_resource(handle->source, instance.model_path);
        s2_error model_error{};
        const s2_result result = s2_model_from_resource(model_resource, &instance.model, &model_error);
        s2_resource_release(model_resource);
        if (result != S2_OK) {
            s2::fail(result, std::string("cannot parse instance model '") + instance.model_path +
                                 "': " + model_error.message);
        }
    } catch (const s2::Error& caught) {
        instance.load_error_code = caught.code();
        instance.load_error_message = caught.what();
        throw;
    }
}

} // namespace

extern "C" {

s2_result s2_map_open(s2_asset_source* source, const char* world_path, s2_map** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (source == nullptr || world_path == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_map_open requires a source, world path, and output");
        }
        *out = nullptr;
        auto map = std::make_unique<s2_map>();
        map->source = source;
        s2_asset_source_retain(source);

        s2_resource* world_resource = load_resource(source, world_path);
        struct WorldResourceGuard {
            s2_resource* resource;
            ~WorldResourceGuard() { s2_resource_release(resource); }
        } world_resource_guard{world_resource};
        KvDocument world_doc;
        if (s2_resource_data_kv3(world_resource, &world_doc.document, error) != S2_OK) {
            s2::fail(error->code, std::string("world resource DATA is not KV3: ") + error->message);
        }
        const s2_kv3_value world_root = [&] {
            s2_kv3_value root{};
            s2_error root_error{};
            if (s2_kv3_root(world_doc.document, &root, &root_error) != S2_OK) {
                s2::fail_parse("cannot read world resource root");
            }
            return root;
        }();
        s2_kv3* world = world_doc.document;

        // World nodes -> vwnod resources.
        std::vector<std::string> node_paths;
        for (s2_kv3_value node : kv_array(world, kv_get(world, world_root, "m_worldNodes"))) {
            const auto prefix = kv_get(world, node, "m_worldNodePrefix");
            if (!prefix) {
                continue;
            }
            node_paths.push_back(normalize_separators(kv_string(*prefix)) + ".vwnod");
            const auto min_b = kv_vec3(world, kv_get(world, node, "m_vMinBounds"));
            const auto max_b = kv_vec3(world, kv_get(world, node, "m_vMaxBounds"));
            if (!map->has_bounds) {
                for (int c = 0; c < 3; ++c) {
                    map->bounds_min[c] = min_b[static_cast<size_t>(c)];
                    map->bounds_max[c] = max_b[static_cast<size_t>(c)];
                }
                map->has_bounds = true;
            } else {
                for (int c = 0; c < 3; ++c) {
                    map->bounds_min[c] = std::min(map->bounds_min[c], min_b[static_cast<size_t>(c)]);
                    map->bounds_max[c] = std::max(map->bounds_max[c], max_b[static_cast<size_t>(c)]);
                }
            }
        }

        // Scene object instances from each world node.
        for (const std::string& node_path : node_paths) {
            KvDocument node_doc;
            const s2_kv3_value node_root = load_resource_kv3(source, node_path, node_doc);
            s2_kv3* node = node_doc.document;
            for (s2_kv3_value scene_object :
                 kv_array(node, kv_get(node, node_root, "m_sceneObjects"))) {
                const auto model_path = kv_get(node, scene_object, "m_renderableModel");
                if (!model_path) {
                    continue;
                }
                s2_map::Instance instance;
                instance.model_path = normalize_separators(kv_string(*model_path));
                instance.transform = kv_mat3x4(node, kv_get(node, scene_object, "m_vTransform"));
                map->instances.push_back(std::move(instance));
            }
        }

        // Entities: every .vents reference in the world RERL list.
        {
            std::vector<std::string> vents_paths;
            for (size_t i = 0; i < s2_resource_external_ref_count(world_resource); ++i) {
                s2_external_ref reference{};
                if (s2_resource_external_ref_at(world_resource, i, &reference, error) != S2_OK) {
                    continue;
                }
                const std::string name = reference.name != nullptr ? reference.name : "";
                if (name.ends_with(".vents")) {
                    vents_paths.push_back(name);
                }
            }
            map->entity_lump_found = !vents_paths.empty();
            for (const std::string& vents_path : vents_paths) {
                KvDocument vents_doc;
                const s2_kv3_value vents_root = load_resource_kv3(source, vents_path, vents_doc);
                s2_kv3* vents = vents_doc.document;
                for (s2_kv3_value entity : kv_array(vents, kv_get(vents, vents_root, "m_entityKeyValues"))) {
                    s2_map::Entity parsed;
                    const auto kvdata = kv_get(vents, entity, "keyValues3Data");
                    if (kvdata) {
                        if (const auto values = kv_get(vents, *kvdata, "values")) {
                            if (const auto classname = kv_get(vents, *values, "classname")) {
                                parsed.classname = kv_string(*classname);
                            }
                            if (const auto targetname = kv_get(vents, *values, "targetname")) {
                                parsed.targetname = kv_string(*targetname);
                            }
                            const auto origin = kv_vec3(vents, kv_get(vents, *values, "origin"));
                            const auto angles = kv_vec3(vents, kv_get(vents, *values, "angles"));
                            for (int c = 0; c < 3; ++c) {
                                parsed.origin[c] = origin[static_cast<size_t>(c)];
                                parsed.angles[c] = angles[static_cast<size_t>(c)];
                            }
                        }
                    }
                    for (s2_kv3_value connection : kv_array(vents, kv_get(vents, entity, "m_connections"))) {
                        s2_map::Connection decoded;
                        if (const auto v = kv_get(vents, connection, "m_outputName")) decoded.output_name = kv_string(*v);
                        if (const auto v = kv_get(vents, connection, "m_targetName")) decoded.target_name = kv_string(*v);
                        if (const auto v = kv_get(vents, connection, "m_inputName")) decoded.input_name = kv_string(*v);
                        if (const auto v = kv_get(vents, connection, "m_overrideParam")) decoded.override_param = kv_string(*v);
                        if (const auto v = kv_get(vents, connection, "m_flDelay")) decoded.delay = kv_float(*v);
                        if (const auto v = kv_get(vents, connection, "m_nTimesToFire")) decoded.times_to_fire = static_cast<int32_t>(kv_int(*v));
                        if (const auto v = kv_get(vents, connection, "m_targetType")) decoded.target_type = static_cast<uint32_t>(kv_int(*v));
                        parsed.connections.push_back(std::move(decoded));
                    }
                    map->entities.push_back(std::move(parsed));
                }
            }
        }

        *out = map.release();
    });
}

void s2_map_free(s2_map* map)
{
    if (map == nullptr || map->magic != kMagic) {
        return;
    }
    map->magic = 0;
    delete map;
}

s2_result s2_map_bounds(const s2_map* map, float min_out[3], float max_out[3], s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_map* handle = check_handle(map);
        if (min_out == nullptr || max_out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "map bounds requires output arrays");
        }
        if (!handle->has_bounds) {
            s2::fail(S2_ERR_NOT_FOUND, "world declares no node bounds");
        }
        for (int c = 0; c < 3; ++c) {
            min_out[c] = handle->bounds_min[c];
            max_out[c] = handle->bounds_max[c];
        }
    });
}

size_t s2_map_instance_count(const s2_map* map)
{
    try {
        return check_handle(map)->instances.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_map_instance_at(const s2_map* map, size_t index, const char** model_path,
                             float transform_out[12], s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_map* handle = check_handle(map);
        if (model_path == nullptr || transform_out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "instance access requires model path and transform outputs");
        }
        if (index >= handle->instances.size()) {
            s2::fail(S2_ERR_BOUNDS, "map instance index out of range");
        }
        const auto& instance = handle->instances[index];
        *model_path = instance.model_path.c_str();
        std::memcpy(transform_out, instance.transform.data(), sizeof(instance.transform));
    });
}

size_t s2_map_mesh_count(const s2_map* map)
{
    try {
        s2_map* handle = check_handle(map);
        size_t total = 0;
        for (size_t i = 0; i < handle->instances.size(); ++i) {
            try {
                ensure_instance_loaded(handle, i);
                total += s2_model_mesh_count(handle->instances[i].model);
            } catch (const s2::Error&) {
                // Failed instances contribute zero meshes.
            }
        }
        return total;
    } catch (...) {
        return 0;
    }
}

s2_result s2_map_instance_mesh_count(const s2_map* map, size_t instance, size_t* out, s2_error* error)
{
    return s2::guard(error, [&] {
        s2_map* handle = check_handle(map);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "instance mesh count requires an output value");
        }
        if (instance >= handle->instances.size()) {
            s2::fail(S2_ERR_BOUNDS, "map instance index out of range");
        }
        ensure_instance_loaded(handle, instance);
        *out = s2_model_mesh_count(handle->instances[instance].model);
    });
}

s2_result s2_map_mesh_at(const s2_map* map, size_t index, s2_mesh_view* out, uint32_t* instance_index,
                         s2_error* error)
{
    return s2::guard(error, [&] {
        s2_map* handle = check_handle(map);
        if (out == nullptr || instance_index == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "map mesh access requires output view and instance index");
        }
        size_t remaining = index;
        for (size_t i = 0; i < handle->instances.size(); ++i) {
            try {
                ensure_instance_loaded(handle, i);
            } catch (const s2::Error&) {
                continue; // failed instances are skipped in the flattened space
            }
            const size_t count = s2_model_mesh_count(handle->instances[i].model);
            if (remaining < count) {
                *instance_index = static_cast<uint32_t>(i);
                return s2_model_mesh_at(handle->instances[i].model, remaining, out, error);
            }
            remaining -= count;
        }
        s2::fail(S2_ERR_BOUNDS, "map mesh index out of range");
    });
}

bool s2_map_entity_lump_found(const s2_map* map)
{
    try {
        return check_handle(map)->entity_lump_found;
    } catch (...) {
        return false;
    }
}

size_t s2_map_entity_count(const s2_map* map)
{
    try {
        return check_handle(map)->entities.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_map_entity_at(const s2_map* map, size_t index, s2_entity_view* out, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_map* handle = check_handle(map);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "entity access requires an output view");
        }
        if (index >= handle->entities.size()) {
            s2::fail(S2_ERR_BOUNDS, "map entity index out of range");
        }
        const auto& entity = handle->entities[index];
        out->classname = entity.classname.c_str();
        out->targetname = entity.targetname.c_str();
        for (int c = 0; c < 3; ++c) {
            out->origin[c] = entity.origin[c];
            out->angles[c] = entity.angles[c];
        }
        out->connection_count = static_cast<uint32_t>(entity.connections.size());
    });
}

s2_result s2_map_entity_connection_at(const s2_map* map, size_t entity_index,
                                      size_t connection_index, s2_entity_connection_view* out,
                                      s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_map* handle = check_handle(map);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "connection access requires an output view");
        }
        if (entity_index >= handle->entities.size()) {
            s2::fail(S2_ERR_BOUNDS, "map entity index out of range");
        }
        const auto& connections = handle->entities[entity_index].connections;
        if (connection_index >= connections.size()) {
            s2::fail(S2_ERR_BOUNDS, "entity connection index out of range");
        }
        const auto& connection = connections[connection_index];
        out->output_name = connection.output_name.c_str();
        out->target_name = connection.target_name.c_str();
        out->input_name = connection.input_name.c_str();
        out->override_param = connection.override_param.c_str();
        out->delay = connection.delay;
        out->times_to_fire = connection.times_to_fire;
        out->target_type = connection.target_type;
    });
}

} // extern "C"
