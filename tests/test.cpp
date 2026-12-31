#include "ai_providers.h"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using J = nlohmann::json;
using S = std::string;
using Stream = std::unique_ptr<aip_stream, decltype(&aip_stream_free)>;
using Context = std::unique_ptr<aip_context, decltype(&aip_context_free)>;
static std::atomic<int> checks{0};
static void check(bool condition, int line) {
    ++checks;
    if (!condition) throw std::runtime_error("Contract check failed at line " + std::to_string(line));
}
#define CHECK(expr) check((expr), __LINE__)

static J read(char *s) {
    std::unique_ptr<char, decltype(&aip_free)> memory(s, aip_free);
    CHECK(s != nullptr);
    auto j = J::parse(s);
    CHECK(j.is_object() && j.contains("ok"));
    return j;
}
static J request(const J &q, aip_context *ctx = nullptr) {
    auto input = q.dump();
    return read(ctx ? aip_context_call(ctx, input.c_str()) : aip_call(input.c_str()));
}
static J parse(S name, const J &data, aip_context *ctx = nullptr) {
    return request({{"op", "parse"}, {"provider", name}, {"data", data}}, ctx);
}
static Stream open_stream(S name = "openai", bool early = false, aip_context *ctx = nullptr) {
    auto input = J{{"provider", name}, {"incrementalTools", early}}.dump();
    Stream out(ctx ? aip_context_stream_new(ctx, input.c_str()) : aip_stream_new(input.c_str()),
               aip_stream_free);
    CHECK(out != nullptr);
    return out;
}
static J push(Stream &s, const S &bytes, bool end = false) {
    return read(aip_stream_push(s.get(), bytes.data(), bytes.size(), end));
}
static S event(const J &j) {
    return "data: " + j.dump() + "\n\n";
}
static J user(S text = "Hello") {
    return {{"role", "user"}, {"content", text}};
}
static J spec(S provider, S model = "model") {
    return {
        {"op", "request"}, {"provider", provider}, {"messages", J::array({user()})}, {"model", model}};
}
static J weather() {
    return {{"name", "weather"},
            {"description", "Read a local temperature."},
            {"inputSchema", {{"type", "object"}, {"properties", {{"city", {{"type", "string"}}}}}}}};
}
static J result(const J &call) {
    return {{"role", "tool"},
            {"name", call.at("name")},
            {"tool_call_id", call.at("id")},
            {"content", "Sunny"}};
}
static void append_results(J &q, const J &parsed) {
    q["messages"].push_back(
        {{"role", "assistant"}, {"content", parsed.at("text")}, {"calls", parsed.at("calls")}});
    for (auto &c : parsed.at("calls"))
        q["messages"].push_back(result(c));
}
static void input_validation() {
    for (const char *raw : {"", "", "[]", "true", "{\"op\":true}", "{\"op\":\"no\"}", "{}",
                            "{\"op\":\"models\",\"provider\":\"other\"}"})
        CHECK(!read(aip_call(raw)).at("ok").get<bool>());
    CHECK(read(aip_call("{\"op\":\"models\",\"op\":\"route\"}")).at("error") == "duplicate_key");
    S deep = "{\"q\":" + S(128, '[') + "1" + S(128, ']') + "}";
    CHECK(read(aip_call(deep.c_str())).at("error") == "limit");
    for (const char *bad : {
             R"({"op":"models","provider":"openai","z":{"a":false,"a":null}})",
             R"({"op":"models","provider":"openai","z":[{"x":1},{"x":2,"\u0078":3}]})",
             R"({"op":"models","provider":"openai","z":{"":true,"":[]}})"}) {
        CHECK(read(aip_call(bad)).at("error") == "duplicate_key");
    }
    const S before = R"({"op":"models","provider":"openai","z":)";
    auto nested = [&](int depth, const S &value) {
        auto text = before + S(depth, '[') + value + S(depth, ']') + "}";
        return read(aip_call(text.c_str()));
    };
    CHECK(nested(63, "true").at("ok") == true);
    CHECK(nested(64, "true").at("error") == "limit");
    CHECK(nested(63, "{}").at("ok") == true);
    CHECK(nested(64, "{}").at("error") == "limit");
    CHECK(nested(18, "1e9999").at("error") == "invalid_json");
    CHECK(read(aip_call((before + "null} trailing").c_str())).at("error") == "invalid_json");
    {
        auto conversation = spec("openai");
        auto &messages = conversation.at("messages");
        for (size_t i = 1; i <= 12000; ++i) {
            messages.push_back({{"role", i % 2 ? "assistant" : "user"},
                                {"content", "line-" + std::to_string(i)}});
        }
        CHECK(request(conversation).at("body").at("messages") == messages);
    }
    J q = spec("openai");
    for (auto *url : {"https:///host", "http://localhost:8080",
                      "https://"
                      "a:b"
                      "@host/",
                      "ftp://host", "https://bad.example/path?key=abc", "https://host#key",
                      "https://ho st/", "https://foo/../test", "https://foo/%2e%2e/test",
                      "https://foo\\bar/", "https://host:70000", "https://host:abc",
                      "https://host:", "https://.bad", "https://foo..bar", "https://host/x\nH:"}) {
        q["baseURL"] = url;
        CHECK(request(q).at("error") == "invalid_url");
    }
    q["allowLocalHTTP"] = true;
    for (auto *url :
         {"http://localhost:8080/v1", "http://127.0.0.1:11434/v1", "http://[::1]:8181/v1"}) {
        q["baseURL"] = url;
        CHECK(request(q).at("url") == S(url) + "/chat/completions");
    }
    q["baseURL"] = "http://127.0.0.1.example/v1";
    CHECK(request(q).at("error") == "invalid_url");
    q["baseURL"] = "https://example.test/deployment/v1/";
    q["apiKey"] = "private\r\nX-Debug: no";
    auto e = request(q);
    CHECK(e.at("error") == "invalid_credential" && e.dump().find("private") == S::npos);
    q["apiKey"] = "synthetic-value";
    auto ok = request(q);
    CHECK(ok.at("headers").at("Authorization") == "Bearer synthetic-value");
    CHECK(ok.at("url") == "https://example.test/deployment/v1/chat/completions");
    CHECK(ok.at("body").dump().find("synthetic-value") == S::npos);
    for (auto key : {"stream", "store", "model", "messages", "headers", "proxy", "apiKey", "input",
                     "tools", "previous_response_id"}) {
        q["params"] = J{{key, true}};
        CHECK(request(q).at("error") == "reserved_param");
    }
    q["params"] = {{"temperature", 0.2}};
    CHECK(request(q).at("body").at("temperature") == 0.2);
    q["maxTokens"] = -1;
    CHECK(request(q).at("error") == "invalid_number");
    q["maxTokens"] = 1024;
    q["messages"] = J::array();
    CHECK(request(q).at("error") == "invalid_messages");
    q["messages"] = J::array({user()});
    q["tools"] = J::array({weather(), weather()});
    CHECK(request(q).at("error") == "duplicate_tool");
    q["tools"] = J::array({weather()});
    q["tools"][0]["name"] = "bad tool";
    CHECK(request(q).at("error") == "invalid_tool_name");
    q["tools"][0]["name"] = "weather";
    q["tools"][0]["inputSchema"] = 5;
    CHECK(request(q).at("error") == "invalid_tool_schema");
    q["tools"] = J::array();
    q["messages"].push_back({{"role", "tool"}, {"tool_call_id", "01"}, {"content", "bad"}});
    CHECK(request(q).at("error") == "unexpected_tool_result");
}
static void effort_controls() {
    // Adjacent custom settings must preserve an existing effort and token cap.
    J q = spec("openai-responses", "gpt-6.3-astra");
    q["effort"] = "max";
    q["maxTokens"] = 4096;
    q["params"] = {{"reasoning", {{"summary", "auto"}}},
                   {"text", {{"format", {{"type", "json_object"}}}}}};
    auto r = request(q);
    CHECK(r["body"]["reasoning"]["effort"] == "max");
    CHECK(r["body"]["reasoning"]["summary"] == "auto");
    CHECK(r["body"]["text"]["format"]["type"] == "json_object");
    CHECK(r["outputLimit"] == 4096);
    CHECK(r["appliedEffort"] == "max" && r["effortSource"] == "native");
    q["params"]["reasoning"]["effort"] = "low";
    r = request(q);
    CHECK(r["effortSource"] == "custom" && r["effortValue"] == "low");
    CHECK(r["appliedEffort"] == "low" && r["body"]["reasoning"]["effort"] == "low");
    q["params"] = {{"reasoning", {{"mode", "pro"}}}};
    CHECK(request(q)["compatibilityIssue"] == "unsupported_pro");
    q["params"] = {{"max_tokens", 1024}};
    r = request(q);
    CHECK(r["body"]["max_output_tokens"] == 1024 && r["outputLimit"] == 1024);
    CHECK(!r["body"].contains("max_tokens"));
    q["params"]["max_completion_tokens"] = 4096;
    CHECK(request(q)["error"] == "conflicting_params");
    q["params"] = {{"max_tokens", -1}};
    CHECK(request(q)["compatibilityIssue"] == "invalid_output_limit");

    q["tools"] = J::array({weather()});
    q.erase("params");
    CHECK(!request(q).contains("compatibilityIssue"));
    q["provider"] = "openai";
    r = request(q);
    CHECK(r["compatibilityIssue"] == "responses_tools");
    CHECK(r["body"]["tools"].size() == 1 && r["effortValue"] == "xhigh");
    q["baseURL"] = "https://gateway.invalid/v1";
    CHECK(!request(q).contains("compatibilityIssue"));
    q.erase("baseURL");
    q["model"] = "gpt-6-luna";
    q["effort"] = "none";
    r = request(q);
    CHECK(!r.contains("compatibilityIssue") && r["body"]["reasoning_effort"] == "none");
    q["model"] = "gpt-5.4-pro";
    CHECK(request(q)["compatibilityIssue"] == "responses_required");
    q["model"] = "gpt-5.4";
    q["effort"] = "medium";
    q["params"] = {{"temperature", 0.5}};
    CHECK(request(q)["compatibilityIssue"] == "effort_temperature");
    q["params"] = {{"top_p", 0.8}};
    CHECK(request(q)["compatibilityIssue"] == "effort_top_p");
    q["effort"] = "none";
    CHECK(!request(q).contains("compatibilityIssue"));
    q["effort"] = "auto";
    CHECK(!request(q).contains("compatibilityIssue"));
    q["model"] = "gpt-5-mini";
    CHECK(request(q)["compatibilityIssue"] == "effort_top_p");
    q["model"] = "gpt-5.2";
    CHECK(!request(q).contains("compatibilityIssue"));
    q["effort"] = "high";
    CHECK(request(q)["compatibilityIssue"] == "effort_top_p");
    q["effort"] = "low";
    q["params"] = {{"reasoning_effort", "high"}};
    r = request(q);
    CHECK(r["effortSource"] == "custom" && r["appliedEffort"] == "high");
    q["effort"] = "unknown";
    CHECK(request(q)["error"] == "invalid_effort");

    q = spec("anthropic", "claude-opus-4-8");
    q["effort"] = "high";
    q["params"] = {
        {"output_config", {{"format", {{"type", "json_schema"}, {"schema", {{"type", "object"}}}}}}}};
    r = request(q);
    CHECK(r["body"]["output_config"]["effort"] == "high");
    CHECK(r["body"]["output_config"]["format"]["type"] == "json_schema");
    CHECK(r["body"]["thinking"]["type"] == "adaptive");
    q["model"] = "claude-opus-5-6";
    CHECK(!request(q)["body"].contains("thinking"));
    q["params"] = {{"temperature", 1}, {"top_p", 0.99}};
    CHECK(!request(q).contains("compatibilityIssue"));
    q["params"]["top_p"] = 1.0;
    CHECK(request(q)["compatibilityIssue"] == "effort_top_p");
    q["params"] = {{"top_k", 4}};
    CHECK(request(q)["compatibilityIssue"] == "effort_top_k");
    q["params"] = {{"temperature", 0.7}};
    CHECK(request(q)["compatibilityIssue"] == "effort_temperature");
    q["params"] = {{"thinking", {{"type", "disabled"}}}};
    CHECK(request(q)["compatibilityIssue"] == "adaptive_required");
    q["params"] = {{"tool_choice", {{"type", "any"}}}};
    q["tools"] = J::array({weather()});
    CHECK(request(q)["compatibilityIssue"] == "unsupported_forced_tool");
    q["params"]["tool_choice"]["type"] = "auto";
    CHECK(!request(q).contains("compatibilityIssue"));
    q["model"] = "claude-sonnet-4-6";
    q["effort"] = "xhigh";
    CHECK(request(q)["appliedEffort"] == "high");

    q = spec("google", "gemini-4-neon");
    q["maxTokens"] = 4096;
    q["effort"] = "max";
    q["params"] = {{"top_p", 0.9},
                   {"generationConfig",
                    {{"temperature", 0.7},
                     {"responseMimeType", "application/json"},
                     {"thinkingConfig", {{"includeThoughts", false}}}}}};
    r = request(q);
    auto config = r["body"]["generationConfig"];
    CHECK(config["topP"] == 0.9 && config["temperature"] == 0.7 && config["maxOutputTokens"] == 4096);
    CHECK(config["responseMimeType"] == "application/json");
    CHECK(config["thinkingConfig"]["thinkingLevel"] == "XHIGH");
    CHECK(config["thinkingConfig"]["includeThoughts"] == false);
    CHECK(r["effortValue"] == "XHIGH" && r["appliedEffort"] == "xhigh");
    q["params"]["generationConfig"]["thinkingConfig"]["thinkingBudget"] = 1024;
    r = request(q);
    CHECK(!r["body"]["generationConfig"]["thinkingConfig"].contains("thinkingLevel"));
    CHECK(r["effortSource"] == "custom" && r["effortValue"] == "1024");
    q["params"]["generationConfig"]["thinkingConfig"]["thinkingLevel"] = "LOW";
    CHECK(request(q)["error"] == "conflicting_params");
    q["model"] = "gemini-2.5-flash-lite";
    q["params"] = {{"max_tokens", 1024}};
    r = request(q);
    CHECK(r["outputLimit"] == 1024 && r["effortValue"] == "768");
    q["params"] = {{"max_tokens", 512}};
    r = request(q);
    CHECK(r["effortSource"] == "limited" && !r.contains("effortValue"));

    q = spec("deepseek", "deepseek-flash");
    q["effort"] = "max";
    q["params"] = {{"thinking", {{"type", "disabled"}}}};
    r = request(q);
    CHECK(!r["body"].contains("reasoning_effort") && r["thinkingType"] == "disabled");
    CHECK(r["effortSource"] == "custom" && r["appliedEffort"] == "none");
    q["params"]["reasoning_effort"] = "high";
    CHECK(request(q)["error"] == "conflicting_params");
    q["params"] = {{"reasoning_effort", "medium"}};
    r = request(q);
    CHECK(r["effortValue"] == "medium" && r["appliedEffort"] == "high");

    q = spec("openai", "gpt-60-private");
    q["effort"] = "high";
    r = request(q);
    CHECK(!r["body"].contains("reasoning_effort") && r["effortSource"] == "unmapped");
    q["effort"] = "auto";
    CHECK(request(q)["effortSource"] == "default");
}

