// SPDX-License-Identifier: MIT
// Offline fixtures only. Never print a provider packet, a text delta or opaque data.
#include "ai_providers.h"

#include <algorithm>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {
using J = nlohmann::json;
using S = std::string;
using Context = std::unique_ptr<aip_context, decltype(&aip_context_free)>;
using Stream = std::unique_ptr<aip_stream, decltype(&aip_stream_free)>;
constexpr auto adapter = "openai-responses";
size_t checks = 0;

void check(bool pass, int line) {
    if (!pass) throw std::runtime_error("Responses check failed at line " + std::to_string(line));
    ++checks;
}
#define CHECK(rule) check((rule), __LINE__)

J read(char *raw) {
    std::unique_ptr<char, decltype(&aip_free)> hold(raw, aip_free);
    CHECK(raw != nullptr);
    return J::parse(raw);
}
J submit(const J &spec, aip_context *ctx = nullptr) {
    const auto value = spec.dump();
    return read(ctx ? aip_context_call(ctx, value.c_str()) : aip_call(value.c_str()));
}
J parse(const J &payload, aip_context *ctx = nullptr) {
    return submit({{"op", "parse"}, {"provider", adapter}, {"data", payload}}, ctx);
}
J ask() {
    return J::parse(R"({
       "op":"request","provider":"openai-responses","model":"gpt-5.4","scope":"test-service",
       "messages":[{"role":"user","content":"Which package is ready?"}],
       "tools":[{"name":"status","description":"Check a package","inputSchema":{"type":"object"}}]
    })");
}
Context exchange_context(const J &spec) {
    Context ctx(aip_context_new(), aip_context_free);
    auto packet = submit(spec, ctx.get());
    CHECK(packet.at("ok") == true);
    CHECK(packet.at("body").at("store") == false);
    CHECK(packet.at("body").at("include") == J::array({"reasoning.encrypted_content"}));
    return ctx;
}
Stream start(aip_context *ctx, bool early) {
    auto settings = J{{"provider", adapter}, {"incrementalTools", early}}.dump();
    Stream s(ctx ? aip_context_stream_new(ctx, settings.c_str()) : aip_stream_new(settings.c_str()),
             aip_stream_free);
    CHECK(s != nullptr);
    return s;
}
J push(Stream &s, const S &data, bool end = false) {
    return read(aip_stream_push(s.get(), data.data(), data.size(), end));
}
S event(const J &p) {
    return "data: " + p.dump() + "\r\n\r\n";
}
J message(const S &text, const S &phase = {}) {
    J item = {{"type", "message"},
              {"role", "assistant"},
              {"status", "completed"},
              {"content", J::array({J{{"type", "output_text"}, {"text", text}}})}};
    if (!phase.empty()) item["phase"] = phase;
    return item;
}
J reasoning(const S &id) {
    return {{"type", "reasoning"},
            {"id", id},
            {"encrypted_content", "opaque-" + id},
            {"summary", J::array({J{{"type", "summary_text"}, {"text", "not-a-visible-part"}}})},
            {"metadata", "unsent-private-value"}};
}
J fn(const S &id, const S &city) {
    return {{"type", "function_call"}, {"id", "wire-" + id},
            {"call_id", id},           {"name", "status"},
            {"status", "completed"},   {"arguments", J{{"city", city}}.dump()}};
}
J output() {
    auto middle = message("途中", "commentary");
    middle["content"].push_back({{"type", "output_text"}, {"text", " / "}});
    return J::array({message("Start. ", "commentary"), reasoning("r1"), fn("z", "台北"), middle,
                     reasoning("r2"), fn("a", "東京"), message("End.", "final_answer")});
}
J response(const J &items) {
    return {{"status", "completed"},
            {"id", "not-for-reuse"},
            {"output", items},
            {"usage", {{"input_tokens", 100}, {"output_tokens", 24}}}};
}
void visible(const J &r) {
    const auto s = r.dump();
    for (const auto *marker :
         {"opaque-", "encrypted_content", "not-a-visible-part", "not-for-reuse", "unsent-private-value",
          "response_items", "wire-", "commentary", "final_answer"})
        CHECK(s.find(marker) == S::npos);
}
void append_results(J &spec, const J &public_reply, bool reverse = false) {
    const auto &calls = public_reply.at("calls");
    spec["messages"].push_back(
        {{"role", "assistant"}, {"content", public_reply.at("text")}, {"calls", calls}});
    for (size_t n = 0; n < calls.size(); ++n) {
        const auto &c = calls[reverse ? calls.size() - n - 1 : n];
        spec["messages"].push_back({{"role", "tool"},
                                    {"tool_call_id", c.at("id")},
                                    {"name", c.at("name")},
                                    {"content", "ready"}});
    }
}
void verify_wire(const J &packet, size_t offset = 1) {
    CHECK(packet.at("ok") == true);
    const auto &body = packet.at("body");
    CHECK(body.at("store") == false);
    CHECK(!body.contains("previous_response_id") && !body.contains("conversation"));
    for (const auto *marker : {"not-a-visible-part", "not-for-reuse", "unsent-private-value", "wire-"})
        CHECK(packet.dump().find(marker) == S::npos);
    const auto &in = body.at("input");
    CHECK(in.at(0).at("role") == "user" && !in.at(0).contains("phase"));
    for (size_t k : {size_t(0), size_t(3), size_t(6)}) {
        const auto &m = in.at(offset + k);
        CHECK(m.at("type") == "message" && m.at("role") == "assistant");
        CHECK(m.at("phase") == ((k == 6) ? "final_answer" : "commentary"));
        CHECK(m.at("content") == ((k == 0) ? "Start. " : (k == 3) ? "途中 / " : "End."));
    }
    for (size_t k : {size_t(1), size_t(4)}) {
        const auto &r = in.at(offset + k);
        CHECK(r.at("type") == "reasoning" && r.at("summary").empty());
        CHECK(r.at("encrypted_content") == ((k == 1) ? "opaque-r1" : "opaque-r2"));
        CHECK(r.size() == 4);
    }
    CHECK(in.at(offset + 2).at("call_id") == "z" && in.at(offset + 5).at("call_id") == "a");
    CHECK(in.at(offset + 2).at("arguments") == fn("z", "台北").at("arguments"));
    CHECK(in.at(offset + 5).at("arguments") == fn("a", "東京").at("arguments"));
    CHECK(in.at(offset + 7).at("type") == "function_call_output");
    CHECK(in.at(offset + 8).at("type") == "function_call_output");
}
void nonstreaming() {
    auto q = ask();
    auto ctx = exchange_context(q);
    const auto original = output();
    auto r = parse(response(original), ctx.get());
    visible(r);
    CHECK(r.at("ok") == true && r.at("done") == true && r.at("text") == "Start. 途中 / End.");
    CHECK(r.at("usage").at("outputTokens") == 24);
    CHECK(r.at("assistantWireBytes").get<size_t>() > r.at("text").get<S>().size());
    CHECK(r.at("calls").size() == 2 && r.at("calls")[0].at("id") == "z");
    append_results(q, r, true);
    auto initial = submit(q);
    CHECK(initial.at("body").dump().find("opaque-") == S::npos);
    CHECK(initial.at("body").dump().find("commentary") == S::npos);
    auto replay = submit(q, ctx.get());
    verify_wire(replay);
    CHECK(replay.at("body").at("input")[8].at("call_id") == "a");
    auto next =
        response(J::array({reasoning("r3"), message("Next. ", "commentary"), fn("three", "Seoul")}));
    r = parse(next, ctx.get());
    visible(r);
    append_results(q, r);
    q.erase("tools");
    auto final = submit(q, ctx.get());
    verify_wire(final);
    const auto &inputs = final.at("body").at("input");
    CHECK(inputs.size() == 14 && inputs[10].at("encrypted_content") == "opaque-r3");
    CHECK(inputs[11].at("phase") == "commentary" && inputs[12].at("call_id") == "three");
    CHECK(inputs[13].at("type") == "function_call_output");
    CHECK(!final.at("body").contains("tools"));
    r = parse(response(J::array({message("Finished.", "final_answer")})), ctx.get());
    CHECK(r.at("text") == "Finished." && r.at("calls").empty());
    visible(r);
    CHECK(!submit(q, ctx.get()).at("ok").get<bool>());
}
void binding() {
    const auto initial = ask();
    auto ctx = exchange_context(initial);
    for (const auto &entry :
         {std::pair{"scope", "moved"}, {"model", "other"}, {"baseURL", "https://other.example/v1"}}) {
        auto wrong = J{{"op", "parse"},
                       {"provider", adapter},
                       {entry.first, entry.second},
                       {"data", response(output())}};
        CHECK(submit(wrong, ctx.get()).at("error") == "context_mismatch");
        auto settings = J{{"provider", adapter}, {entry.first, entry.second}}.dump();
        CHECK(aip_context_stream_new(ctx.get(), settings.c_str()) == nullptr);
    }
    auto q = initial;
    const auto accepted = parse(response(output()), ctx.get());
    append_results(q, accepted);
    CHECK(!parse(response(output()), ctx.get()).at("ok").get<bool>());
    for (int change = 0; change < 11; ++change) {
        auto wrong = q;
        auto &rows = wrong.at("messages");
        switch (change) {
        case 0:
            wrong["scope"] = "other";
            break;
        case 1:
            wrong["provider"] = "openai";
            break;
        case 2:
            wrong["model"] = "changed";
            break;
        case 3:
            wrong["baseURL"] = "https://other.example/v1";
            break;
        case 4:
            wrong["system"] = "unexpected";
            break;
        case 5:
            rows[0]["content"] = "different earlier text";
            break;
        case 6:
            rows[1]["content"] = "edited";
            break;
        case 7:
            rows[1]["calls"][0]["arguments"]["city"] = "different";
            break;
        case 8:
            std::swap(rows[1]["calls"][0], rows[1]["calls"][1]);
            break;
        case 9:
            rows[1]["tool_calls"] = nullptr;
            break;
        case 10:
            rows[1]["calls"][0]["id"] = "new-id";
            rows[2]["tool_call_id"] = "new-id";
            break;
        }
        auto refused = submit(wrong, ctx.get());
        CHECK(refused.at("ok") == false);
        visible(refused);
    }
    verify_wire(submit(q, ctx.get()));
    auto duplicate = parse(response(J::array({fn("a", "Berlin")})), ctx.get());
    CHECK(duplicate.at("error") == "duplicate_call");
    visible(duplicate);
    CHECK(!submit(q, ctx.get()).at("ok").get<bool>());
    for (auto key : {"store", "previous_response_id", "conversation", "include"}) {
        auto invalid = ask();
        invalid["params"][key] = true;
        CHECK(submit(invalid).at("error") == "reserved_param");
    }
}
J packet(const S &signal, int position, const J &item) {
    return {{"type", "response.output_item." + signal}, {"output_index", position}, {"item", item}};
}
J argument(const S &signal, int position, const S &id, const S &payload) {
    return {{"type", "response.function_call_arguments." + signal},
            {"output_index", position},
            {"item_id", "wire-" + id},
            {signal == "done" ? "arguments" : "delta", payload}};
}
J visible_delta(int index, int part, const S &text) {
    return {{"type", "response.output_text.delta"},
            {"output_index", index},
            {"content_index", part},
            {"delta", text}};
}
J completed(const J &snapshot) {
    return {{"type", "response.completed"}, {"response", snapshot}};
}
J pending(J item) {
    item.erase("arguments");
    item.erase("content");
    item.erase("encrypted_content");
    item["status"] = "in_progress";
    return item;
}
void reverse_streams() {
    const auto items = output();
    for (bool early : {false, true})
        for (bool explicit_first : {false, true})
            for (bool bound : {false, true}) {
                auto q = ask();
                auto ctx = bound ? exchange_context(q) : Context(nullptr, aip_context_free);
                auto stream = start(ctx.get(), early);
                S visible_text;
                J calls = J::array();
                auto receive = [&](const S &wire, bool end = false) {
                    auto r = push(stream, wire, end);
                    CHECK(r.at("ok") == true);
                    visible(r);
                    visible_text += r.at("text").get<S>();
                    for (const auto &c : r.at("calls"))
                        calls.push_back(c);
                    return r;
                };
                auto first = receive(
                    event(packet("added", 0, pending(items[0]))) +
                    event(visible_delta(0, 0, "Start. ")) + event(packet("done", 0, items[0])) +
                    event(packet("done", 1, items[1])) + event(packet("added", 2, pending(items[2]))) +
                    event(visible_delta(3, 0, "途中")) + event(packet("done", 3, items[3])) +
                    event(packet("added", 4, pending(items[4]))) +
                    event(packet("added", 5, pending(items[5]))));
                CHECK(first.at("text") == "Start. 途中 / " && first.at("calls").empty());
                const auto a = items[2].at("arguments").get<S>(), b = items[5].at("arguments").get<S>();
                auto partial = event(argument("delta", 5, "a", b));
                const auto cut = partial.find("東") + 1;
                CHECK(receive(partial.substr(0, cut)).at("calls").empty());
                auto second = receive(partial.substr(cut) + event(argument("done", 5, "a", b)));
                CHECK(second.at("calls").size() == size_t(early));
                CHECK(receive(event(packet("done", 5, items[5]))).at("calls").empty());
                CHECK(receive(event(packet("done", 5, items[5]))).at("calls").empty());
                CHECK(receive(event(argument("delta", 2, "z", a))).at("calls").empty());
                if (explicit_first)
                    CHECK(receive(event(packet("done", 2, items[2]))).at("calls").size() ==
                          size_t(early));
                auto terminal = receive(event(completed(response(items))), true);
                CHECK(terminal.at("done") == true && terminal.at("usage").at("outputTokens") == 24);
                CHECK(visible_text == "Start. 途中 / End.");
                CHECK(calls.size() == 2);
                CHECK(calls[0].at("id") == (early ? "a" : "z"));
                CHECK(calls[1].at("id") == (early ? "z" : "a"));
                if (bound) {
                    stream.reset();
                    append_results(q, J{{"text", visible_text}, {"calls", calls}});
                    verify_wire(submit(q, ctx.get()));
                }
            }
}
void interrupted() {
    const auto call = fn("part", "Madrid");
    for (bool early : {false, true}) {
        for (int mode = 0; mode < 7; ++mode) {
            auto q = ask();
            auto ctx = exchange_context(q);
            auto s = start(ctx.get(), early);
            auto init = event(packet("added", 0, pending(call))) +
                        event(argument("delta", 0, "part", call.at("arguments")));
            CHECK(push(s, init).at("calls").empty());
            J terminal = completed(response(J::array({call})));
            switch (mode) {
            case 0:
                terminal["response"]["status"] = "incomplete";
                break;
            case 1:
                terminal["type"] = "response.incomplete";
                break;
            case 2:
                terminal["response"]["output"][0]["status"] = "incomplete";
                break;
            case 3:
                terminal["response"].erase("output");
                break;
            case 4:
                terminal["response"]["output"] = J::array();
                break;
            case 5:
                terminal["response"]["output"].push_back(J::parse(
                    R"({"type":"message","role":"assistant","content":[{"type":"refusal","refusal":"No."}]})"));
                break;
            case 6:
                terminal["response"]["output"][0]["status"] = "in_progress";
                break;
            }
            auto r = push(s, event(terminal), true);
            CHECK(r.at("ok") == true && r.at("calls").empty());
            CHECK(r.value("truncated", false) || r.value("refused", false));
            if (mode == 5) CHECK(r.at("text") == "No.");
            visible(r);
            s.reset();
            CHECK(submit(q, ctx.get()).at("ok") == false);
        }
        auto s = start(nullptr, early);
        const auto nope =
            J{{"type", "response.refusal.delta"}, {"output_index", 0}, {"delta", "Declined"}};
        CHECK(push(s, event(nope)).at("refused") == true);
        CHECK(push(s, event(packet("done", 1, call))).at("calls").empty());
        CHECK(push(s, event(completed({{"status", "completed"}})), true).at("calls").empty());
        s = start(nullptr, early);
        auto active = event(packet("done", 0, call));
        const auto limits =
            event(J{{"type", "response.incomplete"}, {"response", {{"status", "incomplete"}}}});
        // Nothing from the same push may be consumed after a refusal or limit.
        CHECK(push(s, active + limits, true).at("calls").empty());
        s = start(nullptr, early);
        auto early_call = push(s, active);
        CHECK(early_call.at("calls").size() == size_t(early));
        CHECK(push(s, limits, true).at("calls").empty());
    }
    auto bad = call;
    bad["arguments"] = "{}";
    auto s = start(nullptr, true);
    CHECK(push(s, event(packet("done", 0, call)) + event(packet("done", 0, bad))).at("error") ==
          "conflicting_call");
    s = start(nullptr, true);
    CHECK(push(s, event(packet("done", 0, call)) + event(packet("done", 1, call))).at("error") ==
          "duplicate_call");
    s = start(nullptr, false);
    CHECK(push(s,
               event(visible_delta(0, 0, "A")) + event(completed(response(J::array({message("B")})))),
               true)
              .at("error") == "conflicting_content");
    auto q = ask();
    auto ctx = exchange_context(q);
    s = start(ctx.get(), false);
    CHECK(push(s, event(packet("done", 0, call)), true).at("error") == "truncated_stream");
    s.reset();
    CHECK(submit(q, ctx.get()).at("error") == "context_closed");
    ctx = exchange_context(q);
    s = start(ctx.get(), true);
    auto first = push(s, event(packet("done", 0, call)));
    CHECK(first.at("calls").size() == 1);
    s.reset();
    CHECK(submit(q, ctx.get()).at("error") == "context_closed");
    ctx = exchange_context(q);
    CHECK(parse("[DONE]", ctx.get()).at("error") == "truncated_stream");
}
void fallback_items() {
    auto q = ask();
    auto ctx = exchange_context(q);
    auto s = start(ctx.get(), false);
    auto items = output();
    const J opaque = {{"type", "compaction"},
                      {"id", "compaction_test"},
                      {"encrypted_content", "opaque-compact"},
                      {"extra", "unsent-private-value"}};
    items.push_back(opaque);
    S both;
    for (size_t k = items.size(); k > 0; --k) {
        auto r = push(s, event(packet("done", int(k - 1), items[k - 1])));
        CHECK(r.at("ok") == true && r.at("calls").empty());
        both += r.at("text").get<S>();
        visible(r);
    }
    auto last = push(s, event(completed({{"status", "completed"}})), true);
    both += last.at("text").get<S>();
    CHECK(both == "Start. 途中 / End.");
    CHECK(last.at("calls")[0].at("id") == "z");
    s.reset();
    append_results(q, J{{"text", both}, {"calls", last.at("calls")}});
    const auto replay = submit(q, ctx.get());
    const auto &input = replay.at("body").at("input");
    CHECK(input[8].at("type") == "compaction" && input[8].at("encrypted_content") == "opaque-compact");
    CHECK(!input[8].contains("extra"));
    CHECK(input[9].at("type") == "function_call_output");
}
void strict_boundaries() {
    auto q = ask();
    auto initial = exchange_context(q);
    for (auto option : {"store", "previous_response_id", "conversation", "include", "background"}) {
        auto altered = q;
        altered["params"][option] = true;
        CHECK(submit(altered, initial.get()).at("error") == "reserved_param");
    }
    const auto call = fn("trial", "test");
    auto partial = call;
    partial.erase("status");
    auto r = parse({{"output", J::array({partial})}});
    CHECK(r.at("calls").empty() && r.at("truncated") == true);
    for (auto item : {reasoning("state"), J{{"type", "compaction"}}}) {
        auto ctx = exchange_context(q);
        item.erase("encrypted_content");
        r = parse(response(J::array({item, call})), ctx.get());
        CHECK(r.at("ok") == true && r.at("calls").empty() && r.at("truncated") == true);
        visible(r);
        CHECK(submit(q, ctx.get()).at("error") == "context_closed");
    }
    r = parse(response(J::array({message("Wrong", "unrecognized")})));
    CHECK(r.at("error") == "invalid_phase");
    J impersonated = message("Wrong");
    impersonated["role"] = "system";
    CHECK(parse(response(J::array({impersonated}))).at("error") == "invalid_role");
    auto stale = ask();
    stale["messages"].push_back(
        {{"role", "assistant"},
         {"content", ""},
         {"calls", J::array({J{{"id", "trial"}, {"name", "status"}, {"arguments", J::object()}}})}});
    stale["messages"].push_back({{"role", "tool"}, {"tool_call_id", "trial"}, {"content", "prior"}});
    stale["messages"].push_back({{"role", "user"}, {"content", "next"}});
    auto prior = exchange_context(stale);
    r = parse(response(J::array({reasoning("fresh"), call})), prior.get());
    CHECK(r.at("error") == "duplicate_call");
    visible(r);
    // Explicit call completion must survive argument validation but cannot
    // turn into a second action after a later incomplete stream.
    for (bool early : {false, true}) {
        auto ctx = exchange_context(q);
        auto s = start(ctx.get(), early);
        const auto args = call.at("arguments").get<S>();
        auto prefix = event(packet("added", 0, pending(call)));
        auto argument_end = event(argument("done", 0, "trial", args));
        r = push(s, prefix + argument_end);
        CHECK(r.at("calls").size() == size_t(early));
        r = push(s, event(completed({{"status", "completed"}})), true);
        CHECK(r.at("truncated") == true && r.at("calls").empty());
        s.reset();
        CHECK(submit(q, ctx.get()).at("error") == "context_closed");

        s = start(nullptr, early);
        auto not_done = pending(call);
        not_done["status"] = "incomplete";
        r = push(s, event(packet("added", 0, not_done)) + argument_end);
        CHECK(r.at("calls").empty() && r.at("truncated") == true);

        s = start(nullptr, early);
        auto mismatch = argument("done", 0, "different", args);
        CHECK(push(s, prefix + event(mismatch)).at("error") == "conflicting_call");
        s = start(nullptr, early);
        const auto partial_item = packet("added", 0, pending(call));
        CHECK(push(s,
                   event(partial_item) + event(partial_item) +
                       event(argument("delta", 0, "trial", "{\"city\":")) +
                       event(J{{"type", "response.incomplete"},
                               {"response", {{"status", "incomplete"}}}}),
                   true)
                  .at("calls")
                  .empty());
    }
    auto text_only = ask();
    text_only.erase("tools");
    Context ctx(aip_context_new(), aip_context_free);
    CHECK(!submit(text_only, ctx.get()).at("body").contains("include"));
    r = parse(response(J::array({reasoning("r5"), message("visible", "final_answer")})), ctx.get());
    CHECK(r.at("calls").empty() && r.at("text") == "visible");
    visible(r);
    auto self = ask();
    self["messages"][0]["phase"] = "commentary";
    self["messages"][0]["response_items"] = output();
    auto plain = submit(self);
    CHECK(plain.at("body").at("input").size() == 1);
    CHECK(!plain.at("body").at("input")[0].contains("phase"));
    CHECK(plain.dump().find("opaque-") == S::npos);
}
void segmented_content() {
    auto msg = message("First", "commentary");
    msg["content"].push_back({{"type", "output_text"}, {"text", " and second"}});
    auto stream = start(nullptr, false);
    // Content parts arriving out of order must not invert their visible text.
    CHECK(push(stream, event(visible_delta(0, 1, " and second"))).at("text") == "");
    CHECK(push(stream, event(visible_delta(0, 0, "Fir"))).at("text") == "Fir");
    J part = {{"type", "response.content_part.done"},
              {"output_index", 0},
              {"content_index", 0},
              {"part", msg.at("content").at(0)}};
    CHECK(push(stream, event(part)).at("text") == "st and second");
    CHECK(push(stream, event(packet("done", 0, msg))).at("text") == "");
    auto result = push(stream, event(completed(response(J::array({msg})))), true);
    CHECK(result.at("text") == "" && result.at("done") == true);
    stream = start(nullptr, false);
    auto forged = J{{"type", "response.reasoning_text.delta"}, {"delta", "unsent-private-value"}};
    result = push(stream, event(forged) + event(completed(response(J::array({msg})))), true);
    CHECK(result.at("text") == "First and second");
    visible(result);
}
void bounds() {
    auto oversized = J::array();
    for (size_t n = 0; n < 129; ++n)
        oversized.push_back(fn(S("c") + std::to_string(n), "test"));
    CHECK(parse(response(oversized)).at("error") == "limit");
    auto bad = fn("broken", "test");
    bad["arguments"] = "{\"key\":true,\"key\":false}";
    CHECK(parse(response(J::array({bad}))).at("error") == "duplicate_key");
    bad["arguments"] = "[]";
    CHECK(parse(response(J::array({bad}))).at("error") == "invalid_tool_arguments");
    auto huge = J::array();
    for (int n = 0; n < 4097; ++n)
        huge.push_back({{"type", "reasoning"}});
    CHECK(parse(response(huge)).at("error") == "invalid_response");
}

