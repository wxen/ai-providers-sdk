// SPDX-License-Identifier: MIT
// All values, including continuation items and endpoint names, are synthetic.
#include "ai_providers.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace {
using J = nlohmann::json;
using S = std::string;
using Context = std::unique_ptr<aip_context, decltype(&aip_context_free)>;
using Stream = std::unique_ptr<aip_stream, decltype(&aip_stream_free)>;
int checks = 0;

void verify(bool ok, int line) {
    ++checks;
    if (!ok) throw std::runtime_error("Messages contract failed at line " + std::to_string(line));
}
#define CHECK(condition) verify((condition), __LINE__)

Context fresh() {
    return Context(aip_context_new(), aip_context_free);
}

J read(char *raw) {
    std::unique_ptr<char, decltype(&aip_free)> memory(raw, aip_free);
    CHECK(raw);
    return J::parse(raw);
}

J run(const J &query, const Context &ctx) {
    auto data = query.dump();
    return read(aip_context_call(ctx.get(), data.c_str()));
}

J once(const J &query) {
    return read(aip_call(query.dump().c_str()));
}

J parse(const Context &ctx, const J &data) {
    return run({{"op", "parse"}, {"provider", "anthropic"}, {"data", data}}, ctx);
}

Stream open_stream(const Context &ctx) {
    Stream stream(
        aip_context_stream_new(ctx.get(),
                               R"({"provider":"anthropic","incrementalTools":true,"scope":"session"})"),
        aip_stream_free);
    CHECK(stream != nullptr);
    return stream;
}

J push(const Stream &s, const S &wire, bool end = false) {
    return read(aip_stream_push(s.get(), wire.data(), wire.size(), end));
}

J request(bool beta = true) {
    return {{"op", "request"},
            {"provider", "anthropic"},
            {"scope", "session"},
            {"model", "claude-sonnet-5-6"},
            {"resumable", beta},
            {"stream", true},
            {"maxTokens", 4096},
            {"system", "Keep the question intact."},
            {"effort", "high"},
            {"messages", J::array({{{"role", "user"}, {"content", "Read the card."}}})},
            {"tools", J::array({{{"name", "lookup"},
                                 {"description", "Read a local card"},
                                 {"inputSchema", {{"type", "object"}}}}})}};
}

J text(S value) {
    return {{"type", "text"}, {"text", std::move(value)}};
}
J local(S id, int n) {
    return {{"type", "tool_use"}, {"name", "lookup"}, {"id", std::move(id)}, {"input", {{"card", n}}}};
}
J remote() {
    return {{"type", "server_tool_use"},
            {"name", "web_search"},
            {"id", "srv_71"},
            {"input", {{"query", "fixture"}}}};
}
J remote_result() {
    return {{"type", "web_search_tool_result"},
            {"tool_use_id", "srv_71"},
            {"content", J::array({{{"type", "web_search_result"},
                                   {"title", "Card"},
                                   {"url", "https://example.invalid/a"},
                                   {"encrypted_content", "private-result"}}})}};
}
J opaque() {
    return {{"type", "redacted_thinking"}, {"data", "private-state"}};
}

J stop(S reason, S token = {}) {
    J details = {{"type", reason}};
    if (!token.empty()) details["resumption"] = {{"type", "available"}, {"token", std::move(token)}};
    return {{"stop_reason", reason}, {"stop_details", std::move(details)}};
}

J message(J content, S reason, S token = {}) {
    J response = stop(reason, std::move(token));
    response["type"] = "message";
    response["content"] = std::move(content);
    response["usage"] = {{"input_tokens", 42}, {"output_tokens", 11}};
    return response;
}

S event(J payload) {
    return "data: " + payload.dump() + "\r\n\r\n";
}
S begin(J block, int index = 0) {
    return event(
        {{"type", "content_block_start"}, {"index", index}, {"content_block", std::move(block)}});
}
S delta(J data, int index = 0, bool replay = false) {
    return event({{"type", "content_block_delta"},
                  {"index", index},
                  {"delta", std::move(data)},
                  {"replayed", replay}});
}
S fragment(S part, bool repeated = false, int index = 0) {
    return delta({{"type", "text_delta"}, {"text", std::move(part)}}, index, repeated);
}
S end(int index = 0, bool incomplete = false) {
    return event({{"type", "content_block_stop"}, {"index", index}, {"incomplete", incomplete}});
}
S terminal(S reason, S token = {}) {
    auto d = stop(reason, std::move(token));
    return event({{"type", "message_delta"}, {"delta", d}, {"usage", {{"output_tokens", 13}}}}) +
           event({{"type", "message_stop"}});
}

void private_only(const J &parsed) {
    auto value = parsed.dump();
    for (const auto *field : {"private-", "encrypted_content", "stop_details", "container", "signature",
                              "redacted_thinking", "server_tool_use"})
        CHECK(value.find(field) == S::npos);
}