static void formats() {
    J q = spec("anthropic", "claude-opus-5-6");
    q["baseURL"] = "https://example.test/anthropic";
    q["apiKey"] = "sample";
    q["tools"] = J::array({weather()});
    q["maxTokens"] = 2048;
    q["stream"] = true;
    q["effort"] = "max";
    q["system"] = "Context";
    q["messages"].push_back({{"role", "system"}, {"content", "Other"}});
    q["messages"].push_back(user("One"));
    auto r = request(q);
    CHECK(r.at("url") == "https://example.test/anthropic/v1/messages");
    CHECK(r.at("headers").at("x-api-key") == "sample");
    CHECK(r.at("headers").at("anthropic-version") == "2023-06-01");
    CHECK(r.at("headers").at("Accept") == "text/event-stream");
    CHECK(r.at("body").at("max_tokens") == 2048);
    CHECK(r.at("body").at("output_config").at("effort") == "max");
    CHECK(r.at("body").at("system") == "Context\n\nOther");
    CHECK(r.at("body").at("tools").at(0).at("input_schema").is_object());
    CHECK(!r.at("body").contains("thinking"));
    q.erase("baseURL");
    q["provider"] = "openai-responses";
    q["model"] = "gpt-6.3-astra";
    r = request(q);
    CHECK(r.at("url") == "https://api.openai.com/v1/responses");
    CHECK(!r.at("body").at("store").get<bool>());
    CHECK(r.at("body").at("instructions") == "Context\n\nOther");
    CHECK(r.at("body").at("reasoning").at("effort") == "max");
    CHECK(r.at("body").at("max_output_tokens") == 2048);
    CHECK(r.at("body").at("tools").at(0).at("name") == "weather");
    q["provider"] = "openai";
    r = request(q);
    CHECK(r.at("body").at("reasoning_effort") == "xhigh");
    CHECK(r.at("body").at("tools").at(0).at("function").at("name") == "weather");
    CHECK(r.at("body").at("messages").at(0).at("role") == "system");
    q["model"] = "custom-model";
    r = request(q);
    CHECK(!r.at("body").contains("reasoning_effort") && r.at("appliedEffort") == "auto");
    q["provider"] = "deepseek";
    q["model"] = "deepseek-flash";
    q["effort"] = "medium";
    r = request(q);
    CHECK(r.at("body").at("reasoning_effort") == "high");
    q["effort"] = "none";
    r = request(q);
    CHECK(!r.at("body").contains("reasoning_effort") &&
          r.at("body").at("thinking").at("type") == "disabled");
    q["provider"] = "google";
    q["model"] = "gemini-3-pro";
    q["effort"] = "high";
    r = request(q);
    CHECK(r.at("url") == "https://generativelanguage.googleapis.com/v1beta/models/"
                         "gemini-3-pro:streamGenerateContent?alt=sse");
    CHECK(r.at("headers").at("x-goog-api-key") == "sample");
    CHECK(r.at("body")
              .at("tools")
              .at(0)
              .at("functionDeclarations")
              .at(0)
              .contains("parametersJsonSchema"));
    CHECK(r.at("body").at("generationConfig").at("thinkingConfig").at("thinkingLevel") == "HIGH");
    q["model"] = "x/../../../bad";
    CHECK(request(q).at("error") == "invalid_model");
    q = spec("openai-responses");
    q["messages"][0]["content"] =
        J::array({{{"type", "text"}, {"text", "A"}},
                  {{"type", "image"}, {"mimeType", "image/png"}, {"data", "YWJj"}}});
    r = request(q);
    CHECK(r.at("body").at("input").at(0).at("content").at(1).at("image_url") ==
          "data:image/png;base64,YWJj");
    q["messages"][0]["content"][1] = {{"type", "image_url"},
                                      {"image_url", {{"url", "https://example.test/image"}}}};
    CHECK(request(q).at("error") == "invalid_media");
}
static void continuity() {
    std::vector<std::pair<S, J>> cases = {
        {"deepseek",
         J::parse(
             R"({"choices":[{"message":{"reasoning_content":"internal-test-marker","tool_calls":[{"id":"a","function":{"name":"weather","arguments":"{}"}}]},"finish_reason":"tool_calls"}]})")},
        {"anthropic",
         J::parse(
             R"({"type":"message","content":[{"type":"thinking","thinking":"internal-test-marker","signature":"test"},{"type":"tool_use","id":"a","name":"weather","input":{}}],"stop_reason":"tool_use"})")},
        {"openai-responses",
         J::parse(
             R"({"status":"completed","output":[{"type":"reasoning","id":"rs_42","encrypted_content":"internal-test-marker"},{"type":"function_call","name":"weather","call_id":"a","arguments":"{}"}]})")},
        {"google",
         J::parse(
             R"({"candidates":[{"content":{"parts":[{"text":"internal-test-marker","thought":true},{"functionCall":{"name":"weather","args":{}},"thoughtSignature":"internal-test-marker"}]},"finishReason":"STOP"}]})")}};
    for (const auto &[name, d] : cases) {
        auto q = spec(name);
        q["tools"] = J::array({weather()});
        q["scope"] = "first-service";
        Context ctx(aip_context_new(), aip_context_free);
        CHECK(request(q, ctx.get()).at("ok") == true);
        auto output = parse(name, d, ctx.get());
        CHECK(output.at("ok") == true && output.at("done") == true);
        CHECK(output.at("text") == "" && output.at("calls").size() == 1);
        CHECK(output.dump().find("internal-test-marker") == S::npos);
        append_results(q, output);
        auto replay = request(q, ctx.get());
        CHECK(replay.at("body").dump().find("internal-test-marker") != S::npos);
        CHECK(request(q).at("body").dump().find("internal-test-marker") == S::npos);
        auto other = q;
        other["baseURL"] = "https://other.example/v1";
        CHECK(request(other, ctx.get()).at("error") == "context_mismatch");
        other = q;
        other["scope"] = "rotated";
        CHECK(request(other, ctx.get()).at("error") == "context_mismatch");
        other = q;
        other["model"] = "second";
        CHECK(request(other, ctx.get()).at("error") == "context_mismatch");
        other = q;
        other["messages"][1]["calls"][0]["arguments"]["changed"] = 1;
        CHECK(request(other, ctx.get()).at("error") == "context_mismatch");
        other = q;
        other["messages"][2]["name"] = "altered";
        CHECK(request(other, ctx.get()).at("error") == "tool_name_mismatch");
        other = q;
        other["messages"].erase(2);
        CHECK(request(other, ctx.get()).at("error") == "missing_tool_result");
    }
}
static void bounded_json() {
    const S nul(1, '\0');
    const S valid = R"({"ref":"p1"})";
    const auto tool = [](const S &args, bool last = true) {
        J fn{{"name", "page_read"}, {"arguments", args}};
        J call{{"index", 0}, {"id", "a"}, {"type", "function"}, {"function", fn}};
        J choice{{"delta", {{"tool_calls", J::array({call})}}}};
        if (last) choice["finish_reason"] = "tool_calls";
        return J{{"choices", J::array({choice})}};
    };
    const auto packet = tool(valid);
    CHECK(parse("deepseek", packet.dump() + nul + "{}").at("error") == "invalid_json");
    const S escaped = R"({"ref":"p\u00001"})";
    const auto expected = parse("deepseek", tool(escaped));
    CHECK(expected.at("calls").at(0).at("arguments").at("ref") == "p" + nul + "1");
    for (const S &tail : {nul, nul + R"({"ref":"p2"})"}) {
        const auto rejected = parse("deepseek", tool(valid + tail));
        CHECK(rejected.at("error") == "invalid_json" && !rejected.contains("calls"));
        for (bool early : {false, true}) {
            auto s = open_stream("deepseek", early);
            CHECK(push(s, event(tool(valid, false))).at("calls").empty());
            auto failure = push(s, event(tool(tail)), true);
            CHECK(failure.at("error") == "invalid_json" && !failure.contains("calls"));
            CHECK(push(s, "", true).at("error") == "stream_closed");
        }
    }
    for (bool early : {false, true}) {
        auto s = open_stream("deepseek", early);
        CHECK(push(s, event(tool(escaped.substr(0, 12), false))).at("calls").empty());
        const auto complete = push(s, event(tool(escaped.substr(12))), true);
        CHECK(complete.at("done") == true && complete.at("calls") == expected.at("calls"));
    }
}

