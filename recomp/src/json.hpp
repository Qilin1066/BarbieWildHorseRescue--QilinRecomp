// Minimal streaming JSON writer (no dependencies). Output only.
#pragma once

#include <concepts>
#include <cstdint>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace qilin {

// The length of the well-formed UTF-8 sequence at s[i] (1 to 4), or 0 if the
// bytes there aren't one (a stray continuation byte, a cut-off sequence, an
// overlong form, a surrogate, past U+10FFFF). JSON must be UTF-8: names read
// from a file header or a Linux file name may be anything.
inline size_t utf8_sequence(std::string_view s, size_t i) {
    const auto at = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = at(i);
    if (c < 0x80) return 1;
    size_t n;
    uint32_t code;
    if (c >= 0xC2 && c <= 0xDF) n = 2, code = c & 0x1Fu;
    else if (c >= 0xE0 && c <= 0xEF) n = 3, code = c & 0x0Fu;
    else if (c >= 0xF0 && c <= 0xF4) n = 4, code = c & 0x07u;
    else return 0;
    if (i + n > s.size()) return 0;
    for (size_t k = 1; k < n; ++k) {
        if ((at(i + k) & 0xC0) != 0x80) return 0;
        code = code << 6 | (at(i + k) & 0x3Fu);
    }
    if ((n == 3 && code < 0x800) || (n == 4 && (code < 0x10000 || code > 0x10FFFF)) || (code >= 0xD800 && code <= 0xDFFF)) return 0;
    return n;
}

class JsonWriter {
public:
    explicit JsonWriter(bool pretty = false) : pretty_(pretty) {}

    JsonWriter& begin_object() { open('{', true); return *this; }
    JsonWriter& end_object() { close('}'); return *this; }
    JsonWriter& begin_array() { open('[', false); return *this; }
    JsonWriter& end_array() { close(']'); return *this; }

    JsonWriter& key(std::string_view k) {
        if (!first_) out_ += ',';
        newline();
        string_raw(k);
        out_ += pretty_ ? ": " : ":";
        after_key_ = true;
        return *this;
    }

    JsonWriter& value(std::string_view s) { prefix(); string_raw(s); return *this; }
    JsonWriter& value(const char* s) { return value(std::string_view(s)); }
    JsonWriter& value(const std::string& s) { return value(std::string_view(s)); }
    JsonWriter& value(bool b) { prefix(); out_ += b ? "true" : "false"; return *this; }
    // Any integer type, printed as a number (uint8_t too, never as a character).
    template <std::integral T>
        requires(!std::same_as<T, bool>)
    JsonWriter& value(T v) {
        prefix();
        std::format_to(std::back_inserter(out_), "{}", +v);
        return *this;
    }
    JsonWriter& null() { prefix(); out_ += "null"; return *this; }
    JsonWriter& hex32(uint32_t v) { return value(std::string_view(std::format("{:08X}", v))); }

    template <class T> JsonWriter& kv(std::string_view k, const T& v) { key(k); return value(v); }

    const std::string& str() const { return out_; }

private:
    void open(char c, bool object) {
        prefix();
        out_ += c;
        stack_.push_back(object);
        first_ = true;
    }
    void prefix() {
        if (after_key_) {
            after_key_ = false;
            first_ = false;
            return;
        }
        if (!stack_.empty()) {
            if (!first_) out_ += ',';
            newline();
        }
        first_ = false;
    }
    void close(char c) {
        stack_.pop_back();
        if (!first_) newline();
        out_ += c;
        first_ = false;
    }
    void newline() {
        if (!pretty_) return;
        out_ += '\n';
        out_.append(stack_.size() * 2, ' ');
    }
    void string_raw(std::string_view s) {
        out_ += '"';
        for (size_t i = 0; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c >= 0x80) {
                // Well-formed UTF-8 as it is; anything else as U+FFFD.
                if (const size_t n = utf8_sequence(s, i)) {
                    out_.append(s.substr(i, n));
                    i += n - 1;
                } else {
                    out_ += "\\ufffd";
                }
                continue;
            }
            switch (c) {
                case '"': out_ += "\\\""; break;
                case '\\': out_ += "\\\\"; break;
                case '\n': out_ += "\\n"; break;
                case '\r': out_ += "\\r"; break;
                case '\t': out_ += "\\t"; break;
                default:
                    if (c < 0x20) std::format_to(std::back_inserter(out_), "\\u{:04x}", c);
                    else out_ += char(c);
            }
        }
        out_ += '"';
    }

    bool pretty_;
    bool first_ = true;
    bool after_key_ = false;
    std::vector<bool> stack_;
    std::string out_;
};

}  // namespace qilin
