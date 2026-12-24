// SPDX-License-Identifier: MIT
#pragma once

#include "common.hpp"

namespace aip {
inline String map_effort(Provider p, View model, View effort) {
    require(one_of(effort, {"auto", "none", "low", "medium", "high", "xhigh", "max"}),
            "invalid_effort");
    if (effort == "auto") return "auto";
    if (p == Provider::DeepSeek && starts(model, "deepseek-")) {
        return one_of(effort, {"medium", "xhigh"}) ? "high" : String(effort);
    }
    if (p == Provider::Messages && starts(model, "claude-")) {
        bool five = starts(model, "claude-opus-5") || starts(model, "claude-sonnet-5") ||
                    starts(model, "claude-haiku-5") || starts(model, "claude-fable-5");
        bool four = model.find("-4-6") != View::npos || model.find("-4-7") != View::npos ||
                    model.find("-4-8") != View::npos;
        if (!(five || four)) return "auto";
        if (effort == "none") return "low";
        if (model.find("-4-6") != View::npos && effort == "xhigh") return "high";
        return String(effort);
    }
    if (p == Provider::Responses || p == Provider::Chat) {
        if (starts(model, "gpt-6")) {
            if (effort == "none") return "low";
            if (effort == "max" && p == Provider::Chat) return "xhigh";
            return String(effort);
        }
        if (starts(model, "gpt-5") || starts(model, "o3") || starts(model, "o4")) {
            if (effort == "none") return "low";
            if (one_of(effort, {"xhigh", "max"}))
                return starts(model, "gpt-5.") && !starts(model, "gpt-5.1") ? "xhigh" : "high";
            return String(effort);
        }
    }
    if (p == Provider::Gemini && (starts(model, "gemini-3") || starts(model, "gemini-4"))) {
        if (effort == "none") return "low";
        if (one_of(effort, {"xhigh", "max"})) return "high";
        if (effort == "medium" && starts(model, "gemini-3-pro")) return "high";
        return String(effort);
    }
    return "auto";
}

inline void apply_params(const J &o, J &body) {
    const auto &params = get(o, "params");
    if (params.is_null()) return;
    require(params.is_object() && params.size() <= 128, "invalid_params");
    for (const auto &[k, v] : params.items()) {
        // Transport, conversation and retention policy are owned by the host.
        require(token(k, "_-", 128) && !one_of(k, {"url",           "baseURL",
                                                   "endpoint",      "proxy",
                                                   "headers",       "apiKey",
                                                   "api_key",       "authorization",
                                                   "Authorization", "messages",
                                                   "input",         "contents",
                                                   "tools",         "system",
                                                   "instructions",  "systemInstruction",
                                                   "store",         "previous_response_id",
                                                   "conversation",  "include",
                                                   "model",         "model_id",
                                                   "stream",        "n"}),
                "reserved_param");
        body[k] = v;
    }
}

inline J tools_for(Provider p, const J &o) {
    J tools = J::array();
    auto &input = get(o, "tools");
    if (input.is_null()) return tools;
    require(input.is_array() && input.size() <= 256, "invalid_tools");
    std::set<String> names;
    for (const auto &t : input) {
        const auto &f = t.contains("function") ? t.at("function") : t;
        auto name = mandatory(f, "name");
        require(token(name, "-_.:", 128), "invalid_tool_name");
        require(names.insert(name).second, "duplicate_tool");
        auto description = str(f, "description");
        const J &schema = f.contains("inputSchema") ? get(f, "inputSchema") : get(f, "parameters");
        require(schema.is_object(), "invalid_tool_schema");
        J item = {{"name", name}, {"description", std::move(description)}};
        if (p == Provider::Messages)
            item["input_schema"] = schema;
        else if (p == Provider::Gemini)
            item["parametersJsonSchema"] = schema;
        else {
            item["parameters"] = schema;
            if (p == Provider::Responses || p == Provider::GeminiLive) {
                item["type"] = "function";
                if (p == Provider::Responses) item["strict"] = flag(f, "strict", false);
            } else {
                copy_key(f, item, "strict");
                J wrapper = {{"type", "function"}, {"function", std::move(item)}};
                item = std::move(wrapper);
            }
        }
        tools.push_back(std::move(item));
    }
    if (p == Provider::Gemini && !tools.empty())
        return J::array({{{"functionDeclarations", std::move(tools)}}});
    return tools;
}

inline J text_part(Provider p, const String &role, const String &text) {
    if (p == Provider::Gemini) return {{"text", text}};
    String type =
        p == Provider::Responses ? (role == "assistant" ? "output_text" : "input_text") : "text";
    return {{"type", type}, {"text", text}};
}
inline J media_part(Provider p, const J &part) {
    const auto kind = str(part, "type");
    auto mime = str(part, "mimeType");
    auto data = str(part, "data");
    if (kind == "image_url") {
        auto url = str(get(part, "image_url"), "url");
        size_t split = url.find(";base64,");
        require(starts(url, "data:") && split != String::npos && split > 5, "invalid_media");
        mime = url.substr(5, split - 5);
        data = url.substr(split + 8);
    }
    require(!data.empty() && std::all_of(data.begin(), data.end(),
                                         [](unsigned char ch) {
                                             return alnum(ch) || ch == '+' || ch == '/' || ch == '=';
                                         }),
            "invalid_media");
    const bool image = one_of(mime, {"image/png", "image/jpeg", "image/webp", "image/gif"});
    const bool pdf = mime == "application/pdf";
    const bool audio = one_of(mime, {"audio/mpeg", "audio/wav", "audio/mp4", "audio/ogg"});
    const bool video = one_of(mime, {"video/mp4", "video/webm", "video/quicktime"});
    require(image || pdf || audio || video, "invalid_media");
    if (p == Provider::Gemini) return {{"inlineData", {{"mimeType", mime}, {"data", std::move(data)}}}};
    if (p == Provider::Messages && (image || pdf)) {
        return {{"type", image ? "image" : "document"},
                {"source", {{"type", "base64"}, {"media_type", mime}, {"data", std::move(data)}}}};
    }
    auto uri = "data:" + mime + ";base64," + data;
    if (p == Provider::Responses) {
        if (image) return {{"type", "input_image"}, {"image_url", std::move(uri)}};
        if (pdf)
            return {{"type", "input_file"},
                    {"filename", str(part, "filename", "document.pdf")},
                    {"file_data", std::move(uri)}};
    }
    if (p == Provider::Chat && image)
        return {{"type", "image_url"}, {"image_url", {{"url", std::move(uri)}}}};
    throw Failure{"unsupported_media"};
}
inline J content_parts(Provider p, const String &role, const J &content) {
    J parts = J::array();
    if (content.is_null()) return parts;
    if (content.is_string()) {
        if (!content.get_ref<const String &>().empty())
            parts.push_back(text_part(p, role, content.get_ref<const String &>()));
        return parts;
    }
    require(content.is_array() && content.size() <= 256, "invalid_content");
    for (const auto &part : content) {
        const auto type = str(part, "type");
        if (one_of(type, {"text", "input_text", "output_text"}))
            parts.push_back(text_part(p, role, mandatory(part, "text")));
        else {
            require(role == "user" && one_of(type, {"image", "image_url", "file", "audio", "video"}),
                    "invalid_content");
            parts.push_back(media_part(p, part));
        }
    }
    return parts;
}

// A conversation has exactly one active batch of pending results. Matching on
// the tool ID (not position) permits out-of-order completion of parallel calls.
struct Conversation {
    Provider p;
    ContextPtr ctx;
    String system;
    J items = J::array();
    std::map<String, String> waiting;
    bool results = false;
    bool tools_enabled;