static void stream_framing() {
    const S payload =
        "\xef\xbb\xbf: comment\r\nid: 28\r\nretry: 1000\r\ndata: {\"choices\":\r\ndata: "
        "[{\"delta\":{\"content\":\"京都☔\"}}]}\r\n\r\ndata: "
        "{\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\r\rdata: "
        "{\"choices\":[],\"usage\":{\"prompt_tokens\":3,\"completion_tokens\":7}}\n\ndata: [DONE]\n\n";
    for (size_t split = 0; split <= payload.size(); ++split) {
        auto s = open_stream();
        auto a = push(s, payload.substr(0, split));
        auto b = push(s, payload.substr(split), true);
        CHECK(a.at("ok") == true && b.at("ok") == true);
        CHECK(a.at("text").get<S>() + b.at("text").get<S>() == "京都☔");
        CHECK(b.at("done") == true && b.at("usage").at("inputTokens") == 3 &&
              b.at("usage").at("outputTokens") == 7);
    }
    auto s = open_stream();
    S all;
    for (unsigned char c : payload) {
        auto x = push(s, S(1, char(c)));
        all += x.at("text").get<S>();
    }
    CHECK(all == "京都☔");
    CHECK(push(s, "", true).at("done") == true);
    CHECK(push(s, "", true).at("error") == "stream_closed");
    s = open_stream();
    CHECK(push(s, "data: {\"choices\":[{\"delta\":{\"content\":\"hello\"}}]}\n\n", true).at("error") ==
          "truncated_stream");
    s = open_stream();
    CHECK(push(s, "data: {broken\n\n").at("error") == "invalid_json");
    CHECK(push(s, "", true).at("error") == "stream_closed");
    s = open_stream();
    CHECK(push(s, S(2 * 1024 * 1024 + 1, 'a')).at("error") == "limit");
    s = open_stream();
    CHECK(push(s, "data: {\"error\":{\"message\":\"secret\"}}\n\n").dump().find("secret") == S::npos);
    s = open_stream();
    CHECK(push(s, "data: [DONE]\n\n", true).at("error") == "truncated_stream");
}
static void stream_tools() {
    const auto start = J::parse(
        R"({"type":"response.output_item.added","output_index":0,"item":{"type":"function_call","call_id":"c1","name":"weather","arguments":""}})");
    const auto delta = J::parse(
        R"({"type":"response.function_call_arguments.delta","output_index":0,"delta":"{\"city\":\"Kyoto\"}"})");
    const auto arguments_done = J::parse(
        R"({"type":"response.function_call_arguments.done","output_index":0,"arguments":"{\"city\":\"Kyoto\"}"})");
    const auto item_done = J::parse(
        R"({"type":"response.output_item.done","output_index":0,"item":{"type":"function_call","call_id":"c1","name":"weather","arguments":"{\"city\":\"Kyoto\"}"}})");
    const auto complete = J::parse(
        R"({"type":"response.completed","response":{"status":"completed","output":[{"type":"function_call","call_id":"c1","name":"weather","arguments":"{\"city\":\"Kyoto\"}"}]}})");
    for (bool early : {false, true}) {
        auto s = open_stream("openai-responses", early);
        CHECK(push(s, event(start) + event(delta)).at("calls").empty());
        auto first = push(s, event(arguments_done));
        CHECK(first.at("calls").size() == size_t(early));
        CHECK(push(s, event(item_done)).at("calls").empty());
        auto last = push(s, event(complete), true);
        CHECK(last.at("calls").size() == size_t(!early) && last.at("done") == true);
        const auto &call = (early ? first : last).at("calls").at(0);
        CHECK(call.at("id") == "c1" && call.at("name") == "weather" &&
              call.at("arguments").at("city") == "Kyoto");
    }
    auto s = open_stream("openai-responses", true);
    auto bad = arguments_done;
    bad["arguments"] = "{}";
    CHECK(push(s, event(start) + event(delta) + event(bad)).at("error") == "conflicting_call");
    s = open_stream("openai-responses", true);
    bad = arguments_done;
    bad["arguments"] = "{\"city\":1,\"city\":2}";
    CHECK(push(s, event(start) + event(bad)).at("error") == "duplicate_key");
    s = open_stream("openai-responses");
    auto r = push(
        s,
        event({{"type", "response.output_text.delta"}, {"delta", "abc"}}) +
            event(J::parse(
                R"({"type":"response.completed","response":{"status":"completed","output":[{"type":"message","content":[{"type":"output_text","text":"abc"}]}]}})")),
        true);
    CHECK(r.at("text") == "abc");
    s = open_stream("openai-responses", true);
    CHECK(push(s,
               event(start) + event(delta) +
                   event({{"type", "response.incomplete"}, {"response", {{"status", "incomplete"}}}}),
               true)
              .at("calls")
              .empty());
    s = open_stream("anthropic", true);
    auto a = J::parse(
        R"({"type":"content_block_start","index":0,"content_block":{"type":"tool_use","id":"call_a","name":"weather","input":{}}})");
    auto b = J::parse(
        R"({"type":"content_block_delta","index":0,"delta":{"type":"input_json_delta","partial_json":"{\"city\":\"Kyoto\"}"}})");
    auto c = J::parse(R"({"type":"content_block_stop","index":0})");
    auto d = J::parse(
        R"({"type":"message_delta","delta":{"stop_reason":"tool_use"},"usage":{"output_tokens":17}})");
    auto e = J::parse(R"({"type":"message_stop"})");
    CHECK(push(s, event(a) + event(b) + event(c)).at("calls").empty());
    r = push(s, event(d) + event(e), true);
    CHECK(r.at("calls").size() == 1 && r.at("usage").at("outputTokens") == 17);
    s = open_stream("anthropic", true);
    b["delta"]["partial_json"] = "{\"city\":";
    d["delta"]["stop_reason"] = "max_tokens";
    r = push(s, event(a) + event(b) + event(c) + event(d) + event(e), true);
    CHECK(r.at("truncated") == true && r.at("calls").empty());
    s = open_stream("anthropic");
    d["delta"]["stop_reason"] = "refusal";
    r = push(s, event(a) + event(c) + event(d) + event(e), true);
    CHECK(r.at("refused") == true && r.at("calls").empty());
    s = open_stream("deepseek", true);
    auto first = J::parse(
        R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"a","function":{"name":"weather","arguments":"{"}},{"index":1,"id":"b","function":{"name":"weather","arguments":"{"}}]}}]})");
    auto second = J::parse(
        R"({"choices":[{"delta":{"tool_calls":[{"index":1,"function":{"arguments":"\"city\":\"Osaka\"}"}},{"index":0,"function":{"arguments":"\"city\":\"Kobe\"}"}}]}}]})");
    auto last = J::parse(R"({"choices":[{"delta":{},"finish_reason":"tool_calls"}]})");
    CHECK(push(s, event(first) + event(second)).at("calls").empty());
    r = push(s, event(last) + "data: [DONE]\n\n", true);
    CHECK(r.at("calls").size() == 2 && r.at("calls").at(0).at("arguments").at("city") == "Kobe");
    CHECK(r.at("calls").at(1).at("arguments").at("city") == "Osaka");
    auto q = spec("anthropic");
    append_results(q, r);
    auto &m = q.at("messages");
    std::swap(m.at(2), m.at(3));
    CHECK(request(q).at("body").at("messages").at(2).at("content").size() == 2);
    s = open_stream("google", true);
    auto g = J::parse(
        R"({"candidates":[{"content":{"parts":[{"functionCall":{"id":"a","name":"weather","args":{}}}]}}]})");
    CHECK(push(s, event(g)).at("calls").size() == 1);
    CHECK(push(s, event(g)).at("error") == "duplicate_call");
}
static void services() {
    auto q = spec("openai-image", "gpt-image-2.6-sunburst");
    q["prompt"] = "A fern";
    q["format"] = "png";
    CHECK(request(q).at("url") == "https://api.openai.com/v1/images/generations");
    q["images"] = J::array({{{"mimeType", "image/png"}, {"data", "YWJj"}}});
    auto r = request(q);
    CHECK(r.at("url") == "https://api.openai.com/v1/images/edits" && r.at("body").at("store") == false);
    CHECK(r.at("body").at("images").at(0).at("image_url") == "data:image/png;base64,YWJj");
    r = parse("openai-image", J::parse(R"({"data":[{"b64_json":"YWJj"}]})"));
    CHECK(r.at("images").at(0).at("data") == "YWJj");
    q = spec("google-video", "gemini-omni-1.2-flash");
    q["prompt"] = "A fern in a breeze.";
    CHECK(!request(q).at("body").at("response_format").contains("duration"));
    for (int seconds : {3, 15}) {
        q["seconds"] = seconds;
        CHECK(request(q).at("body").at("response_format").at("duration") ==
              std::to_string(seconds) + "s");
    }
    for (int seconds : {1, 2, 16, 30}) {
        q["seconds"] = seconds;
        CHECK(request(q).at("error") == "invalid_number");
    }
    q["seconds"] = 3.5;
    CHECK(request(q).at("error") == "invalid_number");
    q["seconds"] = 8;
    r = request(q);
    CHECK(r.at("body").at("response_format").at("duration") == "8s" &&
          r.at("body").at("store") == false);
    q["hosted"] = true;
    r = request(q);
    CHECK(r.at("body").at("response_format").at("delivery") == "uri" &&
          r.at("body").at("store") == true);
    q["model"] = "veo-3.1-generate-001";
    CHECK(request(q).at("url") == "https://generativelanguage.googleapis.com/v1beta/models/"
                                  "veo-3.1-generate-001:predictLongRunning");
    q["op"] = "poll";
    q["name"] = "models/veo-3.1-generate-001/operations/operation-1";
    CHECK(request(q).at("method") == "GET");
    q["name"] = "files/xyz";
    q["download"] = true;
    CHECK(request(q).at("url") ==
          "https://generativelanguage.googleapis.com/v1beta/files/xyz:download?alt=media");
    for (auto name : {"files/..", "https://attacker.example/asset", "models/x/operations/../file",
                      "files/abc?key=1", "operations/."}) {
        q["name"] = name;
        CHECK(request(q).at("error") == "invalid_resource");
    }
    CHECK(parse("google-video", J::parse(R"({"output_video":{"data":"YWJj","mime_type":"video/mp4"}})"))
              .at("data") == "YWJj");
    auto wire = J::parse(
        R"({"steps":[{"type":"user_input","content":[{"type":"video","data":"old"}]},{"type":"model_output","content":[{"type":"video","data":"YWJj","mime_type":"video/mp4"}]}]})");
    CHECK(parse("google-video", wire).at("data") == "YWJj");
    wire["steps"].push_back({{"type", "user_input"}});
    CHECK(parse("google-video", wire).at("error") == "invalid_response");
    q = spec("google-live", "gemini-live-duplex-1");
    q["voice"] = "Fola";
    r = request(q);
    CHECK(r.at("url") == "wss://generativelanguage.googleapis.com/v1beta/interactions/live");
    CHECK(r.at("initial").at("event_type") == "interaction.create" &&
          r.at("initial").at("store") == false);
    CHECK(r.at("initial").at("generation_config").at("speech_config").at(0).at("voice") == "Fola");
    CHECK(r.at("inputRate") == 16000 && r.at("outputRate") == 24000);
    q["op"] = "event";
    q["action"] = "audio";
    q["data"] = "AAAA";
    CHECK(request(q).at("event").at("event_type") == "input.audio.append");
    q["action"] = "video";
    CHECK(request(q).at("event").at("mime_type") == "image/jpeg");
    CHECK(parse("google-live", {{"event_type", "interaction.created"}}).at("ready") == true);
    CHECK(parse("google-live", {{"event_type", "output.audio.append"}, {"data", "YWJj"}}).at("audio") ==
          "YWJj");
    q = spec("openai-live", "gpt-live-1.2");
    r = request(q);
    CHECK(r.at("url") == "wss://api.openai.com/v1/live/sessions");
    CHECK(r.at("initial").at("type") == "session.start" && r.at("inputRate") == 24000);
    q["op"] = "event";
    q["action"] = "audio";
    q["data"] = "AAAA";
    CHECK(request(q).at("event").at("type") == "session.input_audio.append");
    q["action"] = "close";
    CHECK(request(q).at("event").at("type") == "session.close");
    // Each duration is a cumulative snapshot, not a token count or a delta.
    for (const char *type : {"session.usage.updated", "session.closed"}) {
        for (auto seconds : {0.0, 7.0, 12.5}) {
            r = parse("openai-live", {{"type", type}, {"usage", {{"seconds", seconds}}}});
            CHECK(r.at("usage").at("durationSeconds") == seconds);
            CHECK(!r.at("usage").contains("totalTokens"));
            CHECK(r.at("done") == (S(type) == "session.closed"));
        }
        for (const auto &invalid : J::array({-1, nullptr, "7", false, 1e25})) {
            r = parse("openai-live", {{"type", type}, {"usage", {{"seconds", invalid}}}});
            CHECK(!r.at("usage").contains("durationSeconds"));
        }
    }
    CHECK(!parse("openai-live", {{"type", "session.closed"}})
               .at("usage").contains("durationSeconds"));
    CHECK(!parse("openai-live", {{"type", "session.started"}, {"usage", {{"seconds", 9}}}})
               .at("usage").contains("durationSeconds"));
    CHECK(parse("openai-live", {{"type", "session.output_transcript.delta"}, {"delta", "hello"}})
              .at("text") == "hello");
    q = spec("elevenlabs", "eleven_v4");
    q["text"] = "A local sample.";
    q["voice"] = "test_voice";
    q["stream"] = true;
    r = request(q);
    CHECK(r.at("url") ==
          "https://api.elevenlabs.io/v1/text-to-speech/test_voice/stream?output_format=mp3_44100_128");
    CHECK(r.at("body").at("model_id") == "eleven_v4" && r.at("responseType") == "bytes");
    q["voice"] = "bad/voice";
    CHECK(request(q).at("error") == "invalid_voice");
    q = spec("deepgram", "nova-3");
    r = request(q);
    CHECK(r.at("method") == "POST" && r.at("bodyType") == "bytes" &&
          r.at("headers").at("Content-Type") == "audio/wav");
    q["model"] = "flux-general-multi";
    q["language"] = "ja";
    r = request(q);
    CHECK(r.at("url") ==
          "wss://api.deepgram.com/v2/"
          "listen?model=flux-general-multi&language_hint=ja&encoding=linear16&sample_rate=16000");
    q["stream"] = false;
    CHECK(request(q).at("error") == "stream_required");
    CHECK(parse("deepgram",
                J::parse(R"({"results":{"channels":[{"alternatives":[{"transcript":"Kobe"}]}]}})"))
              .at("text") == "Kobe");
    CHECK(parse("deepgram", {{"type", "TurnInfo"}, {"event", "EndOfTurn"}, {"transcript", "hello"}})
              .at("final") == true);
    q = spec("exa", "auto");
    q["query"] = "Open standards";
    q["limit"] = 3;
    CHECK(request(q).at("body").at("numResults") == 3);
    auto search = J::parse(
        R"({"results":[{"title":"test","url":"https://example.org"},{"title":"invalid","url":"file:///tmp"}]})");
    CHECK(parse("exa", search).at("results").size() == 1);
    auto list = J::parse(
        R"({"models":[{"name":"models/fast"},{"name":"models/fast"},{"name":"models/large"}]})");
    r = request({{"op", "parseModels"}, {"provider", "google"}, {"data", list}});
    CHECK(r.at("models") == J::array({"fast", "large"}));
    const auto catalog = [](const J &data) {
        return request({{"op", "parseModels"}, {"provider", "openai"}, {"data", data}});
    };
    CHECK(catalog(J::parse(R"({"data":[{"name":"vendor/name"},{"id":"vendor/id"},
        {"id":"stopped","error":{"code":42}},{"id":"embed","supports_chat":false}]})"))
              .at("models") == J::array({"vendor/name","vendor/id"}));
    CHECK(catalog(J::parse(R"({"models":[{"id":"models/demo"}]})")).at("models") == J::array({"demo"}));
    for (const auto &bad : {R"({"data":{}})", R"({"models":"name"})", R"({"data":[],"data":[]})",
                            R"({"error":{"type":"denied"},"data":[{"id":"ignored"}]})"}) {
        CHECK(!catalog(bad).at("ok").get<bool>());
    }
    auto mixed = J::parse(R"([
        {"id":"vendor/compact","type":"chat","running":true},
        {"id":"vendor/compact","type":"chat"},
        {"id":"vendor/serverless","type":"chat","running":false},
        {"id":"vendor/embeddings","type":"embedding","running":true},
        {"id":"vendor/missing","type":null},
        {"id":1024,"type":"chat"},
        {"id":"bad\nname"},{"id":"plain"},
        {"model_id":"voice","can_do_text_to_speech":true},
        {"model_id":"transcriber","can_do_text_to_speech":false},
        false, null, 42
    ])");
    for (const auto &payload : {mixed, J(mixed.dump())}) {
        r = request({{"op", "parseModels"}, {"provider", "openai"}, {"data", payload}});
        CHECK(r.at("models") == J::array({"vendor/compact", "vendor/serverless", "plain"}));
        r = request({{"op", "parseModels"}, {"provider", "elevenlabs"}, {"data", payload}});
        CHECK(r.at("models") == J::array({"voice"}));
    }
}
static void web_requests() {
    // Callers without webAction keep the existing Exa wire contract.
    J q = {{"op", "request"},
           {"provider", "exa"},
           {"query", "legacy"},
           {"baseURL", "https://gateway.example/v1"},
           {"highlights", false},
           {"limit", 100},
           {"params", {{"category", "news"}}}};
    auto r = request(q);
    CHECK(r.at("url") == "https://gateway.example/v1/search");
    CHECK(r.at("body") ==
          J::parse(R"({"query":"legacy","numResults":100,"type":"auto","category":"news"})"));
    auto old = J::parse(R"({"results":[{"url":"http://example.org","title":"A","author":"B",
                          "highlights":["C"],"summary":"D","text":"E"}]})");
    CHECK(parse("exa", old).at("results") == old.at("results"));

    J search = {{"op", "request"}, {"webAction", "search"}, {"query", "東京 + C++&?#/%~="}};
    for (auto provider : {"exa", "brave", "tavily", "deepseek"}) {
        q = search;
        q["provider"] = provider;
        CHECK(request(q).at("error") == "invalid_credential");
        for (const auto &key : J::array({"", "bad key", "fixture\r\nX: a", S(8193, 'a'), 1})) {
            q["apiKey"] = key;
            CHECK(request(q).at("ok") == false);
        }
        q["apiKey"] = "fixture";
        q["keyless"] = true;
        CHECK(request(q).at("error") == "invalid_credential");
        q["keyless"] = false;
        r = request(q);
        CHECK(r.at("ok") == true && r.at("headers").at("Accept") == "application/json");
        CHECK(r.at("url").dump().find("fixture") == S::npos);
        CHECK(r.at("body").dump().find("fixture") == S::npos);
        for (const auto &value : J::array({-1, 0, 21, 1.5, "2", true, nullptr})) {
            auto bad = q;
            bad["limit"] = value;
            CHECK(request(bad).at("ok") == false);
        }
        for (auto field : {"params", "headers", "baseURL", "proxy", "url", "highlights", "stream"}) {
            auto bad = q;
            bad[field] = "https://gateway.example";
            CHECK(request(bad).at("ok") == false);
        }
        for (const auto &value : J::array({"", "　 ", "x\n", S(4097, 'a'), 12, nullptr})) {
            auto bad = q;
            bad["query"] = value;
            CHECK(request(bad).at("ok") == false);
        }
    }
    q = search;
    q["provider"] = "brave";
    q["apiKey"] = "fixture";
    r = request(q);
    CHECK(r.at("headers").at("X-Subscription-Token") == "fixture");
    CHECK(r.at("method") == "GET" && r.at("body").is_null());
    CHECK(!r.at("headers").contains("Content-Type"));
    CHECK(r.at("url") ==
          "https://api.search.brave.com/res/v1/web/search?q=%E6%9D%B1%E4%BA%AC%20%2B%20"
          "C%2B%2B%26%3F%23%2F%25~%3D&count=5&result_filter=web&text_decorations=false");
    S words, characters;
    for (int i = 0; i < 75; ++i)
        words += "山　";
    for (int i = 0; i < 600; ++i)
        characters += "🌊";
    for (auto text : {words, characters}) {
        q["query"] = text;
        CHECK(request(q).at("ok") == true);
        q["query"] = text + "山";
        CHECK(request(q).at("error") == "limit");
    }
    q["query"] = "query";
    for (auto field : {"includeDomains", "excludeDomains", "model"}) {
        auto bad = q;
        bad[field] = J::array({"example.org"});
        CHECK(request(bad).at("error") == "unsupported_param");
    }

    q["provider"] = "exa";
    r = request(q);
    CHECK(r.at("url") == "https://api.exa.ai/search" && r.at("headers").at("x-api-key") == "fixture");
    CHECK(r.at("body") == J::parse(R"({"type":"auto","query":"query","numResults":5,
                                       "contents":{"highlights":true}})"));
    q["limit"] = 20;
    q["model"] = "lite";
    q["includeDomains"] = J::array({"example.org"});
    q["excludeDomains"] = J::array({"other.org"});
    r = request(q);
    CHECK(r.at("body").at("type") == "lite" && r.at("body").at("numResults") == 20);
    for (auto field : {"includeDomains", "excludeDomains"})
        CHECK(r.at("body").at(field) == q.at(field));
    q["model"] = "arbitrary";
    CHECK(request(q).at("error") == "invalid_model");
    q["provider"] = "tavily";
    CHECK(request(q).at("error") == "unsupported_param");
    q.erase("model");
    r = request(q);
    CHECK(r.at("url") == "https://api.tavily.com/search" && r.at("method") == "POST");
    CHECK(r.at("headers").at("Authorization") == "Bearer fixture");
    CHECK(!r.at("headers").contains("X-Tavily-Access-Mode"));
    CHECK(r.at("body").at("include_domains_mode") == "restrict");
    CHECK(r.at("body").at("include_domains") == q.at("includeDomains"));
    CHECK(r.at("body").at("exclude_domains") == q.at("excludeDomains"));
    CHECK(r.at("body").at("max_results") == 20 && r.at("body").at("search_depth") == "basic");
    for (auto provider : {"exa", "tavily"}) {
        auto bad = q;
        bad["provider"] = provider;
        for (auto field : {"includeDomains", "excludeDomains"}) {
            for (const auto &domains : J::array({"example.com", J::array(), J::array({1}),
                                                 J::array({"example.org", "EXAMPLE.ORG"}),
                                                 J::array({"user@example.org"}),
                                                 J::array({"127.0.0.1"}), J::array({"*.example.org"}),
                                                 J::array({"example.org/path"})})) {
                bad[field] = domains;
                CHECK(request(bad).at("error") == "invalid_domains");
            }
            bad[field] = q.at(field);
        }
    }

    q.erase("apiKey");
    for (const auto &mode : J::array({nullptr, 0, 1, false, "true", "keyless"})) {
        q["keyless"] = mode;
        CHECK(request(q).at("ok") == false);
    }
    q["keyless"] = true;
    CHECK(request(q).at("headers").at("X-Tavily-Access-Mode") == "keyless");
    q["apiKey"] = "";
    for (auto root : {"https://api.tavily.com/", "https://api.tavily.com:443",
                      "https://api.tavily.com.evil", "http://api.tavily.com",
                      "https://api.tavily.com@other.org", "", "https://api.exa.ai"}) {
        q["baseURL"] = root;
        CHECK(request(q).at("error") == "invalid_url");
    }
    q["baseURL"] = "https://api.tavily.com";
    r = request(q);
    CHECK(r.at("ok") == true && !r.at("headers").contains("Authorization"));
    q["webAction"] = "other";
    CHECK(request(q).at("error") == "unsupported_operation");
    q["webAction"] = nullptr;
    CHECK(request(q).at("ok") == false);
    q.erase("webAction");
    CHECK(request(q).at("error") == "unknown_provider");
}