void paused(const J &value, const S &reason) {
    CHECK(value.at("ok") == true && value.at("done") == true);
    CHECK(value.at("resumable") == true && value.at("truncated") == true);
    CHECK(value.at("continuationBytes").is_number_unsigned() && value.at("continuationBytes") > 0);
    CHECK(!value.contains("assistantWireBytes"));
    CHECK(value.at("finishReason") == reason && value.at("calls").empty());
    private_only(value);
}

void append_results(J &q, const J &result, const S &assistant) {
    q.erase("resume");
    q["messages"].push_back(
        {{"role", "assistant"}, {"content", assistant}, {"calls", result.at("calls")}});
    for (const auto &c : result.at("calls"))
        q["messages"].push_back({{"role", "tool"},
                                 {"tool_call_id", c.at("id")},
                                 {"name", "lookup"},
                                 {"content", "Found."}});
}

void message_cache() {
    auto base = request(false);
    base["baseURL"] = "https://relay.example/anthropic/v1";
    const auto original = once(base).at("body");
    const J marker{{"type", "ephemeral"}};
    CHECK(!original.contains("cache_control") && original.at("system").is_string());
    auto q = base;
    q["messageCache"] = "off";
    CHECK(once(q).at("body") == original);
    q["messageCache"] = "prefix";
    const auto cached = once(q).at("body");
    CHECK(cached.at("system").size() == 1);
    const auto &anchor = cached.at("system").front();
    CHECK(anchor.at("text") == original.at("system") && anchor.at("type") == "text");
    CHECK(anchor.at("cache_control") == marker && !cached.contains("cache_control"));
    CHECK(cached.at("messages") == original.at("messages"));
    CHECK(cached.at("tools") == original.at("tools"));
    q["messageCache"] = "conversation";
    auto conversation = once(q).at("body");
    CHECK(conversation.at("cache_control") == marker);
    conversation.erase("cache_control");
    CHECK(conversation == cached);
    q.erase("system");
    q["messageCache"] = "prefix";
    auto body = once(q).at("body");
    CHECK(body.at("tools").back().at("cache_control") == marker);
    CHECK(!body.contains("system") && !body.contains("cache_control"));
    q.erase("tools");
    CHECK(once(q).at("body").at("messages") == original.at("messages"));
    auto invalid = base;
    invalid["messageCache"] = "permanent";
    CHECK(once(invalid).at("error") == "invalid_cache_mode");
    invalid["messageCache"] = "conversation";
    invalid["params"]["cache_control"] = marker;
    CHECK(once(invalid).at("error") == "conflicting_params");
    invalid.erase("params");
    invalid["provider"] = "openai";
    CHECK(once(invalid).at("error") == "invalid_cache_mode");
}

void availability() {
    for (const auto *model :
         {"claude-opus-4-8", "claude-opus-5-6", "claude-sonnet-5", "claude-haiku-5-5",
          "claude-mythos-5-1", "claude-fable-5-2", "claude-sonnet-5-6-20261203"}) {
        auto q = request(false);
        q["model"] = model;
        auto original = once(q);
        CHECK(original.at("resumptionSupported") == true);
        CHECK(!original.at("headers").contains("anthropic-beta"));
        CHECK(!original.at("body").contains("resumption"));
        q["resumable"] = true;
        for (const auto *base : {"https://api.anthropic.com", "https://api.anthropic.com/v1/"}) {
            q["baseURL"] = base;
            auto beta = once(q);
            CHECK(beta.at("resumptionSupported") == true);
            CHECK(beta.at("url") == "https://api.anthropic.com/v1/messages");
            CHECK(beta.at("headers").at("anthropic-beta") == "resumption-2026-10-08");
            CHECK(beta.at("body").at("resumption") == J::parse(R"({"type":"enabled"})"));
            CHECK(beta.at("body").at("server_timeout_minutes") == 15);
            beta["body"].erase("resumption");
            beta["body"].erase("server_timeout_minutes");
            CHECK(beta.at("body") == original.at("body"));
        }
    }
    for (const auto &variant :
         {J{{"baseURL", "https://example.invalid/anthropic/v1"}},
          J{{"baseURL", "https://api.anthropic.com.example.invalid/v1"}},
          J{{"baseURL", "https://api.anthropic.com/alternate/v1"}}, J{{"model", "claude-opus-4-7"}},
          J{{"model", "claude-sonnet-5-6-private"}}, J{{"model", "claude-mythos-preview"}},
          J{{"model", "unlisted"}},
          J{{"params", {{"output_config", {{"format", {{"type", "json_schema"}}}}}}}},
          J{{"params", {{"stop_sequences", J::array({"HALT"})}}}}}) {
        auto q = request();
        q.update(variant);
        auto result = once(q);
        CHECK(result.at("resumptionSupported") == false);
        q.erase("resumable");
        CHECK(result == once(q));
        CHECK(!result.at("headers").contains("anthropic-beta") &&
              !result.at("body").contains("resumption"));
    }
    auto q = request();
    q["tools"][0]["strict"] = true;
    CHECK(once(q)["resumptionSupported"] == false);
    q = request();
    q["params"] = {{"resumption", {{"type", "enabled"}, {"token", "private-untrusted"}}}};
    auto rejected = once(q);
    CHECK(rejected.at("error") == "reserved_param");
    private_only(rejected);
    q = request();
    q["resume"] = true;
    CHECK(!once(q).at("ok").get<bool>());
    CHECK(!run(q, fresh()).at("ok").get<bool>());
}

