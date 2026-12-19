// SPDX-License-Identifier: MIT
// Morph set decoding. Layout follows ValveResourceFormat's Morph.cs and
// ModelFlex/FlexOps implementation (MIT, ValveResourceFormat contributors):
// atlas rects with per-bundle ranges/offsets, snap-to-zero thresholds,
// and the flex-op stack machine semantics.
#include <libs2/s2_morph.h>

#include "core/core_internal.h"
#include "mesh/model_internal.h"
#include <libs2/s2_kv3.h>
#include <libs2/s2_texture.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kMagic = 0x4D4F5250u; // "S2MP"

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
            s2::fail_parse("cannot read morph KV3 array element");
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

std::array<float, 4> kv_vec4(s2_kv3* document, const std::optional<s2_kv3_value>& value)
{
    std::array<float, 4> result = {0, 0, 0, 0};
    const auto items = kv_array(document, value);
    for (size_t i = 0; i < items.size() && i < 4; ++i) {
        result[i] = kv_float(items[i]);
    }
    return result;
}

struct FlexOp {
    int32_t opcode = 0; // FlexOpCode numeric value
    int32_t data_int = 0;
    float data_float = 0.0f;
};

struct FlexRule {
    int32_t flex_id = -1;
    std::vector<FlexOp> ops;
};

struct Rect {
    int32_t dst_x = 0;
    int32_t dst_y = 0;
    int32_t width = 0;
    int32_t height = 0;
    std::vector<std::array<float, 4>> pixels; // width*height, dst order
};

struct MorphTarget {
    std::string name;
    std::vector<Rect> position_rects;
    std::vector<Rect> normal_rects;
};

int32_t parse_opcode(s2_kv3_value value)
{
    if (value.type == S2_KV3_STRING) {
        const std::string name = kv_string(value);
        struct Entry {
            const char* name;
            int32_t code;
        };
        static const Entry entries[] = {
            {"FLEX_OP_CONST", 1}, {"FLEX_OP_FETCH1", 2}, {"FLEX_OP_FETCH2", 3},
            {"FLEX_OP_ADD", 4},   {"FLEX_OP_SUB", 5},    {"FLEX_OP_MUL", 6},
            {"FLEX_OP_DIV", 7},   {"FLEX_OP_NEG", 8},    {"FLEX_OP_EXP", 9},
            {"FLEX_OP_OPEN", 10}, {"FLEX_OP_CLOSE", 11},{"FLEX_OP_COMMA", 12},
            {"FLEX_OP_MAX", 13},  {"FLEX_OP_MIN", 14},   {"FLEX_OP_2WAY_0", 15},
            {"FLEX_OP_2WAY_1", 16},{"FLEX_OP_NWAY", 17}, {"FLEX_OP_COMBO", 18},
            {"FLEX_OP_DOMINATE", 19},{"FLEX_OP_DME_LOWER_EYELID", 20},
            {"FLEX_OP_DME_UPPER_EYELID", 21},{"FLEX_OP_SQRT", 22},
            {"FLEX_OP_REMAPVALCLAMPED", 23},{"FLEX_OP_SIN", 24},
            {"FLEX_OP_COS", 25},  {"FLEX_OP_ABS", 26},
        };
        for (const Entry& entry : entries) {
            if (name == entry.name) {
                return entry.code;
            }
        }
        return -1;
    }
    return static_cast<int32_t>(kv_int(value));
}

float remap_range(float x, float in_min, float in_max, float out_min, float out_max)
{
    if (in_min == in_max) {
        return out_min;
    }
    return out_min + (out_max - out_min) * ((x - in_min) / (in_max - in_min));
}

float remap_val_clamped(float x, float in_min, float in_max, float out_min, float out_max)
{
    if (in_min == in_max) {
        return x >= in_max ? out_max : out_min;
    }
    const float t = std::clamp((x - in_min) / (in_max - in_min), 0.0f, 1.0f);
    return out_min + (out_max - out_min) * t;
}

} // namespace