void permutation_contract() {
    const auto items = J::array({fn("z", "Lima"), message("A", "commentary"), fn("b", "Milan"),
                                 message("B", "commentary"), fn("a", "Vienna")});
    for (bool early : {false, true}) {
        std::vector<int> order{0, 2, 4};
        do {
            auto q = ask();
            auto ctx = exchange_context(q);
            auto stream = start(ctx.get(), early);
            auto initial =
                event(packet("added", 0, pending(items[0]))) + event(packet("done", 1, items[1])) +
                event(packet("added", 2, pending(items[2]))) + event(packet("done", 3, items[3])) +
                event(packet("added", 4, pending(items[4])));
            CHECK(push(stream, initial).at("text") == "AB");
            J observed = J::array();
            for (auto index : order) {
                auto result = push(stream, event(packet("done", index, items[index])));
                CHECK(result.at("calls").size() == size_t(early));
                if (early) {
                    CHECK(result.at("calls")[0].at("id") == items[index].at("call_id"));
                    observed.push_back(result.at("calls")[0]);
                }
            }
            auto final = push(stream, event(completed(response(items))), true);
            CHECK(final.at("done") == true && final.at("text") == "");
            if (early)
                CHECK(final.at("calls").empty());
            else {
                observed = final.at("calls");
                for (size_t i = 0; i < 3; ++i)
                    CHECK(observed.at(i).at("id") == items.at(2 * i).at("call_id"));
            }
            stream.reset();
            append_results(q, J{{"text", "AB"}, {"calls", observed}}, true);
            const auto wire = submit(q, ctx.get()).at("body").at("input");
            for (size_t i = 0; i < 3; ++i)
                CHECK(wire.at(2 * i + 1).at("call_id") == items.at(2 * i).at("call_id"));
            CHECK(wire.at(2).at("content") == "A" && wire.at(4).at("content") == "B");
        } while (std::next_permutation(order.begin(), order.end()));
    }
}

