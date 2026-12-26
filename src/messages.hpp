// SPDX-License-Identifier: MIT
#pragma once

#include "common.hpp"

namespace aip {
namespace messages {

using Phase = MessageTurn::Phase;
using Clock = std::chrono::steady_clock;
constexpr size_t max_blocks = 4096;
constexpr auto beta_header = "resumption-2026-10-08";

inline bool supports(View model, bool direct, const J &body, const J &tools) {
    if (!direct ||
        !one_of(model, {"claude-opus-4-8", "claude-opus-5", "claude-opus-5-5", "claude-opus-5-6",
                        "claude-sonnet-5", "claude-sonnet-5-5", "claude-sonnet-5-6", "claude-haiku-5-5",
                        "claude-fable-5", "claude-fable-5-1", "claude-fable-5-2", "claude-mythos-5",
                        "claude-mythos-5-1", "claude-mythos-5-2"}))
        return false;
    // These modes can lack an incomplete-block token or require their own
    // continuation protocol. Do not silently opt the host into one of them.
    for (auto key : {"thread", "fallbacks", "stop_sequences", "server_timeout_minutes", "mcp_servers",
                     "context_management"})
        if (body.contains(key)) return false;
    if (get(body, "output_config").contains("format")) return false;
    for (const auto &tool : tools)
        if (get(tool, "strict") == true || get(get(tool, "function"), "strict") == true) return false;
    return true;
}

inline RequestStamp settings(const J &o) {
    J parameters = J::object();
    for (const auto &[key, value] : o.items()) {
        if (!one_of(key, {"apiKey", "messages", "resume", "maxTokens"})) parameters[key] = value;
    }
    return RequestStamp(parameters.dump());
}

inline void check_binding(const MessageTurn &turn, const J &o, bool resume, bool beta) {
    require(turn.phase != Phase::closed, "context_closed");
    require(turn.requests < max_rounds, "limit");
    require(resume == (turn.phase == Phase::paused), "invalid_resume");
    require(turn.phase != Phase::awaiting, "context_busy");
    if (turn.phase == Phase::initial) return;
    require(turn.beta == beta && turn.root == str(o, "baseURL") &&
                turn.credential == RequestStamp(str(o, "apiKey")),
            "context_mismatch");
    if (resume || beta || turn.resumed) require(settings(o) == turn.options, "context_mismatch");
    const auto &input = get(o, "messages");
    const auto prior = turn.history.size();
    const auto extra = turn.phase == Phase::results ? turn.result_count + 1 : 0;
    require(input.size() == prior + extra, "context_mismatch");
    for (size_t i = 0; i < prior; ++i)
        require(turn.history[i] == RequestStamp(input[i].dump()), "context_mismatch");
    if (extra) {
        const auto calls = normalized_calls(input[prior]);
        require(str(input[prior], "role") == "assistant" && calls.size() == turn.result_count &&
                    str(calls.at(0), "id") == turn.result_id,
                "context_mismatch");
        for (size_t i = prior + 1; i < input.size(); ++i)
            require(str(input[i], "role") == "tool", "context_mismatch");
    }
    if (resume && beta) require(!turn.token.empty() && Clock::now() < turn.expires, "invalid_resume");
}

// Called only after Conversation has validated every prior call and tool result.
// No token, container, or accumulated assistant blocks enter a normalized reply.
inline void prepare(const ContextPtr &ctx, const J &o, J &packet, bool supported) {
    auto &body = packet.at("body");
    require(!body.contains("resumption"), "reserved_param");
    const bool resume = flag(o, "resume");
    const bool beta = flag(o, "resumable") && supported;
    packet["resumptionSupported"] = supported;
    if (beta) {
        packet["headers"]["anthropic-beta"] = beta_header;
        body["resumption"] = {{"type", "enabled"}};
        body["server_timeout_minutes"] = 15;
    }
    if (!ctx) {
        require(!resume, "invalid_resume");
        return;
    }
    auto &turn = ctx->messages;
    check_binding(turn, o, resume, beta);
    if (resume) {
        for (const auto &message : turn.assistant)
            body.at("messages").push_back(message);
        if (beta) body["resumption"]["token"] = turn.token;
    }
    if (!turn.container.empty()) body["container"] = turn.container;
    if (resume || beta || turn.resumed) require(body.dump().size() <= max_input, "limit");
    if (!resume) {
        turn.history.clear();
        for (const auto &entry : o.at("messages"))
            turn.history.emplace_back(entry.dump());
        turn.options = settings(o);
        turn.credential = RequestStamp(str(o, "apiKey"));
        turn.root = str(o, "baseURL");
        turn.beta = beta;
    }
    ++turn.requests;
    turn.phase = Phase::awaiting;
    turn.resumed = turn.resumed || resume;
    turn.opted_in = turn.opted_in || flag(o, "resumable");
    turn.token.clear(); // a single outbound packet consumes the current grant
}

inline void restore(J &items, const J &wire, const J &visible) {
    String whole;
    for (const auto &message : wire)
        for (const auto &block : message.at("content"))
            if (str(block, "type") == "text") append(whole, str(block, "text"), max_data);
    require((visible.is_null() && whole.empty()) ||
                (visible.is_string() && whole == visible.get_ref<const String &>()),
            "context_mismatch");
    for (const auto &message : wire)
        items.push_back(message);
}

} // namespace messages
} // namespace aip
