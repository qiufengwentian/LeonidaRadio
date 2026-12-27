#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace leonidaradio::resources {

namespace {

enum class JsonKind { null_value, boolean, number, string, array, object };

struct JsonValue {
    JsonKind kind = JsonKind::null_value;
    bool boolean = false;
    std::string number_token;
    std::string string;
    std::vector<JsonValue> array;
    std::map<std::string, JsonValue> object;
};

bool parse_integer_value(std::string_view token, std::int64_t& integer) {
    const bool negative = !token.empty() && token.front() == '-';
    std::size_t end = negative ? 1 : 0;
    std::string digits;
    if (end < token.size() && token[end] == '0') {
        digits.push_back(token[end++]);
        if (end < token.size() && token[end] >= '0' && token[end] <= '9') {
            return false;
        }
    } else if (end < token.size() && token[end] >= '1' && token[end] <= '9') {
        do {
            digits.push_back(token[end++]);
        } while (end < token.size() && token[end] >= '0' && token[end] <= '9');
    } else {
        return false;
    }
    std::int64_t fraction_digits = 0;
    if (end < token.size() && token[end] == '.') {
        ++end;
        const std::size_t first_fraction_digit = end;
        while (end < token.size() && token[end] >= '0' && token[end] <= '9') {
            digits.push_back(token[end++]);
            ++fraction_digits;
        }
        if (end == first_fraction_digit) {
            return false;
        }
    }
    std::int64_t exponent = 0;
    bool negative_exponent = false;
    if (end < token.size() && (token[end] == 'e' || token[end] == 'E')) {
        ++end;
        if (end < token.size() && (token[end] == '+' || token[end] == '-')) {
            negative_exponent = token[end] == '-';
            ++end;
        }
        const std::size_t first_exponent_digit = end;
        while (end < token.size() && token[end] >= '0' && token[end] <= '9') {
            const std::int64_t cap = static_cast<std::int64_t>(digits.size()) + 20;
            exponent = std::min(exponent * 10 + (token[end] - '0'), cap);
            ++end;
        }
        if (end == first_exponent_digit) {
            return false;
        }
    }
    if (end != token.size()) {
        return false;
    }
    if (negative_exponent) {
        exponent = -exponent;
    }
    const std::size_t first_nonzero = digits.find_first_not_of('0');
    if (first_nonzero == std::string::npos) {
        integer = 0;
        return true;
    }
    const std::int64_t scale = exponent - fraction_digits;
    if (scale > 19 || scale < -static_cast<std::int64_t>(digits.size())) {
        return false;
    }
    digits.erase(0, first_nonzero);
    if (scale < 0) {
        const std::size_t fractional = digits.find_last_not_of('0') + 1;
        const std::size_t trailing_zeros = digits.size() - fractional;
        if (static_cast<std::int64_t>(trailing_zeros) < -scale) {
            return false;
        }
        digits.resize(digits.size() - static_cast<std::size_t>(-scale));
        if (digits.empty()) {
            integer = 0;
            return true;
        }
    } else {
        digits.append(static_cast<std::size_t>(scale), '0');
    }
    if (digits.size() > 19) {
        return false;
    }
    std::uint64_t magnitude = 0;
    const std::uint64_t limit =
        negative ? std::uint64_t{1} << 63 : static_cast<std::uint64_t>(INT64_MAX);
    for (const char digit_character : digits) {
        const std::uint64_t digit = static_cast<std::uint64_t>(digit_character - '0');
        if (magnitude > (limit - digit) / 10) {
            return false;
        }
        magnitude = magnitude * 10 + digit;
    }
    if (negative) {
        integer = magnitude == (std::uint64_t{1} << 63)
                      ? INT64_MIN
                      : -static_cast<std::int64_t>(magnitude);
    } else {
        integer = static_cast<std::int64_t>(magnitude);
    }
    return true;
}

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : input_(input) {}

    bool parse(JsonValue& out) {
        if (!parse_value(out, 0)) {
            return false;
        }
        skip_whitespace();
        return input_.empty();
    }

private:
    void skip_whitespace() {
        while (!input_.empty() &&
               (input_.front() == ' ' || input_.front() == '\t' ||
                input_.front() == '\r' || input_.front() == '\n')) {
            input_.remove_prefix(1);
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > 128) {
            return false;
        }
        skip_whitespace();
        if (input_.empty()) {
            return false;
        }
        const char ch = input_.front();
        if (ch == '{') {
            return parse_object(out, depth);
        }
        if (ch == '[') {
            return parse_array(out, depth);
        }
        if (ch == '"') {
            out = {};
            out.kind = JsonKind::string;
            return parse_string(out.string);
        }
        if (ch == 't' && input_.starts_with("true")) {
            input_.remove_prefix(4);
            out = {};
            out.kind = JsonKind::boolean;
            out.boolean = true;
            return true;
        }
        if (ch == 'f' && input_.starts_with("false")) {
            input_.remove_prefix(5);
            out = {};
            out.kind = JsonKind::boolean;
            out.boolean = false;
            return true;
        }
        if (ch == 'n' && input_.starts_with("null")) {
            input_.remove_prefix(4);
            out = {};
            out.kind = JsonKind::null_value;
            return true;
        }
        return parse_number(out);
    }

