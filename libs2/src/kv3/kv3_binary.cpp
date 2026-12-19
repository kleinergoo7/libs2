// SPDX-License-Identifier: MIT
// Binary KV3 reader. The on-disk layout follows ValveResourceFormat's
// BinaryKV3 implementation (MIT, ValveResourceFormat contributors).
#include "kv3_internal.h"

#include "core/core_internal.h"

#include <cstring>
#include <limits>
#include <span>

#include <lz4.h>
#include <zstd.h>

namespace s2::kv3 {

namespace {

constexpr uint32_t kMagicPrefix = 0x4B563300u;
constexpr uint32_t kLegacyMagic = 0x03564B56u;
constexpr uint32_t kTrailer = 0xFFEEDD00u;
constexpr size_t kMaxBufferSize = 256ull * 1024 * 1024;

enum NodeType : uint8_t {
    N_NULL = 1,
    N_BOOLEAN = 2,
    N_INT64 = 3,
    N_UINT64 = 4,
    N_DOUBLE = 5,
    N_STRING = 6,
    N_BINARY_BLOB = 7,
    N_ARRAY = 8,
    N_OBJECT = 9,
    N_ARRAY_TYPED = 10,
    N_INT32 = 11,
    N_UINT32 = 12,
    N_BOOLEAN_TRUE = 13,
    N_BOOLEAN_FALSE = 14,
    N_INT64_ZERO = 15,
    N_INT64_ONE = 16,
    N_DOUBLE_ZERO = 17,
    N_DOUBLE_ONE = 18,
    N_FLOAT = 19,
    N_INT16 = 20,
    N_UINT16 = 21,
    N_INT8 = 22,
    N_UINT8 = 23,
    N_ARRAY_TYPE_BYTE_LENGTH = 24,
    N_ARRAY_TYPE_AUXILIARY_BUFFER = 25,
    N_UINT32_ZERO = 26,
    N_UINT32_ONE = 27,
};

class Reader {
public:
    Reader(const uint8_t* data, size_t size)
        : data_(data), size_(size)
    {
    }

    [[nodiscard]] size_t remaining() const { return size_ - position_; }

    std::span<const uint8_t> take(size_t count)
    {
        if (count > remaining()) {
            fail_parse("binary KV3 is truncated");
        }
        const std::span<const uint8_t> result(data_ + position_, count);
        position_ += count;
        return result;
    }

    void skip(size_t count) { (void)take(count); }

    uint32_t read_u32()
    {
        const auto bytes = take(4);
        uint32_t value = 0;
        std::memcpy(&value, bytes.data(), 4);
        return value;
    }

    uint16_t read_u16()
    {
        const auto bytes = take(2);
        uint16_t value = 0;
        std::memcpy(&value, bytes.data(), 2);
        return value;
    }

    int32_t read_i32() { return static_cast<int32_t>(read_u32()); }

private:
    const uint8_t* data_;
    size_t size_;
    size_t position_ = 0;
};

struct LaneCursor {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t position = 0;

    [[nodiscard]] size_t remaining() const { return size - position; }

    const uint8_t* take(size_t count)
    {
        if (count > remaining()) {
            fail_parse("binary KV3 lane is exhausted");
        }
        const uint8_t* result = data + position;
        position += count;
        return result;
    }