    Conversation(Provider p, const J &o, const ContextPtr &ctx, bool enabled)
        : p(p), ctx(ctx), system(str(o, "system")), tools_enabled(enabled) {
        const auto &messages = get(o, "messages");
        require(messages.is_array() && !messages.empty() && messages.size() <= 16384,
                "invalid_messages");
        for (const auto &m : messages) {
            const auto role = mandatory(m, "role");
            if (role == "system" || role == "developer") {
                require(waiting.empty(), "missing_tool_result");
                if (!system.empty()) system += "\n\n";
                system += mandatory(m, "content");
                continue;
            }
            if (role == "tool") {
                add_result(m);
                continue;
            }
            require(role == "user" || role == "assistant", "invalid_role");
            require(waiting.empty(), "missing_tool_result");
            auto calls = normalized_calls(m);
            require(calls.empty() || role == "assistant", "invalid_calls");
            for (const auto &c : calls)
                waiting.emplace(str(c, "id"), str(c, "name"));
            const J empty;
            const auto &state = ctx ? ctx->lookup(calls) : empty;
            add_message(role, get(m, "content"), calls, state);
            results = false;
        }
        require(waiting.empty(), "missing_tool_result");
        require(!items.empty(), "invalid_messages");
    }

    void add_result(const J &m) {
        auto id = mandatory(m, "tool_call_id");
        auto it = waiting.find(id);
        require(it != waiting.end(), "unexpected_tool_result");
        auto name = it->second;
        require(str(m, "name", name) == name, "tool_name_mismatch");
        const auto &value = get(m, "content");
        require(m.contains("content"), "missing_tool_result");
        auto text = value.is_string() ? value.get<String>() : value.dump();
        if (p == Provider::Messages || p == Provider::Gemini) {
            auto key = p == Provider::Messages ? "content" : "parts";
            if (!results) items.push_back({{"role", "user"}, {key, J::array()}});
            J part;
            if (p == Provider::Messages) {
                part = {{"type", "tool_result"}, {"tool_use_id", id}, {"content", std::move(text)}};
                if (flag(m, "isError")) part["is_error"] = true;
            } else {
                auto output =
                    value.is_object() ? value : J{{flag(m, "isError") ? "error" : "output", text}};
                J response = {{"name", name}, {"response", std::move(output)}};
                if (!starts(id, "aip_generated_")) response["id"] = id;
                part = {{"functionResponse", std::move(response)}};
            }
            items.back().at(key).push_back(std::move(part));
            results = true;
        } else if (p == Provider::Responses) {
            items.push_back(
                {{"type", "function_call_output"}, {"call_id", id}, {"output", std::move(text)}});
        } else {
            items.push_back({{"role", "tool"}, {"tool_call_id", id}, {"content", std::move(text)}});
        }
        waiting.erase(it);
    }
    void add_message(const String &role, const J &content, const J &calls, const J &state) {
        const bool text = content.is_string() && !content.get_ref<const String &>().empty();
        require(text || (content.is_array() && !content.empty()) || !calls.empty(), "empty_message");
        if (p == Provider::Chat || p == Provider::DeepSeek) {
            J item = {{"role", role},
                      {"content", content.is_array() ? content_parts(p, role, content) : content}};
            for (const auto &c : calls) {
                J function = {{"name", c.at("name")}, {"arguments", c.at("arguments").dump()}};
                item["tool_calls"].push_back(
                    {{"id", c.at("id")}, {"type", "function"}, {"function", std::move(function)}});
            }
            if (p == Provider::DeepSeek && tools_enabled && state.contains("reasoning_content"))
                item["reasoning_content"] = state.at("reasoning_content");
            items.push_back(std::move(item));
        } else if (p == Provider::Responses) {
            for (const auto &r : get(state, "reasoning"))
                items.push_back(r);
            if (text || content.is_array()) {
                if (text)
                    items.push_back({{"role", role}, {"content", content}});
                else
                    items.push_back({{"role", role}, {"content", content_parts(p, role, content)}});
            }
            for (const auto &c : calls)
                items.push_back({{"type", "function_call"},
                                 {"call_id", c.at("id")},
                                 {"name", c.at("name")},
                                 {"arguments", c.at("arguments").dump()}});
        } else if (p == Provider::Messages) {
            J parts = J::array();
            for (const auto &block : get(state, "blocks"))
                parts.push_back(block);
            for (auto &part : content_parts(p, role, content))
                parts.push_back(std::move(part));
            for (const auto &c : calls)
                parts.push_back({{"type", "tool_use"},
                                 {"id", c.at("id")},
                                 {"name", c.at("name")},
                                 {"input", c.at("arguments")}});
            items.push_back({{"role", role}, {"content", std::move(parts)}});
        } else {
            auto parts = content_parts(p, role, content);
            for (const auto &c : calls) {
                const auto id = str(c, "id");
                J function = {{"name", c.at("name")}, {"args", c.at("arguments")}};
                if (!starts(id, "aip_generated_")) function["id"] = id;
                J part = {{"functionCall", std::move(function)}};
                if (get(state, "signatures").contains(id))
                    part["thoughtSignature"] = state.at("signatures").at(id);
                parts.push_back(std::move(part));
            }
            items.push_back(
                {{"role", role == "assistant" ? "model" : "user"}, {"parts", std::move(parts)}});
        }
    }
};
inline J chat_request(Provider p, const J &o, const ContextPtr &ctx) {
    auto model = mandatory(o, "model");
    require(model.size() <= 512 && std::none_of(model.begin(), model.end(), control), "invalid_model");
    auto effort = map_effort(p, model, str(o, "effort", "auto"));
    auto tools = tools_for(p, o);
    Conversation chat(p, o, ctx, !tools.empty());
    bool stream = flag(o, "stream");
    int max_tokens = integer(o, "maxTokens", 0, 1, 16777216);
    J body = J::object();
    String path;
    if (p == Provider::Gemini) {
        require(token(model), "invalid_model");
        path = "/models/" + model + (stream ? ":streamGenerateContent?alt=sse" : ":generateContent");
        if (!chat.system.empty())
            body["systemInstruction"] = {{"parts", J::array({{{"text", chat.system}}})}};
        body["contents"] = std::move(chat.items);
        if (max_tokens) body["generationConfig"]["maxOutputTokens"] = max_tokens;
        if (effort != "auto") {
            auto upper = effort;
            for (char &c : upper)
                c = char(c - 'a' + 'A');
            body["generationConfig"]["thinkingConfig"]["thinkingLevel"] = upper;
        }
    } else {
        body["model"] = model;
        body["stream"] = stream;
        if (p == Provider::Responses) {
            path = "/responses";
            body["store"] = false;
            body["input"] = std::move(chat.items);
            if (!chat.system.empty()) body["instructions"] = chat.system;
            if (max_tokens) body["max_output_tokens"] = max_tokens;
            if (effort != "auto") body["reasoning"]["effort"] = effort;
            if (ctx && !tools.empty()) body["include"] = J::array({"reasoning.encrypted_content"});
        } else {
            if (p == Provider::Messages) {
                path = "/messages";
                if (!chat.system.empty()) body["system"] = chat.system;
                body["max_tokens"] = max_tokens ? max_tokens : 8192;
                if (effort != "auto") body["output_config"]["effort"] = effort;
            } else {
                path = "/chat/completions";
                if (!chat.system.empty())
                    chat.items.insert(chat.items.begin(),
                                      J{{"role", "system"}, {"content", chat.system}});
                if (max_tokens)
                    body[(p == Provider::DeepSeek || flag(o, "legacyMaxTokens"))
                             ? "max_tokens"
                             : "max_completion_tokens"] = max_tokens;
                if (effort != "auto") {
                    if (p == Provider::DeepSeek)
                        body["thinking"]["type"] = effort == "none" ? "disabled" : "enabled";
                    if (effort != "none") body["reasoning_effort"] = effort;
                }
                if (stream && flag(o, "includeUsage")) body["stream_options"]["include_usage"] = true;
            }
            body["messages"] = std::move(chat.items);
        }
    }
    if (!tools.empty()) body["tools"] = std::move(tools);
    apply_params(o, body);
    auto result = http(p, o, path, std::move(body));
    result["appliedEffort"] = effort;
    if (ctx) ctx->bind(p, o);
    return result;
}
} // namespace aip
