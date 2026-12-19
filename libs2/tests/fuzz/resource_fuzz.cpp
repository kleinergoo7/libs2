// Fuzz harness for the compiled-resource container parser.
#include <libs2/s2_kv3.h>
#include <libs2/s2_resource.h>

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    s2_resource* resource = nullptr;
    s2_error error{};
    if (s2_resource_from_memory(data, size, "fuzzinput", &resource, &error) != S2_OK) {
        return 0;
    }
    const uint32_t count = s2_resource_block_count(resource);
    for (uint32_t i = 0; i < count; ++i) {
        s2_block_view block{};
        if (s2_resource_block_at(resource, i, &block, &error) != S2_OK) {
            break;
        }
        if (block.data == nullptr && block.size != 0) {
            // Recorded for humans: a block view must never be null with a size.
            __builtin_trap();
        }
    }
    s2_kv3* document = nullptr;
    if (s2_resource_data_kv3(resource, &document, &error) == S2_OK) {
        s2_kv3_free(document);
    }
    s2_resource_release(resource);
    return 0;
}
