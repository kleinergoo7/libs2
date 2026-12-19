// Model decoding against the real CS2 AK-47. Skipped when CS2 is absent.
#include <doctest.h>
#include <libs2/s2_animation.h>
#include <libs2/s2_asset_source.h>
#include <libs2/s2_model.h>
#include <libs2/s2_morph.h>
#include <libs2/s2_resource.h>
#include <libs2/s2_vpk.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace {

std::filesystem::path cs2_root()
{
    if (const char* env = std::getenv("LIBS2_CS2_DIR")) {
        return env;
    }
    return "/mnt/shared/hdd/SteamLibrary/steamapps/common/Counter-Strike Global Offensive";
}

struct VpkHandle {
    s2_vpk* vpk = nullptr;
    ~VpkHandle() { s2_vpk_close(vpk); }
};

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct ModelHandle {
    s2_model* model = nullptr;
    ~ModelHandle() { s2_model_free(model); }
};

struct MorphHandle {
    s2_morph_set* morphs = nullptr;
    ~MorphHandle() { s2_morph_free(morphs); }
};

struct AnimationHandle {
    s2_animation* animation = nullptr;
    ~AnimationHandle() { s2_animation_free(animation); }
};

} // namespace

TEST_CASE("CS2 AK-47 model decodes into meshes")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }

    VpkHandle vpk;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);

    const char* path = "weapons/models/ak47/weapon_rif_ak47.vmdl_c";
    s2_vpk_entry_info info{};
    if (s2_vpk_find_entry(vpk.vpk, path, &info, &error) != S2_OK) {
        MESSAGE("asset not present in this CS2 build, skipping");
        return;
    }

    s2_buffer file{};
    REQUIRE(s2_vpk_read_file(vpk.vpk, path, &file, &error) == S2_OK);

    ResourceHandle resource;
    REQUIRE(s2_resource_from_memory(file.data, file.size, path, &resource.resource, &error) == S2_OK);
    s2_buffer_free(&file);

    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);
    // The resource is retained by the model; releasing our handle must be safe.
    s2_resource_release(resource.resource);
    resource.resource = nullptr;

    const size_t mesh_count = s2_model_mesh_count(model.model);
    MESSAGE("AK-47 has " << mesh_count << " draw-call meshes");
    REQUIRE(mesh_count > 0);

    size_t total_vertices = 0;
    size_t total_indices = 0;
    for (size_t i = 0; i < mesh_count; ++i) {
        s2_mesh_view mesh{};
        REQUIRE(s2_model_mesh_at(model.model, i, &mesh, &error) == S2_OK);
        CHECK(mesh.vertex_count > 0);
        CHECK(mesh.index_count > 0);
        CHECK(mesh.index_count % 3 == 0);
        CHECK(mesh.positions != nullptr);
        CHECK(mesh.material_path != nullptr);

        for (size_t v = 0; v < mesh.vertex_count; ++v) {
            CHECK(std::isfinite(mesh.positions[v * 3 + 0]));
            CHECK(std::isfinite(mesh.positions[v * 3 + 1]));
            CHECK(std::isfinite(mesh.positions[v * 3 + 2]));
        }
        for (size_t k = 0; k < mesh.index_count; ++k) {
            REQUIRE(mesh.indices[k] < mesh.vertex_count);
        }
        CHECK(mesh.bounds_min[0] <= mesh.bounds_max[0]);
        CHECK(mesh.lod_mask == 0xFF); // both AK-47 bodies are in every LOD level
        CHECK(mesh.blend_count == 4);
        CHECK(mesh.blend_indices != nullptr);
        CHECK(mesh.blend_weights != nullptr);
        CHECK(mesh.bounds_min[1] <= mesh.bounds_max[1]);
        CHECK(mesh.bounds_min[2] <= mesh.bounds_max[2]);

        const std::string material = mesh.material_path != nullptr ? mesh.material_path : "";
        CHECK(!material.empty());
        MESSAGE("mesh " << i << ": " << mesh.vertex_count << " vertices, " << mesh.index_count
                        << " indices, material " << material);
        total_vertices += mesh.vertex_count;
        total_indices += mesh.index_count;

        // A second request must return the cached result unchanged.
        s2_mesh_view again{};
        REQUIRE(s2_model_mesh_at(model.model, i, &again, &error) == S2_OK);
        CHECK(again.positions == mesh.positions);
        CHECK(again.index_count == mesh.index_count);
    }
    CHECK(total_vertices > 0);
    CHECK(total_indices > 0);

    // Real LOD/group tables from the AK-47 DATA block: masks 0xFF, no switch
    // distances, default mesh group selects body_hd (mesh index 1).
    CHECK(s2_model_lod_level_count(model.model) == 8);
    CHECK(s2_model_select_lod(model.model, 1000.0f) == 0);
    CHECK(s2_model_default_mesh_group_mask(model.model) == 1);
    CHECK(s2_model_mesh_lod_mask(model.model, 1) == 0xFF);
    CHECK(s2_model_mesh_in_lod(model.model, 0, 0));
    CHECK(s2_model_mesh_in_lod(model.model, 1, 7));
    CHECK(s2_model_reference_mesh_count(model.model) == 0);

    s2_mesh_view legacy{};
    REQUIRE(s2_model_mesh_at(model.model, 0, &legacy, &error) == S2_OK);
    CHECK(legacy.mesh_index == 0);
    CHECK(legacy.mesh_group_mask == 2);
    s2_mesh_view hd{};
    REQUIRE(s2_model_mesh_at(model.model, 2, &hd, &error) == S2_OK);
    CHECK(hd.mesh_index == 1);
    CHECK(hd.mesh_group_mask == 1);

    // Model skeleton and skinned blend data on the real asset.
    CHECK(s2_model_bone_count(model.model) == 7);
    s2_bone_view root_bone{};
    REQUIRE(s2_model_bone_at(model.model, 0, &root_bone, &error) == S2_OK);
    REQUIRE(root_bone.name != nullptr);
    CHECK(std::string(root_bone.name) == "weapon");
    CHECK(root_bone.parent_index == -1);
    s2_bone_view bolt{};
    REQUIRE(s2_model_bone_at(model.model, 2, &bolt, &error) == S2_OK);
    REQUIRE(bolt.name != nullptr);
    CHECK(std::string(bolt.name) == "bolt");
    CHECK(bolt.parent_index == 1);

    // Embedded animation: five clips in the AK-47 ANIM block.
    AnimationHandle animation;
    REQUIRE(s2_animation_from_model(model.model, &animation.animation, &error) == S2_OK);
    CHECK(s2_animation_bone_count(animation.animation) == 7);
    const size_t clip_count = s2_animation_clip_count(animation.animation);
    MESSAGE("AK-47 clips: " << clip_count);
    CHECK(clip_count >= 5);

    int reload_index = -1;
    for (size_t i = 0; i < clip_count; ++i) {
        const char* clip_name = nullptr;
        float clip_fps = 0.0f;
        uint32_t clip_frames = 0;
        float clip_duration = 0.0f;
        REQUIRE(s2_animation_clip_info(animation.animation, i, &clip_name, &clip_fps, &clip_frames,
                                       &clip_duration, &error) == S2_OK);
        REQUIRE(clip_name != nullptr);
        MESSAGE("clip " << i << ": " << std::string(clip_name) << " fps=" << clip_fps
                        << " frames=" << clip_frames << " duration=" << clip_duration);
        if (std::string(clip_name) == "reload") {
            reload_index = static_cast<int>(i);
            CHECK(clip_frames == 74);
            CHECK(clip_fps == doctest::Approx(30.0f));
            CHECK(clip_duration == doctest::Approx(73.0f / 30.0f));
        }
    }
    REQUIRE(reload_index >= 0);

    std::vector<float> pose_start(7 * 16);
    std::vector<float> pose_mid(7 * 16);
    REQUIRE(s2_animation_sample(animation.animation, static_cast<size_t>(reload_index), 0.0f,
                                pose_start.data(), pose_start.size(), &error) == S2_OK);
    REQUIRE(s2_animation_sample(animation.animation, static_cast<size_t>(reload_index), 1.2f,
                                pose_mid.data(), pose_mid.size(), &error) == S2_OK);
    bool finite = true;
    bool differs = false;
    for (size_t i = 0; i < pose_start.size(); ++i) {
        finite = finite && std::isfinite(pose_start[i]) && std::isfinite(pose_mid[i]);
        differs = differs || pose_start[i] != pose_mid[i];
    }
    CHECK(finite);
    CHECK(differs);

    // ASEQ sequences mirror the clips for the AK-47 (all single-reference).
    CHECK(s2_animation_sequence_count(animation.animation) == 5);
    int sequence_reload = -1;
    for (size_t i = 0; i < s2_animation_sequence_count(animation.animation); ++i) {
        s2_sequence_view sequence{};
        REQUIRE(s2_animation_sequence_view_at(animation.animation, i, &sequence, &error) == S2_OK);
        REQUIRE(sequence.name != nullptr);
        if (std::string(sequence.name) == "reload") {
            sequence_reload = static_cast<int>(i);
            CHECK(sequence.reference_count == 1);
        }
    }
    REQUIRE(sequence_reload >= 0);
    std::vector<float> seq_start(7 * 16);
    std::vector<float> seq_mid(7 * 16);
    REQUIRE(s2_animation_sample_sequence(animation.animation, static_cast<size_t>(sequence_reload), 0.0f,
                                         0.0f, 0.0f, seq_start.data(), seq_start.size(), &error) == S2_OK);
    REQUIRE(s2_animation_sample_sequence(animation.animation, static_cast<size_t>(sequence_reload), 1.2f,
                                         0.0f, 0.0f, seq_mid.data(), seq_mid.size(), &error) == S2_OK);
    bool seq_differs = false;
    for (size_t i = 0; i < seq_start.size(); ++i) {
        seq_differs = seq_differs || seq_start[i] != seq_mid[i];
    }
    CHECK(seq_differs);

    // AnimGraph2 clip (standalone vnmclip_c) on the model skeleton.
    {
        s2_asset_source* ag2_source = nullptr;
        REQUIRE(s2_asset_source_open_vpk(pak.c_str(), &ag2_source, &error) == S2_OK);
        AnimationHandle ag2;
        REQUIRE(s2_animation_from_ag2_clip(
                    ag2_source, "animation/anims/ui_anims/main_menu/ct/ct_main_menu_rifle_awp_idle.vnmclip",
                    model.model, &ag2.animation, &error) == S2_OK);
        CHECK(s2_animation_clip_count(ag2.animation) == 1);
        const char* ag2_name = nullptr;
        float ag2_fps = 0.0f;
        uint32_t ag2_frames = 0;
        float ag2_duration = 0.0f;
        REQUIRE(s2_animation_clip_info(ag2.animation, 0, &ag2_name, &ag2_fps, &ag2_frames, &ag2_duration,
                                       &error) == S2_OK);
        MESSAGE("ag2 clip frames=" << ag2_frames << " duration=" << ag2_duration);
        CHECK(ag2_frames == 552);
        CHECK(ag2_duration == doctest::Approx(18.3667f).epsilon(0.01));
        std::vector<float> ag2_a(7 * 16);
        std::vector<float> ag2_b(7 * 16);
        REQUIRE(s2_animation_sample(ag2.animation, 0, 0.0f, ag2_a.data(), ag2_a.size(), &error) == S2_OK);
        REQUIRE(s2_animation_sample(ag2.animation, 0, 5.0f, ag2_b.data(), ag2_b.size(), &error) == S2_OK);
        bool ag2_finite = true;
        bool ag2_differs = false;
        for (size_t i = 0; i < ag2_a.size(); ++i) {
            ag2_finite = ag2_finite && std::isfinite(ag2_a[i]) && std::isfinite(ag2_b[i]);
            ag2_differs = ag2_differs || ag2_a[i] != ag2_b[i];
        }
        CHECK(ag2_finite);
        CHECK(ag2_differs);
        s2_asset_source_free(ag2_source);
    }
}