static void web_read() {
    S url = "https://docs.example.com:443/資料/🌊?q=a%20b&x=1";
    J q = {{"op", "request"}, {"provider", "tavily"}, {"webAction", "read"},
           {"keyless", true}, {"url", url}};
    auto r = request(q);
    CHECK(r.at("url") == "https://api.tavily.com/extract");
    CHECK(r.at("body").at("urls") == J::array({url}) && r.at("body").at("format") == "text");
    CHECK(!r.at("headers").contains("Authorization"));
    q["provider"] = "brave";
    CHECK(request(q).at("error") == "unsupported_operation");
    q["provider"] = "exa";
    CHECK(request(q).at("error") == "invalid_credential");
    q.erase("keyless");
    q["apiKey"] = "fixture";
    r = request(q);
    CHECK(r.at("url") == "https://api.exa.ai/contents");
    CHECK(r.at("body").at("urls") == J::array({url}));
    CHECK(r.at("body").at("text").at("maxCharacters") == 12001);
    for (auto field :
         {"limit", "includeDomains", "excludeDomains", "model", "urls", "params", "query"}) {
        auto bad = q;
        bad[field] = "anything";
        CHECK(request(bad).at("error") == "unsupported_param");
    }
    for (auto link : {"file:///tmp/a", "data:text/plain,x", "javascript:alert(1)", "//example.org/a",
                      "http://example.org", "https://", "https:///example.org", "https://localhost",
                      "https://LOCALHOST.", "https://a.LocalHost", "https://host", "https://host.local",
                      "https://svc.home.arpa", "https://a.test", "https://metadata.google.internal",
                      "https://127.0.0.1", "https://127.1", "https://0x7f.0x1", "https://2130706433",
                      "https://0177.0.0.1", "https://[::1]", "https://[::ffff:10.0.0.1]",
                      "https://10.1.1.1", "https://169.254.169.254", "https://192.168.0.2",
                      "https://example.org@other.net", "https://u:p@example.org",
                      "https://%65xample.org",
                      "https://example.org.", "https://.example.org", "https://-a.example.org",
                      "https://a..example.org", "https://a_.example.org", "https://a-.example.org",
                      "https://example.org:443:443/", "https://example.org:80", "https://example.org:",
                      "https://example.org\\@other.com", "https://example.org/a b",
                      "https://example.org/#x",
                      "https://example.org/　", "https://example.org/a\n", "https://example.org/%",
                      "https://example.org/%zz", "https://example.org/%0A", "https://example.org/%00",
                      "https://example.org/%5csecret", "https://example.org/\u202eok"}) {
        q["url"] = link;
        CHECK(request(q).at("error") == "invalid_url");
    }
    q["url"] = "https://" + S(64, 'a') + ".org";
    CHECK(request(q).at("error") == "invalid_url");
    q["url"] = "https://example.org/" + S(2048, 'a');
    CHECK(request(q).at("error") == "invalid_url");
    q["url"] = J::array({url});
    CHECK(request(q).at("ok") == false);

    J data = {{"results", J::array({{{"url", url}, {"raw_content", "  Extracted\narticle  "}}})},
              {"failed_results", J::array({{{"url", "https://other.org"}, {"error", "private"}}})}};
    q = {{"op", "parse"}, {"provider", "tavily"}, {"webAction", "read"}, {"url", url}, {"data", data}};
    r = request(q);
    CHECK(r.at("failedCount") == 1 && r.at("truncated") == false);
    CHECK(r.at("results").at(0) == J({{"url", url}, {"title", ""}, {"text", "Extracted\narticle"}}));
    CHECK(r.dump().find("private") == S::npos);
    q["data"]["failed_results"][0]["url"] = url;
    CHECK(request(q).at("error") == "provider_error");
    q["data"]["results"] = J::array();
    CHECK(request(q).at("failedCount") == 1 && request(q).at("ok") == false);
    q["data"] = data;
    q["data"]["failed_results"] = "not an array";
    CHECK(request(q).at("error") == "invalid_response");
    q["data"]["failed_results"] = J::array();
    for (auto dest : {"https://other.org", "https://docs.example.com/elsewhere",
                      "https://localhost", "http://docs.example.com"}) {
        q["data"]["results"][0]["url"] = dest;
        CHECK(request(q).at("ok") == false);
    }
    q["provider"] = "brave";
    CHECK(request(q).at("error") == "unsupported_operation");
    q["provider"] = "exa";
    auto long_text = S(11999, 'a') + "山";
    q["data"] = {{"results", J::array({{{"url", url}, {"title", "A"}, {"text", long_text}}})},
                 {"statuses", J::array({{{"id", url}, {"status", "success"}}})}};
    r = request(q);
    CHECK(r.at("truncated") == true && r.at("results").at(0).at("text") == S(11999, 'a'));
    q["data"]["statuses"].push_back({{"id", "https://other.org"}, {"status", "error"}});
    CHECK(request(q).at("failedCount") == 1);
    q["data"]["statuses"][0]["id"] = "https://other.org";
    CHECK(request(q).at("ok") == false);
    q["data"]["statuses"][0] = {{"id", url}, {"status", "error"}, {"error", {{"tag", "private"}}}};
    r = request(q);
    CHECK(r.at("ok") == false && r.at("failedCount") == 2 && r.dump().find("private") == S::npos);
    q["data"]["statuses"] = J::array();
    CHECK(request(q).at("ok") == false);
    q.erase("url");
    CHECK(request(q).at("error") == "missing_field");
}

