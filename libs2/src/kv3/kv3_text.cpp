// SPDX-License-Identifier: MIT
#include "kv3_internal.h"

#include "core/core_internal.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace s2::kv3 {

void Value::set_member(std::string key, Value value)
{
    for (auto& member : object) {
        if (member.key == key) {
            *member.value = std::move(value);
            return;
        }
    }
    object.push_back(Member{std::move(key), std::make_unique<Value>(std::move(value))});
}

const Value* Value::find(std::string_view key) const
{
    if (type != Type::Object) {
        return nullptr;
    }
    for (const auto& member : object) {
        if (member.key == key) {
            return member.value.get();
        }
    }
    return nullptr;
}

namespace {

bool is_token_terminator(char c)
{
    switch (c) {
    case '{':
    case '}':
    case '[':
    case ']':
    case '=':
    case ',':
    case '\'':
    case '"':
    case ':':
    case '|':
    case ';':
        return true;
    default:
        return false;
    }
}

bool is_unquoted_token_char(char c)
{
    const auto uc = static_cast<unsigned char>(c);
    return uc > ' ' && uc < 0x80 && !is_token_terminator(c);
}

bool is_identifier(std::string_view text)
{
    if (text.empty() || std::isdigit(static_cast<unsigned char>(text[0]))) {
        return false;
    }
    for (char c : text) {
        const auto uc = static_cast<unsigned char>(c);
        if (!std::isalnum(uc) && c != '_' && c != '.') {
            return false;
        }
    }
    return true;
}

class TextParser {
public:
    explicit TextParser(std::string_view text)
        : text_(text)
    {
    }