void integrity() {
    auto call = fn("a", "Lima");
    auto second = fn("b", "Boston");
    second["id"] = call.at("id");
    CHECK(parse(response(J::array({call, second}))).at("error") == "duplicate_call");
    auto s = start(nullptr, false);
    auto gap =
        push(s, event(packet("done", 3, call)) + event(completed({{"status", "completed"}})), true);
    CHECK(gap.at("calls").empty() && gap.at("truncated") == true);
    auto q = ask();
    auto ctx = exchange_context(q);
    auto unknown = J{{"type", "future_item"}, {"data", "unsent-private-value"}};
    auto result = parse(response(J::array({unknown, call})), ctx.get());
    visible(result);
    CHECK(result.at("calls").empty() && result.at("truncated") == true);
    ctx = exchange_context(q);
    s = start(ctx.get(), false);
    auto missing = push(s,
                        event(visible_delta(0, 0, "A")) + event(packet("done", 1, call)) +
                            event(completed({{"status", "completed"}})),
                        true);
    CHECK(missing.at("truncated") == true && missing.at("calls").empty());
    s.reset();
    ctx = exchange_context(q);
    s = start(ctx.get(), true);
    auto wire = event(packet("added", 0, pending(call))) +
                event(argument("done", 0, "a", call.at("arguments")));
    const auto proposal = push(s, wire);
    CHECK(proposal.at("calls").size() == 1);
    call["arguments"] = R"({ "city": "Lima" })";
    const auto final = push(s, event(completed(response(J::array({call})))), true);
    CHECK(final.at("calls").empty());
    s.reset();
    append_results(q, proposal);
    auto restored = submit(q, ctx.get());
    CHECK(restored.at("body").at("input").at(1).at("arguments") == call.at("arguments"));
}

