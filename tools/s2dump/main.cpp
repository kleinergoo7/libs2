// s2dump - inspect Source 2 resources inside a VPK.
#include <libs2/s2_kv3.h>
#include <libs2/s2_resource.h>
#include <libs2/s2_vpk.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

void print_error(const char* what, const s2_error& error)
{
    std::fprintf(stderr, "%s failed: %s (%d)\n", what, error.message, static_cast<int>(error.code));
}

const char* block_name(uint32_t type, char out[5])
{
    for (int i = 0; i < 4; ++i) {
        const char c = static_cast<char>((type >> (8 * i)) & 0xFF);
        out[i] = (c >= 32 && c < 127) ? c : '?';
    }
    out[4] = '\0';
    return out;
}

void print_indent(int depth)
{
    for (int i = 0; i < depth; ++i) {
        std::fputs("  ", stdout);
    }
}

std::string value_to_string(const s2_kv3_value& value)
{
    char buffer[64];
    switch (value.type) {
    case S2_KV3_NULL:
        return "null";
    case S2_KV3_BOOL:
        return value.int_value != 0 ? "true" : "false";
    case S2_KV3_INT:
        std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value.int_value));
        return buffer;
    case S2_KV3_UINT:
        std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(value.uint_value));
        return buffer;
    case S2_KV3_DOUBLE:
        std::snprintf(buffer, sizeof(buffer), "%g", value.double_value);
        return buffer;
    case S2_KV3_STRING:
        return "\"" + std::string(value.string, value.string_length) + "\"";
    case S2_KV3_BLOB:
        std::snprintf(buffer, sizeof(buffer), "<blob %zu bytes>", value.size);
        return buffer;
    case S2_KV3_ARRAY:
        std::snprintf(buffer, sizeof(buffer), "<array %zu>", value.size);
        return buffer;
    case S2_KV3_OBJECT:
        std::snprintf(buffer, sizeof(buffer), "<object %zu>", value.size);
        return buffer;
    }
    return "?";
}