    Value parse_document()
    {
        skip_whitespace_and_comments();
        if (text_.substr(position_, 4) == "<!--") {
            const size_t end = text_.find("-->", position_ + 4);
            if (end == std::string_view::npos) {
                fail_parse("unterminated KV3 header");
            }
            position_ = end + 3;
        }
        skip_whitespace_and_comments();
        Value root = parse_value();
        skip_whitespace_and_comments();
        // Resource-embedded text KV3 is often NUL terminated.
        while (position_ < text_.size() && text_[position_] == '\0') {
            ++position_;
        }
        if (position_ != text_.size()) {
            fail_parse("trailing data after KV3 root value");
        }
        return root;
    }

private:
    void skip_whitespace_and_comments()
    {
        while (position_ < text_.size()) {
            const char c = text_[position_];
            if (std::isspace(static_cast<unsigned char>(c))) {
                ++position_;
                continue;
            }
            if (c != '/') {
                break;
            }
            if (position_ + 1 >= text_.size()) {
                break;
            }
            const char next = text_[position_ + 1];
            if (next == '/') {
                position_ += 2;
                while (position_ < text_.size() && text_[position_] != '\n') {
                    ++position_;
                }
            } else if (next == '*') {
                const size_t end = text_.find("*/", position_ + 2);
                if (end == std::string_view::npos) {
                    fail_parse("unterminated block comment");
                }
                position_ = end + 2;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] char peek() const { return position_ < text_.size() ? text_[position_] : '\0'; }

    char take()
    {
        if (position_ >= text_.size()) {
            fail_parse("unexpected end of KV3 text");
        }
        return text_[position_++];
    }

    void expect(char expected)
    {
        if (take() != expected) {
            fail_parse(std::string("expected '") + expected + "' in KV3 text");
        }
    }

    std::string read_unquoted_token()
    {
        const size_t start = position_;
        while (position_ < text_.size() && is_unquoted_token_char(text_[position_])) {
            ++position_;
        }
        return std::string(text_.substr(start, position_ - start));
    }

    // Reads a flag prefix ("resource:" or "resource|") if present.
    uint32_t parse_flag_prefix()
    {
        const size_t saved = position_;
        const std::string token = read_unquoted_token();
        if (!token.empty() && is_identifier(token)) {
            skip_whitespace_and_comments();
            if (peek() == ':' || peek() == '|') {
                ++position_;
                skip_whitespace_and_comments();
                return flag_for_name(token);
            }
        }
        position_ = saved;
        return 0;
    }

    static uint32_t flag_for_name(const std::string& name)
    {
        std::string lower;
        lower.reserve(name.size());
        for (char c : name) {
            lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
        if (lower == "resource") {
            return 1;
        }
        if (lower == "resource_name") {
            return 2;
        }
        if (lower == "panorama") {
            return 3;
        }
        if (lower == "soundevent") {
            return 4;
        }
        if (lower == "subclass") {
            return 5;
        }
        if (lower == "entity_name") {
            return 6;
        }
        if (lower == "localize") {
            return 7;
        }
        fail_parse("unknown KV3 flag '" + name + "'");
    }

    Value parse_value()
    {
        skip_whitespace_and_comments();
        const uint32_t flag = parse_flag_prefix();

        Value value;
        const char c = peek();
        if (c == '{') {
            value = parse_object();
        } else if (c == '[') {
            value = parse_array();
        } else if (c == '"' || c == '\'') {
            value = Value::make_string(parse_quoted_string());
        } else if (c == '#') {
            value = parse_blob();
        } else {
            value = parse_primitive();
        }
        value.flag = flag;
        return value;
    }

    Value parse_object()
    {
        expect('{');
        Value object = Value::make_object();
        while (true) {
            skip_whitespace_and_comments();
            if (peek() == '}') {
                ++position_;
                break;
            }
            // A flag may precede a key; it is not retained.
            (void)parse_flag_prefix();
            std::string key;
            if (peek() == '"' || peek() == '\'') {
                key = parse_quoted_string();
            } else {
                key = read_unquoted_token();
                if (key.empty()) {
                    fail_parse("expected a key in KV3 object");
                }
            }
            skip_whitespace_and_comments();
            expect('=');
            object.set_member(std::move(key), parse_value());
        }
        return object;
    }

    Value parse_array()
    {
        expect('[');
        Value array = Value::make_array();
        skip_whitespace_and_comments();
        if (peek() == ']') {
            ++position_;
            return array;
        }
        while (true) {
            array.array.push_back(parse_value());
            skip_whitespace_and_comments();
            if (peek() == ',') {
                ++position_;
                skip_whitespace_and_comments();
                if (peek() == ']') {
                    ++position_;
                    break;
                }
                continue;
            }
            expect(']');
            break;
        }
        return array;
    }

    std::string parse_quoted_string()
    {
        const char quote = take();
        // Triple-quoted multiline string.
        if (quote == '"' && position_ + 1 < text_.size() && text_[position_] == '"' &&
            text_[position_ + 1] == '"') {
            position_ += 2;
            if (position_ < text_.size() && text_[position_] == '\r') {
                ++position_;
            }
            if (position_ < text_.size() && text_[position_] == '\n') {
                ++position_;
            }
            std::string result;
            while (position_ < text_.size()) {
                if (text_.substr(position_, 3) == "\"\"\"") {
                    position_ += 3;
                    return result;
                }
                result.push_back(text_[position_++]);
            }
            fail_parse("unterminated multiline KV3 string");
        }

        std::string result;
        while (true) {
            const char c = take();
            if (c == quote) {
                break;
            }
            if (c == '\\') {
                const char escaped = take();
                switch (escaped) {
                case 'n':
                    result.push_back('\n');
                    break;
                case 't':
                    result.push_back('\t');
                    break;
                default:
                    result.push_back(escaped);
                    break;
                }
            } else {
                result.push_back(c);
            }
        }
        return result;
    }

    Value parse_blob()
    {
        expect('#');
        skip_whitespace_and_comments();
        expect('[');
        std::vector<uint8_t> bytes;
        while (true) {
            skip_whitespace_and_comments();
            if (peek() == ']') {
                ++position_;
                break;
            }
            const std::string token = read_unquoted_token();
            if (token.size() != 2) {
                fail_parse("KV3 binary blob expects pairs of hex digits");
            }
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') {
                    return c - '0';
                }
                if (c >= 'a' && c <= 'f') {
                    return c - 'a' + 10;
                }
                if (c >= 'A' && c <= 'F') {
                    return c - 'A' + 10;
                }
                fail_parse("invalid hex digit in KV3 binary blob");
            };
            bytes.push_back(static_cast<uint8_t>((hex(token[0]) << 4) | hex(token[1])));
        }
        return Value::make_blob(std::move(bytes));
    }

    Value parse_primitive()
    {
        const std::string token = read_unquoted_token();
        if (token.empty()) {
            fail_parse("expected a value in KV3 text");
        }

        std::string lower = token;
        for (char& c : lower) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (lower == "true") {
            return Value::make_bool(true);
        }
        if (lower == "false") {
            return Value::make_bool(false);
        }
        if (lower == "null") {
            return Value::make_null();
        }
        if (lower == "nan") {
            return Value::make_double(std::numeric_limits<double>::quiet_NaN());
        }
        if (lower == "inf" || lower == "+inf") {
            return Value::make_double(std::numeric_limits<double>::infinity());
        }
        if (lower == "-inf") {
            return Value::make_double(-std::numeric_limits<double>::infinity());
        }
        if (token == "+") {
            return Value::make_uint(0);
        }

        // Integers first, matching ValveKeyValue: negative tokens are int64,
        // otherwise uint64, then double.
        errno = 0;
        char* end = nullptr;
        if (token[0] == '-') {
            const long long value = std::strtoll(token.c_str(), &end, 10);
            if (end != nullptr && *end == '\0' && errno == 0) {
                return Value::make_int(value);
            }
        } else {
            const unsigned long long value = std::strtoull(token.c_str(), &end, 10);
            if (end != nullptr && *end == '\0' && errno == 0) {
                return Value::make_uint(value);
            }
        }

        errno = 0;
        const double value = std::strtod(token.c_str(), &end);
        if (end != nullptr && *end == '\0' && errno == 0) {
            return Value::make_double(value);
        }

        fail_parse("invalid KV3 value '" + token + "' (strings must be quoted)");
    }

    std::string_view text_;
    size_t position_ = 0;
};

} // namespace

Value parse_text(std::string_view text)
{
    TextParser parser(text);
    return parser.parse_document();
}

bool is_text(const uint8_t* data, size_t size)
{
    if (data == nullptr || size == 0) {
        return false;
    }
    size_t position = 0;
    while (position < size && (data[position] == ' ' || data[position] == '\t' || data[position] == '\r' ||
                              data[position] == '\n')) {
        ++position;
    }
    if (position + 4 <= size && std::memcmp(data + position, "<!--", 4) == 0) {
        return true;
    }
    return position < size && (data[position] == '{' || data[position] == '[');
}

} // namespace s2::kv3