void buffered() {
    auto ctx = fresh();
    auto q = request();
    q["stream"] = false;
    auto first = run(q, ctx);
    auto a =
        message(J::array({text("Part one. "), opaque(), local("l1", 1)}), "max_tokens", "private-one");
    a["container"] = {{"id", "private-container"}};
    a["incomplete_content"] = J::array({{{"type", "incomplete_text"}, {"text", "Par"}}});
    auto p = parse(ctx, a);
    paused(p, "max_tokens");
    CHECK(p["text"] == "Part one. Par");
    CHECK(!run(q, ctx).at("ok").get<bool>());
    q["resume"] = true;
    for (auto key : {"baseURL", "scope", "model", "apiKey", "messages", "tools", "effort", "system",
                     "stream", "resumable", "params"}) {
        auto changed = q;
        if (S(key) == "messages")
            changed[key][0]["content"] = "Other";
        else if (S(key) == "tools")
            changed[key][0]["description"] = "Other tool";
        else if (S(key) == "baseURL")
            changed[key] = "https://other.invalid/v1";
        else if (S(key) == "model")
            changed[key] = "claude-opus-5-6";
        else if (S(key) == "effort")
            changed[key] = "low";
        else if (S(key) == "stream")
            changed[key] = true;
        else if (S(key) == "resumable")
            changed[key] = false;
        else if (S(key) == "params")
            changed[key] = {{"temperature", 1}};
        else
            changed[key] = "changed-fixture";
        const auto failed = run(changed, ctx);
        CHECK(failed.at("ok") == false);
        private_only(failed);
    }
    q["maxTokens"] = 3072;
    auto resume = run(q, ctx);
    CHECK(resume.at("body").at("max_tokens") == 3072);
    CHECK(resume.at("body").at("container") == "private-container");
    CHECK(resume.at("body").at("resumption").at("token") == "private-one");
    CHECK(resume.at("body").at("messages").size() == 2);
    CHECK(resume.at("body").at("messages").back().at("content") == a.at("content"));
    CHECK(resume.at("body").at("tools") == first.at("body").at("tools"));
    CHECK(!run(q, ctx).at("ok").get<bool>());
    auto b = message(J::array({text("Part two. "), local("l2", 2)}), "server_timeout", "private-two");
    b["container"] = {{"id", "private-new"}};
    auto second = parse(ctx, b);
    paused(second, "server_timeout");
    CHECK(second.at("text") == "t two. ");
    auto again = run(q, ctx);
    auto blocks = a.at("content");
    for (const auto &v : b.at("content"))
        blocks.push_back(v);
    CHECK(again.at("body").at("messages").size() == 2);
    CHECK(again.at("body").at("messages").back().at("content") == blocks);
    CHECK(again.at("body").at("container") == "private-new");
    CHECK(again.at("body").at("resumption").at("token") == "private-two");
    CHECK(again.dump().find("private-one") == S::npos);
    auto action = parse(ctx, message(J::array(), "tool_use"));
    CHECK(action.at("calls").size() == 2 && !action.contains("resumable"));
    CHECK(action.at("calls")[0].at("id") == "l1" && action.at("calls")[1].at("id") == "l2");
    private_only(action);
    append_results(q, action, "Part one. Part two. ");
    auto modified = q;
    modified["messages"][1]["content"] = "edited";
    CHECK(run(modified, ctx).at("error") == "context_mismatch");
    modified = q;
    modified["messages"][1]["calls"][0]["id"] = "new-call";
    modified["messages"][2]["tool_call_id"] = "new-call";
    CHECK(run(modified, ctx).at("error") == "context_mismatch");
    modified = q;
    modified["messages"][2]["tool_call_id"] = "bad-id";
    CHECK(run(modified, ctx).at("error") == "unexpected_tool_result");
    const auto connected = run(q, ctx);
    const auto &wire = connected.at("body");
    CHECK(wire.at("resumption").at("type") == "enabled" && !wire.at("resumption").contains("token"));
    CHECK(wire.at("messages").size() == 3 && wire.at("messages")[1].at("content") == blocks);
    CHECK(wire.at("messages")[2].at("content").size() == 2);
    const auto terminal = parse(ctx, message(J::array({text("Done.")}), "end_turn"));
    CHECK(terminal.at("text") == "Done." && terminal.at("done") == true &&
          !terminal.contains("resumable"));
    private_only(terminal);
    q["resume"] = true;
    CHECK(!run(q, ctx).at("ok").get<bool>());
}