    bool parse_object(JsonValue& out, int depth) {
        input_.remove_prefix(1);
        out = {};
        out.kind = JsonKind::object;
        skip_whitespace();
        if (!input_.empty() && input_.front() == '}') {
            input_.remove_prefix(1);
            return true;
        }
        while (!input_.empty()) {
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_whitespace();
            if (input_.empty() || input_.front() != ':') {
                return false;
            }
            input_.remove_prefix(1);
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            if (!out.object.emplace(std::move(key), std::move(value)).second) {
                return false;
            }
            skip_whitespace();
            if (input_.empty()) {
                return false;
            }
            if (input_.front() == '}') {
                input_.remove_prefix(1);
                return true;
            }
            if (input_.front() != ',') {
                return false;
            }
            input_.remove_prefix(1);
            skip_whitespace();
        }
        return false;
    }

    bool parse_array(JsonValue& out, int depth) {
        input_.remove_prefix(1);
        out = {};
        out.kind = JsonKind::array;
        skip_whitespace();
        if (!input_.empty() && input_.front() == ']') {
            input_.remove_prefix(1);
            return true;
        }
        while (!input_.empty()) {
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skip_whitespace();
            if (input_.empty()) {
                return false;
            }
            if (input_.front() == ']') {
                input_.remove_prefix(1);
                return true;
            }
            if (input_.front() != ',') {
                return false;
            }
            input_.remove_prefix(1);
        }
        return false;
    }

    bool parse_string(std::string& out) {
        skip_whitespace();
        if (input_.empty() || input_.front() != '"') {
            return false;
        }
        input_.remove_prefix(1);
        out.clear();
        while (!input_.empty()) {
            const char ch = input_.front();
            input_.remove_prefix(1);
            if (ch == '"') {
                return true;
            }
            if (ch != '\\') {
                out.push_back(ch);
                continue;
            }
            if (input_.empty()) {
                return false;
            }
            const char escaped = input_.front();
            input_.remove_prefix(1);
            switch (escaped) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    unsigned int code = 0;
                    if (!parse_hex4(code)) {
                        return false;
                    }
                    if (code >= 0xD800 && code <= 0xDBFF) {
                        if (!input_.starts_with("\\u")) {
                            return false;
                        }
                        input_.remove_prefix(2);
                        unsigned int low = 0;
                        if (!parse_hex4(low) || low < 0xDC00 || low > 0xDFFF) {
                            return false;
                        }
                        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    } else if (code >= 0xDC00 && code <= 0xDFFF) {
                        return false;
                    }
                    append_utf8(out, code);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }

    bool parse_hex4(unsigned int& out) {
        if (input_.size() < 4) {
            return false;
        }
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = input_.front();
            input_.remove_prefix(1);
            out <<= 4;
            if (ch >= '0' && ch <= '9') {
                out |= static_cast<unsigned int>(ch - '0');
            } else if (ch >= 'a' && ch <= 'f') {
                out |= static_cast<unsigned int>(ch - 'a' + 10);
            } else if (ch >= 'A' && ch <= 'F') {
                out |= static_cast<unsigned int>(ch - 'A' + 10);
            } else {
                return false;
            }
        }
        return true;
    }

    static void append_utf8(std::string& out, unsigned int code) {
        if (code <= 0x7F) {
            out.push_back(static_cast<char>(code));
        } else if (code <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else if (code <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (code >> 18)));
            out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    }

    bool parse_number(JsonValue& out) {
        skip_whitespace();
        const std::string_view remaining = input_;
        std::size_t index = 0;
        if (remaining.starts_with('-')) {
            index = 1;
        }
        if (index >= remaining.size()) {
            return false;
        }
        if (remaining[index] == '0') {
            ++index;
            if (index < remaining.size() && remaining[index] >= '0' && remaining[index] <= '9') {
                return false;
            }
        } else if (remaining[index] >= '1' && remaining[index] <= '9') {
            do {
                ++index;
            } while (index < remaining.size() && remaining[index] >= '0' &&
                     remaining[index] <= '9');
        } else {
            return false;
        }
        if (index < remaining.size() && remaining[index] == '.') {
            ++index;
            const std::size_t first_fraction_digit = index;
            while (index < remaining.size() && remaining[index] >= '0' &&
                   remaining[index] <= '9') {
                ++index;
            }
            if (index == first_fraction_digit) {
                return false;
            }
        }
        if (index < remaining.size() && (remaining[index] == 'e' || remaining[index] == 'E')) {
            ++index;
            if (index < remaining.size() &&
                (remaining[index] == '+' || remaining[index] == '-')) {
                ++index;
            }
            const std::size_t first_exponent_digit = index;
            while (index < remaining.size() && remaining[index] >= '0' &&
                   remaining[index] <= '9') {
                ++index;
            }
            if (index == first_exponent_digit) {
                return false;
            }
        }
        out = {};
        out.kind = JsonKind::number;
        out.number_token = std::string(remaining.substr(0, index));
        input_.remove_prefix(index);
        return true;
    }

    std::string_view input_;
};

bool parse_integer_field(const JsonValue& object, const char* name, std::int64_t& out) {
    const auto found = object.object.find(name);
    if (found == object.object.end() || found->second.kind != JsonKind::number ||
        !parse_integer_value(found->second.number_token, out)) {
        return false;
    }
    return true;
}
bool parse_string_field(const JsonValue& object, const char* name, std::string& out) {
    const auto found = object.object.find(name);
    if (found == object.object.end() || found->second.kind != JsonKind::string) {
        return false;
    }
    out = found->second.string;
    return true;
}
}  // namespace

}  // namespace leonidaradio::resources