TEST_CASE("CS2 agent morph set decodes controllers and deltas")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }
    VpkHandle vpk;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);
    const char* path = "agents/models/ctm_fbi/ctm_fbi.vmdl_c";
    s2_vpk_entry_info info{};
    if (s2_vpk_find_entry(vpk.vpk, path, &info, &error) != S2_OK) {
        MESSAGE("asset not present, skipping");
        return;
    }
    s2_buffer file{};
    REQUIRE(s2_vpk_read_file(vpk.vpk, path, &file, &error) == S2_OK);
    ResourceHandle resource;
    REQUIRE(s2_resource_from_memory(file.data, file.size, path, &resource.resource, &error) == S2_OK);
    s2_buffer_free(&file);
    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);

    s2_asset_source* source = nullptr;
    REQUIRE(s2_asset_source_open_vpk(pak.c_str(), &source, &error) == S2_OK);
    MorphHandle morphs;
    REQUIRE(s2_morph_from_model(model.model, source, &morphs.morphs, &error) == S2_OK);
    s2_asset_source_free(source);

    MESSAGE("fbi controllers: " << s2_morph_controller_count(morphs.morphs)
                                << " morphs: " << s2_morph_count(morphs.morphs)
                                << " atlas: " << s2_morph_has_atlas(morphs.morphs));
    CHECK(s2_morph_controller_count(morphs.morphs) >= 3);
    CHECK(s2_morph_count(morphs.morphs) == 3);
    CHECK(s2_morph_has_atlas(morphs.morphs));

    int blink_morph = -1;
    for (size_t i = 0; i < s2_morph_count(morphs.morphs); ++i) {
        const char* morph_name = nullptr;
        REQUIRE(s2_morph_name_at(morphs.morphs, i, &morph_name, &error) == S2_OK);
        REQUIRE(morph_name != nullptr);
        if (std::string(morph_name) == "blink_eyes") {
            blink_morph = static_cast<int>(i);
        }
    }
    REQUIRE(blink_morph >= 0);

    bool found_delta = false;
    for (size_t v = 0; v < 20000 && !found_delta; ++v) {
        float delta[4] = {};
        REQUIRE(s2_morph_flex_delta(morphs.morphs, static_cast<size_t>(blink_morph), v,
                                    S2_MORPH_POSITION_SPEED, delta, &error) == S2_OK);
        found_delta = delta[0] != 0.0f || delta[1] != 0.0f || delta[2] != 0.0f;
    }
    CHECK(found_delta);

    // Evaluating rules with only eye_blink driven should weight blink_eyes.
    const size_t controllers = s2_morph_controller_count(morphs.morphs);
    std::vector<float> values(controllers, 0.0f);
    for (size_t i = 0; i < controllers; ++i) {
        s2_flex_controller_view controller{};
        REQUIRE(s2_morph_controller_at(morphs.morphs, i, &controller, &error) == S2_OK);
        REQUIRE(controller.name != nullptr);
        if (std::string(controller.name) == "eye_blink") {
            values[i] = 1.0f;
        }
    }
    std::vector<float> weights(s2_morph_count(morphs.morphs), 0.0f);
    REQUIRE(s2_morph_evaluate_rules(morphs.morphs, values.data(), values.size(), weights.data(),
                                    weights.size(), &error) == S2_OK);
    MESSAGE("blink weight with eye_blink=1: " << weights[static_cast<size_t>(blink_morph)]);
    CHECK(weights[static_cast<size_t>(blink_morph)] > 0.0f);
}

