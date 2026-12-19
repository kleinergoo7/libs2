#include <doctest.h>
#include <libs2/s2_kv3.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

std::string text_of(s2_kv3_value value)
{
    if (value.string == nullptr) {
        return {};
    }
    return std::string(value.string, value.string_length);
}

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

// Builds an uncompressed binary KV3 v5 document:
//   { hello = "world", n = 42 }
std::vector<uint8_t> make_binary_kv3()
{
    // String table: 0 = "hello", 1 = "world", 2 = "n"
    const std::string strings = std::string("hello\0world\0n\0", 14);

    // Buffer 1: string lane + count of strings in the 4-byte lane.
    std::vector<uint8_t> buffer1(strings.begin(), strings.end()); // countBytes1 = 14
    buffer1.resize(16, 0);                                         // align 4
    append_u32(buffer1, 3);                                       // countStrings

    // Buffer 2.
    std::vector<uint8_t> buffer2;
    append_u32(buffer2, 2); // object length (root has two members)
    // 4-byte lane: key0, value0(string id), key1, value1(int)
    append_u32(buffer2, 0);  // "hello"
    append_u32(buffer2, 1);  // "world"
    append_u32(buffer2, 2);  // "n"
    append_u32(buffer2, 42); // 42
    buffer2.push_back(9);  // root OBJECT
    buffer2.push_back(6);  // member 1 STRING
    buffer2.push_back(11); // member 2 INT32
    append_u32(buffer2, 0xFFEEDD00u);

    std::vector<uint8_t> out;
    append_u32(out, 0x4B563305u);
    out.resize(out.size() + 16, 0); // format GUID
    append_u32(out, 0);             // no compression
    append_u16(out, 0);             // dictionary id
    append_u16(out, 0);             // frame size
    append_u32(out, 14);            // countBytes1
    append_u32(out, 1);             // countBytes4
    append_u32(out, 0);             // countBytes8
    append_u32(out, 3);             // countTypes
    append_u16(out, 0);             // countObjects
    append_u16(out, 0);             // countArrays
    append_u32(out, 55);            // sizeUncompressedTotal
    append_u32(out, 55);            // sizeCompressedTotal
    append_u32(out, 0);             // countBlocks
    append_u32(out, 0);             // sizeBinaryBlobs
    append_u32(out, 0);             // countBytes2
    append_u32(out, 0);             // sizeBlockCompressedSizes
    append_u32(out, static_cast<uint32_t>(buffer1.size())); // sizeUncompressedBuffer1
    append_u32(out, static_cast<uint32_t>(buffer1.size())); // sizeCompressedBuffer1
    append_u32(out, static_cast<uint32_t>(buffer2.size())); // sizeUncompressedBuffer2
    append_u32(out, static_cast<uint32_t>(buffer2.size())); // sizeCompressedBuffer2
    append_u32(out, 0);            // countBytes1 buffer2
    append_u32(out, 0);            // countBytes2 buffer2
    append_u32(out, 4);            // countBytes4 buffer2
    append_u32(out, 0);            // countBytes8 buffer2
    append_u32(out, 2);            // countNodes (hint)
    append_u32(out, 1);            // countObjects buffer2
    append_u32(out, 0);            // countArrays (hint)
    append_u32(out, 0);            // countArrayElements (hint)

    out.insert(out.end(), buffer1.begin(), buffer1.end());
    out.insert(out.end(), buffer2.begin(), buffer2.end());
    return out;
}

struct Kv3Handle {
    s2_kv3* document = nullptr;
    ~Kv3Handle() { s2_kv3_free(document); }
};

} // namespace

TEST_CASE("KV3 text parses objects, arrays and values")
{
    const std::string text = R"KV3(
        <!-- kv3 encoding:text:version{e21c7f3c-8a33-41c5-9977-a76d3a32a06d} format:generic:version{3151320d-9c1f-4d3b-9d38-74a0f2b4e0e6} -->
        {
            // a comment
            name = "hello\nworld"
            count = 3
            negative = -7
            scale = 1.5
            enabled = true
            missing = null
            list = [1, 2, 3,]
            nested = { resource_ref = resource:"materials/foo.vmat_c" }
        }
    )KV3";

    Kv3Handle handle;
    s2_error error{};
    REQUIRE(s2_kv3_parse_text(text.c_str(), text.size(), &handle.document, &error) == S2_OK);

    s2_kv3_value root{};
    REQUIRE(s2_kv3_root(handle.document, &root, &error) == S2_OK);
    CHECK(root.type == S2_KV3_OBJECT);

    s2_kv3_value value{};
    REQUIRE(s2_kv3_object_get(handle.document, root, "name", &value, &error) == S2_OK);
    CHECK(value.type == S2_KV3_STRING);
    CHECK(text_of(value) == "hello\nworld");

    REQUIRE(s2_kv3_object_get(handle.document, root, "count", &value, &error) == S2_OK);
    CHECK(value.type == S2_KV3_UINT);
    CHECK(value.uint_value == 3);

    REQUIRE(s2_kv3_object_get(handle.document, root, "negative", &value, &error) == S2_OK);
    CHECK(value.type == S2_KV3_INT);
    CHECK(value.int_value == -7);

    REQUIRE(s2_kv3_object_get(handle.document, root, "scale", &value, &error) == S2_OK);
    CHECK(value.type == S2_KV3_DOUBLE);
    CHECK(value.double_value == doctest::Approx(1.5));

    REQUIRE(s2_kv3_object_get(handle.document, root, "enabled", &value, &error) == S2_OK);
    CHECK(value.type == S2_KV3_BOOL);
    CHECK(value.int_value == 1);

    REQUIRE(s2_kv3_object_get(handle.document, root, "missing", &value, &error) == S2_OK);
    CHECK(value.type == S2_KV3_NULL);

    REQUIRE(s2_kv3_object_get(handle.document, root, "list", &value, &error) == S2_OK);
    REQUIRE(value.type == S2_KV3_ARRAY);
    CHECK(value.size == 3);
    s2_kv3_value element{};
    REQUIRE(s2_kv3_array_at(handle.document, value, 1, &element, &error) == S2_OK);
    CHECK(element.uint_value == 2);

    REQUIRE(s2_kv3_object_get(handle.document, root, "nested", &value, &error) == S2_OK);
    s2_kv3_value reference{};
    REQUIRE(s2_kv3_object_get(handle.document, value, "resource_ref", &reference, &error) == S2_OK);
    CHECK(reference.type == S2_KV3_STRING);
    CHECK(reference.flag == S2_KV3_FLAG_RESOURCE);
    CHECK(text_of(reference) == "materials/foo.vmat_c");
}

