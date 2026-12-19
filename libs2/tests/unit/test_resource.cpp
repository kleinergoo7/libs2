#include <doctest.h>
#include <libs2/s2_kv3.h>
#include <libs2/s2_resource.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

void append_u16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
}

void append_u32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}

void append_u64(std::vector<uint8_t>& out, uint64_t v)
{
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}

const char* kTextKv3 = "{ answer = 42 }";

// A minimal resource with a DATA block holding text KV3 and a RERL block
// holding one external reference.
std::vector<uint8_t> make_resource()
{
    // Block data starts after the 16 byte header + 2 * 12 byte directory.
    const uint32_t data_start = 16 + 2 * 12;
    const uint32_t rer_entry = data_start;
    // RERL: offset=8 (entries right after the 8 byte header), count=1,
    // entry: id, string offset, padding, then the string.
    const std::string rer_name = "materials/referenced.vmat_c";
    std::vector<uint8_t> rer;
    append_u32(rer, 8);
    append_u32(rer, 1);
    append_u64(rer, 0x1122334455667788ull);
    append_u32(rer, 8); // string starts 8 bytes after this field
    append_u32(rer, 0);
    rer.insert(rer.end(), rer_name.begin(), rer_name.end());
    rer.push_back(0);
    while (rer.size() % 4 != 0) {
        rer.push_back(0);
    }

    const uint32_t data_entry = rer_entry + static_cast<uint32_t>(rer.size());
    const size_t text_size = std::strlen(kTextKv3) + 1;

    std::vector<uint8_t> out;
    append_u32(out, 0); // declared size, patched below
    append_u16(out, 12);
    append_u16(out, 1);
    append_u32(out, 8);
    append_u32(out, 2);

    // Block 0: RERL.
    append_u32(out, S2_BLOCK_RERL);
    append_u32(out, rer_entry - (16 + 4));
    append_u32(out, static_cast<uint32_t>(rer.size()));
    // Block 1: DATA.
    append_u32(out, S2_BLOCK_DATA);
    append_u32(out, data_entry - (28 + 4));
    append_u32(out, static_cast<uint32_t>(text_size));

    out.insert(out.end(), rer.begin(), rer.end());
    out.insert(out.end(), kTextKv3, kTextKv3 + text_size);

    const uint32_t total = static_cast<uint32_t>(out.size());
    std::memcpy(out.data(), &total, 4);
    return out;
}

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct Kv3Handle {
    s2_kv3* document = nullptr;
    ~Kv3Handle() { s2_kv3_free(document); }
};

} // namespace

TEST_CASE("resource container exposes blocks and external references")
{
    const std::vector<uint8_t> bytes = make_resource();
    ResourceHandle handle;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), "synthetic.vmdl_c", &handle.resource,
                                    &error) == S2_OK);

    CHECK(s2_resource_header_version(handle.resource) == 12);
    CHECK(s2_resource_file_version(handle.resource) == 1);
    CHECK(s2_resource_declared_size(handle.resource) == bytes.size());
    CHECK(s2_resource_data_size(handle.resource) == bytes.size());
    CHECK(s2_resource_block_count(handle.resource) == 2);

    s2_block_view block{};
    REQUIRE(s2_resource_find_block(handle.resource, S2_BLOCK_DATA, &block, &error) == S2_OK);
    CHECK(block.type == S2_BLOCK_DATA);

    REQUIRE(s2_resource_external_ref_count(handle.resource) == 1);
    s2_external_ref reference{};
    REQUIRE(s2_resource_external_ref_at(handle.resource, 0, &reference, &error) == S2_OK);
    CHECK(reference.id == 0x1122334455667788ull);
    CHECK(std::string(reference.name) == "materials/referenced.vmat_c");

    Kv3Handle kv3;
    REQUIRE(s2_resource_data_kv3(handle.resource, &kv3.document, &error) == S2_OK);
    s2_kv3_value root{};
    REQUIRE(s2_kv3_root(kv3.document, &root, &error) == S2_OK);
    s2_kv3_value answer{};
    REQUIRE(s2_kv3_object_get(kv3.document, root, "answer", &answer, &error) == S2_OK);
    CHECK(answer.uint_value == 42);
}

TEST_CASE("resource container rejects malformed input")
{
    s2_error error{};
    ResourceHandle handle;

    SUBCASE("empty")
    {
        CHECK(s2_resource_from_memory(nullptr, 0, nullptr, &handle.resource, &error) ==
              S2_ERR_INVALID_ARGUMENT);
    }

    SUBCASE("too small")
    {
        const uint8_t small[8] = {};
        CHECK(s2_resource_from_memory(small, sizeof(small), nullptr, &handle.resource, &error) ==
              S2_ERR_PARSE);
    }

    SUBCASE("bad header version")
    {
        std::vector<uint8_t> bytes = make_resource();
        bytes[4] = 99;
        CHECK(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &handle.resource, &error) ==
              S2_ERR_UNSUPPORTED);
    }

    SUBCASE("block outside the file")
    {
        std::vector<uint8_t> bytes = make_resource();
        // First block's relative offset.
        uint32_t huge = 0xFFFFFFF0u;
        std::memcpy(bytes.data() + 16 + 4, &huge, 4);
        CHECK(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &handle.resource, &error) ==
              S2_ERR_PARSE);
    }

    SUBCASE("absurd block count")
    {
        std::vector<uint8_t> bytes = make_resource();
        const uint32_t huge = 0xFFFFFFFFu;
        std::memcpy(bytes.data() + 12, &huge, 4);
        CHECK(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &handle.resource, &error) ==
              S2_ERR_PARSE);
    }

    SUBCASE("declared size larger than input")
    {
        std::vector<uint8_t> bytes = make_resource();
        const uint32_t huge = 0xFFFFFFF0u;
        std::memcpy(bytes.data(), &huge, 4);
        CHECK(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &handle.resource, &error) ==
              S2_ERR_PARSE);
    }
}