struct s2_morph_set {
    uint32_t magic = kMagic;
    s2_model* model = nullptr;
    s2_resource* retained_resource = nullptr;

    struct Controller {
        std::string name;
        std::string type;
        float min_value = 0.0f;
        float max_value = 0.0f;
    };
    std::vector<Controller> controllers;
    std::vector<FlexRule> rules;
    std::vector<MorphTarget> morphs;
    int32_t grid_width = 0;
    int32_t grid_height = 0;
    bool has_atlas = false;
};

namespace {

s2_morph_set* check_handle(const s2_morph_set* morphs)
{
    if (morphs == nullptr || morphs->magic != kMagic) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_morph_set handle");
    }
    return const_cast<s2_morph_set*>(morphs);
}

struct KvDocument {
    s2_kv3* document = nullptr;
    ~KvDocument() { s2_kv3_free(document); }
    KvDocument(const KvDocument&) = delete;
    KvDocument& operator=(const KvDocument&) = delete;
    KvDocument() = default;
};

s2_kv3_value parse_block(s2_resource* resource, uint32_t block_index, KvDocument& holder)
{
    s2_block_view block{};
    s2_error error{};
    if (s2_resource_block_at(resource, block_index, &block, &error) != S2_OK) {
        s2::fail_bounds("morph block index is out of range");
    }
    if (s2_kv3_parse_auto(block.data, block.size, &holder.document, &error) != S2_OK) {
        s2::fail_parse(std::string("cannot parse morph block: ") + error.message);
    }
    s2_kv3_value root{};
    if (s2_kv3_root(holder.document, &root, &error) != S2_OK) {
        s2::fail_parse("cannot read morph block root");
    }
    return root;
}

uint32_t parse_bundle_type(s2_kv3* document, const s2_kv3_value& value)
{
    if (value.type == S2_KV3_STRING) {
        const std::string name = kv_string(value);
        if (name == "MORPH_BUNDLE_TYPE_POSITION_SPEED" || name == "BUNDLE_TYPE_POSITION_SPEED") {
            return S2_MORPH_POSITION_SPEED;
        }
        if (name == "MORPH_BUNDLE_TYPE_NORMAL_WRINKLE" || name == "BUNDLE_TYPE_NORMAL_WRINKLE") {
            return S2_MORPH_NORMAL_WRINKLE;
        }
        return 0;
    }
    (void)document;
    return static_cast<uint32_t>(kv_int(value));
}