TEST_CASE("CS2 chicken walk clip carries root motion")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }
    s2_asset_source* source = nullptr;
    s2_error error{};
    REQUIRE(s2_asset_source_open_vpk(pak.c_str(), &source, &error) == S2_OK);

    VpkHandle vpk;
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);
    s2_buffer file{};
    REQUIRE(s2_vpk_read_file(vpk.vpk, "models/chicken/chicken.vmdl_c", &file, &error) == S2_OK);
    ResourceHandle resource;
    REQUIRE(s2_resource_from_memory(file.data, file.size, "chicken", &resource.resource, &error) == S2_OK);
    s2_buffer_free(&file);
    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);

    AnimationHandle animation;
    REQUIRE(s2_animation_from_ag2_clip(source, "animation/anims/chicken/world/chick_walk.vnmclip",
                                       model.model, &animation.animation, &error) == S2_OK);
    s2_asset_source_free(source);

    uint32_t frames = 0;
    REQUIRE(s2_animation_root_motion_frame_count(animation.animation, 0, &frames, &error) == S2_OK);
    CHECK(frames == 39);

    float position[3] = {};
    float rotation[4] = {};
    REQUIRE(s2_animation_root_motion_delta(animation.animation, 0, 0.0f, 1.2667f, position, rotation,
                                           &error) == S2_OK);
    MESSAGE("chick walk root motion: (" << position[0] << ", " << position[1] << ", " << position[2] << ")");
    CHECK(std::fabs(position[0]) > 1.0f);

    REQUIRE(s2_animation_sync_event_count(animation.animation, 0) == 1);
    s2_sync_event_view sync{};
    REQUIRE(s2_animation_sync_event_at(animation.animation, 0, 0, &sync, &error) == S2_OK);
    CHECK(sync.duration == doctest::Approx(1.0f));
}

