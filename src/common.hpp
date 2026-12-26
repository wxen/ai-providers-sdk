// SPDX-License-Identifier: MIT
#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aip {
using J = nlohmann::json;
using String = std::string;
using View = std::string_view;
constexpr size_t MiB = 1024 * 1024;
constexpr size_t max_input = 32 * MiB;
constexpr size_t max_event = 2 * MiB;
constexpr size_t max_arguments = 1 * MiB;
constexpr size_t max_data = 8 * MiB;
constexpr size_t max_calls = 128;
constexpr size_t max_rounds = 128;

// All codes crossing the ABI are static strings. Provider messages and input
// fragments never become errors, including on a JSON conversion exception.
struct Failure {
    const char *code;
};
inline void require(bool ok, const char *code = "invalid_input") {
    if (!ok) throw Failure{code};
}
inline bool starts(View s, View prefix) {
    return s.substr(0, prefix.size()) == prefix;
}
inline bool ends(View s, View suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}
inline bool one_of(View s, std::initializer_list<View> values) {
    return std::find(values.begin(), values.end(), s) != values.end();
}
inline bool control(unsigned char ch) {
    return ch < 32 || ch == 127;
}
inline bool alnum(unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}
inline bool token(View s, View extra = "-_.", size_t max = 256) {
    return !s.empty() && s.size() <= max && s != "." && s != ".." &&
           std::all_of(s.begin(), s.end(),
                       [&](unsigned char ch) { return alnum(ch) || extra.find(ch) != View::npos; });
}
inline void append(String &out, View bytes, size_t limit = max_event) {
    require(bytes.size() <= limit && out.size() <= limit - bytes.size(), "limit");
    out.append(bytes.data(), bytes.size());
}

inline const J &get(const J &o, const char *key) {
    static const J nil;
    auto it = o.find(key);
    return it == o.end() ? nil : *it;
}
inline String str(const J &o, const char *key, String fallback = {}) {
    const auto &v = get(o, key);
    if (v.is_null()) return fallback;
    require(v.is_string(), "invalid_string");
    return v.get<String>();
}
inline bool flag(const J &o, const char *key, bool fallback = false) {
    const auto &v = get(o, key);
    if (v.is_null()) return fallback;
    require(v.is_boolean(), "invalid_boolean");
    return v.get<bool>();
}
inline int integer(const J &o, const char *key, int fallback, int lo, int hi) {
    const auto &v = get(o, key);
    if (v.is_null()) return fallback;
    require(v.is_number_integer() && v >= lo && v <= hi, "invalid_number");
    return v.get<int>();
}
inline String mandatory(const J &o, const char *key) {
    auto s = str(o, key);
    require(!s.empty(), "missing_field");
    return s;
}
inline void copy_key(const J &from, J &to, const char *key, const char *rename = nullptr) {
    if (from.contains(key) && !from.at(key).is_null()) to[rename ? rename : key] = from.at(key);
}

inline J parse_json(View data, size_t limit = max_input) {
    require(!data.empty(), "invalid_json");
    require(data.size() <= limit, "limit");
    // Bound recursion before the parser descends, and reject duplicate keys.
    // In particular, never execute a tool where parsers can disagree on values.
    std::vector<std::set<String, std::less<>>> keys;
    auto check = [&](int depth, J::parse_event_t event, J &v) {
        require(depth >= 0 && depth <= 64, "limit");
        if (event == J::parse_event_t::object_start)
            keys.emplace_back();
        else if (event == J::parse_event_t::object_end)
            keys.pop_back();
        else if (event == J::parse_event_t::key) {
            require(!keys.empty() && keys.back().insert(v.get_ref<const String &>()).second,
                    "duplicate_key");
        }
        return true;
    };
    try {
        return J::parse(data.begin(), data.end(), check);
    } catch (const J::exception &) {
        throw Failure{"invalid_json"};
    }
}
inline J parse_input(const char *json) {
    require(json != nullptr);
    auto result = parse_json(json);
    require(result.is_object());
    return result;
}