void parse_morph_data(s2_morph_set& morphs, s2_kv3* document, const s2_kv3_value& root,
                      const std::vector<uint8_t>& atlas, int32_t atlas_width, int32_t atlas_height)
{
    morphs.grid_width = 0;
    morphs.grid_height = 0;
    if (const auto value = kv_get(document, root, "m_nWidth")) {
        morphs.grid_width = static_cast<int32_t>(kv_int(*value));
    }
    if (const auto value = kv_get(document, root, "m_nHeight")) {
        morphs.grid_height = static_cast<int32_t>(kv_int(*value));
    }

    for (s2_kv3_value controller : kv_array(document, kv_get(document, root, "m_FlexControllers"))) {
        s2_morph_set::Controller parsed;
        if (const auto v = kv_get(document, controller, "m_szName")) parsed.name = kv_string(*v);
        if (const auto v = kv_get(document, controller, "m_szType")) parsed.type = kv_string(*v);
        if (const auto v = kv_get(document, controller, "min")) parsed.min_value = kv_float(*v);
        if (const auto v = kv_get(document, controller, "max")) parsed.max_value = kv_float(*v);
        morphs.controllers.push_back(std::move(parsed));
    }

    for (s2_kv3_value rule : kv_array(document, kv_get(document, root, "m_FlexRules"))) {
        FlexRule parsed;
        if (const auto v = kv_get(document, rule, "m_nFlex")) {
            parsed.flex_id = static_cast<int32_t>(kv_int(*v));
        }
        bool unknown_op = false;
        for (s2_kv3_value op : kv_array(document, kv_get(document, rule, "m_FlexOps"))) {
            const auto opcode_value = kv_get(document, op, "m_OpCode");
            const auto data_value = kv_get(document, op, "m_Data");
            if (!opcode_value || !data_value) {
                unknown_op = true;
                break;
            }
            FlexOp flex_op;
            flex_op.opcode = parse_opcode(*opcode_value);
            flex_op.data_int = static_cast<int32_t>(kv_int(*data_value));
            std::memcpy(&flex_op.data_float, &flex_op.data_int, 4);
            if (flex_op.opcode < 1 || flex_op.opcode > 26) {
                unknown_op = true;
                break;
            }
            parsed.ops.push_back(flex_op);
        }
        if (unknown_op) {
            parsed.ops.clear();
            FlexOp constant;
            constant.opcode = 1;
            constant.data_float = 0.0f;
            parsed.ops.push_back(constant);
        }
        morphs.rules.push_back(std::move(parsed));
    }

    std::vector<uint32_t> bundle_types;
    for (s2_kv3_value item : kv_array(document, kv_get(document, root, "m_bundleTypes"))) {
        bundle_types.push_back(parse_bundle_type(document, item));
    }

    const bool have_atlas = morphs.has_atlas;
    for (s2_kv3_value morph_data : kv_array(document, kv_get(document, root, "m_morphDatas"))) {
        if (morph_data.type != S2_KV3_OBJECT) {
            continue;
        }
        const auto name_value = kv_get(document, morph_data, "m_name");
        const std::string name = name_value ? kv_string(*name_value) : std::string();
        if (name.empty()) {
            continue;
        }
        MorphTarget target;
        target.name = name;
        if (have_atlas) {
            for (s2_kv3_value rect : kv_array(document, kv_get(document, morph_data, "m_morphRectDatas"))) {
                const auto int_prop = [&](const char* key) -> int32_t {
                    const auto v = kv_get(document, rect, key);
                    return v ? static_cast<int32_t>(kv_int(*v)) : 0;
                };
                const auto float_prop = [&](const char* key) -> float {
                    const auto v = kv_get(document, rect, key);
                    return v ? kv_float(*v) : 0.0f;
                };
                Rect placement;
                placement.dst_x = int_prop("m_nXLeftDst");
                placement.dst_y = int_prop("m_nYTopDst");
                placement.width = static_cast<int32_t>(
                    std::lround(float_prop("m_flUWidthSrc") * static_cast<float>(atlas_width)));
                placement.height = static_cast<int32_t>(
                    std::lround(float_prop("m_flVHeightSrc") * static_cast<float>(atlas_height)));
                if (placement.width <= 0 || placement.height <= 0) {
                    continue;
                }
                const auto bundle_datas = kv_array(document, kv_get(document, rect, "m_bundleDatas"));
                for (size_t bundle_index = 0; bundle_index < bundle_datas.size(); ++bundle_index) {
                    const uint32_t bundle_type =
                        bundle_index < bundle_types.size() ? bundle_types[bundle_index] : 0;
                    if (bundle_type != S2_MORPH_POSITION_SPEED && bundle_type != S2_MORPH_NORMAL_WRINKLE) {
                        continue;
                    }
                    const s2_kv3_value& bundle_data = bundle_datas[bundle_index];
                    const int32_t rect_u = static_cast<int32_t>(std::lround(
                        [&] {
                            const auto v = kv_get(document, bundle_data, "m_flULeftSrc");
                            return v ? kv_float(*v) : 0.0f;
                        }() *
                        static_cast<float>(atlas_width)));
                    const int32_t rect_v = static_cast<int32_t>(std::lround(
                        [&] {
                            const auto v = kv_get(document, bundle_data, "m_flVTopSrc");
                            return v ? kv_float(*v) : 0.0f;
                        }() *
                        static_cast<float>(atlas_height)));
                    const std::array<float, 4> ranges =
                        kv_vec4(document, kv_get(document, bundle_data, "m_ranges"));
                    const std::array<float, 4> offsets =
                        kv_vec4(document, kv_get(document, bundle_data, "m_offsets"));

                    Rect decoded;
                    decoded.dst_x = placement.dst_x;
                    decoded.dst_y = placement.dst_y;
                    decoded.width = placement.width;
                    decoded.height = placement.height;
                    decoded.pixels.assign(
                        static_cast<size_t>(placement.width) * static_cast<size_t>(placement.height),
                        {0, 0, 0, 0});
                    for (int32_t row = 0; row < placement.height; ++row) {
                        for (int32_t col = 0; col < placement.width; ++col) {
                            const int32_t src_x = rect_u + col;
                            const int32_t src_y = rect_v + row;
                            const int32_t dst_x = placement.dst_x + col;
                            const int32_t dst_y = placement.dst_y + row;
                            if (src_x < 0 || src_x >= atlas_width || src_y < 0 || src_y >= atlas_height ||
                                dst_x < 0 || dst_x >= morphs.grid_width || dst_y < 0 ||
                                dst_y >= morphs.grid_height) {
                                continue;
                            }
                            const size_t texel =
                                (static_cast<size_t>(src_y) * static_cast<size_t>(atlas_width) +
                                 static_cast<size_t>(src_x)) *
                                4;
                            std::array<float, 4> value{};
                            for (int c = 0; c < 4; ++c) {
                                const float normalized =
                                    static_cast<float>(atlas[texel + static_cast<size_t>(c)]) / 255.0f;
                                float decoded_value = normalized * ranges[static_cast<size_t>(c)] +
                                                      offsets[static_cast<size_t>(c)];
                                const float threshold = std::fabs(ranges[static_cast<size_t>(c)]) / 510.0f;
                                if (std::fabs(decoded_value) < threshold) {
                                    decoded_value = 0.0f;
                                }
                                value[static_cast<size_t>(c)] = decoded_value;
                            }
                            decoded.pixels[static_cast<size_t>(row * placement.width + col)] = value;
                        }
                    }
                    if (bundle_type == S2_MORPH_POSITION_SPEED) {
                        target.position_rects.push_back(std::move(decoded));
                    } else {
                        target.normal_rects.push_back(std::move(decoded));
                    }
                }
            }
        }
        morphs.morphs.push_back(std::move(target));
    }
}

} // namespace

