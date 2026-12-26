// SPDX-License-Identifier: MIT
#pragma once

#include "decoder.hpp"
#include "web_url.hpp"

namespace aip::web {
constexpr size_t search_bytes = 4096;
constexpr size_t read_bytes = 12000;
constexpr size_t max_body = 2 * MiB;

// Explicit web calls have a closed contract. In particular, never merge
// arbitrary provider params, supply a gateway, or retry with another key.
inline void check_fields(const J &o, bool request, bool read) {
    for (auto it = o.begin(); it != o.end(); ++it) {
        const auto &k = it.key();
        require(!it->is_null(), "invalid_param");
        if (one_of(k, {"op", "provider", "webAction"})) continue;
        if (read ? k == "url" : k == "limit") continue;
        if (!request) {
            require(k == "data", "unsupported_param");
        } else if (!one_of(k, {"apiKey", "keyless", "baseURL"})) {
            require(!read && one_of(k, {"query", "model", "includeDomains", "excludeDomains"}),
                    "unsupported_param");
        }
    }
}
inline void add_filters(const J &o, J &body, View provider) {
    std::set<String> seen;
    for (auto k : {"includeDomains", "excludeDomains"}) {
        if (!o.contains(k)) continue;
        require(provider == "exa" || provider == "tavily", "unsupported_param");
        const auto &domains = o.at(k);
        require(domains.is_array() && !domains.empty() && domains.size() <= 100, "invalid_domains");
        for (const auto &domain : domains) {
            require(domain.is_string() && public_domain(domain.get_ref<const String &>()),
                    "invalid_domains");
            auto name = domain.get<String>();
            for (char &c : name)
                if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            require(seen.insert(name).second, "invalid_domains");
        }
        if (provider == "exa")
            body[k] = domains;
        else if (View(k) == "includeDomains") {
            body["include_domains"] = domains;
            body["include_domains_mode"] = "restrict";
        } else
            body["exclude_domains"] = domains;
    }
}
inline J build(const J &o, View provider, const String &url, int limit) {
    const bool exa = provider == "exa", brave = provider == "brave", deepseek = provider == "deepseek";
    const String origin = exa        ? "https://api.exa.ai"
                          : brave    ? "https://api.search.brave.com"
                          : deepseek ? "https://api.deepseek.com"
                                     : "https://api.tavily.com";
    require(str(o, "baseURL", origin) == origin, "invalid_url");
    J h = {{"Accept", "application/json"}};
    const auto key = str(o, "apiKey");
    if (flag(o, "keyless")) {
        require(provider == "tavily" && key.empty(), "invalid_credential");
        h["X-Tavily-Access-Mode"] = "keyless";
    } else {
        require(!key.empty() && key.size() <= 8192 &&
                    std::all_of(key.begin(), key.end(),
                                [](unsigned char c) { return c > 32 && c < 127; }),
                "invalid_credential");
        if (exa)
            h["x-api-key"] = key;
        else if (brave)
            h["X-Subscription-Token"] = key;
        else
            h["Authorization"] = "Bearer " + key;
    }

    String path;
    J body;
    if (deepseek && !url.empty()) {
        path = "/v1/tools/fetch";
        body = {{"url", url}};
    } else if (!url.empty()) {
        path = exa ? "/contents" : "/extract";
        body = {{"urls", J::array({url})}};
        if (exa) {
            // One extra character lets the local byte cap signal clipping.
            body["text"] = {{"maxCharacters", read_bytes + 1}};
        } else {
            body["format"] = "text";
            body["extract_depth"] = "basic";
            body["include_published_date"] = true;
        }
    } else {
        auto query = mandatory(o, "query");
        validate_query(query, brave);
        require(exa || !o.contains("model"), "unsupported_param");
        path = "/search";
        if (exa) {
            const auto model = str(o, "model", "auto");
            require(one_of(model, {"auto", "lite", "deep-lite", "deep", "instant", "fast",
                                   "deep-reasoning"}),
                    "invalid_model");
            body = {{"query", query},
                    {"type", model},
                    {"numResults", limit},
                    {"contents", {{"highlights", true}}}};
        } else if (brave) {
            path = "/res/v1/web/search?q=" + encode_query(query) + "&count=" + std::to_string(limit) +
                   "&result_filter=web&text_decorations=false";
        } else if (deepseek) {
            path = "/v1/tools/search";
            body = {{"type", "text"}, {"query", query}, {"count", limit}, {"need_content", false}};
        } else {
            body = {{"query", query},
                    {"max_results", limit},
                    {"search_depth", "basic"},
                    {"include_published_date", true}};
        }
        add_filters(o, body, provider);
    }
    if (!brave) h["Content-Type"] = "application/json";
    return {{"ok", true},
            {"method", brave ? "GET" : "POST"},
            {"url", origin + path},
            {"headers", std::move(h)},
            {"body", std::move(body)}};
}

inline View value(const J &v) {
    if (!v.is_string()) return {};
    return v.get_ref<const String &>();
}
inline View clean(View s) {
    View rest = s;
    size_t begin = View::npos, end = 0;
    while (!rest.empty()) {
        size_t pos = s.size() - rest.size();
        auto c = scalar(rest);
        if (c == '\r' || c == '\n' || c == '\t') continue;
        if (c < 32 || (c >= 127 && c <= 159)) return {};
        if (space(c) || invisible(c)) continue;
        if (begin == View::npos) begin = pos;
        end = s.size() - rest.size();
    }
    return begin == View::npos ? View{} : s.substr(begin, end - begin);
}
inline View prefix(View text, size_t bytes, bool &truncated) {
    if (text.size() <= bytes) return text;
    truncated = true;
    while (bytes && (text[bytes] & 0xc0) == 0x80)
        --bytes;
    return text.substr(0, bytes);
}
inline String excerpt(const J &r, View provider, bool read, bool &truncated) {
    if (provider == "exa" && !read) {
        const auto &parts = get(r, "highlights");
        String result;
        if (parts.is_array()) {
            for (const auto &part : parts) {
                auto text = clean(value(part));
                if (text.empty()) continue;
                auto left = search_bytes - result.size();
                if (left <= 1) {
                    truncated = true;
                    break;
                }
                bool clipped = false;
                auto chunk = prefix(text, left - (result.empty() ? 0 : 1), clipped);
                if (!chunk.empty()) {
                    if (!result.empty()) result += '\n';
                    result += chunk;
                }
                if (clipped) {
                    truncated = true;
                    break;
                }
            }
        }
        if (!result.empty()) return result;
    }
    auto key = provider == "exa"        ? "text"
               : provider == "brave"    ? "description"
               : provider == "deepseek" ? (read ? "content" : "snippet")
               : read                   ? "raw_content"
                                        : "content";
    return String(prefix(clean(value(get(r, key))), read ? read_bytes : search_bytes, truncated));
}
inline bool error_marked(const J &d) {
    for (auto key : {"error", "err_code", "detail"})
        if (!get(d, key).is_null()) return true;
    const auto &errors = get(d, "errors");
    if (!errors.is_null() && !(errors.is_array() && errors.empty())) return true;
    for (auto key : {"status", "status_code", "statusCode"}) {
        const auto &s = get(d, key);
        if (s.is_null() || s == "success" || s == "ok") continue;
        if (!s.is_number_integer() || s < 200 || s >= 300) return true;
    }
    return one_of(value(get(d, "type")), {"error", "Error", "ErrorResponse"}) ||
           get(d, "ok") == false || get(d, "success") == false;
}
inline J failed(const char *code, size_t count) {
    return {{"ok", false}, {"error", code}, {"failedCount", count}};
}

// A provider may report per-URL failures in an otherwise successful response.
// A failure for the requested URL takes precedence over conflicting content.
inline bool read_status(const J &d, View provider, View url, size_t &failures) {
    const bool exa = provider == "exa";
    const auto key = exa ? "statuses" : "failed_results";
    if (!d.contains(key)) return true;
    const auto &entries = d.at(key);
    require(entries.is_array(), "invalid_response");
    require(entries.size() <= 100, "limit");
    bool found = !exa, denied = false;
    for (const auto &entry : entries) {
        auto id = value(get(entry, exa ? "id" : "url"));
        require(!id.empty(), "invalid_response");
        if (exa && get(entry, "status") == "success" && !error_marked(entry)) {
            if (id == url) found = true;
        } else {
            ++failures;
            if (id == url) denied = true;
        }
    }
    return found && !denied;
}

inline J decode(View provider, const String &url, int limit, const J &d) {
    require(d.is_object(), "invalid_response");
    require(!error_marked(d), "provider_error");
    const bool read = !url.empty(), brave = provider == "brave", deepseek = provider == "deepseek";
    const bool fetch = deepseek && read;
    if (deepseek && !read) require(get(d, "type") == "text", "invalid_response");
    size_t failures = 0;
    if (read && !fetch && !read_status(d, provider, url, failures))
        return failed(failures ? "provider_error" : "invalid_response", failures);
    const auto &container = brave ? get(d, "web") : d;
    if (brave) require(!error_marked(container), "provider_error");
    const auto &rows = get(container, "results");
    // Brave can omit its nullable web section when a search has no web matches.
    bool no_web = brave && container.is_null() && get(d, "type") == "search";
    if (fetch)
        require(!d.contains("results"), "invalid_response");
    else
        require(rows.is_array() || no_web, failures ? "provider_error" : "invalid_response");
    const size_t count = fetch ? 1 : rows.size();
    require(count <= 100, "limit");
    J results = J::array();
    std::set<View> seen;
    bool truncated = get(d, "truncated") == true;
    const auto date_key = brave               ? "page_age"
                          : provider == "exa" ? "publishedDate"
                          : deepseek          ? "date"
                                              : "published_date";
    for (size_t i = 0; i < count; ++i) {
        // DeepSeek Fetch returns one page without a URL. Only an absent URL
        // inherits the approved target. An explicit value must match exactly.
        const auto &r = fetch ? d : rows.at(i);
        auto link = fetch && !r.contains("url") ? View(url) : value(get(r, "url"));
        if (error_marked(r) || !public_url(link, read) || (read && link != url)) {
            ++failures;
            continue;
        }
        // A heading fragment is local to the document. Return the canonical
        // document link once. Leave queries, router fragments and opaque
        // values alone. A Fetch response must always match its exact request.
        if (deepseek && !read) {
            auto anchor = link.find('#');
            if (anchor != View::npos && link.find('?') == View::npos) {
                auto part = link.substr(anchor + 1);
                if (part.size() <= 128 && std::all_of(part.begin(), part.end(), [](unsigned char c) {
                        return alnum(c) || c == '-' || c == '_' || c == '.' || c == ':';
                    })) link = link.substr(0, anchor);
            }
        }
        if (seen.count(link)) continue;
        if (results.size() >= static_cast<size_t>(limit)) {
            truncated = true;
            continue;
        }
        auto text = excerpt(r, provider, read, truncated);
        if (text.empty()) {
            ++failures;
            continue;
        }
        seen.emplace(link);
        auto title = prefix(clean(value(get(r, "title"))), 512, truncated);
        J item = {{"url", String(link)}, {"title", String(title)}, {"text", std::move(text)}};
        auto date = fetch ? View{} : clean(value(get(r, date_key)));
        if (!date.empty() && date.size() <= 128) item["publishedDate"] = String(date);
        if (get(r, "truncated") == true) truncated = true;
        results.push_back(std::move(item));
    }
    if (results.empty() && (read || failures))
        return failed(failures ? "provider_error" : "invalid_response", failures);
    auto result = normalized_result();
    result["done"] = true;
    result["results"] = std::move(results);
    result["failedCount"] = failures;
    result["truncated"] = truncated;
    return result;
}

inline J execute(const J &o, View op) {
    auto provider = mandatory(o, "provider");
    require(one_of(provider, {"exa", "tavily", "brave", "deepseek"}), "unsupported_operation");
    auto action = mandatory(o, "webAction");
    bool request = op == "request", read = action == "read";
    require((request || op == "parse") && (read ? provider != "brave" : action == "search"),
            "unsupported_operation");
    check_fields(o, request, read);
    auto url = read ? mandatory(o, "url") : String{};
    if (read) require(public_url(url, true), "invalid_url");
    int limit = read ? 1 : integer(o, "limit", 5, 1, 20);
    if (request) return build(o, provider, url, limit);

    const auto &data = get(o, "data");
    if (data.is_string()) {
        const auto &raw = data.get_ref<const String &>();
        // A JSON parser can otherwise treat an embedded NUL as end of input.
        require(raw.find('\0') == String::npos, "invalid_json");
        return decode(provider, url, limit, parse_json(raw, max_body));
    }
    require(data.is_object(), "invalid_response");
    require(data.dump().size() <= max_body, "limit");
    return decode(provider, url, limit, data);
}
} // namespace aip::web