void ordinary() {
    auto ctx = fresh();
    auto q = request(false);
    q["baseURL"] = "https://gateway.invalid/anthropic/v1";
    auto first = run(q, ctx);
    CHECK(first["resumptionSupported"] == false);
    auto content = J::array({text("First"), opaque(), remote()});
    auto frame = message(content, "pause_turn");
    frame["container"] = {{"id", "private-container"}};
    auto result = parse(ctx, frame);
    paused(result, "pause_turn");
    CHECK(result.at("text") == "First");
    q["resume"] = true;
    auto continuation = run(q, ctx);
    CHECK(!continuation["body"].contains("resumption"));
    CHECK(continuation.at("body").at("messages").size() == 2);
    CHECK(continuation.at("body").at("messages").back().at("content") == content);
    CHECK(continuation.at("body").at("container") == "private-container");
    auto more = J::array({remote_result(), text("Second"), local("x", 8), text("Third")});
    auto next = parse(ctx, message(more, "tool_use"));
    CHECK(next.at("calls").size() == 1 && next.at("text") == "SecondThird");
    private_only(next);
    append_results(q, next, "FirstSecondThird");
    auto batch = run(q, ctx);
    CHECK(batch.at("body").at("messages").size() == 4);
    CHECK(batch.at("body").at("messages")[1].at("content") == content);
    CHECK(batch.at("body").at("messages")[2].at("content") == more);
    CHECK(batch.at("body").at("messages").back().at("role") == "user");
    CHECK(batch.at("body").at("messages").back().at("content")[0].at("type") == "tool_result");

    ctx = fresh();
    q = request(false);
    CHECK(run(q, ctx).at("ok") == true);
    auto mixed =
        J::array({text("Left"), local("x", 2), opaque(), text("Right"), remote(), local("y", 4)});
    auto parsed = parse(ctx, message(mixed, "tool_use"));
    CHECK(parsed.at("calls").size() == 2);
    private_only(parsed);
    append_results(q, parsed, "LeftRight");
    const auto replay = run(q, ctx);
    CHECK(replay.at("body").at("messages")[1].at("content") == mixed);
    CHECK(replay.at("body").at("messages")[2].at("content").size() == 2);
}

void streamed_usage() {
    // A host merging deltas must never see a provisional output count as
    // authorization to issue a follow-up on a partially metered stream.
    for (const J &last : std::array<J, 9>{
             J::object(), J{{"output_tokens", nullptr}}, J{{"output_tokens", -1}},
             J{{"output_tokens", "17"}}, J{{"output_tokens", 1.5}},
             J{{"completion_tokens", 19}}, J{{"output_tokens", 3}},
             J{{"output_tokens", 17}}, J{{"output_tokens", 17}, {"output_tokens_details", {{"output_tokens", 1}}}}}) {
        auto ctx = fresh();
        CHECK(run(request(), ctx).at("ok") == true);
        auto stream = open_stream(ctx);
        auto start = push(stream, event({{"type", "message_start"},
            {"message", {{"usage", {{"input_tokens", 23}, {"output_tokens", 1},
                                   {"cache_read_input_tokens", 7}}}}}}));
        CHECK(start.at("usage").at("inputTokens") == 23);
        CHECK(!start.at("usage").contains("outputTokens"));
        auto interim = push(stream, begin(text("")) + fragment("Visible") + end() +
            event({{"type", "message_delta"}, {"delta", J::object()}, {"usage", {{"output_tokens", 9}}}}));
        CHECK(interim.at("text") == "Visible" && !interim.at("usage").contains("outputTokens"));
        auto closing = push(stream, event({{"type", "message_delta"},
            {"delta", stop("max_tokens", "private-next")}, {"usage", last}}));
        CHECK(!closing.at("done").get<bool>() && !closing.at("usage").contains("outputTokens"));
        const auto reply = push(stream, event({{"type", "message_stop"}}), true);
        paused(reply, "max_tokens");
        const auto &usage = reply.at("usage");
        CHECK(usage.at("inputTokens") == 23 && usage.at("cachedTokens") == 7);
        if (last.contains("output_tokens") && last.at("output_tokens") == 17) {
            CHECK(usage.at("outputTokens") == 17);
        } else {
            CHECK(!usage.contains("outputTokens"));
        }
    }
}

