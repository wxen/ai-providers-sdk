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

int main() {
    try {
        input_validation();
        formats();
        effort_controls();
        continuity();
        stream_framing();
        stream_tools();
        services();
        routing();
        robust_parsing();
        std::cout << checks.load() << " contract checks passed.\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