    template <typename T>
    T read()
    {
        static_assert(std::is_trivially_copyable_v<T>);
        const uint8_t* bytes = take(sizeof(T));
        T value{};
        std::memcpy(&value, bytes, sizeof(T));
        return value;
    }
};

struct Lanes {
    LaneCursor bytes1;
    LaneCursor bytes2;
    LaneCursor bytes4;
    LaneCursor bytes8;
};

struct Context {
    int version = 5;
    std::vector<std::string> strings;
    Lanes buffer;
    Lanes auxiliary;
    const uint8_t* types = nullptr;
    size_t types_size = 0;
    size_t types_position = 0;
    LaneCursor object_lengths;
    std::vector<std::vector<uint8_t>> blobs;
    size_t next_blob = 0;
};

size_t align_up(size_t value, size_t alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

std::vector<uint8_t> read_buffer_data(Reader& reader, uint32_t compression, size_t uncompressed_size,
                                     size_t compressed_size)
{
    if (uncompressed_size > kMaxBufferSize) {
        fail(S2_ERR_UNSUPPORTED, "binary KV3 buffer is too large");
    }
    std::vector<uint8_t> output(uncompressed_size);

    switch (compression) {
    case 0: {
        const auto input = reader.take(uncompressed_size);
        std::memcpy(output.data(), input.data(), uncompressed_size);
        break;
    }
    case 1: {
        const auto input = reader.take(compressed_size);
        const int written = LZ4_decompress_safe(reinterpret_cast<const char*>(input.data()),
                                               reinterpret_cast<char*>(output.data()),
                                               static_cast<int>(compressed_size),
                                               static_cast<int>(uncompressed_size));
        if (written < 0 || static_cast<size_t>(written) != uncompressed_size) {
            fail_parse("failed to decompress LZ4 binary KV3 buffer");
        }
        break;
    }
    case 2: {
        const auto input = reader.take(compressed_size);
        const size_t written = ZSTD_decompress(output.data(), output.size(), input.data(), input.size());
        if (ZSTD_isError(written) || written != uncompressed_size) {
            fail_parse("failed to decompress Zstd binary KV3 buffer");
        }
        break;
    }
    default:
        fail(S2_ERR_UNSUPPORTED, "unsupported binary KV3 compression method " + std::to_string(compression));
    }
    return output;
}

// Slices the lanes out of a buffer. Returns the offset after the lanes.
size_t setup_lanes(const std::vector<uint8_t>& buffer, int count1, int count2, int count4, int count8,
                   bool always_align8, Lanes& lanes)
{
    size_t offset = 0;
    auto slice = [&](size_t count) -> LaneCursor {
        if (count > buffer.size() - offset) {
            fail_parse("binary KV3 buffer is smaller than its header claims");
        }
        LaneCursor cursor{buffer.data() + offset, count, 0};
        offset += count;
        return cursor;
    };

    lanes.bytes1 = slice(static_cast<size_t>(count1));
    if (count2 > 0) {
        offset = align_up(offset, 2);
    }
    lanes.bytes2 = slice(static_cast<size_t>(count2) * 2);
    if (count4 > 0) {
        offset = align_up(offset, 4);
    }
    lanes.bytes4 = slice(static_cast<size_t>(count4) * 4);
    if (count8 > 0 || always_align8) {
        offset = align_up(offset, 8);
    }
    lanes.bytes8 = slice(static_cast<size_t>(count8) * 8);
    return offset;
}

// Reads NUL terminated UTF-8 strings, advancing `bytes`.
void read_strings(LaneCursor& bytes, std::vector<std::string>& strings, int32_t count)
{
    if (count < 0) {
        fail_parse("negative binary KV3 string count");
    }
    if (static_cast<size_t>(count) > bytes.remaining()) {
        fail_parse("binary KV3 string count exceeds its string data");
    }
    strings.reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        const size_t start = bytes.position;
        bool terminated = false;
        while (bytes.remaining() > 0) {
            if (*bytes.take(1) == 0) {
                terminated = true;
                break;
            }
        }
        if (!terminated) {
            fail_parse("unterminated string in binary KV3");
        }
        const size_t end = bytes.position - 1;
        strings.emplace_back(reinterpret_cast<const char*>(bytes.data + start), end - start);
    }
}

uint8_t read_type_byte(Context& context)
{
    if (context.types_position >= context.types_size) {
        fail_parse("binary KV3 type data is exhausted");
    }
    return context.types[context.types_position++];
}

uint32_t convert_legacy_flags(uint8_t flags)
{
    if ((flags & 0x80) != 0) {
        fail_parse("unexpected legacy binary KV3 flag");
    }
    if ((flags & 1) != 0) {
        return 1; // resource
    }
    if ((flags & 2) != 0) {
        return 2; // resource name
    }
    if ((flags & 8) != 0) {
        return 3; // panorama
    }
    return 0;
}

std::pair<uint8_t, uint32_t> read_type(Context& context)
{
    uint8_t databyte = read_type_byte(context);
    uint32_t flag = 0;

    if (context.version >= 3) {
        if ((databyte & 0x80) != 0) {
            flag = read_type_byte(context);
            if (flag == 0) {
                fail_parse("invalid binary KV3 flag");
            }
        }
        if ((databyte & 0x40) != 0) {
            (void)read_type_byte(context);
        }
        databyte &= 0x3F;
    } else {
        if ((databyte & 0x80) != 0) {
            flag = convert_legacy_flags(read_type_byte(context));
        }
        databyte &= 0x7F;
    }
    return {databyte, flag};
}

const std::string& string_at(const Context& context, int32_t id)
{
    static const std::string empty;
    if (id < 0 || static_cast<size_t>(id) >= context.strings.size()) {
        return empty;
    }
    return context.strings[static_cast<size_t>(id)];
}

Value read_value(Context& context, uint8_t datatype, Lanes& lane);

Value read_value_flagged(Context& context, uint8_t datatype, uint32_t flag, Lanes& lane)
{
    Value value = read_value(context, datatype, lane);
    if (flag != 0) {
        value.flag = flag;
    }
    return value;
}

// Parses the next (type, value) pair inside an array or object.
void parse_member(Context& context, Value& parent)
{
    const auto [datatype, flag] = read_type(context);

    if (parent.type == Type::Array) {
        parent.array.push_back(read_value_flagged(context, datatype, flag, context.buffer));
        return;
    }

    const int32_t name_id = context.buffer.bytes4.read<int32_t>();
    parent.set_member(string_at(context, name_id),
                      read_value_flagged(context, datatype, flag, context.buffer));
}

Value read_value(Context& context, uint8_t datatype, Lanes& lane)
{
    switch (datatype) {
    case N_NULL:
        return Value::make_null();
    case N_BOOLEAN_TRUE:
        return Value::make_bool(true);
    case N_BOOLEAN_FALSE:
        return Value::make_bool(false);
    case N_INT64_ZERO:
        return Value::make_int(0);
    case N_INT64_ONE:
        return Value::make_int(1);
    case N_DOUBLE_ZERO:
        return Value::make_double(0.0);
    case N_DOUBLE_ONE:
        return Value::make_double(1.0);
    case N_UINT32_ZERO:
        return Value::make_uint(0);
    case N_UINT32_ONE:
        return Value::make_uint(1);

    case N_BOOLEAN:
        return Value::make_bool(lane.bytes1.read<uint8_t>() != 0);
    case N_INT8:
        return Value::make_int(lane.bytes1.read<int8_t>());
    case N_UINT8:
        return Value::make_uint(lane.bytes1.read<uint8_t>());
    case N_INT16:
        return Value::make_int(lane.bytes2.read<int16_t>());
    case N_UINT16:
        return Value::make_uint(lane.bytes2.read<uint16_t>());
    case N_INT32:
        return Value::make_int(lane.bytes4.read<int32_t>());
    case N_UINT32:
        return Value::make_uint(lane.bytes4.read<uint32_t>());
    case N_FLOAT:
        return Value::make_double(lane.bytes4.read<float>());
    case N_INT64:
        return Value::make_int(lane.bytes8.read<int64_t>());
    case N_UINT64:
        return Value::make_uint(lane.bytes8.read<uint64_t>());
    case N_DOUBLE:
        return Value::make_double(lane.bytes8.read<double>());

    case N_STRING:
        return Value::make_string(string_at(context, context.buffer.bytes4.read<int32_t>()));

    case N_BINARY_BLOB: {
        if (context.version < 2) {
            const int32_t length = context.buffer.bytes4.read<int32_t>();
            if (length < 0) {
                fail_parse("negative binary KV3 blob length");
            }
            std::vector<uint8_t> blob(static_cast<size_t>(length));
            for (int32_t i = 0; i < length; ++i) {
                blob[static_cast<size_t>(i)] = context.buffer.bytes1.read<uint8_t>();
            }
            return Value::make_blob(std::move(blob));
        }
        if (context.next_blob >= context.blobs.size()) {
            fail_parse("binary KV3 references a missing binary blob");
        }
        return Value::make_blob(context.blobs[context.next_blob++]);
    }

    case N_ARRAY: {
        const int32_t length = context.buffer.bytes4.read<int32_t>();
        if (length < 0) {
            fail_parse("negative binary KV3 array length");
        }
        Value array = Value::make_array();
        for (int32_t i = 0; i < length; ++i) {
            parse_member(context, array);
        }
        return array;
    }

    case N_OBJECT: {
        const int32_t length =
            context.version >= 5 ? context.object_lengths.read<int32_t>()
                                 : context.buffer.bytes4.read<int32_t>();
        if (length < 0) {
            fail_parse("negative binary KV3 object length");
        }
        Value object = Value::make_object();
        for (int32_t i = 0; i < length; ++i) {
            parse_member(context, object);
        }
        return object;
    }

    case N_ARRAY_TYPED:
    case N_ARRAY_TYPE_BYTE_LENGTH:
    case N_ARRAY_TYPE_AUXILIARY_BUFFER: {
        const int32_t length = datatype == N_ARRAY_TYPED
                                   ? context.buffer.bytes4.read<int32_t>()
                                   : static_cast<int32_t>(context.buffer.bytes1.read<uint8_t>());
        if (length < 0) {
            fail_parse("negative binary KV3 typed array length");
        }
        const auto [subtype, subflag] = read_type(context);
        Lanes& element_lane =
            datatype == N_ARRAY_TYPE_AUXILIARY_BUFFER ? context.auxiliary : context.buffer;
        Value array = Value::make_array();
        for (int32_t i = 0; i < length; ++i) {
            array.array.push_back(read_value_flagged(context, subtype, subflag, element_lane));
        }
        return array;
    }

    default:
        fail_parse("unknown binary KV3 node type " + std::to_string(datatype));
    }
}

} // namespace

Value parse_binary(const uint8_t* data, size_t size)
{
    Reader reader(data, size);

    const uint32_t magic = reader.read_u32();
    if (magic == kLegacyMagic) {
        fail(S2_ERR_UNSUPPORTED, "legacy binary KV3 version 0 is not supported");
    }
    if ((magic & 0xFFFFFF00u) != kMagicPrefix) {
        fail_parse("not a binary KV3 document");
    }
    const int version = static_cast<int>(magic & 0xFF);
    if (version < 1 || version > 5) {
        fail(S2_ERR_UNSUPPORTED, "unsupported binary KV3 version " + std::to_string(version));
    }

    reader.skip(16); // format GUID
    const uint32_t compression = reader.read_u32();
    const uint16_t dictionary_id = reader.read_u16();
    if (dictionary_id != 0) {
        fail(S2_ERR_UNSUPPORTED, "binary KV3 compression dictionaries are not supported");
    }
    const uint16_t compression_frame_size = reader.read_u16();
    const int32_t count_bytes1 = reader.read_i32();
    const int32_t count_bytes4 = reader.read_i32();
    const int32_t count_bytes8 = reader.read_i32();
    const int32_t count_types = reader.read_i32();
    (void)reader.read_u16(); // count objects (hint)
    (void)reader.read_u16(); // count arrays (hint)
    const int32_t size_uncompressed_total = reader.read_i32();
    const int32_t size_compressed_total = reader.read_i32();
    const int32_t count_blocks = reader.read_i32();
    const int32_t size_binary_blobs = reader.read_i32();
    int32_t count_bytes2 = 0;
    int32_t size_block_compressed_sizes = 0;
    if (version >= 4) {
        count_bytes2 = reader.read_i32();
        size_block_compressed_sizes = reader.read_i32();
    }

    int32_t size_uncompressed1 = 0;
    int32_t size_compressed1 = 0;
    int32_t size_uncompressed2 = 0;
    int32_t size_compressed2 = 0;
    int32_t count_bytes1_b2 = 0;
    int32_t count_bytes2_b2 = 0;
    int32_t count_bytes4_b2 = 0;
    int32_t count_bytes8_b2 = 0;
    int32_t count_objects_b2 = 0;

    if (version >= 5) {
        size_uncompressed1 = reader.read_i32();
        size_compressed1 = reader.read_i32();
        size_uncompressed2 = reader.read_i32();
        size_compressed2 = reader.read_i32();
        count_bytes1_b2 = reader.read_i32();
        count_bytes2_b2 = reader.read_i32();
        count_bytes4_b2 = reader.read_i32();
        count_bytes8_b2 = reader.read_i32();
        (void)reader.read_i32(); // count nodes (hint)
        count_objects_b2 = reader.read_i32();
        (void)reader.read_i32(); // count arrays (hint)
        (void)reader.read_i32(); // count array elements (hint)
    } else {
        // Before version 5 there is a single buffer.
        size_uncompressed1 = size_uncompressed_total;
        size_compressed1 = size_compressed_total;
    }

    if (count_bytes1 < 0 || count_bytes4 < 0 || count_bytes8 < 0 || count_types < 0 ||
        count_bytes2 < 0 || size_block_compressed_sizes < 0 || size_uncompressed1 < 0 ||
        size_compressed1 < 0 || size_uncompressed2 < 0 || size_compressed2 < 0 ||
        count_bytes1_b2 < 0 || count_bytes2_b2 < 0 || count_bytes4_b2 < 0 || count_bytes8_b2 < 0 ||
        count_objects_b2 < 0 || count_blocks < 0 || size_binary_blobs < 0) {
        fail_parse("binary KV3 header contains negative sizes");
    }
    if (count_blocks > 0 && version < 2) {
        fail(S2_ERR_UNSUPPORTED, "binary KV3 blobs require version 2 or newer");
    }

    // Before version 5, Zstd stores the buffer and blobs as one frame
    // pair: decompressing yields the buffer followed by the blob bytes.
    const bool legacy_zstd_blobs = version < 5 && compression == 2 && count_blocks > 0;
    std::vector<uint8_t> buffer1;
    std::vector<uint8_t> legacy_blob_tail;
    if (legacy_zstd_blobs) {
        std::vector<uint8_t> full = read_buffer_data(
            reader, compression,
            static_cast<size_t>(size_uncompressed_total) + static_cast<size_t>(size_binary_blobs),
            static_cast<size_t>(size_compressed_total));
        if (full.size() < static_cast<size_t>(size_uncompressed_total)) {
            fail_parse("legacy binary KV3 buffer is truncated");
        }
        buffer1.assign(full.begin(), full.begin() + size_uncompressed_total);
        legacy_blob_tail.assign(full.begin() + size_uncompressed_total, full.end());
    } else {
        buffer1 = read_buffer_data(reader, compression, static_cast<size_t>(size_uncompressed1),
                                   static_cast<size_t>(size_compressed1));
    }

    std::vector<int32_t> blob_lengths;
    const uint8_t* frame_sizes = nullptr;
    size_t frame_sizes_size = 0;
    const auto read_blob_lengths = [&](const uint8_t* table) {
        blob_lengths.clear();
        blob_lengths.reserve(static_cast<size_t>(count_blocks));
        for (int32_t i = 0; i < count_blocks; ++i) {
            int32_t length = 0;
            std::memcpy(&length, table + static_cast<size_t>(i) * 4, 4);
            blob_lengths.push_back(length);
        }
    };

    Context context;
    context.version = version;

    // Must outlive the value reads below: the lane cursors point into it.
    std::vector<uint8_t> buffer2;

    if (version >= 5) {
        buffer2 = read_buffer_data(reader, compression, static_cast<size_t>(size_uncompressed2),
                                   static_cast<size_t>(size_compressed2));

        // Buffer 1: byte lanes and the string table.
        const size_t offset = setup_lanes(buffer1, count_bytes1, count_bytes2, count_bytes4, count_bytes8,
                                         false, context.auxiliary);
        if (offset != buffer1.size()) {
            fail_parse("binary KV3 buffer 1 has trailing bytes");
        }
        const int32_t string_count = context.auxiliary.bytes4.read<int32_t>();
        read_strings(context.auxiliary.bytes1, context.strings, string_count);

        // Buffer 2: object lengths, value lanes, type descriptors.
        size_t offset2 = 0;
        auto slice2 = [&](size_t count) -> LaneCursor {
            if (count > buffer2.size() - offset2) {
                fail_parse("binary KV3 buffer 2 is smaller than its header claims");
            }
            LaneCursor cursor{buffer2.data() + offset2, count, 0};
            offset2 += count;
            return cursor;
        };
        context.object_lengths = slice2(static_cast<size_t>(count_objects_b2) * 4);
        context.buffer.bytes1 = slice2(static_cast<size_t>(count_bytes1_b2));
        if (count_bytes2_b2 > 0) {
            offset2 = align_up(offset2, 2);
        }
        context.buffer.bytes2 = slice2(static_cast<size_t>(count_bytes2_b2) * 2);
        if (count_bytes4_b2 > 0) {
            offset2 = align_up(offset2, 4);
        }
        context.buffer.bytes4 = slice2(static_cast<size_t>(count_bytes4_b2) * 4);
        if (count_bytes8_b2 > 0) {
            offset2 = align_up(offset2, 8);
        }
        context.buffer.bytes8 = slice2(static_cast<size_t>(count_bytes8_b2) * 8);

        context.types = buffer2.data() + offset2;
        context.types_size = static_cast<size_t>(count_types);
        if (offset2 + context.types_size + 4 + static_cast<size_t>(size_block_compressed_sizes) >
            buffer2.size()) {
            fail_parse("binary KV3 buffer 2 is missing its types or trailer");
        }
        offset2 += context.types_size;
        if (count_blocks > 0) {
            const size_t table_bytes = static_cast<size_t>(count_blocks) * 4 + 4;
            if (offset2 + table_bytes + static_cast<size_t>(size_block_compressed_sizes) >
                buffer2.size()) {
                fail_parse("binary KV3 buffer 2 is missing its blob table");
            }
            read_blob_lengths(buffer2.data() + offset2);
            uint32_t trailer = 0;
            std::memcpy(&trailer, buffer2.data() + offset2 + static_cast<size_t>(count_blocks) * 4, 4);
            if (trailer != kTrailer) {
                fail_parse("binary KV3 blob table has an invalid trailer");
            }
            offset2 += table_bytes;
            frame_sizes = buffer2.data() + offset2;
            frame_sizes_size = buffer2.size() - offset2;
            if (frame_sizes_size != static_cast<size_t>(size_block_compressed_sizes)) {
                fail_parse("binary KV3 frame size table does not match its header");
            }
        } else {
            uint32_t trailer = 0;
            std::memcpy(&trailer, buffer2.data() + offset2, 4);
            if (trailer != kTrailer) {
                fail_parse("binary KV3 buffer 2 has an invalid trailer");
            }
            offset2 += 4;
            if (offset2 + static_cast<size_t>(size_block_compressed_sizes) != buffer2.size()) {
                fail_parse("binary KV3 buffer 2 has trailing bytes");
            }
        }
    } else {
        // Single buffer: lanes, strings, types, trailer.
        const size_t lanes_end = setup_lanes(buffer1, count_bytes1, count_bytes2, count_bytes4,
                                            count_bytes8, true, context.buffer);
        const size_t strings_start = lanes_end;
        if (strings_start > buffer1.size()) {
            fail_parse("binary KV3 buffer is smaller than its lanes");
        }
        if (count_bytes4 < 1) {
            fail_parse("binary KV3 has no string count");
        }
        // The first int of the 4-byte lane is the string count and is not
        // part of the value lanes.
        const int32_t string_count = context.buffer.bytes4.read<int32_t>();

        LaneCursor strings_cursor{buffer1.data() + strings_start, buffer1.size() - strings_start, 0};
        read_strings(strings_cursor, context.strings, string_count);
        const size_t consumed = strings_cursor.position;
        int64_t types_length64 = 0;
        if (version == 1) {
            types_length64 = static_cast<int64_t>(size_uncompressed_total) -
                             static_cast<int64_t>(strings_start + consumed) - 4;
        } else {
            types_length64 = static_cast<int64_t>(count_types) - static_cast<int64_t>(consumed);
        }
        if (types_length64 < 0) {
            fail_parse("binary KV3 type length is negative");
        }
        const size_t types_length = static_cast<size_t>(types_length64);
        const size_t types_start = strings_start + consumed;
        if (types_start > buffer1.size() || types_length > buffer1.size() - types_start) {
            fail_parse("binary KV3 type data is outside the buffer");
        }
        context.types = buffer1.data() + types_start;
        context.types_size = types_length;
        const size_t after_types = types_start + types_length;
        if (count_blocks > 0) {
            const size_t table_bytes = static_cast<size_t>(count_blocks) * 4 + 4;
            if (after_types + table_bytes > buffer1.size()) {
                fail_parse("binary KV3 is missing its blob table");
            }
            read_blob_lengths(buffer1.data() + after_types);
            uint32_t trailer = 0;
            std::memcpy(&trailer, buffer1.data() + after_types + static_cast<size_t>(count_blocks) * 4, 4);
            if (trailer != kTrailer) {
                fail_parse("binary KV3 blob table has an invalid trailer");
            }
            const size_t frame_table = after_types + table_bytes;
            frame_sizes = buffer1.data() + frame_table;
            frame_sizes_size = buffer1.size() - frame_table;
        } else {
            if (after_types + 4 > buffer1.size()) {
                fail_parse("binary KV3 is missing its trailer");
            }
            uint32_t trailer = 0;
            std::memcpy(&trailer, buffer1.data() + after_types, 4);
            if (trailer != kTrailer) {
                fail_parse("binary KV3 has an invalid trailer");
            }
            if (after_types + 4 + static_cast<size_t>(size_block_compressed_sizes) != buffer1.size()) {
                fail_parse("binary KV3 buffer has trailing bytes");
            }
        }
    }


    if (count_blocks > 0) {
        context.blobs.assign(static_cast<size_t>(count_blocks), {});
        int64_t remaining = size_binary_blobs;
        for (int32_t i = 0; i < count_blocks; ++i) {
            const int32_t length = blob_lengths[static_cast<size_t>(i)];
            if (length < 0 || length > remaining) {
                fail_parse("binary KV3 blob length exceeds the remaining blob bytes");
            }
            remaining -= length;
            context.blobs[static_cast<size_t>(i)].assign(static_cast<size_t>(length), 0);
        }
        if (remaining != 0 || blob_lengths.size() != static_cast<size_t>(count_blocks)) {
            fail_parse("binary KV3 blob lengths do not add up to the blob size");
        }

        if (legacy_zstd_blobs) {
            size_t offset = 0;
            for (std::vector<uint8_t>& blob : context.blobs) {
                if (offset + blob.size() > legacy_blob_tail.size()) {
                    fail_parse("legacy binary KV3 blobs are truncated");
                }
                std::memcpy(blob.data(), legacy_blob_tail.data() + offset, blob.size());
                offset += blob.size();
            }
        } else if (compression == 0) {
            for (std::vector<uint8_t>& blob : context.blobs) {
                const auto input = reader.take(blob.size());
                std::memcpy(blob.data(), input.data(), blob.size());
            }
        } else if (compression == 1) {
            if (compression_frame_size != 16384) {
                fail(S2_ERR_UNSUPPORTED, "unsupported binary KV3 LZ4 frame size");
            }
            size_t frame_cursor = 0;
            std::vector<uint8_t> history;
            history.reserve(static_cast<size_t>(size_binary_blobs));
            for (std::vector<uint8_t>& blob : context.blobs) {
                size_t produced = 0;
                while (produced < blob.size()) {
                    if (frame_cursor + 2 > frame_sizes_size) {
                        fail_parse("binary KV3 LZ4 frame sizes are exhausted");
                    }
                    uint16_t frame_length = 0;
                    std::memcpy(&frame_length, frame_sizes + frame_cursor, 2);
                    frame_cursor += 2;
                    const auto frame = reader.take(frame_length);
                    const size_t dictionary_size = std::min<size_t>(history.size(), 65535);
                    const int written =
                        dictionary_size > 0
                            ? LZ4_decompress_safe_usingDict(
                                  reinterpret_cast<const char*>(frame.data()),
                                  reinterpret_cast<char*>(blob.data() + produced),
                                  static_cast<int>(frame_length),
                                  static_cast<int>(blob.size() - produced),
                                  reinterpret_cast<const char*>(history.data() + history.size() -
                                                                dictionary_size),
                                  static_cast<int>(dictionary_size))
                            : LZ4_decompress_safe(reinterpret_cast<const char*>(frame.data()),
                                                  reinterpret_cast<char*>(blob.data() + produced),
                                                  static_cast<int>(frame_length),
                                                  static_cast<int>(blob.size() - produced));
                    if (written <= 0) {
                        fail_parse("failed to decompress LZ4 binary KV3 blob frame");
                    }
                    produced += static_cast<size_t>(written);
                    history.insert(history.end(), blob.begin() + static_cast<ptrdiff_t>(produced - written),
                                   blob.begin() + static_cast<ptrdiff_t>(produced));
                }
            }
        } else if (compression == 2) {
            const int64_t compressed_blob_bytes =
                static_cast<int64_t>(size_compressed_total) - size_compressed1 - size_compressed2;
            if (compressed_blob_bytes < 0) {
                fail_parse("binary KV3 compressed blob size is negative");
            }
            std::vector<uint8_t> joined(static_cast<size_t>(size_binary_blobs));
            const auto input = reader.take(static_cast<size_t>(compressed_blob_bytes));
            const size_t written =
                ZSTD_decompress(joined.data(), joined.size(), input.data(), input.size());
            if (ZSTD_isError(written) || written != joined.size()) {
                fail_parse("failed to decompress Zstd binary KV3 blobs");
            }
            size_t offset = 0;
            for (std::vector<uint8_t>& blob : context.blobs) {
                std::memcpy(blob.data(), joined.data() + offset, blob.size());
                offset += blob.size();
            }
        } else {
            fail(S2_ERR_UNSUPPORTED, "unsupported binary KV3 blob compression");
        }

        if (reader.read_u32() != kTrailer) {
            fail_parse("binary KV3 blob stream has an invalid trailer");
        }
    }

    const auto [root_type, root_flag] = read_type(context);
    Value root = read_value_flagged(context, root_type, root_flag, context.buffer);

    if (context.types_position != context.types_size) {
        fail_parse("binary KV3 has unconsumed type data");
    }
    if (context.next_blob != context.blobs.size()) {
        fail_parse("binary KV3 has unconsumed binary blobs");
    }
    if (version >= 5 && context.object_lengths.remaining() != 0) {
        fail_parse("binary KV3 has unconsumed object lengths");
    }
    if (context.buffer.bytes1.remaining() != 0 || context.buffer.bytes2.remaining() != 0 ||
        context.buffer.bytes4.remaining() != 0 || context.buffer.bytes8.remaining() != 0) {
        fail_parse("binary KV3 has unconsumed value data");
    }
    if (version >= 5 &&
        (context.auxiliary.bytes1.remaining() != 0 || context.auxiliary.bytes2.remaining() != 0 ||
         context.auxiliary.bytes4.remaining() != 0 || context.auxiliary.bytes8.remaining() != 0)) {
        fail_parse("binary KV3 has unconsumed auxiliary data");
    }
    return root;
}

} // namespace s2::kv3