void streaming() {
    auto ctx = fresh();
    auto q = request();
    CHECK(run(q, ctx).at("ok") == true);
    auto stream = open_stream(ctx);
    S wire = event({{"type", "message_start"}, {"message", {{"container", {{"id", "private-can"}}}}}});
    wire += begin(text("")) + fragment("Hello ") + end();
    wire += begin(opaque(), 1) + end(1);
    wire += begin(text(""), 2) + fragment("世", false, 2) + end(2, true);
    wire += terminal("max_tokens", "private-1");
    S shown;
    for (auto c : wire) {
        auto batch = push(stream, S(1, c));
        CHECK(batch.at("ok") == true && batch.at("calls").empty());
        shown += batch.at("text").get<S>();
    }
    CHECK(shown == "Hello 世");
    auto closed = push(stream, "", true);
    paused(closed, "max_tokens");
    q["resume"] = true;
    CHECK(run(q, ctx).at("error") == "context_busy");
    stream.reset();
    auto p = run(q, ctx);
    auto messages = p.at("body").at("messages");
    CHECK(messages.back().at("content").size() == 2);
    CHECK(p.at("body").at("container") == "private-can");
    stream = open_stream(ctx);
    J stub = local("call-2", 9);
    stub["input"] = J::object();
    S second = begin(text("")) + fragment("世", true) + fragment("界") + end();
    second += begin(stub, 1) +
              delta({{"type", "input_json_delta"}, {"partial_json", "{\"card\":"}}, 1) + end(1, true);
    auto segment = push(stream, second + terminal("server_timeout", "private-2"), true);
    paused(segment, "server_timeout");
    CHECK(segment["text"] == "界");
    stream.reset();
    auto more = run(q, ctx);
    auto blocks = more.at("body").at("messages").back().at("content");
    CHECK(blocks.size() == 3 && blocks[2] == text("世界"));
    stream = open_stream(ctx);
    const auto tool = begin(stub) +
                      delta({{"type", "input_json_delta"}, {"partial_json", "{\"card\":"}}, 0, true) +
                      delta({{"type", "input_json_delta"}, {"partial_json", "9}"}}) + end();
    auto pending = push(stream, tool);
    CHECK(pending.at("calls").empty() && !pending.at("done").get<bool>());
    const auto actual = push(stream, terminal("tool_use"));
    private_only(actual);
    CHECK(actual.at("calls").size() == 1 && actual["calls"][0]["arguments"]["card"] == 9);
    CHECK(push(stream, "", true)["calls"].empty());
    stream.reset();
    append_results(q, actual, "Hello 世界");
    auto completed = run(q, ctx);
    blocks.push_back(local("call-2", 9));
    CHECK(completed.at("body").at("messages")[1]["content"] == blocks);
}

void aborts() {
    for (const auto *reason : {"max_tokens", "server_timeout", "pause_turn",
                               "model_context_window_exceeded", "refusal", "content_filter"}) {
        auto q = request();
        auto ctx = fresh();
        CHECK(run(q, ctx).at("ok") == true);
        auto frame = message(J::array({local("x", 8), opaque()}), reason);
        frame["stop_details"]["resumption"] = {{"type", "available_on_other_model"},
                                               {"token", "private-no"}};
        auto reply = parse(ctx, frame);
        CHECK(reply["calls"].empty() && !reply.contains("resumable"));
        CHECK(reply.value("truncated", false) || reply.value("refused", false));
        private_only(reply);
        q["resume"] = true;
        CHECK(run(q, ctx).at("ok") == false);
    }
    auto reply = once({{"op", "parse"},
                       {"provider", "anthropic"},
                       {"data", message(J::array({text("Pending")}), "pause_turn")}});
    CHECK(reply["truncated"] == true && !reply.contains("resumable"));
    auto q = request(false);
    auto ctx = fresh();
    CHECK(run(q, ctx).at("ok") == true);
    auto empty = parse(ctx, message(J::array(), "pause_turn"));
    CHECK(empty.at("truncated") == true && !empty.contains("resumable"));
    ctx = fresh();
    q = request();
    CHECK(run(q, ctx).at("ok") == true);
    auto refused = message(J::array({opaque(), local("x", 9)}), "refusal", "private-grant");
    auto ignored = parse(ctx, refused);
    CHECK(ignored.at("refused") == true && ignored.at("calls").empty() &&
          !ignored.contains("resumable"));
    private_only(ignored);
    ctx = fresh();
    run(q, ctx);
    auto s = open_stream(ctx);
    CHECK(!push(s, begin(text("")), true).at("ok").get<bool>());
    s.reset();
    q["resume"] = true;
    CHECK(!run(q, ctx).at("ok").get<bool>());
    ctx = fresh();
    q = request();
    run(q, ctx);
    s = open_stream(ctx);
    auto stale = push(
        s, begin(text("A")) + end() + terminal("pause_turn", "private-A") + "data: {bad\n\n", true);
    CHECK(!stale.at("ok").get<bool>());
    s.reset();
    q["resume"] = true;
    CHECK(!run(q, ctx).at("ok").get<bool>());
    ctx = fresh();
    q = request();
    run(q, ctx);
    const auto repeated = message(J::array(), "max_tokens", "private-repeat");
    paused(parse(ctx, repeated), "max_tokens");
    q["resume"] = true;
    auto empty_history = run(q, ctx);
    CHECK(empty_history.at("body").at("messages").size() == 1);
    auto repeated_grant = parse(ctx, repeated);
    CHECK(repeated_grant["truncated"] == true && !repeated_grant.contains("resumable"));
    CHECK(!run(q, ctx).at("ok").get<bool>());
}

