/* Compiles every public header as C11 and exercises basic ABI calls.
 * The C ABI is the library's contract, so it must work from plain C. */
#include <libs2/s2_animation.h>
#include <libs2/s2_asset_source.h>
#include <libs2/s2_cache.h>
#include <libs2/s2_core.h>
#include <libs2/s2_kv3.h>
#include <libs2/s2_map.h>
#include <libs2/s2_material.h>
#include <libs2/s2_model.h>
#include <libs2/s2_morph.h>
#include <libs2/s2_resource.h>
#include <libs2/s2_texture.h>
#include <libs2/s2_vpk.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    assert(s2_abi_version() == S2_ABI_VERSION);
    assert(s2_version_string() != NULL);

    s2_error error;
    memset(&error, 0, sizeof(error));

    /* Error paths prove the symbols link and the error struct is filled. */
    s2_vpk* vpk = NULL;
    assert(s2_vpk_open("/nonexistent/pak01_dir.vpk", &vpk, &error) == S2_ERR_IO);
    assert(vpk == NULL);
    assert(error.code == S2_ERR_IO);
    assert(strlen(error.message) > 0);

    s2_resource* resource = NULL;
    assert(s2_resource_from_memory(NULL, 0, NULL, &resource, &error) == S2_ERR_INVALID_ARGUMENT);

    s2_kv3* document = NULL;
    const char* text = "{ a = 1 }";
    assert(s2_kv3_parse_text(text, strlen(text), &document, &error) == S2_OK);
    s2_kv3_value root;
    assert(s2_kv3_root(document, &root, &error) == S2_OK);
    s2_kv3_value value;
    assert(s2_kv3_object_get(document, root, "a", &value, &error) == S2_OK);
    assert(value.type == S2_KV3_UINT && value.uint_value == 1);
    s2_kv3_free(document);

    s2_cache* cache = NULL;
    assert(s2_cache_create(64, &cache, &error) == S2_OK);
    const char payload[] = "abc";
    assert(s2_cache_put(cache, "k", payload, 3, &error) == S2_OK);
    s2_buffer buffer;
    assert(s2_cache_get(cache, "k", &buffer, &error) == S2_OK);
    assert(buffer.size == 3 && memcmp(buffer.data, payload, 3) == 0);
    s2_buffer_free(&buffer);
    s2_cache_free(cache);

    s2_texture* texture = NULL;
    assert(s2_texture_from_resource(NULL, &texture, &error) == S2_ERR_INVALID_ARGUMENT);

    s2_model* model = NULL;
    assert(s2_model_from_resource(NULL, &model, &error) == S2_ERR_INVALID_ARGUMENT);
    assert(s2_model_mesh_count(model) == 0);

    s2_animation* animation = NULL;
    assert(s2_animation_from_model(NULL, &animation, &error) == S2_ERR_INVALID_ARGUMENT);

    s2_morph_set* morphs = NULL;
    assert(s2_morph_from_model(NULL, NULL, &morphs, &error) == S2_ERR_INVALID_ARGUMENT);

    s2_asset_source* source = NULL;
    assert(s2_asset_source_open_directory("/nonexistent-dir", &source, &error) == S2_ERR_IO);

    s2_map* map = NULL;
    assert(s2_map_open(NULL, "x", &map, &error) == S2_ERR_INVALID_ARGUMENT);

    printf("C ABI test passed (abi %u, version %s)\n", s2_abi_version(), s2_version_string());
    return 0;
}