extern "C" {

s2_result s2_morph_from_model(const s2_model* model, s2_asset_source* source, s2_morph_set** out,
                              s2_error* error)
{
    return s2::guard(error, [&] {
        if (model == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_morph_from_model requires a model and output");
        }
        *out = nullptr;
        auto morphs = std::make_unique<s2_morph_set>();
        morphs->model = const_cast<s2_model*>(model);
        s2_resource* resource = s2::model_internal::resource_of(morphs->model);
        morphs->retained_resource = resource;
        s2_resource_retain(resource);

        KvDocument morph_doc;
        s2_kv3_value morph_root{};
        bool found = false;

        s2_block_view mrph{};
        s2_error find_error{};
        if (s2_resource_find_block(resource, S2_BLOCK_MRPH, &mrph, &find_error) == S2_OK) {
            // First MRPH block (embedded morph set).
            uint32_t block_index = 0;
            for (uint32_t i = 0; i < s2_resource_block_count(resource); ++i) {
                s2_block_view candidate{};
                if (s2_resource_block_at(resource, i, &candidate, &find_error) == S2_OK &&
                    candidate.type == S2_BLOCK_MRPH) {
                    block_index = i;
                    break;
                }
            }
            morph_root = parse_block(resource, block_index, morph_doc);
            found = true;
        }

        std::string atlas_path;
        if (found) {
            if (const auto value = kv_get(morph_doc.document, morph_root, "m_pTextureAtlas")) {
                atlas_path = kv_string(*value);
            }
        }

        std::vector<uint8_t> atlas;
        int32_t atlas_width = 0;
        int32_t atlas_height = 0;
        if (found && source != nullptr && !atlas_path.empty()) {
            s2_buffer file{};
            if (s2_asset_source_read(source, atlas_path.c_str(), &file, error) == S2_OK) {
                s2_resource* atlas_resource = nullptr;
                const s2_result result =
                    s2_resource_from_memory(file.data, file.size, atlas_path.c_str(), &atlas_resource, error);
                s2_buffer_free(&file);
                if (result == S2_OK) {
                    s2_texture* texture = nullptr;
                    if (s2_texture_from_resource(atlas_resource, &texture, error) == S2_OK) {
                        s2_buffer pixels{};
                        if (s2_texture_decode_rgba8(texture, 0, &pixels, error) == S2_OK) {
                            atlas_width = static_cast<int32_t>(s2_texture_width(texture));
                            atlas_height = static_cast<int32_t>(s2_texture_height(texture));
                            atlas.assign(pixels.data, pixels.data + pixels.size);
                            s2_buffer_free(&pixels);
                            morphs->has_atlas = true;
                        }
                        s2_texture_free(texture);
                    }
                    s2_resource_release(atlas_resource);
                }
            }
        }

        if (found) {
            parse_morph_data(*morphs, morph_doc.document, morph_root, atlas, atlas_width, atlas_height);
        }
        *out = morphs.release();
    });
}

void s2_morph_free(s2_morph_set* morphs)
{
    if (morphs == nullptr || morphs->magic != kMagic) {
        return;
    }
    morphs->magic = 0;
    s2_resource_release(morphs->retained_resource);
    delete morphs;
}

size_t s2_morph_controller_count(const s2_morph_set* morphs)
{
    try {
        return check_handle(morphs)->controllers.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_morph_controller_at(const s2_morph_set* morphs, size_t index, s2_flex_controller_view* out,
                                 s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_morph_set* handle = check_handle(morphs);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "controller access requires an output view");
        }
        if (index >= handle->controllers.size()) {
            s2::fail(S2_ERR_BOUNDS, "flex controller index out of range");
        }
        const auto& controller = handle->controllers[index];
        out->name = controller.name.c_str();
        out->type = controller.type.c_str();
        out->min_value = controller.min_value;
        out->max_value = controller.max_value;
    });
}