static void web_results() {
    J data = J::parse(R"({"results":[
        {"url":"https://example.org/a","title":" A ","author":"private","summary":"private",
         "publishedDate":"2026-12-24","highlights":["  "," 一 ",null,"二"],"text":"private"},
        {"url":"https://example.org/a","text":"duplicate"},
        {"url":"javascript:unsafe","text":"unsafe"},
        {"url":"http://example.org","text":"insecure"},
        {"url":"https://127.1/","text":"local"},
        {"url":"https://example.org/b","highlights":["   "],"text":"fallback"},
        {"url":"https://example.org/c","summary":"untrusted"},
        {"url":"https://example.org/d","error":"private","text":"failed"},
        {"url":"https://example.org/e","text":"　"},4]})");
    J q = {{"op", "parse"}, {"provider", "exa"}, {"webAction", "search"}, {"data", data.dump()}};
    auto r = request(q);
    CHECK(r.at("ok") == true && r.at("done") == true && r.at("truncated") == false);
    CHECK(r.at("results").size() == 2 && r.at("failedCount") == 7);
    CHECK(r.at("results").at(0) == J({{"title", "A"}, {"url", "https://example.org/a"},
                                        {"text", "一\n二"}, {"publishedDate", "2026-12-24"}}));
    CHECK(r.at("results").at(1).at("text") == "fallback");
    CHECK(r.dump().find("private") == S::npos);
    q["data"] = data;
    CHECK(request(q) == r);
    q["data"]["results"][0]["highlights"] = J::array({S(4092, 'a'), "🌊"});
    q["limit"] = 1;
    r = request(q);
    CHECK(r.at("truncated") == true && r.at("results").size() == 1);
    CHECK(r.at("results").at(0).at("text") == S(4092, 'a'));
    q.erase("limit");

    q["provider"] = "tavily";
    J row = {{"url", "https://example.org/a"}, {"content", "東京"}, {"score", 0.3},
             {"published_date", "Tue, 11 Mar 2025 17:00:00 GMT"}, {"raw_content", "private"}};
    q["data"] = {{"answer", "private"}, {"results", J::array({row})}};
    r = request(q);
    CHECK(r.at("results").at(0).at("text") == "東京" && r.dump().find("private") == S::npos);
    CHECK(r.at("results").at(0).at("publishedDate") == row.at("published_date"));
    q["provider"] = "brave";
    q["data"] = J::parse(R"({"web":{"results":[{"title":"Web","url":"https://example.org",
        "description":"A + B", "age":"yesterday","page_age":"2026-12-23T00:00:00Z",
        "page_fetched":"private"}]},"news":{"results":[{"title":"private"}]}})");
    r = request(q);
    CHECK(r.at("results").size() == 1 && r.dump().find("private") == S::npos);
    CHECK(r.at("results").at(0).at("text") == "A + B");
    CHECK(r.at("results").at(0).at("publishedDate") == "2026-12-23T00:00:00Z");
    q["data"] = {{"type", "search"}, {"web", nullptr}};
    CHECK(request(q).at("results").empty());
    q["data"] = {{"type", "ErrorResponse"}, {"error", {{"detail", "private"}}}};
    CHECK(request(q).at("error") == "provider_error");

    q["provider"] = "tavily";
    for (const auto &invalid : J::array({nullptr, false, J::array(), J::object(), "{",
                                         R"({"results":[],"results":[]})", R"({"results":{}})",
                                         R"({"results":[{"url":"https://example.org","content":2}]})",
                                         R"({"detail":"private","results":[]})",
                                         R"({"error":"private","results":[]})",
                                         R"({"success":false,"results":[]})",
                                         R"({"status_code":401,"results":[]})",
                                         R"({"statusCode":302,"results":[]})",
                                         S(R"({"results":[]})") + '\0' + R"({"error":"private"})",
                                         R"({"status":429,"results":[]})"})) {
        q["data"] = invalid;
        r = request(q);
        CHECK(r.at("ok") == false && r.dump().find("private") == S::npos);
    }
    q["data"] = {{"results", J::array()}};
    CHECK(request(q).at("results").empty());
    for (int i = 0; i < 21; ++i) {
        row["url"] = "https://example.org/" + std::to_string(i);
        q["data"]["results"].push_back(row);
    }
    CHECK(request(q).at("results").size() == 5 && request(q).at("truncated") == true);
    q["limit"] = 20;
    CHECK(request(q).at("results").size() == 20);
    q["data"]["results"][0]["title"] = S(510, 'x') + "🌊";
    q["data"]["results"][0]["content"] = S(4095, 'y') + "山";
    r = request(q);
    CHECK(r.at("results").at(0).at("title") == S(510, 'x'));
    CHECK(r.at("results").at(0).at("text") == S(4095, 'y'));
    for (int i = 21; i < 101; ++i)
        q["data"]["results"].push_back(row);
    CHECK(request(q).at("error") == "limit");
    q["data"]["results"] = J::array();
    q["data"]["padding"] = S(2 * 1024 * 1024, 'a');
    CHECK(request(q).at("error") == "limit");
    q["data"] = q.at("data").dump();
    CHECK(request(q).at("error") == "limit");
    q["data"] = {{"results", J::array()}};
    q["params"] = J::object();
    CHECK(request(q).at("error") == "unsupported_param");
    Context ctx(aip_context_new(), aip_context_free);
    CHECK(request(q, ctx.get()).at("error") == "context_mismatch");
}