void replay_guards() {
    auto q = request();
    auto ctx = fresh();
    CHECK(run(q, ctx)["ok"] == true);
    auto initial = message(J::array(), "max_tokens", "private-bootstrap");
    initial["incomplete_content"] = J::array({{{"type", "incomplete_text"}, {"text", "首部分"}}});
    auto reply = parse(ctx, initial);
    paused(reply, "max_tokens");
    q["resume"] = true;
    CHECK(run(q, ctx)["body"]["messages"].size() == 1);
    CHECK(!aip_context_stream_new(ctx.get(), R"({"provider":"anthropic","scope":"different"})"));
    auto s = open_stream(ctx);
    S start = begin(text(""));
    auto partial = push(s, start + fragment("首", true) + fragment("部分", true) + fragment("分割") +
                               end(0, true));
    CHECK(partial["text"] == "分割" && partial["calls"].empty());
    auto stop_frame = event({{"type", "message_delta"}, {"delta", stop("max_tokens", "private-next")}});
    auto waiting = push(s, stop_frame);
    CHECK(waiting["done"] == false && !waiting.contains("resumable") &&
          !waiting.contains("finishReason"));
    auto result = push(s, event({{"type", "message_stop"}}), true);
    paused(result, "max_tokens");
    s.reset();
    CHECK(run(q, ctx)["body"]["messages"].size() == 1);
    auto final = parse(ctx, message(J::array({text("首部分分割完了")}), "end_turn"));
    CHECK(final.at("text") == "完了" && final.at("done") == true);
    CHECK(!run(q, ctx).at("ok").get<bool>());
    for (const auto &failure : {fragment("wrong", true), fragment("首部分", false)}) {
        q = request();
        ctx = fresh();
        run(q, ctx);
        paused(parse(ctx, initial), "max_tokens");
        q["resume"] = true;
        CHECK(run(q, ctx)["ok"] == true);
        s = open_stream(ctx);
        auto error = push(s, start + failure + end() + terminal("end_turn"), true);
        CHECK(error["error"] == "invalid_replay");
        private_only(error);
        s.reset();
        CHECK(!run(q, ctx)["ok"].get<bool>());
    }
    q = request();
    ctx = fresh();
    run(q, ctx);
    s = open_stream(ctx);
    auto bad = push(s, start + fragment("private-bad", true) + end() + terminal("end_turn"), true);
    CHECK(bad.at("error") == "invalid_replay");
    private_only(bad);
    s.reset();
}