size_t s2_morph_count(const s2_morph_set* morphs)
{
    try {
        return check_handle(morphs)->morphs.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_morph_name_at(const s2_morph_set* morphs, size_t index, const char** out, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_morph_set* handle = check_handle(morphs);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "morph name requires an output pointer");
        }
        if (index >= handle->morphs.size()) {
            s2::fail(S2_ERR_BOUNDS, "morph index out of range");
        }
        *out = handle->morphs[index].name.c_str();
    });
}

bool s2_morph_has_atlas(const s2_morph_set* morphs)
{
    try {
        return check_handle(morphs)->has_atlas;
    } catch (...) {
        return false;
    }
}

s2_result s2_morph_flex_delta(const s2_morph_set* morphs, size_t morph_index, size_t vertex_index,
                              uint32_t bundle_type, float out_delta[4], s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_morph_set* handle = check_handle(morphs);
        if (out_delta == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "flex delta requires an output array");
        }
        for (int c = 0; c < 4; ++c) {
            out_delta[c] = 0.0f;
        }
        if (morph_index >= handle->morphs.size()) {
            s2::fail(S2_ERR_BOUNDS, "morph index out of range");
        }
        if (!handle->has_atlas || handle->grid_width <= 0) {
            return;
        }
        const MorphTarget& target = handle->morphs[morph_index];
        const std::vector<Rect>& rects =
            bundle_type == S2_MORPH_NORMAL_WRINKLE ? target.normal_rects : target.position_rects;
        const int32_t grid_x = static_cast<int32_t>(vertex_index % static_cast<size_t>(handle->grid_width));
        const int32_t grid_y = static_cast<int32_t>(vertex_index / static_cast<size_t>(handle->grid_width));
        for (const Rect& rect : rects) {
            if (grid_x >= rect.dst_x && grid_x < rect.dst_x + rect.width && grid_y >= rect.dst_y &&
                grid_y < rect.dst_y + rect.height) {
                const std::array<float, 4>& pixel =
                    rect.pixels[static_cast<size_t>((grid_y - rect.dst_y) * rect.width +
                                                     (grid_x - rect.dst_x))];
                for (int c = 0; c < 4; ++c) {
                    out_delta[c] = pixel[static_cast<size_t>(c)];
                }
                return;
            }
        }
    });
}