void model_rejections() {
    const J http{{"ok", true}, {"reason", "http"}};
    const J blocked{{"ok", true}, {"reason", "balance_rejected"}};
    auto check_http = [&](int status, const S &raw, bool match) {
        for (auto name : {"openai", "openai-responses", "deepseek", "anthropic", "google"}) {
            auto result = submit({{"op", "classifyModelRejection"}, {"provider", name},
                                  {"status", status}, {"data", raw}});
            CHECK(result == (match ? blocked : http));
        }
    };
    for (auto [status, label, name] : {std::tuple{403, "code", "insufficient_balance"},
                                       std::tuple{400, "code", "Arrearage"},
                                       std::tuple{402, "type", "insufficient_balance_error"},
                                       std::tuple{429, "code", "credit_balance_exhausted"}}) {
        const J packet{{"error", {{label, name}, {"message", "private-response"}}}};
        const S raw = packet.dump();
        for (int value : {0, 200, 400, 401, 402, 403, 407, 422, 429, 500})
            check_http(value, raw, status == value);
        check_http(status, raw + S(8192 - raw.size(), ' '), true);
        check_http(status, raw + S(8193 - raw.size(), ' '), false);
        check_http(status, raw + S(1, '\0') + "trailing", false);
        check_http(status, raw + raw, false);
        for (auto field : {"choices", "output", "candidates", "role", "content", "input", "data",
                           "models", "messages", "tool_calls", "refusal", "response", "unrelated"}) {
            J mixed = packet;
            mixed[field] = J::array({"model output"});
            check_http(status, mixed.dump(), false);
        }
        J conflict = packet;
        conflict["error"][S(label) == "code" ? "type" : "code"] = "authentication_error";
        check_http(status, conflict.dump(), false);
        J route{{"op", "route"}, {"status", status}, {"failure", "balance_rejected"},
                {"hasNextKey", true}, {"hasNextProvider", true}, {"allowProviderFallback", true}};
        CHECK(submit(route).at("action") == "stop");
        CHECK(parse(packet).at("error") == (status == 429 ? "quota" : "provider_error"));
    }
    check_http(403, R"({"error":{"code":"insufficient_balance","code":"invalid_api_key"}})", false);
    check_http(400, R"({"error":{"code":"arrearage"}})", false);
    check_http(402, R"({"error":{"code":"insufficient_balance_error"}})", false);
    check_http(429, R"({"error":{"message":"credit_balance_exhausted"}})", false);
    check_http(429, R"({"error":{"type":"insufficient_quota","code":"rate_limit_exceeded"}})", false);
    check_http(429, R"({"error":{"code":"insufficient_quota"}})", false);
    check_http(429, R"({"error":{"code":"credit_balance_exhausted","type":"insufficient_quota"}})", true);
    check_http(429, R"({"type":"error","error":{"type":"credit_balance_exhausted"}})", true);
    for (const auto &raw : {"", "not JSON", "{}", "[]", "null", "{", R"({"code":"insufficient_balance"})",
                            R"({"error":"insufficient_balance"})", R"({"error":{"code":["insufficient_balance"]}})"})
        check_http(403, raw, false);
    for (int status : {0, 200, 401, 403, 407, 429, 500}) {
        J route{{"op", "route"}, {"status", status}, {"failure", "balance_rejected"},
                {"hasNextKey", true}, {"hasNextProvider", true}, {"allowProviderFallback", true},
                {"proxyHandshake", true}, {"allowDirectOnProxyAuth", true}};
        CHECK(submit(route).at("action") == "stop");
    }
    CHECK(submit({{"op", "route"}, {"status", 429}, {"hasNextKey", true}}).at("action") == "next_key");
}