void ordered_stream() {
    auto ctx = fresh();
    auto q = request();
    CHECK(run(q, ctx)["ok"] == true);
    auto s = open_stream(ctx);
    auto citation = J{{"type", "char_location"}, {"start_char_index", 0}, {"end_char_index", 1}};
    auto annotated = text("Read");
    annotated["citations"] = J::array({citation});
    auto thought = J{{"type", "thinking"}, {"thinking", ""}, {"signature", ""}};
    auto server = remote();
    server["input"] = J::object();
    S wire = begin(text("")) + fragment("Read") +
             delta({{"type", "citations_delta"}, {"citation", citation}}) + end();
    wire += begin(thought, 1) + delta({{"type", "thinking_delta"}, {"thinking", "private-pass"}}, 1) +
            delta({{"type", "signature_delta"}, {"signature", "private-signature"}}, 1) + end(1);
    wire += begin(server, 2) +
            delta({{"type", "input_json_delta"}, {"partial_json", R"({"query":"fixture"})"}}, 2) +
            end(2);
    auto first = push(s, wire + terminal("pause_turn", "private-bridge"), true);
    paused(first, "pause_turn");
    CHECK(first["text"] == "Read");
    s.reset();
    q["resume"] = true;
    auto resume = run(q, ctx);
    thought["thinking"] = "private-pass";
    thought["signature"] = "private-signature";
    auto all = J::array({annotated, thought, remote()});
    CHECK(resume["body"]["messages"].back()["content"] == all);
    s = open_stream(ctx);
    wire = begin(remote_result()) + end() + begin(local("alpha", 1), 1) + end(1) +
           begin(text(" after"), 2) + end(2) + begin(local("beta", 2), 3) + end(3);
    auto waiting = push(s, wire);
    CHECK(waiting.at("calls").empty() && waiting["text"] == " after");
    private_only(waiting);
    auto issued = push(s, terminal("tool_use"), true);
    CHECK(issued.at("calls").size() == 2 && issued["calls"][0]["id"] == "alpha");
    private_only(issued);
    s.reset();
    append_results(q, issued, "Read after");
    for (const auto &block : {remote_result(), local("alpha", 1), text(" after"), local("beta", 2)})
        all.push_back(block);
    auto next = run(q, ctx);
    CHECK(next.at("body").at("messages").at(1).at("content") == all);
    auto another = message(J::array({text("Again"), opaque(), local("gamma", 3)}), "tool_use");
    auto reply = parse(ctx, another);
    CHECK(reply.at("calls").size() == 1);
    append_results(q, reply, "Again");
    auto previous = run(q, ctx);
    const auto &hist = previous.at("body").at("messages");
    CHECK(hist.size() == 5 && hist.at(1).at("content") == all);
    CHECK(hist.at(3).at("content") == another.at("content"));
    CHECK(issued.at("assistantWireBytes") == J::array({hist.at(1)}).dump().size());
    CHECK(reply.at("assistantWireBytes") == J::array({hist.at(3)}).dump().size());
    CHECK(!issued.contains("continuationBytes") && !reply.contains("continuationBytes"));
}

void complete_calls_wait_for_turn() {
    for (const auto *reason : {"max_tokens", "server_timeout"}) {
        auto ctx = fresh();
        auto q = request();
        run(q, ctx);
        auto s = open_stream(ctx);
        auto first = push(s, begin(local("before", 1)) + end());
        CHECK(first["calls"].empty() && !first.contains("assistantWireBytes"));
        auto stopped = push(s, terminal(reason, "private-a"), true);
        paused(stopped, reason);
        s.reset();
        q["resume"] = true;
        auto replay = run(q, ctx);
        CHECK(replay.at("body").at("messages").back().at("content") == J::array({local("before", 1)}));
        s = open_stream(ctx);
        auto interrupted = push(s, begin(local("during", 2)) + end() + terminal(reason), true);
        CHECK(interrupted["calls"].empty() && interrupted.at("truncated") == true);
        CHECK(!interrupted.contains("resumable") && !interrupted.contains("assistantWireBytes"));
        s.reset();
        CHECK(run(q, ctx)["ok"] == false);
    }
    auto ctx = fresh();
    auto q = request();
    run(q, ctx);
    auto s = open_stream(ctx);
    auto pending = push(s, begin(local("one", 1)) + end() + terminal("max_tokens", "private-t"), true);
    paused(pending, "max_tokens");
    s.reset();
    q["resume"] = true;
    auto resumed = run(q, ctx);
    s = open_stream(ctx);
    auto released = push(s, terminal("tool_use"));
    CHECK(released.at("calls") == J::parse(R"([{"id":"one","name":"lookup","arguments":{"card":1}}])"));
    CHECK(released["assistantWireBytes"] ==
          J::array({resumed["body"]["messages"].back()}).dump().size());
    auto last = push(s, "", true);
    CHECK(last["calls"].empty() && last["assistantWireBytes"] == released["assistantWireBytes"]);
    s.reset();

    ctx = fresh();
    q = request();
    q["baseURL"] = "https://gateway.invalid/v1";
    CHECK(run(q, ctx)["resumptionSupported"] == false);
    auto paused_body = message(J::array({remote()}), "pause_turn");
    paused(parse(ctx, paused_body), "pause_turn");
    q["resume"] = true;
    run(q, ctx);
    auto action = parse(ctx, message(J::array({remote_result(), local("one", 1)}), "tool_use"));
    append_results(q, action, "");
    auto items = run(q, ctx).at("body").at("messages");
    CHECK(action.at("assistantWireBytes") == J::array({items.at(1), items.at(2)}).dump().size());
    ctx = fresh();
    q = request(false);
    run(q, ctx);
    auto ordinary = parse(ctx, message(J::array({local("one", 1)}), "tool_use"));
    CHECK(!ordinary.contains("assistantWireBytes"));

    ctx = fresh();
    q = request();
    run(q, ctx);
    s = open_stream(ctx);
    auto stale = event({{"type", "message_start"}, {"message", stop("max_tokens", "private-before")}});
    auto no_grant = push(s, stale + begin(text("Partial")) + end() + terminal("max_tokens"), true);
    CHECK(no_grant.at("truncated") == true && !no_grant.contains("resumable"));
    private_only(no_grant);
}

