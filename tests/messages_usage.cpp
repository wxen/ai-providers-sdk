// SPDX-License-Identifier: MIT
// Standalone public C ABI regression. No HTTP transport, keys, or model calls.
#include "ai_providers.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using J = nlohmann::json;
int passed = 0, failed = 0;

J unpack(char *packet) {
    std::unique_ptr<char, decltype(&aip_free)> owned(packet, aip_free);
    if (!owned) throw std::runtime_error("no decoder result");
    auto result = J::parse(owned.get());
    if (!result.at("ok").get<bool>()) throw std::runtime_error(result.dump());
    return result;
}

void test(const std::string &name, const J &reported, const J &expected) {
    if (reported == expected) {
        ++passed;
    } else {
        ++failed;
        std::cout << name << " saw " << reported.dump() << " expected " << expected.dump() << '\n';
    }
}

J content(bool tool) {
    if (!tool) return {{"type", "text"}, {"text", "合成"}};
    return {{"type", "tool_use"}, {"name", "calculate"}, {"id", "fixture-1"},
            {"input", {{"expression", "2+2"}}}};
}

J buffered(const J &usage, bool tool) {
    J packet{{"type", "message"}, {"role", "assistant"}, {"content", J::array({content(tool)})},
             {"stop_reason", tool ? "tool_use" : "end_turn"}, {"usage", usage}};
    J args{{"provider", "anthropic"}, {"op", "parse"}, {"data", packet}};
    const auto reply = unpack(aip_call(args.dump().c_str()));
    if (!reply.at("done").get<bool>() || reply.at("calls").size() != (tool ? 1u : 0u))
        throw std::runtime_error("incorrect buffered completion");
    return reply.at("usage");
}

J streamed(const J &start, const J &end, bool tool, size_t width) {
    auto block = content(tool);
    auto initial = block;
    if (tool) initial["input"] = J::object();
    auto frames = J::array({
        {{"type", "message_start"}, {"message", {{"usage", start}}}},
        {{"type", "content_block_start"}, {"index", 0}, {"content_block", initial}}
    });
    if (tool) {
        frames.push_back({{"type", "content_block_delta"}, {"index", 0},
                          {"delta", {{"type", "input_json_delta"}, {"partial_json", block.at("input").dump()}}}});
    }
    frames.push_back({{"type", "content_block_stop"}, {"index", 0}});
    frames.push_back({{"type", "message_delta"},
                      {"delta", {{"stop_reason", tool ? "tool_use" : "end_turn"}}}, {"usage", end}});
    frames.push_back({{"type", "message_stop"}});
    std::string wire;
    for (const auto &frame : frames) wire += "data: " + frame.dump() + "\r\n\r\n";
    std::unique_ptr<aip_stream, decltype(&aip_stream_free)> stream(
        aip_stream_new(R"({"provider":"anthropic"})"), aip_stream_free);
    if (!stream) throw std::runtime_error("no stream");
    size_t calls = 0;
    J usage = J::object();
    for (size_t at = 0; at < wire.size(); at += width) {
        const auto n = std::min(width, wire.size() - at);
        const auto batch = unpack(aip_stream_push(stream.get(), wire.data() + at, n, at + n == wire.size()));
        const bool done = batch.at("done").get<bool>();
        if (!done && batch.at("usage").contains("outputTokens")) throw std::runtime_error("provisional output");
        if (at + n == wire.size() && !done) throw std::runtime_error("incomplete stream");
        calls += batch.at("calls").size();
        usage.update(batch.at("usage"));
    }
    if (calls != (tool ? 1u : 0u)) throw std::runtime_error("incorrect tool emission count");
    return usage;
}
}

int main() {
    const auto none = J::object();
    const J ordinary{{"input_tokens", 100}, {"cache_read_input_tokens", 1024},
                     {"cache_creation_input_tokens", 12}, {"output_tokens", 8}};
    const J expected{{"inputTokens", 100}, {"cachedTokens", 1024},
                     {"cacheWriteTokens", 12}, {"outputTokens", 8}};
    const J alias{{"input_tokens_details", {{"cached_tokens", 0}}}, {"prompt_tokens", 1136}};
    const J equal{{"input_tokens_details", {{"cached_tokens", 1024}}}, {"prompt_tokens", 100}};
    const J update{{"output_tokens", 8}};
    J cold = ordinary;
    cold["cache_read_input_tokens"] = 0;
    cold["cache_creation_input_tokens"] = 1036;
    cold["prompt_tokens_details"] = {{"cached_tokens", 1024}};
    J zero = expected;
    zero["cachedTokens"] = 0;
    zero["cacheWriteTokens"] = 1036;
    const J partial{{"cache_creation_input_tokens", 12}};
    const J invalid{{"cache_read_input_tokens", true}, {"cache_creation_input_tokens", -1}};
    for (bool tool : {false, true}) {
        const std::string mode = tool ? "tool" : "text";
        test(mode + " absent", buffered(none, tool), none);
        test(mode + " invalid", buffered(invalid, tool), none);
        test(mode + " partial", buffered(partial, tool), J{{"cacheWriteTokens", 12}});
        test(mode + " cold", buffered(cold, tool), zero);
        test(mode + " alias only", buffered(equal, tool), J{{"inputTokens", 100}, {"cachedTokens", 1024}});
        for (const J &extra : {none, equal, alias, J{{"cached_tokens", 0}}, J{{"prompt_cache_hit_tokens", 0}},
                               J{{"prompt_tokens_details", {{"cached_tokens", 0}}}}}) {
            J mixed = ordinary;
            mixed.update(extra);
            test(mode + " native plus " + extra.dump(), buffered(mixed, tool), expected);
        }
        for (size_t width : {1, 7, 13, 4096}) {
            const auto id = mode + " chunk=" + std::to_string(width);
            J open = ordinary, close = alias;
            open["output_tokens"] = 1;
            close.update(update);
            test(id + " late alias", streamed(open, close, tool, width), expected);
            test(id + " late native", streamed(alias, ordinary, tool, width), expected);
            test(id + " native", streamed(open, update, tool, width), expected);
            test(id + " native correction", streamed(open, cold, tool, width), zero);
            test(id + " absent", streamed(none, none, tool, width), none);
            test(id + " missing output", streamed(open, none, tool, width),
                 J{{"inputTokens", 100}, {"cachedTokens", 1024}, {"cacheWriteTokens", 12}});
            test(id + " decreasing output", streamed(ordinary, J{{"output_tokens", 1}}, tool, width),
                 J{{"inputTokens", 100}, {"cachedTokens", 1024}, {"cacheWriteTokens", 12}});
        }
    }
    std::cout << "Messages usage checks passed " << passed << ", failed " << failed << '\n';
    return failed == 0 ? 0 : 1;
}