void print_value(const s2_kv3* document, const s2_kv3_value& value, int depth, int max_depth,
                 size_t max_elements)
{
    const std::string summary = value_to_string(value);
    print_indent(depth);
    std::fputs(summary.c_str(), stdout);
    if (value.flag != 0) {
        std::printf(" [flag %u]", value.flag);
    }
    std::fputc('\n', stdout);

    if (depth >= max_depth) {
        return;
    }

    s2_error error{};
    if (value.type == S2_KV3_OBJECT) {
        const size_t count = value.size < max_elements ? value.size : max_elements;
        for (size_t i = 0; i < count; ++i) {
            const char* key = nullptr;
            s2_kv3_value child{};
            if (s2_kv3_object_at(document, value, i, &key, &child, &error) != S2_OK) {
                print_indent(depth + 1);
                std::fputs("<error>\n", stdout);
                return;
            }
            print_indent(depth + 1);
            std::printf("%s =\n", key != nullptr ? key : "?");
            print_value(document, child, depth + 2, max_depth, max_elements);
        }
        if (value.size > count) {
            print_indent(depth + 1);
            std::printf("... %zu more\n", value.size - count);
        }
    } else if (value.type == S2_KV3_ARRAY) {
        const size_t count = value.size < max_elements ? value.size : max_elements;
        for (size_t i = 0; i < count; ++i) {
            s2_kv3_value child{};
            if (s2_kv3_array_at(document, value, i, &child, &error) != S2_OK) {
                print_indent(depth + 1);
                std::fputs("<error>\n", stdout);
                return;
            }
            print_indent(depth + 1);
            std::printf("[%zu] =\n", i);
            print_value(document, child, depth + 2, max_depth, max_elements);
        }
        if (value.size > count) {
            print_indent(depth + 1);
            std::printf("... %zu more\n", value.size - count);
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::fprintf(stderr,
                     "usage: %s <pak01_dir.vpk> <asset path inside the vpk> [--depth N] [--elements N] "
                     "[--block NAME] [--list]\n",
                     argv[0]);
        return 2;
    }

    int max_depth = 8;
    size_t max_elements = 4;
    std::string only_block;
    bool list_only = false;
    for (int i = 3; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--depth" && i + 1 < argc) {
            max_depth = std::atoi(argv[++i]);
        } else if (arg == "--elements" && i + 1 < argc) {
            max_elements = static_cast<size_t>(std::atoi(argv[++i]));
        } else if (arg == "--block" && i + 1 < argc) {
            only_block = argv[++i];
        } else if (arg == "--list") {
            list_only = true;
        }
    }

    s2_error error{};
    s2_vpk* vpk = nullptr;
    if (s2_vpk_open(argv[1], &vpk, &error) != S2_OK) {
        print_error("s2_vpk_open", error);
        return 1;
    }

    s2_buffer file{};
    if (s2_vpk_read_file(vpk, argv[2], &file, &error) != S2_OK) {
        print_error("s2_vpk_read_file", error);
        s2_vpk_close(vpk);
        return 1;
    }

    std::printf("%s: %zu bytes\n", argv[2], file.size);

    s2_resource* resource = nullptr;
    if (s2_resource_from_memory(file.data, file.size, argv[2], &resource, &error) != S2_OK) {
        print_error("s2_resource_from_memory", error);
        s2_buffer_free(&file);
        s2_vpk_close(vpk);
        return 1;
    }
    s2_buffer_free(&file);

    std::printf("header version %u, file version %u, declared size %u, data size %zu, %u blocks\n",
                s2_resource_header_version(resource), s2_resource_file_version(resource),
                s2_resource_declared_size(resource), s2_resource_data_size(resource),
                s2_resource_block_count(resource));

    for (uint32_t i = 0; i < s2_resource_block_count(resource); ++i) {
        s2_block_view block{};
        if (s2_resource_block_at(resource, i, &block, &error) == S2_OK) {
            char name[5];
            std::printf("  block %2u: %s offset %llu size %zu\n", i, block_name(block.type, name),
                        static_cast<unsigned long long>(block.offset), block.size);
        }
    }

    const size_t refs = s2_resource_external_ref_count(resource);
    if (refs > 0) {
        std::printf("external references: %zu\n", refs);
        for (size_t i = 0; i < refs && i < 32; ++i) {
            s2_external_ref reference{};
            if (s2_resource_external_ref_at(resource, i, &reference, &error) == S2_OK) {
                std::printf("  %016llx %s\n", static_cast<unsigned long long>(reference.id), reference.name);
            }
        }
    }

    for (uint32_t i = 0; i < s2_resource_block_count(resource); ++i) {
        s2_block_view block{};
        if (s2_resource_block_at(resource, i, &block, &error) != S2_OK) {
            continue;
        }
        char name[5];
        block_name(block.type, name);
        if (!only_block.empty() && only_block != name) {
            continue;
        }
        if (block.size < 4) {
            continue;
        }
        const uint32_t magic = static_cast<uint32_t>(block.data[0]) |
                               (static_cast<uint32_t>(block.data[1]) << 8) |
                               (static_cast<uint32_t>(block.data[2]) << 16) |
                               (static_cast<uint32_t>(block.data[3]) << 24);
        const bool looks_kv3 = (magic & 0xFFFFFF00u) == 0x4B563300u || magic == 0x03564B56u ||
                               (block.data[0] == '{' || (block.size > 4 && block.data[0] == '<'));
        if (!looks_kv3) {
            continue;
        }
        s2_kv3* document = nullptr;
        if (s2_kv3_parse_binary(block.data, block.size, &document, &error) != S2_OK) {
            std::printf("%s: not KV3 (%s)\n", name, error.message);
            continue;
        }
        s2_kv3_value root{};
        if (s2_kv3_root(document, &root, &error) == S2_OK) {
            std::printf("%s:\n", name);
            if (!list_only) {
                print_value(document, root, 1, max_depth, max_elements);
            }
        }
        s2_kv3_free(document);
    }

    s2_resource_release(resource);
    s2_vpk_close(vpk);
    return 0;
}