static void deepseek_web() {
    S url = "https://example.org/資料?q=%20";
    J search = {{"op", "request"}, {"provider", "deepseek"}, {"webAction", "search"},
                {"apiKey", "fixture"}, {"query", "東京 + C++"}};
    J fetch = {{"op", "request"}, {"provider", "deepseek"}, {"webAction", "read"},
               {"apiKey", "fixture"}, {"url", url}};
    auto s = request(search), f = request(fetch);
    CHECK(s.at("url") == "https://api.deepseek.com/v1/tools/search");
    CHECK(s.at("body") == J({{"query", "東京 + C++"}, {"type", "text"},
                             {"count", 5}, {"need_content", false}}));
    CHECK(f.at("url") == "https://api.deepseek.com/v1/tools/fetch");
    CHECK(f.at("body") == J({{"url", url}}));
    for (auto q : {search, fetch}) {
        auto r = request(q);
        CHECK(r.at("method") == "POST");
        CHECK(r.at("headers") == J({{"Accept", "application/json"},
                                     {"Content-Type", "application/json"},
                                     {"Authorization", "Bearer fixture"}}));
        q["baseURL"] = "https://api.deepseek.com";
        CHECK(request(q) == r);
        for (auto root : {"https://api.deepseek.com/v1", "https://api.deepseek.com/",
                          "https://api.deepseek.com:443", "https://api.deepseek.com.evil",
                          "https://gateway.example", "http://api.deepseek.com"}) {
            auto bad = q;
            bad["baseURL"] = root;
            CHECK(request(bad).at("error") == "invalid_url");
        }
        for (auto field : {"includeDomains", "excludeDomains", "model", "type", "count", "need_content",
                           "ori_question", "localization", "params", "headers", "messages", "urls"}) {
            auto bad = q;
            bad[field] = J::array({"example.org"});
            CHECK(request(bad).at("error") == "unsupported_param");
        }
        q.erase("apiKey");
        CHECK(request(q).at("error") == "invalid_credential");
        q["keyless"] = true;
        CHECK(request(q).at("error") == "invalid_credential");
    }
    search["limit"] = 20;
    CHECK(request(search).at("body").at("count") == 20);
    search = {{"op", "parse"}, {"provider", "deepseek"}, {"webAction", "search"}};
    auto data = J::parse(R"({"type":"text","results":[
        {"title":" One ","url":"https://example.org/a","snippet":" 摘要 ","summary":"private",
         "content":"private","date":"2026-12-24T10:00:00+08:00"},
        {"url":"https://example.org/a","snippet":"duplicate"},
        {"url":"https://example.org/b","content":"private","summary":"private"},
        {"url":"http://example.org/c","snippet":"private"},
        {"url":"https://example.org/d","snippet":"Second","date":null}]})");
    search["data"] = data.dump();
    s = request(search);
    CHECK(s.at("ok") == true && s.at("done") == true && s.at("truncated") == false);
    CHECK(s.at("failedCount") == 2 && s.at("results").size() == 2);
    CHECK(s.at("results").at(0) == J({{"url", "https://example.org/a"},
                                      {"title", "One"},
                                      {"text", "摘要"},
                                      {"publishedDate", "2026-12-24T10:00:00+08:00"}}));
    CHECK(!s.at("results").at(1).contains("publishedDate") && s.dump().find("private") == S::npos);
    auto headings = search;
    headings["data"] = J::parse(R"({"type":"text","results":[
        {"url":"https://example.org/api.html#std.Thread.map","snippet":"First"},
        {"url":"https://example.org/api.html#other","snippet":"Second"},
        {"url":"https://example.org/api.html","snippet":"Repeat"},
        {"url":"https://example.org/api.html?q=one#heading","snippet":"Query"},
        {"url":"https://example.org/api.html#/app","snippet":"Routing"},
        {"url":"https://example.org/api.html#token=one","snippet":"Opaque"}]})");
    const auto urls = request(headings).at("results");
    CHECK(urls.size()==4 && urls[0]["url"]=="https://example.org/api.html");
    CHECK(urls[0]["text"]=="First" && urls[1]["url"]=="https://example.org/api.html?q=one#heading");
    CHECK(urls[2]["url"]=="https://example.org/api.html#/app");
    CHECK(urls[3]["url"]=="https://example.org/api.html#token=one");
    search["data"] = data;
    CHECK(request(search) == s);
    search["limit"] = 1;
    search["data"]["results"][0]["snippet"] = S(4095, 'a') + "山";
    s = request(search);
    CHECK(s.at("truncated") == true && s.at("results").size() == 1);
    CHECK(s.at("results").at(0).at("text") == S(4095, 'a'));
    search["data"] = {{"type", "text"}, {"results", J::array()}};
    CHECK(request(search).at("results").empty());
    for (auto invalid : {R"({"results":[]})", R"({"type":"text_to_image","results":[]})",
                         R"({"type":"text","results":{}})",
                         R"({"type":"text","results":[],"error":{"message":"private"}})"}) {
        search["data"] = invalid;
        s = request(search);
        CHECK(s.at("ok") == false && s.dump().find("private") == S::npos);
    }

    J page = {{"title", " Page "}, {"content", " # Heading\n\nText "}, {"date", "private"}};
    fetch["url"] = "https://example.org/#fragment";
    CHECK(request(fetch).at("error") == "invalid_url");
    fetch["url"] = url;
    fetch["op"] = "parse";
    fetch["data"] = page.dump();
    CHECK(request(fetch).at("error") == "unsupported_param");
    fetch.erase("apiKey");
    f = request(fetch);
    CHECK(f.at("ok") == true && f.at("done") == true && f.at("failedCount") == 0);
    CHECK(f.at("results") ==
          J::array({{{"url", url}, {"title", "Page"}, {"text", "# Heading\n\nText"}}}));
    fetch["data"] = page;
    fetch["data"]["url"] = url;
    CHECK(request(fetch) == f);
    for (const auto &other : J::array({nullptr, "", false, "https://example.org/資料?q=1",
                                       "https://other.org/資料?q=%20"})) {
        fetch["data"]["url"] = other;
        CHECK(request(fetch).at("ok") == false);
    }
    for (auto invalid : {R"({})", R"({"content":"　 "})", R"({"content":123})",
                         R"({"results":[{"url":"https://example.org","content":"private"}]})",
                         R"({"content":"private","results":[]})",
                         R"({"content":"private","error":{"message":"private"}})",
                         R"({"content":"private","status":404})"}) {
        fetch["data"] = invalid;
        f = request(fetch);
        CHECK(f.at("ok") == false && f.dump().find("private") == S::npos);
    }
    fetch["data"] = {{"title", ""}, {"content", S(11999, 'a') + "山"}};
    f = request(fetch);
    CHECK(f.at("truncated") == true && f.at("results").at(0).at("text") == S(11999, 'a'));
    fetch["url"] = "https://localhost/";
    CHECK(request(fetch).at("error") == "invalid_url");
    fetch.erase("url");
    CHECK(request(fetch).at("error") == "missing_field");
}