TEST_CASE("KV3 text supports binary blobs and multiline strings")
{
    const std::string text = "{ blob = #[de ad be ef] multi = \"\"\"\nline1\nline2\n\"\"\" }";
    Kv3Handle handle;
    s2_error error{};
    REQUIRE(s2_kv3_parse_text(text.c_str(), text.size(), &handle.document, &error) == S2_OK);

    s2_kv3_value root{};
    REQUIRE(s2_kv3_root(handle.document, &root, &error) == S2_OK);

    s2_kv3_value blob{};
    REQUIRE(s2_kv3_object_get(handle.document, root, "blob", &blob, &error) == S2_OK);
    CHECK(blob.type == S2_KV3_BLOB);
    const uint8_t* bytes = nullptr;
    size_t size = 0;
    REQUIRE(s2_kv3_blob_data(handle.document, blob, &bytes, &size, &error) == S2_OK);
    REQUIRE(size == 4);
    CHECK(bytes[0] == 0xDE);
    CHECK(bytes[3] == 0xEF);

    s2_kv3_value multiline{};
    REQUIRE(s2_kv3_object_get(handle.document, root, "multi", &multiline, &error) == S2_OK);
    CHECK(text_of(multiline) == "line1\nline2\n");
}

TEST_CASE("KV3 text rejects malformed documents")
{
    s2_error error{};
    Kv3Handle handle;

    const char* cases[] = {
        "{ a = }",
        "{ a = unquoted }",
        "{ a = [1 2] }",
        "{ a = \"unterminated }",
        "{ a = 1 } trailing",
        "{ a = 1 ",
        "/* unterminated",
    };

    for (const char* text : cases) {
        CAPTURE(text);
        CHECK(s2_kv3_parse_text(text, std::strlen(text), &handle.document, &error) != S2_OK);
        CHECK(handle.document == nullptr);
        CHECK(error.code != S2_OK);
    }
}

TEST_CASE("KV3 binary v5 parses primitives, strings and objects")
{
    const std::vector<uint8_t> data = make_binary_kv3();
    Kv3Handle handle;
    s2_error error{};
    REQUIRE(s2_kv3_parse_binary(data.data(), data.size(), &handle.document, &error) == S2_OK);

    s2_kv3_value root{};
    REQUIRE(s2_kv3_root(handle.document, &root, &error) == S2_OK);
    CHECK(root.type == S2_KV3_OBJECT);
    CHECK(root.size == 2);

    s2_kv3_value value{};
    REQUIRE(s2_kv3_object_get(handle.document, root, "hello", &value, &error) == S2_OK);
    CHECK(value.type == S2_KV3_STRING);
    CHECK(text_of(value) == "world");

    REQUIRE(s2_kv3_object_get(handle.document, root, "n", &value, &error) == S2_OK);
    CHECK(value.type == S2_KV3_INT);
    CHECK(value.int_value == 42);

    const char* key = nullptr;
    REQUIRE(s2_kv3_object_at(handle.document, root, 0, &key, &value, &error) == S2_OK);
    REQUIRE(key != nullptr);
    CHECK(std::string(key) == "hello");
}

TEST_CASE("KV3 binary rejects malformed documents")
{
    s2_error error{};
    Kv3Handle handle;

    SUBCASE("empty")
    {
        CHECK(s2_kv3_parse_binary(nullptr, 0, &handle.document, &error) == S2_ERR_INVALID_ARGUMENT);
    }

    SUBCASE("bad magic")
    {
        const uint8_t data[] = {1, 2, 3, 4, 5, 6, 7, 8};
        CHECK(s2_kv3_parse_binary(data, sizeof(data), &handle.document, &error) == S2_ERR_PARSE);
    }

    SUBCASE("truncated")
    {
        std::vector<uint8_t> data = make_binary_kv3();
        data.resize(40);
        CHECK(s2_kv3_parse_binary(data.data(), data.size(), &handle.document, &error) != S2_OK);
    }

    SUBCASE("corrupted trailer")
    {
        std::vector<uint8_t> data = make_binary_kv3();
        data[data.size() - 1] = 0x00;
        CHECK(s2_kv3_parse_binary(data.data(), data.size(), &handle.document, &error) != S2_OK);
    }

    SUBCASE("absurd buffer size")
    {
        std::vector<uint8_t> data = make_binary_kv3();
        // sizeUncompressedBuffer1 lives at header offset 72.
        const uint32_t huge = 0xFFFFFFFFu;
        std::memcpy(data.data() + 72, &huge, 4);
        CHECK(s2_kv3_parse_binary(data.data(), data.size(), &handle.document, &error) != S2_OK);
    }
}