enum class Provider {
    Chat,
    Responses,
    Messages,
    DeepSeek,
    Gemini,
    Image,
    Video,
    GeminiLive,
    GPTLive,
    Speech,
    Transcription,
    Search
};
inline Provider provider(const J &o) {
    const auto name = str(o, "provider");
    if (name == "openai") return Provider::Chat;
    if (name == "openai-responses") return Provider::Responses;
    if (name == "anthropic") return Provider::Messages;
    if (name == "deepseek") return Provider::DeepSeek;
    if (name == "google" || name == "gemini") return Provider::Gemini;
    if (name == "openai-image") return Provider::Image;
    if (name == "google-video") return Provider::Video;
    if (name == "google-live") return Provider::GeminiLive;
    if (name == "openai-live") return Provider::GPTLive;
    if (name == "elevenlabs") return Provider::Speech;
    if (name == "deepgram") return Provider::Transcription;
    if (name == "exa") return Provider::Search;
    throw Failure{"unknown_provider"};
}
inline bool is_chat(Provider p) {
    return p == Provider::Chat || p == Provider::Responses || p == Provider::Messages ||
           p == Provider::DeepSeek || p == Provider::Gemini;
}
inline String default_base(Provider p) {
    switch (p) {
    case Provider::Messages:
        return "https://api.anthropic.com/v1";
    case Provider::DeepSeek:
        return "https://api.deepseek.com";
    case Provider::Gemini:
    case Provider::GeminiLive:
    case Provider::Video:
        return "https://generativelanguage.googleapis.com/v1beta";
    case Provider::Speech:
        return "https://api.elevenlabs.io/v1";
    case Provider::Transcription:
        return "https://api.deepgram.com";
    case Provider::Search:
        return "https://api.exa.ai";
    default:
        return "https://api.openai.com/v1";
    }
}
inline String base_url(Provider p, const J &o) {
    auto url = str(o, "baseURL");
    if (url.empty()) url = default_base(p);
    require(url.size() <= 2048 && std::all_of(url.begin(), url.end(),
                                              [](unsigned char c) {
                                                  return c > 32 && c < 127 &&
                                                         View("@?#\\%").find(c) == View::npos;
                                              }),
            "invalid_url");
    bool https = starts(url, "https://");
    require(https || (starts(url, "http://") && flag(o, "allowLocalHTTP")), "invalid_url");
    size_t start = https ? 8 : 7;
    auto slash = url.find('/', start);
    auto authority = url.substr(start, slash - start);
    auto port = authority.find(':', starts(authority, "[::1]") ? 5 : 0);
    auto host = authority.substr(0, port);
    const bool local = one_of(host, {"localhost", "127.0.0.1", "[::1]"});
    require(https || local, "invalid_url");
    if (!local) {
        require(token(host, ".-", 253) && host.front() != '.' && host.back() != '.' &&
                    host.find("..") == String::npos,
                "invalid_url");
    }
    if (port != String::npos) {
        unsigned v = 0;
        auto end = authority.data() + authority.size();
        auto r = std::from_chars(authority.data() + port + 1, end, v);
        require(r.ec == std::errc() && r.ptr == end && v > 0 && v <= 65535, "invalid_url");
    }
    if (slash != String::npos) {
        while (url.size() > start && url.back() == '/')
            url.pop_back();
        if (slash < url.size()) {
            auto path = View(url).substr(slash + 1);
            require(token(path, "/-._~", 2048) && path.find("//") == View::npos, "invalid_url");
            auto segments = "/" + String(path) + "/";
            require(segments.find("/../") == String::npos && segments.find("/./") == String::npos,
                    "invalid_url");
        }
    }
    if (p == Provider::Messages && !ends(url, "/v1")) url += "/v1";
    return url;
}
inline J headers(Provider p, const J &o) {
    J h = J::object();
    if (p == Provider::Messages) h["anthropic-version"] = "2023-06-01";
    auto key = str(o, "apiKey");
    if (!key.empty()) {
        require(key.size() <= 8192 && std::all_of(key.begin(), key.end(),
                                                  [](unsigned char c) { return c > 32 && c < 127; }),
                "invalid_credential");
        switch (p) {
        case Provider::Messages:
        case Provider::Search:
            h["x-api-key"] = key;
            break;
        case Provider::Gemini:
        case Provider::Video:
        case Provider::GeminiLive:
            h["x-goog-api-key"] = key;
            break;
        case Provider::Speech:
            h["xi-api-key"] = key;
            break;
        case Provider::Transcription:
            h["Authorization"] = "Token " + key;
            break;
        default:
            h["Authorization"] = "Bearer " + key;
        }
    }
    return h;
}
inline J http(Provider p, const J &o, const String &path, J body = nullptr) {
    auto h = headers(p, o);
    bool post = !body.is_null();
    if (post) h["Content-Type"] = "application/json";
    if (is_chat(p) && post && flag(o, "stream")) h["Accept"] = "text/event-stream";
    return {{"ok", true},
            {"method", post ? "POST" : "GET"},
            {"url", base_url(p, o) + path},
            {"headers", std::move(h)},
            {"body", std::move(body)}};
}
inline J socket(Provider p, const J &o, const String &path, J hello = nullptr) {
    auto r = http(p, o, path);
    auto url = str(r, "url");
    require(starts(url, "https://"), "invalid_url");
    r["url"] = "wss" + url.substr(5);
    r["transport"] = "websocket";
    if (!hello.is_null()) r["initial"] = std::move(hello);
    return r;
}