void account_errors() {
    const J detail{{"type", "insufficient_quota"},
                   {"code", "credit_balance_exhausted"},
                   {"message", "unsent-private-value"}};
    const J failed{{"object", "response"}, {"status", "failed"}, {"error", detail}};
    const J failure{{"type", "response.failed"}, {"response", failed}};
    const J quota{{"ok", false}, {"error", "quota"}};
    const J generic{{"ok", false}, {"error", "provider_error"}};
    auto expect = [&](const J &wire, const J &error) {
        CHECK(parse(wire) == error);
        CHECK(parse(wire.dump()) == error);
        auto stream = start(nullptr, true);
        CHECK(push(stream, event(wire), true) == error);
        CHECK(push(stream, "", true).at("error") == "stream_closed");
    };
    expect(failure, quota);
    expect(failed, quota);
    expect({{"type", "response"}, {"status", "failed"}, {"error", detail}}, quota);
    expect({{"error", {{"type", "insufficient_quota"}}}}, quota);
    expect({{"error", {{"code", "insufficient_quota"}}}}, quota);
    expect({{"type", "error"}, {"code", "credit_balance_exhausted"}}, quota);
    expect({{"type", "error"}, {"error", {{"code", "credit_balance_exhausted"}}}}, quota);
    expect({{"type", "response.failed"}, {"error", detail}}, quota);
    for (auto code : {"rate_limit_exceeded", "rate_limit", "not_insufficient_quota", "INSUFFICIENT_QUOTA"}) {
        J other{{"code", code}, {"message", "insufficient_quota credit_balance_exhausted"}};
        expect({{"error", other}}, generic);
        expect({{"type", "response.failed"}, {"response", {{"error", other}}}}, generic);
    }
    expect({{"error", "insufficient_quota"}}, generic);
    expect({{"error", {{"type", 123}, {"code", J::array({"insufficient_quota"})}}}}, generic);
    expect({{"type", "response.cancelled"}, {"response", failed}}, generic);
    expect({{"type", "response.cancelled"}, {"error", detail}}, generic);
    expect({{"status", "cancelled"}, {"error", detail}}, generic);
    expect({{"type", "response.failed"}, {"response", {{"status", "cancelled"}, {"error", detail}}}}, generic);
    expect({{"status", "completed"}, {"error", detail}}, generic);
    expect({{"type", "error"}, {"code", "invalid_api_key"}, {"error", detail}}, generic);
    expect({{"object", "chat.completion"}, {"error", detail}}, generic);
    expect({{"message", {{"role", "assistant"}, {"content", "reply"}}}, {"error", detail}}, generic);
    expect({{"error", {{"type", "insufficient_quota"}, {"code", "invalid_api_key"}}}}, generic);
    expect({{"error", {{"code", "credit_balance_exhausted"}, {"type", "rate_limit_error"}}}}, generic);
    for (auto field : {"output", "choices", "candidates", "role", "content", "input", "data", "models"}) {
        J mixed{{"error", detail}, {field, J::array({"output"})}};
        expect(mixed, generic);
        expect({{"type", "response.failed"}, {"response", mixed}}, generic);
    }
    expect({{"status", "failed"}, {"error", detail}, {"output", J::array()}}, quota);
    expect({{"type", "response.output_text.delta"}, {"error", detail}}, generic);

    // Only provider failure envelopes qualify. A model can quote an entire error packet.
    const auto text = failure.dump();
    auto good = response(J::array({message(text)}));
    good["metadata"] = failure;
    CHECK(parse(good).at("text") == text);
    auto output_stream = start(nullptr, false);
    CHECK(push(output_stream, event(completed(good)), true).at("text") == text);
    CHECK(submit({{"op", "parseModels"}, {"provider", adapter}, {"data", failed}}) == generic);
    for (auto other : {"openai", "anthropic", "deepseek", "google"}) {
        CHECK(submit({{"op", "parse"}, {"provider", other}, {"data", failed}}) == generic);
        Stream stream(aip_stream_new(J{{"provider", other}}.dump().c_str()), aip_stream_free);
        CHECK(stream && push(stream, event(failed), true) == generic);
    }

    // The HTTP status can be 200. The terminal event still closes the context,
    // including when the SSE event name supplies the type across split reads.
    auto q = ask();
    auto ctx = exchange_context(q);
    CHECK(parse(failure, ctx.get()) == quota);
    CHECK(submit(q, ctx.get()).at("error") == "context_closed");
    ctx = exchange_context(q);
    auto stream = start(ctx.get(), true);
    const auto frames = event({{"type", "response.created"}}) +
                        event({{"type", "response.in_progress"}}) +
                        event(packet("added", 0, reasoning("pending"))) +
                        "event: response.failed\ndata: " + J{{"response", failed}}.dump() + "\n\n";
    for (size_t i = 0; i < frames.size(); ++i) {
        auto result = push(stream, frames.substr(i, 1));
        if (i + 1 == frames.size()) CHECK(result == quota);
        else CHECK(result.at("ok") == true && result.at("calls").empty());
    }
    stream.reset();
    CHECK(submit(q, ctx.get()).at("error") == "context_closed");
    J route{{"op", "route"}, {"status", 200}, {"failure", quota.at("error")}};
    CHECK(submit(route).at("action") == "stop");
    route["hasNextKey"] = true;
    CHECK(submit(route).at("action") == "next_key");
    route["toolStarted"] = true;
    CHECK(submit(route).at("action") == "stop");
}