namespace {

struct FlexContext {
    const float* controller_values = nullptr;
    size_t controller_count = 0;
    const s2_morph_set* morphs = nullptr;
    float* flex_values = nullptr;
    std::vector<float> stack;

    float pop()
    {
        if (stack.empty()) {
            return 0.0f;
        }
        const float value = stack.back();
        stack.pop_back();
        return value;
    }

    int32_t pop_index()
    {
        const float value = pop();
        int32_t bits = 0;
        std::memcpy(&bits, &value, 4);
        return bits;
    }

    float controller_value(int32_t index) const
    {
        if (index < 0 || static_cast<size_t>(index) >= controller_count) {
            return 0.0f;
        }
        return controller_values[static_cast<size_t>(index)];
    }

    float remapped_controller_value(int32_t index, float out_min, float out_max) const
    {
        const float value = controller_value(index);
        if (index < 0 || static_cast<size_t>(index) >= morphs->controllers.size()) {
            return value;
        }
        const auto& controller = morphs->controllers[static_cast<size_t>(index)];
        return remap_val_clamped(value, controller.min_value, controller.max_value, out_min, out_max);
    }

    float flex_value(int32_t index) const
    {
        if (flex_values == nullptr || index < 0 ||
            static_cast<size_t>(index) >= morphs->morphs.size()) {
            return 0.0f;
        }
        return flex_values[index];
    }
};

void run_flex_op(const FlexOp& op, FlexContext& context)
{
    switch (op.opcode) {
    case 1: // Const
        context.stack.push_back(op.data_float);
        break;
    case 2: // Fetch1
        context.stack.push_back(context.controller_value(op.data_int));
        break;
    case 3: // Fetch2
        context.stack.push_back(context.flex_value(op.data_int));
        break;
    case 4: { // Add
        const float a = context.pop();
        const float b = context.pop();
        context.stack.push_back(b + a);
        break;
    }
    case 5: { // Sub
        const float a = context.pop();
        const float b = context.pop();
        context.stack.push_back(b - a);
        break;
    }
    case 6: { // Mul
        const float a = context.pop();
        const float b = context.pop();
        context.stack.push_back(b * a);
        break;
    }
    case 7: { // Div
        const float a = context.pop();
        const float b = context.pop();
        context.stack.push_back(std::fabs(a) <= 0.0001f ? 0.0f : b / a);
        break;
    }
    case 8: // Neg
        context.stack.push_back(-context.pop());
        break;
    case 9: case 10: case 11: case 12: // Exp/Open/Close/Comma: nop (stack untouched)
        break;
    case 13: { // Max
        const float a = context.pop();
        const float b = context.pop();
        context.stack.push_back(std::max(a, b));
        break;
    }
    case 14: { // Min
        const float a = context.pop();
        const float b = context.pop();
        context.stack.push_back(std::min(a, b));
        break;
    }
    case 15: // TwoWay0
        context.stack.push_back(remap_val_clamped(context.controller_value(op.data_int), -1.0f, 0.0f, 1.0f, 0.0f));
        break;
    case 16: // TwoWay1
        context.stack.push_back(remap_val_clamped(context.controller_value(op.data_int), 0.0f, 1.0f, 0.0f, 1.0f));
        break;
    case 17: { // NWay
        const int32_t t_controller = context.pop_index();
        const float t_current = context.controller_value(t_controller);
        const float value = context.controller_value(op.data_int);
        const float t4 = context.pop();
        const float t3 = context.pop();
        const float t2 = context.pop();
        const float t1 = context.pop();
        float out_value = 0.0f;
        if (t_current < t1) {
            out_value = 0.0f;
        } else if (t_current < t2) {
            out_value = remap_range(t_current, t1, t2, 0.0f, value);
        } else if (t_current < t3) {
            out_value = value;
        } else if (t_current < t4) {
            out_value = remap_range(t_current, t3, t4, value, 0.0f);
        }
        context.stack.push_back(out_value);
        break;
    }
    case 18: { // Combo
        float product = 1.0f;
        for (int32_t i = 0; i < op.data_int; ++i) {
            product *= context.pop();
        }
        context.stack.push_back(product);
        break;
    }
    case 19: { // Dominate
        float dominators = 1.0f;
        for (int32_t i = 0; i < op.data_int; ++i) {
            dominators *= context.pop();
        }
        context.stack.push_back(context.pop() * (1.0f - dominators));
        break;
    }
    case 20:
    case 21: { // DME eyelids
        const float close_lid_v = context.remapped_controller_value(op.data_int, 0.0f, 1.0f);
        const float close_lid = context.remapped_controller_value(context.pop_index(), 0.0f, 1.0f);
        const int32_t blink_index = context.pop_index();
        const int32_t eye_index = context.pop_index();
        const float blink = blink_index >= 0 ? context.remapped_controller_value(blink_index, 0.0f, 1.0f) : 0.0f;
        const float eye = eye_index >= 0 ? context.remapped_controller_value(eye_index, -1.0f, 1.0f) : 0.0f;
        const float closed = std::max(blink, close_lid);
        float result = 0.0f;
        if (op.opcode == 20) {
            result = closed * (1.0f - close_lid_v) * (eye > 0.0f ? 1.0f - eye : 1.0f);
        } else {
            result = closed * close_lid_v * (eye < 0.0f ? 1.0f + eye : 1.0f);
        }
        context.stack.push_back(result);
        break;
    }
    case 22: // Sqrt
        context.stack.push_back(std::sqrt(context.pop()));
        break;
    case 23: { // RemapValClamped
        const float d = context.pop();
        const float c = context.pop();
        const float b = context.pop();
        const float a = context.pop();
        const float value = context.pop();
        context.stack.push_back(remap_val_clamped(value, a, b, c, d));
        break;
    }
    case 24:
        context.stack.push_back(std::sin(context.pop()));
        break;
    case 25:
        context.stack.push_back(std::cos(context.pop()));
        break;
    case 26:
        context.stack.push_back(std::fabs(context.pop()));
        break;
    default:
        break;
    }
}

} // namespace

s2_result s2_morph_evaluate_rules(const s2_morph_set* morphs, const float* controller_values,
                                  size_t controller_count, float* out_morph_weights, size_t capacity,
                                  s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_morph_set* handle = check_handle(morphs);
        if (out_morph_weights == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "rule evaluation requires an output array");
        }
        if (capacity < handle->morphs.size()) {
            s2::fail(S2_ERR_BOUNDS, "morph weight output is too small");
        }
        if (controller_values == nullptr && controller_count > 0) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "controller values are required");
        }
        for (size_t i = 0; i < handle->morphs.size(); ++i) {
            out_morph_weights[i] = 0.0f;
        }
        FlexContext context;
        context.controller_values = controller_values;
        context.controller_count = controller_count;
        context.morphs = handle;
        context.flex_values = out_morph_weights;
        for (const FlexRule& rule : handle->rules) {
            context.stack.clear();
            for (const FlexOp& op : rule.ops) {
                run_flex_op(op, context);
            }
            const float result = context.pop();
            if (rule.flex_id >= 0 && static_cast<size_t>(rule.flex_id) < handle->morphs.size()) {
                out_morph_weights[static_cast<size_t>(rule.flex_id)] = result;
            }
        }
    });
}

} // extern "C"