inline J args_object(const J &value) {
    auto args = value.is_string() ? parse_json(value.get_ref<const String &>(), max_arguments) : value;
    require(args.is_object(), "invalid_tool_arguments");
    return args;
}
inline void valid_id(const String &id) {
    require(!id.empty() && id.size() <= 512 && std::none_of(id.begin(), id.end(), control),
            "invalid_call_id");
}
inline J call(String id, String name, const J &args) {
    valid_id(id);
    require(token(name, "-_.:", 128), "invalid_tool_name");
    return {{"id", std::move(id)}, {"name", std::move(name)}, {"arguments", args_object(args)}};
}
inline J normalized_calls(const J &message) {
    J out = J::array();
    auto &calls = message.contains("calls") ? get(message, "calls") : get(message, "tool_calls");
    if (calls.is_null()) return out;
    require(calls.is_array() && calls.size() <= max_calls, "invalid_calls");
    std::set<String> ids;
    for (auto &c : calls) {
        auto &f = c.contains("function") ? c.at("function") : c;
        auto id = str(c, "id");
        require(ids.insert(id).second, "duplicate_call");
        out.push_back(call(id, str(f, "name"), get(f, "arguments")));
    }
    return out;
}

// A local drift check for one trusted caller, never an authorization decision.
// Bind the canonical values without retaining an additional prompt or key.
struct RequestStamp {
    size_t bytes = 0, value = 0;
    RequestStamp() = default;
    explicit RequestStamp(View raw) : bytes(raw.size()), value(std::hash<View>{}(raw)) {}
    bool operator==(const RequestStamp &other) const {
        return bytes == other.bytes && value == other.value;
    }
};

struct ResponseTurn {
    bool awaiting = false, closed = false, developer_prefix = false;
    size_t count = 0;
    String first;
    RequestStamp credential, instructions;
    std::vector<RequestStamp> history;
    std::set<String> ids;
};

struct MessageTurn {
    enum class Phase { initial, awaiting, paused, results, closed };
    Phase phase = Phase::initial;
    bool beta = false, resumed = false, opted_in = false;
    size_t requests = 0, result_count = 0;
    String root, token, container, replay, result_id;
    RequestStamp options, credential;
    std::vector<RequestStamp> history, prior_tokens;
    J assistant;
    std::chrono::steady_clock::time_point expires{};
};

// Continuity data belongs exclusively to an in-memory context. Do not cache
// credentials, request headers, the original prompt or proxy configuration.
struct Context {
    bool bound = false;
    Provider kind = Provider::Chat;
    String endpoint, model, scope;
    struct Round {
        J calls, state;
    };
    std::map<String, Round> rounds;
    size_t stored = 0;
    size_t active_streams = 0;
    MessageTurn messages;
    ResponseTurn responses;

    void close_messages() {
        messages = MessageTurn{};
        messages.phase = MessageTurn::Phase::closed;
        rounds.clear();
        stored = 0;
    }

    void bind(Provider p, const J &o) {
        require(active_streams == 0, "context_busy");
        auto url = base_url(p, o);
        auto m = mandatory(o, "model");
        auto s = str(o, "scope");
        require(s.size() <= 512, "limit");
        if (bound)
            require(p == kind && url == endpoint && m == model && s == scope, "context_mismatch");
        else {
            kind = p;
            endpoint = std::move(url);
            model = std::move(m);
            scope = std::move(s);
            bound = true;
        }
    }
    void check(Provider p) const { require(bound && p == kind, "context_mismatch"); }
    void check_message_source(const J &o) const {
        check(Provider::Messages);
        require(messages.phase == MessageTurn::Phase::awaiting &&
                    (!o.contains("baseURL") || str(o, "baseURL") == messages.root) &&
                    (!o.contains("scope") || str(o, "scope") == scope) &&
                    (!o.contains("model") || str(o, "model") == model) &&
                    (!o.contains("apiKey") || RequestStamp(str(o, "apiKey")) == messages.credential),
                "context_mismatch");
    }
    void save(const J &calls, const J &state) {
        if (calls.empty() || state.empty()) return;
        auto id = str(calls.at(0), "id");
        require(!rounds.count(id), "duplicate_call");
        auto bytes = state.dump().size() + calls.dump().size();
        require(rounds.size() < max_rounds && stored + bytes <= max_data, "limit");
        rounds.emplace(std::move(id), Round{calls, state});
        stored += bytes;
    }
    const J &lookup(const J &calls) const {
        static const J none;
        if (calls.empty()) return none;
        auto it = rounds.find(str(calls.at(0), "id"));
        if (it == rounds.end()) return none;
        require(calls == it->second.calls, "context_mismatch");
        return it->second.state;
    }
};
using ContextPtr = std::shared_ptr<Context>;
} // namespace aip