void usage_breakdown_and_prefix() {
    auto payload = response(J::array({message("Ready.")}));
    auto details = J::parse(R"({"cached_tokens":22,"cache_write_tokens":44,"cache_write_tokens_details":{"ttl_30m_tokens":41,"ttl_12h_tokens":3}})");
    payload["usage"]["input_tokens_details"] = details;
    const auto usage = parse(payload).at("usage");
    CHECK(usage.at("inputTokens") == 100 && usage.at("cachedTokens") == 22);
    CHECK(usage.value("cacheWriteTokens", -1) == 44);
    CHECK(usage.at("cacheWrite30mTokens") == 41 && usage.at("cacheWrite12hTokens") == 3);
    CHECK(usage.at("uncachedInputTokens") == 34 && !usage.contains("cacheMissTokens"));
    auto stream = start(nullptr, false);
    auto bytes = event(completed(payload));
    for (size_t i = 0; i < bytes.size(); ++i) {
        auto result = push(stream, bytes.substr(i, 1), i + 1 == bytes.size());
        CHECK(result.at("ok") == true);
        if (i + 1 == bytes.size()) CHECK(result.at("usage") == usage);
    }
    auto meter = [&](const J &d) {
        payload["usage"]["input_tokens_details"] = d;
        return parse(payload).at("usage");
    };
    for (auto invalid : {J(true), J(-1), J(2.5), J(nullptr), J("44"), J(UINT64_MAX), J(79)}) {
        auto bad = details;
        bad["cache_write_tokens"] = invalid;
        auto value = meter(bad);
        CHECK(!value.contains("cacheWriteTokens") && !value.contains("uncachedInputTokens"));
        CHECK(!value.contains("cacheWrite30mTokens") && !value.contains("cacheWrite12hTokens"));
    }
    auto mismatch = details;
    mismatch["cache_write_tokens_details"]["ttl_30m_tokens"] = 42;
    auto count = meter(mismatch);
    CHECK(count.at("cacheWriteTokens") == 44 && count.at("uncachedInputTokens") == 34);
    CHECK(!count.contains("cacheWrite30mTokens") && !count.contains("cacheWrite12hTokens"));
    auto old = meter({{"cached_tokens", 21}});
    CHECK(!old.contains("cacheWriteTokens") && !old.contains("uncachedInputTokens"));
    auto missing = meter({{"cache_write_tokens", 7}});
    CHECK(missing.at("cacheWriteTokens") == 7 && !missing.contains("uncachedInputTokens"));
    auto zeros = meter({{"cached_tokens", 0}, {"cache_write_tokens", 0}});
    CHECK(zeros.at("uncachedInputTokens") == 100 && zeros.at("cacheWriteTokens") == 0);
    auto badread = meter({{"cached_tokens", 101}, {"cache_write_tokens", 4}});
    CHECK(!badread.contains("cachedTokens") && !badread.contains("uncachedInputTokens"));

    auto spec = ask();
    spec["model"] = "gpt-6.3-astra";
    spec["system"] = "Preserve the route.";
    const auto ordinary = submit(spec).at("body");
    CHECK(ordinary.at("instructions") == spec.at("system"));
    spec["developerPrefix"] = true;
    auto first = submit(spec).at("body");
    CHECK(!first.contains("instructions") && first.at("input").size() == 2);
    CHECK(first.at("input")[0].at("role") == "developer");
    CHECK(first.at("input")[0].at("content")[0].at("type") == "input_text");
    CHECK(first.at("input")[0].at("content")[0].at("text") == spec.at("system"));
    CHECK(first.at("input")[1] == ordinary.at("input")[0] && first.at("tools") == ordinary.at("tools"));
    CHECK(!first.at("store").get<bool>() && !first.contains("prompt_cache_options"));
    for (auto model : {"gpt-6.2-astra", "gpt-6.2-sol", "gpt-6.3-astra-2026-12-01"}) {
        auto x = spec;
        x["model"] = model;
        CHECK(submit(x).at("body").at("input")[0].at("role") == "developer");
    }
    for (auto model : {"gpt-5.4", "gpt-6.1-terra", "gpt-6.3-astra-custom"}) {
        auto x = spec;
        x["model"] = model;
        CHECK(submit(x).at("body").at("instructions") == spec.at("system"));
    }
    auto other = spec;
    other["baseURL"] = "https://gateway.example/v1";
    CHECK(submit(other).at("body").at("instructions") == spec.at("system"));
    auto empty = spec;
    empty.erase("system");
    CHECK(submit(empty).at("body").at("input").size() == 1);
    auto ctx = exchange_context(spec);
    auto reply = parse(response(output()), ctx.get());
    append_results(spec, reply);
    auto changed = spec;
    changed["developerPrefix"] = false;
    CHECK(!submit(changed, ctx.get()).at("ok").get<bool>());
    auto next = submit(spec, ctx.get());
    CHECK(next.at("ok") == true);
    CHECK(next.at("body").at("input")[0] == first.at("input")[0]);
    next["body"]["input"].erase(0);
    verify_wire(next);
}