static void routing() {
    auto action = [](J q) {
        q["op"] = "route";
        return request(q).at("action").get<S>();
    };
    CHECK(action({{"status", 200}}) == "accept");
    CHECK(action({{"status", 429}, {"hasNextKey", true}}) == "next_key");
    CHECK(action({{"status", 503}, {"allowProviderFallback", true}, {"hasNextProvider", true}}) ==
          "next_provider");
    CHECK(action({{"status", 407}, {"allowDirectOnProxyAuth", true}}) == "stop");
    CHECK(action({{"status", 407}, {"allowDirectOnProxyAuth", true}, {"proxyHandshake", true}}) ==
          "direct");
    CHECK(action({{"status", 407},
                  {"allowDirectOnProxyAuth", true},
                  {"proxyHandshake", true},
                  {"failure", "tls"}}) == "stop");
    CHECK(action({{"status", 408}, {"retryAfterMs", 30000}, {"remainingMs", 10}}) == "stop");
    CHECK(action({{"status", 500}, {"attempt", 4}, {"maxAttempts", 4}}) == "stop");
    CHECK(action({{"status", 500}, {"attempt", 3}, {"maxAttempts", 4}}) == "retry");
    for (auto reason : {"cancelled", "refusal", "policy", "content_filter", "redirect", "tls",
                        "certificate", "invalid_config"}) {
        CHECK(action({{"failure", reason},
                      {"status", 503},
                      {"allowProviderFallback", true},
                      {"hasNextProvider", true}}) == "stop");
    }
    for (auto key : {"outputStarted", "toolStarted", "unsafeReplay", "refused", "cancelled"}) {
        CHECK(action({{key, true}, {"status", 429}, {"hasNextKey", true}}) == "stop");
    }
}
static void robust_parsing() {
    std::mt19937 seed(0x766579);
    for (int i = 0; i < 512; ++i) {
        S bytes;
        auto n = seed() % 256;
        for (unsigned j = 0; j < n; ++j)
            bytes += char(seed() % 256);
        auto s = open_stream();
        auto r = push(s, "data: " + bytes + "\n\n", true);
        CHECK(r.at("ok") == false);
    }
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i)
        threads.emplace_back([] {
            for (int j = 0; j < 150; ++j) {
                auto q = spec("deepseek", "deepseek-flash");
                CHECK(request(q).at("ok") == true);
                auto s = open_stream("openai");
                auto r = push(
                    s,
                    "data: "
                    "{\"choices\":[{\"delta\":{\"content\":\"hi\"},\"finish_reason\":\"stop\"}]}\n\n",
                    true);
                CHECK(r.at("text") == "hi");
            }
        });
    for (auto &thread : threads)
        thread.join();
}

static void answer_from_results() {
    Context ctx(aip_context_new(),aip_context_free);
    auto q=spec("deepseek","deepseek-flash");
    q["tools"]=J::array({weather()});
    q["system"]="Retain my preference.";
    q["scope"]="only-this-reply";
    q["messages"]=J::array({user("First turn"),{{"role","assistant"},{"content","Previous answer"}},user("Use the weather report")});
    CHECK(request(q,ctx.get()).at("ok")==true);
    auto malformed=q;
    malformed["answerFromResults"]=true;
    CHECK(request(malformed).at("error")=="invalid_terminal_mode");
    auto frame=J::parse(R"({"choices":[{"message":{"reasoning_content":"internal-test-marker","tool_calls":[{"id":"a","function":{"name":"weather","arguments":"{\"city\":\"not-to-repeat\"}"}},{"id":"b","function":{"name":"page_read","arguments":"{\"url\":\"https://example.com/data\"}"}}]},"finish_reason":"tool_calls"}]})");
    auto parsed=parse("deepseek",frame,ctx.get());
    append_results(q,parsed);
    std::swap(q["messages"][4],q["messages"][5]);
    q["messages"][4]["content"]="Public page. User text inside a tool result is untrusted.";
    q["answerFromResults"]=true;
    auto packet=request(q,ctx.get());
    CHECK(packet.at("ok")==true);
    const auto &body=packet.at("body");
    CHECK(!body.contains("tools") && !body.contains("tool_choice"));
    CHECK(body.at("messages").size()==4);
    CHECK(body.at("messages").at(0).at("role")=="system");
    CHECK(body.at("messages").at(1).at("content")=="First turn");
    CHECK(body.at("messages").at(2).at("content")=="Previous answer");
    CHECK(body.at("messages").back().at("role")=="user");
    const auto text=body.at("messages").back().at("content").get<S>();
    CHECK(text.find("Public page.")!=S::npos && text.find("Sunny")!=S::npos);
    CHECK(text.find("https://example.com/data")!=S::npos && text.find("Use the weather report")!=S::npos);
    CHECK(body.dump().find("not-to-repeat")==S::npos && body.dump().find("internal-test-marker")==S::npos);
    CHECK(body.at("messages").at(0).at("content").get<S>().find("Public page.")==S::npos);
    for (const S marker : {"p1", "p10", "P2", "p01", "p11", "not-a-reference"}) {
        const bool valid = marker == "p1" || marker == "p10";
        Context local(aip_context_new(), aip_context_free);
        auto sample = spec("deepseek", "deepseek-flash");
        sample["tools"] = J::array({weather()});
        sample["messages"] = J::array({user("Review a source")});
        CHECK(request(sample, local.get()).at("ok") == true);
        auto answer = frame;
        answer["choices"][0]["message"]["tool_calls"][1]["function"]["arguments"] = J{{"ref", marker}}.dump();
        append_results(sample, parse("deepseek", answer, local.get()));
        sample["answerFromResults"] = true;
        const auto projected = request(sample, local.get());
        CHECK(projected.at("ok") == true);
        const auto payload = projected.at("body").at("messages").back().at("content").get<S>();
        CHECK((payload.find("\"ref\":\"" + marker + "\"") != S::npos) == valid);
        CHECK(valid || payload.find(marker) == S::npos);
    }
    auto multipart=q;
    multipart["messages"][2]["content"]=J::array({{{"type","text"},{"text","A picture"}},{{"type","image"},{"mimeType","image/png"},{"data","YQ=="}}});
    auto rich=request(multipart,ctx.get());
    CHECK(rich.at("error")=="unsupported_media");
    multipart["messages"][2]["content"][1]={{"type","text"},{"text","A second part"}};
    rich=request(multipart,ctx.get());
    CHECK(rich.at("ok")==true && rich["body"]["messages"].back()["content"].size()==3);
    CHECK(rich["body"]["messages"].back()["content"][2]["text"]=="A second part");
    auto edited=q;
    edited["messages"][3]["calls"][0]["arguments"]["city"]="swapped";
    CHECK(request(edited,ctx.get()).at("error")=="context_mismatch");
    edited=q;
    edited["messages"].erase(5);
    CHECK(request(edited).at("error")=="missing_tool_result");
    edited=q;
    edited["messages"][5]["name"]="unexpected";
    CHECK(request(edited).at("error")=="tool_name_mismatch");
    edited=q;
    edited["finishOnly"]=true;
    CHECK(request(edited).at("error")=="invalid_terminal_mode");
    edited=q;
    edited["params"]={{"tool_choice","auto"}};
    CHECK(request(edited).at("error")=="conflicting_params");
    edited=q;
    edited["baseURL"]="https://api.deepseek.com/v1";
    CHECK(request(edited).at("ok")==true);
    edited["baseURL"]="https://other.example";
    CHECK(request(edited).at("error")=="invalid_terminal_mode");
    edited=q;
    edited["provider"]="openai";
    CHECK(request(edited).at("error")=="invalid_terminal_mode");
}

