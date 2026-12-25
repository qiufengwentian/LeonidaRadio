#include "leonidaradio/resources/subtitle_pack.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsqlite/winsqlite3.h>

#include <cmath>
#include <cctype>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace leonidaradio::resources {

namespace {

sqlite3* as_database(void* database) {
    return static_cast<sqlite3*>(database);
}

const sqlite3* as_database(const void* database) {
    return static_cast<const sqlite3*>(database);
}

struct Statement {
    sqlite3_stmt* statement = nullptr;

    ~Statement() {
        if (statement != nullptr) {
            sqlite3_finalize(statement);
        }
    }
};

bool has_table_column(sqlite3* database, const char* table, const char* column) {
    const std::string sql = std::string("PRAGMA table_info(") + table + ")";
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
        return false;
    }
    while (sqlite3_step(statement) == SQLITE_ROW) {
        const unsigned char* name = sqlite3_column_text(statement, 1);
        if (name != nullptr && std::strcmp(reinterpret_cast<const char*>(name), column) == 0) {
            sqlite3_finalize(statement);
            return true;
        }
    }
    sqlite3_finalize(statement);
    return false;
}

bool has_meta_key(sqlite3* database, const char* key) {
    Statement statement;
    if (sqlite3_prepare_v2(database, "SELECT 1 FROM meta WHERE key = ?", -1,
                           &statement.statement, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(statement.statement, 1, key, -1, SQLITE_STATIC);
    const bool found = sqlite3_step(statement.statement) == SQLITE_ROW;
    sqlite3_reset(statement.statement);
    sqlite3_clear_bindings(statement.statement);
    return found;
}

std::optional<std::string> read_meta(sqlite3* database, const char* key) {
    Statement statement;
    if (sqlite3_prepare_v2(database, "SELECT value FROM meta WHERE key = ?", -1,
                           &statement.statement, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(statement.statement, 1, key, -1, SQLITE_STATIC);
    if (sqlite3_step(statement.statement) != SQLITE_ROW) {
        return std::nullopt;
    }
    const unsigned char* value = sqlite3_column_text(statement.statement, 0);
    if (value == nullptr) {
        return std::nullopt;
    }
    return std::string(reinterpret_cast<const char*>(value),
                       static_cast<std::size_t>(sqlite3_column_bytes(statement.statement, 0)));
}

std::string column_text(sqlite3_stmt* statement, int column) {
    const unsigned char* value = sqlite3_column_text(statement, column);
    if (value == nullptr) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(value),
                       static_cast<std::size_t>(sqlite3_column_bytes(statement, column)));
}

void read_cue(sqlite3_stmt* statement, bool native_identity, SubtitleCue& cue) {
    cue.audio_id = column_text(statement, 0);
    cue.start_seconds = sqlite3_column_double(statement, 1);
    cue.end_seconds = sqlite3_column_double(statement, 2);
    cue.source_text = column_text(statement, 3);
    cue.translated_text = column_text(statement, 4);
    cue.speaker = column_text(statement, 5);
    if (native_identity) {
        cue.cue_id = column_text(statement, 6);
        cue.source_rev = sqlite3_column_int64(statement, 7);
    }
}

bool valid_time(double seconds) {
    return std::isfinite(seconds) && seconds >= 0.0;
}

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

struct ParsedCatalogCue {
    std::string cue_id;
    std::string audio_id;
    double start_seconds = 0.0;
    double end_seconds = 0.0;
    std::string source_text;
    std::int64_t source_rev = 0;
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

bool valid_cue_id(std::string_view cue_id) {
    if (cue_id.empty() || cue_id.size() < 2 || cue_id.size() > 96) {
        return false;
    }
    for (std::size_t i = 0; i < cue_id.size(); ++i) {
        const char ch = cue_id[i];
        const bool alpha_num = (ch >= 'a' && ch <= 'z') ||
                               (ch >= '0' && ch <= '9');
        if (i == 0) {
            if (!alpha_num) {
                return false;
            }
        } else if (!alpha_num && ch != '_' && ch != '-') {
            return false;
        }
    }
    return true;
}

bool is_blank(std::string_view value) {
    for (const char character : value) {
        if (!std::isspace(static_cast<unsigned char>(character))) {
            return false;
        }
    }
    return true;
}

bool parse_catalog_cue(std::string_view line, ParsedCatalogCue& cue) {
    JsonValue root;
    if (!JsonParser(line).parse(root) || root.kind != JsonKind::object) {
        return false;
    }
    std::int64_t start_ms = 0;
    std::int64_t end_ms = 0;
    if (!parse_string_field(root, "cue_id", cue.cue_id) ||
        !parse_string_field(root, "audio_id", cue.audio_id) ||
        !parse_string_field(root, "source_text", cue.source_text) ||
        !parse_integer_field(root, "start_ms", start_ms) ||
        !parse_integer_field(root, "end_ms", end_ms) ||
        !parse_integer_field(root, "source_rev", cue.source_rev)) {
        return false;
    }
    if (!valid_cue_id(cue.cue_id) || cue.audio_id.empty() ||
        start_ms < 0 || end_ms <= start_ms || cue.source_rev < 1) {
        return false;
    }
    cue.start_seconds = static_cast<double>(start_ms) / 1000.0;
    cue.end_seconds = static_cast<double>(end_ms) / 1000.0;
    return true;
}

bool read_text_file(const std::filesystem::path& path, std::string& out) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return false;
    }
    std::ostringstream contents;
    contents << stream.rdbuf();
    if (stream.bad()) {
        return false;
    }
    out = contents.str();
    return true;
}

std::string path_to_utf8(const std::filesystem::path& path) {
#ifdef _WIN32
    const std::wstring wide = path.wstring();
    if (wide.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
        result.data(), size, nullptr, nullptr);
    return result;
#else
    const std::u8string utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
#endif
}

}  // namespace

SubtitlePack::SubtitlePack(void* database) : database_(database) {}

SubtitlePack::~SubtitlePack() {
    if (database_ != nullptr) {
        sqlite3_close_v2(as_database(database_));
        database_ = nullptr;
    }
}

SubtitlePack::SubtitlePack(SubtitlePack&& other) noexcept
    : database_(other.database_),
      resource_id_(std::move(other.resource_id_)),
      audio_revision_(std::move(other.audio_revision_)),
      pack_language_(std::move(other.pack_language_)),
      has_native_identity_(other.has_native_identity_),
      local_language_(std::move(other.local_language_)),
      catalog_by_id_(std::move(other.catalog_by_id_)),
      catalog_by_time_(std::move(other.catalog_by_time_)),
      local_overrides_(std::move(other.local_overrides_)) {
    other.database_ = nullptr;
    other.has_native_identity_ = false;
}

SubtitlePack& SubtitlePack::operator=(SubtitlePack&& other) noexcept {
    if (this != &other) {
        if (database_ != nullptr) {
            sqlite3_close_v2(as_database(database_));
        }
        database_ = other.database_;
        resource_id_ = std::move(other.resource_id_);
        audio_revision_ = std::move(other.audio_revision_);
        pack_language_ = std::move(other.pack_language_);
        has_native_identity_ = other.has_native_identity_;
        local_language_ = std::move(other.local_language_);
        catalog_by_id_ = std::move(other.catalog_by_id_);
        catalog_by_time_ = std::move(other.catalog_by_time_);
        local_overrides_ = std::move(other.local_overrides_);
        other.database_ = nullptr;
        other.has_native_identity_ = false;
    }
    return *this;
}

ResourceError SubtitlePack::open(
    const std::filesystem::path& database_path,
    const ExpectedIdentity& expected,
    std::optional<SubtitlePack>& out) {
    sqlite3* database = nullptr;
    const std::filesystem::path absolute_path = std::filesystem::absolute(database_path);
    const std::string utf8_path = path_to_utf8(absolute_path);
    if (utf8_path.empty()) {
        return ResourceError::open_failed;
    }
    const int open_result = sqlite3_open_v2(
        utf8_path.c_str(), &database, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (open_result != SQLITE_OK || database == nullptr) {
        if (database != nullptr) {
            sqlite3_close_v2(database);
        }
        return ResourceError::open_failed;
    }

    Statement meta_check;
    if (sqlite3_prepare_v2(database, "SELECT key, value FROM meta", -1,
                           &meta_check.statement, nullptr) != SQLITE_OK) {
        sqlite3_close_v2(database);
        return ResourceError::invalid_schema;
    }

    const bool has_six_columns =
        has_table_column(database, "subtitle_cue", "audio_id") &&
        has_table_column(database, "subtitle_cue", "a") &&
        has_table_column(database, "subtitle_cue", "b") &&
        has_table_column(database, "subtitle_cue", "src") &&
        has_table_column(database, "subtitle_cue", "zh") &&
        has_table_column(database, "subtitle_cue", "speaker");
    if (!has_six_columns) {
        sqlite3_close_v2(database);
        return ResourceError::invalid_schema;
    }

    const bool has_cue_id = has_table_column(database, "subtitle_cue", "cue_id");
    const bool has_source_rev = has_table_column(database, "subtitle_cue", "source_rev");
    if (has_cue_id != has_source_rev) {
        sqlite3_close_v2(database);
        return ResourceError::invalid_schema;
    }

    const auto stored_resource = read_meta(database, "resource_id");
    if (!stored_resource.has_value()) {
        sqlite3_close_v2(database);
        return ResourceError::invalid_schema;
    }
    if (*stored_resource != expected.resource_id) {
        sqlite3_close_v2(database);
        return ResourceError::resource_mismatch;
    }

    const auto stored_audio_revision = read_meta(database, "audio_revision");
    if (!stored_audio_revision.has_value()) {
        sqlite3_close_v2(database);
        return ResourceError::invalid_schema;
    }
    if (*stored_audio_revision != expected.audio_revision) {
        sqlite3_close_v2(database);
        return ResourceError::audio_revision_mismatch;
    }

    if (!has_meta_key(database, "schema_version")) {
        sqlite3_close_v2(database);
        return ResourceError::invalid_schema;
    }
    const auto schema_version = read_meta(database, "schema_version");
    if (!schema_version.has_value() || *schema_version != "1") {
        sqlite3_close_v2(database);
        return ResourceError::invalid_schema;
    }

    SubtitlePack opened(database);
    opened.resource_id_ = *stored_resource;
    opened.audio_revision_ = *stored_audio_revision;
    if (auto stored_language = read_meta(database, "language");
        stored_language.has_value() && !stored_language->empty()) {
        opened.pack_language_ = std::move(*stored_language);
    }
    opened.has_native_identity_ = has_cue_id && has_source_rev;
    out = std::move(opened);
    return ResourceError::none;
}

ResourceError SubtitlePack::attach_catalog(
    const std::filesystem::path& catalog_resource_directory,
    const ExpectedIdentity& expected) {
    if (database_ == nullptr) {
        return ResourceError::open_failed;
    }
    if (expected.resource_id != resource_id_) {
        return ResourceError::resource_mismatch;
    }
    if (expected.audio_revision != audio_revision_) {
        return ResourceError::audio_revision_mismatch;
    }

    std::error_code error;
    if (!std::filesystem::is_directory(catalog_resource_directory, error)) {
        return ResourceError::identity_unavailable;
    }

    std::string resource_text;
    if (!read_text_file(catalog_resource_directory / "resource.json", resource_text)) {
        return ResourceError::identity_unavailable;
    }
    JsonValue resource_root;
    if (!JsonParser(resource_text).parse(resource_root) ||
        resource_root.kind != JsonKind::object) {
        return ResourceError::invalid_schema;
    }
    std::string catalog_resource_id;
    std::string catalog_audio_revision;
    if (!parse_string_field(resource_root, "resource_id", catalog_resource_id) ||
        !parse_string_field(resource_root, "audio_revision", catalog_audio_revision)) {
        return ResourceError::invalid_schema;
    }
    if (catalog_resource_id != resource_id_) {
        return ResourceError::resource_mismatch;
    }
    if (catalog_audio_revision != audio_revision_) {
        return ResourceError::audio_revision_mismatch;
    }

    std::vector<std::filesystem::path> cue_files;
    std::filesystem::recursive_directory_iterator iterator(
        catalog_resource_directory,
        std::filesystem::directory_options::skip_permission_denied,
        error);
    const std::filesystem::recursive_directory_iterator end;
    while (!error && iterator != end) {
        if (iterator->is_regular_file(error) &&
            iterator->path().filename() == "cues.jsonl") {
            cue_files.push_back(iterator->path());
        }
        iterator.increment(error);
    }
    if (error || cue_files.empty()) {
        return ResourceError::identity_unavailable;
    }
    std::sort(cue_files.begin(), cue_files.end());

    std::map<std::pair<std::string, std::string>, CatalogCueIdentity> by_id;
    std::map<std::pair<std::string, double>, CatalogCueIdentity> by_time;
    std::set<std::string> seen_cues;
    for (const auto& path : cue_files) {
        std::ifstream stream(path, std::ios::binary);
        if (!stream) {
            return ResourceError::identity_unavailable;
        }
        std::string line;
        while (std::getline(stream, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                continue;
            }
            ParsedCatalogCue parsed;
            if (!parse_catalog_cue(line, parsed)) {
                return ResourceError::invalid_schema;
            }
            if (!seen_cues.insert(parsed.cue_id).second) {
                return ResourceError::identity_mismatch;
            }
            const std::pair<std::string, double> time_key{
                parsed.audio_id, parsed.start_seconds};
            if (by_time.contains(time_key)) {
                return ResourceError::identity_mismatch;
            }
            CatalogCueIdentity identity;
            identity.cue_id = parsed.cue_id;
            identity.audio_id = parsed.audio_id;
            identity.start_seconds = parsed.start_seconds;
            identity.end_seconds = parsed.end_seconds;
            identity.source_text = parsed.source_text;
            identity.source_rev = parsed.source_rev;
            by_id.emplace(std::make_pair(parsed.audio_id, parsed.cue_id), identity);
            by_time.emplace(time_key, identity);
        }
        if (stream.bad()) {
            return ResourceError::identity_unavailable;
        }
    }

    if (has_native_identity_) {
        for (const auto& [key, identity] : by_id) {
            Statement statement;
            const char* sql =
                "SELECT source_rev, src, a, b FROM subtitle_cue "
                "WHERE audio_id = ? AND cue_id = ? LIMIT 1";
            if (sqlite3_prepare_v2(as_database(database_), sql, -1,
                                   &statement.statement, nullptr) != SQLITE_OK) {
                return ResourceError::query_failed;
            }
            sqlite3_bind_text(statement.statement, 1, key.first.data(),
                              static_cast<int>(key.first.size()), SQLITE_TRANSIENT);
            sqlite3_bind_text(statement.statement, 2, key.second.data(),
                              static_cast<int>(key.second.size()), SQLITE_TRANSIENT);
            const int step = sqlite3_step(statement.statement);
            if (step != SQLITE_ROW) {
                return ResourceError::identity_mismatch;
            }
            const std::int64_t source_rev = sqlite3_column_int64(statement.statement, 0);
            const std::string source_text = column_text(statement.statement, 1);
            const double start_seconds = sqlite3_column_double(statement.statement, 2);
            const double end_seconds = sqlite3_column_double(statement.statement, 3);
            if (source_rev != identity.source_rev ||
                source_text != identity.source_text ||
                std::abs(start_seconds - identity.start_seconds) > 1e-9 ||
                std::abs(end_seconds - identity.end_seconds) > 1e-9) {
                return ResourceError::identity_mismatch;
            }
        }
        return ResourceError::none;
    }

    catalog_by_id_ = std::move(by_id);
    catalog_by_time_ = std::move(by_time);
    return ResourceError::none;
}

ResourceError SubtitlePack::attach_local_overrides(
    const std::filesystem::path& overrides_file,
    const std::string& language) {
    if (database_ == nullptr) {
        return ResourceError::open_failed;
    }
    if (language.empty() ||
        (pack_language_.has_value() && *pack_language_ != language)) {
        return ResourceError::language_mismatch;
    }
    std::string text;
    if (!read_text_file(overrides_file, text)) {
        return ResourceError::open_failed;
    }
    JsonValue root;
    if (!JsonParser(text).parse(root) || root.kind != JsonKind::object) {
        return ResourceError::invalid_schema;
    }
    std::int64_t schema_version = 0;
    std::string resource_id;
    if (!parse_integer_field(root, "schema_version", schema_version) ||
        schema_version != 1 ||
        !parse_string_field(root, "resource_id", resource_id)) {
        return ResourceError::invalid_schema;
    }
    if (resource_id != resource_id_) {
        return ResourceError::resource_mismatch;
    }
    const auto entries = root.object.find("overrides");
    if (entries == root.object.end() || entries->second.kind != JsonKind::array) {
        return ResourceError::invalid_schema;
    }
    std::map<LocalTranslationKey, std::string> loaded;
    for (const JsonValue& entry : entries->second.array) {
        if (entry.kind != JsonKind::object) {
            return ResourceError::invalid_schema;
        }
        std::string entry_language;
        std::string audio_id;
        std::string cue_id;
        std::int64_t source_rev = 0;
        std::string translated_text;
        if (!parse_string_field(entry, "language", entry_language) ||
            !parse_string_field(entry, "audio_id", audio_id) ||
            !parse_string_field(entry, "cue_id", cue_id) ||
            !parse_integer_field(entry, "source_rev", source_rev) ||
            !parse_string_field(entry, "translated_text", translated_text)) {
            return ResourceError::invalid_schema;
        }
        if (is_blank(entry_language) || is_blank(audio_id) ||
            !valid_cue_id(cue_id) || source_rev < 1 ||
            translated_text.empty()) {
            return ResourceError::invalid_schema;
        }
        LocalTranslationKey key{
            std::move(entry_language), std::move(audio_id),
            std::move(cue_id), source_rev};
        if (!loaded.emplace(std::move(key), std::move(translated_text)).second) {
            return ResourceError::invalid_schema;
        }
    }
    local_language_ = language;
    local_overrides_ = std::move(loaded);
    return ResourceError::none;
}

void SubtitlePack::apply_local_translation(SubtitleCue& cue) const {
    if (local_language_.empty() || cue.cue_id.empty() || !cue.source_rev.has_value()) {
        return;
    }
    const auto found = local_overrides_.find(
        {local_language_, cue.audio_id, cue.cue_id, *cue.source_rev});
    if (found != local_overrides_.end()) {
        cue.translated_text = found->second;
    }
}

ResourceError SubtitlePack::query_at_time(
    const std::string& audio_id,
    double seconds,
    QueryResult& result) const {
    result = {};
    if (database_ == nullptr || audio_id.empty() || !valid_time(seconds)) {
        result.error = ResourceError::query_failed;
        return result.error;
    }

    const bool native = has_native_identity_;
    const char* sql = native
        ? "SELECT audio_id, a, b, src, zh, speaker, cue_id, source_rev "
          "FROM subtitle_cue WHERE audio_id = ? AND ? >= a AND ? < b LIMIT 1"
        : "SELECT audio_id, a, b, src, zh, speaker "
          "FROM subtitle_cue WHERE audio_id = ? AND ? >= a AND ? < b LIMIT 1";
    Statement statement;
    if (sqlite3_prepare_v2(as_database(database_), sql, -1,
                           &statement.statement, nullptr) != SQLITE_OK) {
        result.error = ResourceError::query_failed;
        return result.error;
    }
    sqlite3_bind_text(statement.statement, 1, audio_id.data(),
                      static_cast<int>(audio_id.size()), SQLITE_TRANSIENT);
    sqlite3_bind_double(statement.statement, 2, seconds);
    sqlite3_bind_double(statement.statement, 3, seconds);
    const int step = sqlite3_step(statement.statement);
    if (step == SQLITE_ROW) {
        SubtitleCue cue;
        read_cue(statement.statement, native, cue);
        if (!native && !catalog_by_time_.empty()) {
            const auto found = catalog_by_time_.find({audio_id, cue.start_seconds});
            if (found == catalog_by_time_.end() ||
                found->second.audio_id != audio_id ||
                std::abs(found->second.start_seconds - cue.start_seconds) > 1e-9 ||
                std::abs(found->second.end_seconds - cue.end_seconds) > 1e-9 ||
                found->second.source_text != cue.source_text) {
                result.error = ResourceError::identity_mismatch;
                return result.error;
            }
            cue.cue_id = found->second.cue_id;
            cue.source_rev = found->second.source_rev;
        }
        apply_local_translation(cue);
        result.cue = std::move(cue);
        return ResourceError::none;
    }
    if (step == SQLITE_DONE) {
        result.error = ResourceError::none;
        return ResourceError::none;
    }
    result.error = ResourceError::query_failed;
    return result.error;
}

ResourceError SubtitlePack::query_by_cue_id(
    const std::string& audio_id,
    const std::string& cue_id,
    QueryResult& result) const {
    result = {};
    if (database_ == nullptr || audio_id.empty() || cue_id.empty()) {
        result.error = ResourceError::query_failed;
        return result.error;
    }
    if (!has_native_identity_ && catalog_by_id_.empty()) {
        result.error = ResourceError::identity_unavailable;
        return result.error;
    }

    if (!has_native_identity_) {
        const auto found = catalog_by_id_.find({audio_id, cue_id});
        if (found == catalog_by_id_.end()) {
            return ResourceError::none;
        }
        const CatalogCueIdentity& identity = found->second;
        const char* sql =
            "SELECT audio_id, a, b, src, zh, speaker "
            "FROM subtitle_cue WHERE audio_id = ? AND ? >= a AND ? < b LIMIT 1";
        Statement statement;
        if (sqlite3_prepare_v2(as_database(database_), sql, -1,
                               &statement.statement, nullptr) != SQLITE_OK) {
            result.error = ResourceError::query_failed;
            return result.error;
        }
        sqlite3_bind_text(statement.statement, 1, audio_id.data(),
                          static_cast<int>(audio_id.size()), SQLITE_TRANSIENT);
        sqlite3_bind_double(statement.statement, 2, identity.start_seconds);
        sqlite3_bind_double(statement.statement, 3, identity.start_seconds);
        const int step = sqlite3_step(statement.statement);
        if (step == SQLITE_DONE) {
            return ResourceError::none;
        }
        if (step != SQLITE_ROW) {
            result.error = ResourceError::query_failed;
            return result.error;
        }
        SubtitleCue cue;
        read_cue(statement.statement, false, cue);
        if (cue.audio_id != identity.audio_id ||
            std::abs(cue.start_seconds - identity.start_seconds) > 1e-9 ||
            std::abs(cue.end_seconds - identity.end_seconds) > 1e-9 ||
            cue.source_text != identity.source_text) {
            result.error = ResourceError::identity_mismatch;
            return result.error;
        }
        cue.cue_id = identity.cue_id;
        cue.source_rev = identity.source_rev;
        apply_local_translation(cue);
        result.cue = std::move(cue);
        return ResourceError::none;
    }

    const char* sql =
        "SELECT audio_id, a, b, src, zh, speaker, cue_id, source_rev "
        "FROM subtitle_cue WHERE audio_id = ? AND cue_id = ? LIMIT 1";
    Statement statement;
    if (sqlite3_prepare_v2(as_database(database_), sql, -1,
                           &statement.statement, nullptr) != SQLITE_OK) {
        result.error = ResourceError::query_failed;
        return result.error;
    }
    sqlite3_bind_text(statement.statement, 1, audio_id.data(),
                      static_cast<int>(audio_id.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(statement.statement, 2, cue_id.data(),
                      static_cast<int>(cue_id.size()), SQLITE_TRANSIENT);
    const int step = sqlite3_step(statement.statement);
    if (step == SQLITE_ROW) {
        SubtitleCue cue;
        read_cue(statement.statement, true, cue);
        apply_local_translation(cue);
        result.cue = std::move(cue);
        return ResourceError::none;
    }
    if (step == SQLITE_DONE) {
        return ResourceError::none;
    }
    result.error = ResourceError::query_failed;
    return result.error;
}

bool SubtitlePack::has_native_identity() const noexcept {
    return has_native_identity_;
}

IdentitySource SubtitlePack::identity_source() const noexcept {
    if (has_native_identity_) {
        return IdentitySource::pack_native;
    }
    if (!catalog_by_id_.empty()) {
        return IdentitySource::catalog_joined;
    }
    return IdentitySource::unavailable;
}

}  // namespace leonidaradio::resources