TEST_CASE("CS2 FBI animation drives morph channels")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }
    VpkHandle vpk;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);
    s2_buffer file{};
    REQUIRE(s2_vpk_read_file(vpk.vpk, "agents/models/ctm_fbi/ctm_fbi.vmdl_c", &file, &error) == S2_OK);
    ResourceHandle resource;
    REQUIRE(s2_resource_from_memory(file.data, file.size, "fbi", &resource.resource, &error) == S2_OK);
    s2_buffer_free(&file);
    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);

    AnimationHandle animation;
    REQUIRE(s2_animation_from_model(model.model, &animation.animation, &error) == S2_OK);

    struct Capture {
        size_t count = 0;
        std::string first_name;
        float first_value = 0.0f;
    } capture;
    const auto callback = [](const char* name, float value, void* user) {
        auto* state = static_cast<Capture*>(user);
        if (state->count == 0) {
            state->first_name = name != nullptr ? name : "";
            state->first_value = value;
        }
        state->count++;
    };

    size_t total_values = 0;
    const size_t clip_count = s2_animation_clip_count(animation.animation);
    for (size_t clip = 0; clip < clip_count; ++clip) {
        for (float time : {0.0f, 0.25f, 0.5f}) {
            Capture local;
            if (s2_animation_sample_morph_values(animation.animation, clip, time, callback, &local,
                                                &error) == S2_OK) {
                total_values += local.count;
                if (local.count > 0 && capture.count == 0) {
                    capture = local;
                }
            }
        }
    }
    MESSAGE("FBI morph channel values across clips: " << total_values
            << (capture.count > 0 ? ", first: " + capture.first_name + "=" + std::to_string(capture.first_value) : ""));
    CHECK(total_values > 0);
}