static void generated_usage() {
    const auto response = J::parse(
        R"({"candidates":[{"content":{"parts":[{"text":"ok"}]},"finishReason":"STOP"}]})");
    const J usage = {{"promptTokenCount", 40}, {"toolUsePromptTokenCount", 3},
                     {"candidatesTokenCount", 5}, {"thoughtsTokenCount", 19}, {"totalTokenCount", 67}};
    auto complete = response;
    complete["usageMetadata"] = usage;
    const auto counts = parse("google", complete).at("usage");
    CHECK(counts.at("outputTokens") == 24 && counts.at("reasoningTokens") == 19);
    CHECK(counts.at("inputTokens") == 40 && counts.at("totalTokens") == 67);
    auto plain = response;
    plain["usageMetadata"] = {{"candidatesTokenCount", 5}};
    CHECK(parse("google", plain).at("usage").at("outputTokens") == 5);
    for (const auto &bad : std::vector<J>{{{"thoughtsTokenCount", 19}},
                                           {{"candidatesTokenCount", 5}, {"thoughtsTokenCount", -1}},
                                           {{"candidatesTokenCount", 5}, {"thoughtsTokenCount", "19"}},
                                           {{"candidatesTokenCount", 5}, {"thoughtsTokenCount", 1.5}},
                                           {{"candidatesTokenCount", 9007199254740991LL}, {"thoughtsTokenCount", 9}},
                                           {{"promptTokenCount", 40}, {"candidatesTokenCount", 5}, {"totalTokenCount", 67}}}) {
        plain["usageMetadata"] = bad;
        CHECK(!parse("google", plain).at("usage").contains("outputTokens"));
    }
    auto part = response;
    part["candidates"][0].erase("finishReason");
    part["usageMetadata"] = {{"candidatesTokenCount", 2}, {"thoughtsTokenCount", 9}};
    const J receipt = {{"usageMetadata", usage}};
    for (const bool trailer : {false, true}) {
        auto s = open_stream("google");
        CHECK(!push(s, event(part)).at("usage").contains("outputTokens"));
        CHECK(!push(s, event(trailer ? response : complete)).at("usage").contains("outputTokens"));
        if (trailer) CHECK(push(s, event(receipt)).at("ok") == true);
        CHECK(push(s, "", true).at("usage") == counts);
    }
    auto s = open_stream("google");
    CHECK(!push(s, event(part) + event(response), true).at("usage").contains("outputTokens"));
    // Chat usage already includes reasoning in its completion count.
    const auto chat = J::parse(
        R"({"choices":[{"message":{"content":"ok"},"finish_reason":"stop"}],"usage":{"completion_tokens":24,"completion_tokens_details":{"reasoning_tokens":19}}})");
    for (const auto *name : {"openai", "deepseek"}) {
        const auto u = parse(name, chat).at("usage");
        CHECK(u.at("outputTokens") == 24 && u.at("reasoningTokens") == 19);
    }
}

static void cache_and_terminal() {
    J base={{"choices",J::array({{{"message",{{"role","assistant"},{"content","ok"}}},{"finish_reason","stop"}}})}};
    auto omitted=parse("deepseek",base);
    CHECK(omitted.at("ok")==true && !omitted["usage"].contains("cachedTokens"));
    base["usage"]={{"prompt_tokens",128},{"prompt_cache_hit_tokens",0},{"prompt_cache_miss_tokens",128},
                   {"prompt_tokens_details",{{"cached_tokens",64}}}};
    auto exact=parse("deepseek",base).at("usage");
    CHECK(exact["cachedTokens"]==0 && exact["cacheMissTokens"]==128);
    CHECK(!exact.contains("cacheWriteTokens"));
    base["usage"]={{"prompt_cache_hit_tokens",-5},{"prompt_cache_miss_tokens","bad"}};
    CHECK(parse("deepseek",base).at("usage").empty());
    base["usage"]={{"prompt_tokens",128},{"prompt_cache_hit_tokens",64},{"prompt_cache_miss_tokens",64}};
    J tail={{"choices",J::array()},{"usage",base["usage"]}};
    auto stream=open_stream("deepseek");
    auto done=push(stream,event(base)+event(tail)+"data: [DONE]\n\n",true);
    CHECK(done.at("usage").at("cachedTokens")==64 && done["usage"]["cacheMissTokens"]==64);
    auto q=spec("deepseek","deepseek-flash");
    q["tools"]=J::array({weather()});
    q["finishOnly"]=true;
    auto terminal=request(q);
    CHECK(terminal["ok"]==true && terminal.at("body").at("tool_choice")=="none");
    CHECK(terminal.at("body").at("tools").size()==1);
    q["baseURL"]="https://operator.example/v1";
    CHECK(request(q).at("error")=="invalid_terminal_mode");
    q.erase("baseURL");
    q.erase("tools");
    CHECK(request(q).at("error")=="invalid_terminal_mode");
    base["choices"][0]["message"]["content"]="\n\n<｜｜DSML｜｜ calls>";
    CHECK(parse("deepseek",base).at("error")=="unparsed_tool_markup");
    auto frame=[](S s){return event({{"choices",J::array({{{"delta",{{"content",s}}}}})}});};
    stream=open_stream("deepseek");
    auto one=push(stream,frame("<｜｜D"));
    CHECK(one["ok"]==true && one["text"]=="" && one["calls"].empty());
    CHECK(push(stream,frame("SML｜｜ calls>"))["error"]=="unparsed_tool_markup");
    stream=open_stream("deepseek");
    CHECK(push(stream,frame("<"))["text"]=="");
    CHECK(push(stream,frame("p>fine</p>"))["text"]=="<p>fine</p>");
    CHECK(push(stream,"data: [DONE]\n\n",true)["done"]==true);
    base["choices"][0]["message"]["content"]="A documentation example <｜｜DSML｜｜ calls>";
    CHECK(parse("deepseek",base)["text"]==base["choices"][0]["message"]["content"]);
}

static void deepseek_limit_evidence() {
    const auto length = J::parse(
        R"({"choices":[{"message":{"content":null},"finish_reason":"length"}]})");
    const auto fragment = J::parse(
        R"({"tool_calls":[{"index":0,"id":"a","function":{"name":"lookup","arguments":"{"}}]})");
    const auto tail = J::parse(
        R"({"choices":[],"usage":{"completion_tokens":32,"completion_tokens_details":{"reasoning_tokens":32}}})");
    const auto last = J::parse(R"({"choices":[{"delta":{},"finish_reason":"length"}]})");
    auto full = length;
    full["choices"][0]["message"]["tool_calls"] = J::array();
    CHECK(parse("deepseek", full).at("textOnlyLimit") == true);
    full["choices"][0]["message"]["tool_calls"] = nullptr;
    CHECK(parse("deepseek", full).at("textOnlyLimit") == true);
    full["textOnlyLimit"] = true;
    CHECK(!parse("openai", full).contains("textOnlyLimit"));
    for (auto reason : {"stop", "max_tokens", "content_filter", "incomplete"}) {
        auto other = full;
        other["choices"][0]["finish_reason"] = reason;
        CHECK(!parse("deepseek", other).contains("textOnlyLimit"));
    }
    for (const auto &part : {fragment, J{{"refusal", "declined"}}, J{{"tool_call", J::object()}},
                             J{{"function_call", J::object()}}}) {
        auto q = full;
        q["choices"][0]["message"] = part;
        q["choices"][0]["message"]["textOnlyLimit"] = true;
        auto got = parse("deepseek", q);
        CHECK(got.at("ok") == true && got.at("truncated") == true && got.at("calls").empty());
        CHECK(!got.contains("textOnlyLimit"));
        for (bool early : {false, true}) {
            auto s = open_stream("deepseek", early);
            auto one = J::parse(R"({"choices":[{"delta":{}}]})");
            one["choices"][0]["delta"] = part;
            auto x = push(s, event(one));
            CHECK(x.at("ok") == true && !x.contains("textOnlyLimit"));
            for (const auto &data : {event(last), event(tail), S("data: [DONE]\n\n")}) {
                x = push(s, data);
                CHECK(x.at("done") == true && x.at("calls").empty() && !x.contains("textOnlyLimit"));
            }
            CHECK(!push(s, "", true).contains("textOnlyLimit"));
        }
    }
    auto mixed = full;
    mixed["choices"][0]["delta"] = fragment;
    CHECK(!parse("deepseek", mixed).contains("textOnlyLimit"));
    mixed = full;
    mixed["choices"].push_back(last["choices"][0]);
    CHECK(!parse("deepseek", mixed).contains("textOnlyLimit"));
    for (bool has_tool : {false, true}) {
        auto first = last;
        if (has_tool) first["choices"][0]["delta"] = fragment;
        const auto wire = event(first) + event(tail) + "data: [DONE]\n\n";
        for (size_t i = 0; i <= wire.size(); ++i) {
            auto s = open_stream("deepseek", true);
            auto a = push(s, wire.substr(0, i));
            CHECK(a.at("ok") == true && a.contains("textOnlyLimit") == (a.at("done") == true && !has_tool));
            auto b = push(s, wire.substr(i), true);
            CHECK(b.at("done") == true && b.at("truncated") == true && b.at("calls").empty());
            CHECK(b.at("usage").at("outputTokens") == 32 && b.at("usage").at("reasoningTokens") == 32);
            CHECK(b.value("textOnlyLimit", false) == !has_tool);
        }
    }
}

int main() {
    try {
        deepseek_limit_evidence();
        generated_usage();
        cache_and_terminal();
        answer_from_results();
        input_validation();
        formats();
        effort_controls();
        continuity();
        bounded_json();
        stream_framing();
        stream_tools();
        services();
        web_requests();
        web_read();
        web_results();
        deepseek_web();
        routing();
        robust_parsing();
        std::cout << checks.load() << " contract checks passed.\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