void byte_boundaries() {
    const auto first = message("🚂 / 京都", "commentary"), last = message(" done", "final_answer");
    const auto call = fn("one", "São Paulo");
    auto transcript = event(visible_delta(0, 0, "🚂")) + event(packet("done", 0, first)) +
                      event(packet("done", 1, call)) +
                      event(completed(response(J::array({first, call, last}))));
    for (size_t off = 0; off <= transcript.size(); ++off) {
        auto stream = start(nullptr, false);
        auto a = push(stream, transcript.substr(0, off));
        auto b = push(stream, transcript.substr(off), true);
        CHECK(a.at("ok") == true && b.at("ok") == true);
        CHECK(a.at("calls").size() + b.at("calls").size() == 1);
        CHECK(a.at("text").get<S>() + b.at("text").get<S>() == "🚂 / 京都 done");
    }
}
} // namespace

int main() {
    try {
        nonstreaming();
        binding();
        reverse_streams();
        interrupted();
        fallback_items();
        strict_boundaries();
        segmented_content();
        bounds();
        permutation_contract();
        integrity();
        account_errors();
        model_rejections();
        usage_breakdown_and_prefix();
        byte_boundaries();
        std::cout << "Responses history checks passed: " << checks << '\n';
        return 0;
    } catch (const std::runtime_error &e) {
        std::cerr << e.what() << '\n';
    } catch (...) {
        std::cerr << "Responses history unexpected exception\n";
    }
    return 1;
}