void bounds_and_terminal() {
    for (const auto &value : {J(), J(""), J("private- bad"), J(true), J::object()}) {
        auto ctx = fresh();
        auto q = request();
        run(q, ctx);
        auto fixture = message(J::array({text("Partial")}), "pause_turn", "private-token");
        fixture["stop_details"]["resumption"]["token"] = value;
        auto reply = parse(ctx, fixture);
        CHECK(reply.at("truncated") == true && !reply.contains("resumable") && reply["calls"].empty());
        private_only(reply);
        q["resume"] = true;
        CHECK(run(q, ctx)["ok"] == false);
    }
    for (const auto &why : {"refusal", "max_tokens", "model_context_window_exceeded", "pause_turn"}) {
        auto ctx = fresh();
        auto q = request();
        run(q, ctx);
        auto s = open_stream(ctx);
        auto pre = push(s, begin(local("hidden", 9)) + end());
        CHECK(pre["calls"].empty());
        auto result = push(s, terminal(why), true);
        CHECK(!result.contains("resumable") && result.at("calls").empty());
        CHECK(result.value("refused", false) || result.value("truncated", false));
        private_only(result);
    }
    auto q = request();
    auto ctx = fresh();
    run(q, ctx);
    auto skipped =
        message(J::array({local("one", 1), {{"type", "fallback"}}, local("two", 2)}), "tool_use");
    auto result = parse(ctx, skipped);
    CHECK(result["calls"].empty() && result.at("refused") == true && !result.contains("resumable"));
    ctx = fresh();
    run(q, ctx);
    auto unknown = parse(ctx, message(J::array({text("Hello")}), "private-unsupported-reason"));
    CHECK(unknown.at("truncated") == true && unknown["finishReason"] == "unsupported_stop");
    private_only(unknown);
    ctx = fresh();
    run(q, ctx);
    auto stale = message(J::array({local("pending", 5)}), "max_tokens", "private-A");
    paused(parse(ctx, stale), "max_tokens");
    q["resume"] = true;
    run(q, ctx);
    auto refusal = parse(ctx, message(J::array({local("never", 9)}), "refusal"));
    CHECK(refusal["calls"].empty() && refusal.at("refused") == true);
    ctx = fresh();
    q = request();
    run(q, ctx);
    auto s = open_stream(ctx);
    auto not_done = push(s, begin(text("")) + end() + terminal("max_tokens", "private-unconfirmed"));
    paused(not_done, "max_tokens");
    s.reset(); // Abandoning the stream before EOF invalidates a tentative grant.
    q["resume"] = true;
    CHECK(run(q, ctx)["ok"] == false);
    ctx = fresh();
    q = request();
    run(q, ctx);
    s = open_stream(ctx);
    auto invalid = push(s, begin(text("")) + end(4) + terminal("pause_turn", "private-block"), true);
    CHECK(invalid["error"] == "invalid_block");
    s.reset();
    q["resume"] = true;
    CHECK(run(q, ctx)["ok"] == false);
    ctx = fresh();
    q = request();
    run(q, ctx);
    auto duplicate = message(J::array({local("same", 1), local("same", 2)}), "tool_use");
    CHECK(parse(ctx, duplicate).at("error") == "duplicate_call");
    ctx = fresh();
    run(q, ctx);
    auto over = message(J::array(), "max_tokens", "private-oversize");
    for (int i = 0; i < 4097; i++)
        over["content"].push_back(text("x"));
    CHECK(parse(ctx, over)["ok"] == false);
    ctx = fresh();
    run(q, ctx);
    auto oversized = message(J::array(), "max_tokens", S(8 * 1024 * 1024, 'A'));
    auto capped = parse(ctx, oversized);
    CHECK(capped["truncated"] == true && !capped.contains("resumable"));
    ctx = fresh();
    q = request();
    for (int i = 1; i <= 128; i++) {
        CHECK(run(q, ctx).at("ok") == true);
        auto reply = parse(ctx, message(J::array(), "max_tokens", "private-page-" + std::to_string(i)));
        CHECK(reply.at("truncated") == true && reply["calls"].empty());
        CHECK(reply.value("resumable", false) == (i < 128));
        q["resume"] = true;
    }
    CHECK(run(q, ctx).at("ok") == false);
}

} // namespace

int main() {
    try {
        message_cache();
        availability();
        buffered();
        ordinary();
        streamed_usage();
        streaming();
        aborts();
        replay_guards();
        ordered_stream();
        complete_calls_wait_for_turn();
        bounds_and_terminal();
        std::cout << checks << " synthetic Messages assertions passed\n";
        return 0;
    } catch (const std::runtime_error &e) {
        std::cerr << e.what() << '\n';
    } catch (...) {
        std::cerr << "Messages contract failed with a malformed fixture\n";
    }
    return 1;
}
