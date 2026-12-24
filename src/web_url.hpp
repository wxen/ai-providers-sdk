// SPDX-License-Identifier: MIT
#pragma once

#include "common.hpp"

namespace aip::web {
// All strings originate in parse_json(), which already validates UTF-8.
inline uint32_t scalar(View &s) {
    auto c = static_cast<unsigned char>(s.front());
    s.remove_prefix(1);
    if (c < 128) return c;
    int remaining = c < 224 ? 1 : c < 240 ? 2 : 3;
    uint32_t value = c & (0x3f >> remaining);
    while (remaining-- > 0) {
        value = (value << 6) | (s.front() & 0x3f);
        s.remove_prefix(1);
    }
    return value;
}
inline bool space(uint32_t c) {
    return (c >= 9 && c <= 13) || c == 32 || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f ||
           c == 0x205f || c == 0x3000;
}
inline bool invisible(uint32_t c) {
    return c < 32 || (c >= 127 && c <= 159) || c == 0x200b || c == 0xfeff ||
           (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069);
}
inline void validate_query(View s, bool brave) {
    require(s.size() <= 4096, "limit");
    size_t words = 0, chars = 0;
    bool in_word = false;
    while (!s.empty()) {
        auto c = scalar(s);
        require(!invisible(c), "invalid_query");
        ++chars;
        bool word = !space(c);
        if (!in_word && word) ++words;
        in_word = word;
    }
    require(words != 0, "invalid_query");
    require(!brave || (chars <= 600 && words <= 75), "limit");
}

// Conservative syntax gate. Do not resolve, connect, or infer that any
// syntactically valid name actually resolves to a public address.
inline bool public_domain(View host) {
    if (host.empty() || host.size() > 253 || host.find('.') == View::npos) return false;
    while (true) {
        size_t dot = host.find('.');
        auto label = host.substr(0, dot);
        if (!token(label, "-", 63) || !alnum(label.front()) || !alnum(label.back())) return false;
        if (dot == View::npos) break;
        host.remove_prefix(dot + 1);
    }
    String suffix(host);
    for (char &c : suffix)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (starts(suffix, "xn--")) return suffix.size() > 4;
    return suffix.size() >= 2 &&
           std::all_of(suffix.begin(), suffix.end(), [](char c) { return c >= 'a' && c <= 'z'; }) &&
           !one_of(suffix, {"alt", "arpa", "corp", "example", "home", "internal", "intranet", "invalid",
                            "lan", "local", "localdomain", "localhost", "onion", "private", "test"});
}
inline int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
inline bool public_url(View s, bool read) {
    if (s.size() > 2048 || !starts(s, "https://")) return false;
    s.remove_prefix(8);
    auto host = s.substr(0, s.find_first_of("/?#"));
    s.remove_prefix(host.size());
    if (ends(host, ":443")) host.remove_suffix(4);
    if (!public_domain(host)) return false;
    bool fragment = false;
    while (!s.empty()) {
        auto c = scalar(s);
        if (c == '#') {
            if (read || fragment) return false;
            fragment = true;
        } else if (c == '%') {
            if (s.size() < 2) return false;
            int high = hex_digit(s[0]), low = hex_digit(s[1]);
            if (high < 0 || low < 0) return false;
            int byte = high * 16 + low;
            if (control(static_cast<unsigned char>(byte)) || byte == '\\') return false;
            s.remove_prefix(2);
        } else if (c < 128) {
            auto ch = static_cast<unsigned char>(c);
            if (!alnum(ch) && View("-._~!$&'()*+,;=:@/?").find(ch) == View::npos) return false;
        } else if (space(c) || invisible(c))
            return false;
    }
    return true;
}
inline String encode_query(View query) {
    static constexpr char hex[] = "0123456789ABCDEF";
    String encoded;
    for (unsigned char c : query) {
        if (alnum(c) || View("-._~").find(c) != View::npos)
            encoded.push_back(static_cast<char>(c));
        else {
            encoded.push_back('%');
            encoded.push_back(hex[c >> 4]);
            encoded.push_back(hex[c & 15]);
        }
    }
    return encoded;
}
} // namespace aip::web
