// Fuzz harness for the KV3 parsers (text and binary).
#include <libs2/s2_kv3.h>

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    s2_kv3* document = nullptr;
    s2_error error{};
    if (s2_kv3_parse_auto(data, size, &document, &error) != S2_OK) {
        return 0;
    }
    s2_kv3_value root{};
    if (s2_kv3_root(document, &root, &error) == S2_OK && root.type == S2_KV3_OBJECT) {
        for (size_t i = 0; i < root.size; ++i) {
            const char* key = nullptr;
            s2_kv3_value member{};
            if (s2_kv3_object_at(document, root, i, &key, &member, &error) == S2_OK &&
                member.type == S2_KV3_ARRAY) {
                for (size_t j = 0; j < member.size; ++j) {
                    s2_kv3_value element{};
                    (void)s2_kv3_array_at(document, member, j, &element, &error);
                }
            }
        }
    }
    s2_kv3_free(document);
    return 0;
}
