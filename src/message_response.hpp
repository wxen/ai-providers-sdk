// SPDX-License-Identifier: MIT
#pragma once

#include "messages.hpp"

namespace aip::messages {

// One response, irrespective of buffering. Rebuild complete blocks in provider
// order. Keep incomplete fragments out of the assistant message used on resume.
struct Blocks {
    J complete = J::array();
    J active;
    String args, replay, incomplete_text, container, token;
    size_t shown = 0, assistant_bytes = 0;
    int index = -1;
    bool incomplete = false, invalid = false, fallback = false, started = false;

    void metadata(const J &packet, bool terminal = true) {
        const auto &value = get(packet, "container");
        if (!value.is_null()) {
            auto id = str(value, "id");
            if (!aip::token(id, "-_.:", 512))
                invalid = true;
            else
                container = std::move(id);
        }
        if (!terminal) return;
        const auto &details = get(packet, "stop_details");
        if (details.is_null()) return;
        const auto &grant = get(details, "resumption");
        auto reason = str(packet, "stop_reason");
        if (!details.is_object() || (details.contains("type") && get(details, "type") != reason))
            invalid = true;
        if (get(grant, "type") == "available" && get(grant, "token").is_string()) {
            token = str(grant, "token");
            if (token.empty() || token.size() > max_data ||
                std::any_of(token.begin(), token.end(),
                            [](unsigned char c) { return c <= 32 || c >= 127; }))
                invalid = true;
        }
    }

    // Replayed bytes reconstruct the block even when the UI already saw them.
    // Only suppress an exact prefix already emitted by the previous response.
    View display(View delta, bool streamed = false, bool repeated = false) {
        if (!delta.empty() && shown < replay.size()) {
            require(!streamed || repeated, "invalid_replay");
            size_t count = std::min(delta.size(), replay.size() - shown);
            require(delta.substr(0, count) == View(replay).substr(shown, count), "invalid_replay");
            shown += count;
            delta.remove_prefix(count);
        }
        require(!repeated || delta.empty(), "invalid_replay");
        return delta;
    }

    void begin(const J &packet) {
        int next = integer(packet, "index", -1, 0, 1000000);
        require(active.is_null() && next == index + 1 && !incomplete, "invalid_block");
        require(complete.size() < max_blocks, "limit");
        index = next;
        active = get(packet, "content_block");
        require(active.is_object() && !str(active, "type").empty(), "invalid_block");
        if (flag(active, "incomplete") || starts(str(active, "type"), "incomplete_")) invalid = true;
        if (str(active, "type") == "fallback") fallback = true;
        args.clear();
    }

    void check_index(const J &packet) const {
        require(!active.is_null() && integer(packet, "index", -1, 0, 1000000) == index,
                "invalid_block");
    }

    void add(const J &packet) {
        check_index(packet);
        const auto &delta = get(packet, "delta");
        const auto kind = mandatory(delta, "type");
        const auto block = str(active, "type");
        if (kind == "input_json_delta") {
            require(one_of(block, {"tool_use", "server_tool_use", "mcp_tool_use"}), "unexpected_delta");
            append(args, str(delta, "partial_json"), max_arguments);
        } else if (kind == "citations_delta" && block == "text") {
            require(get(delta, "citation").is_object(), "invalid_block");
            active["citations"].push_back(delta.at("citation"));
        } else {
            const char *field = nullptr;
            if (kind == "text_delta" && block == "text") field = "text";
            if (kind == "thinking_delta" && block == "thinking") field = "thinking";
            if (kind == "signature_delta" && block == "thinking") field = "signature";
            if (!field) {
                // An unsupported delta cannot safely be reconstructed for another request.
                invalid = true;
                return;
            }
            auto &value = active[field];
            if (value.is_null()) value = "";
            require(value.is_string(), "invalid_block");
            append(value.get_ref<String &>(), str(delta, field), max_data);
        }
    }

    void end(const J &packet) {
        check_index(packet);
        const auto kind = str(active, "type");
        if (flag(packet, "incomplete")) {
            incomplete = true;
            if (kind == "text") incomplete_text = str(active, "text");
        } else {
            if (!args.empty()) {
                try {
                    auto input = parse_json(args, max_arguments);
                    const auto &initial = get(active, "input");
                    if (!input.is_object() || (!initial.empty() && initial != input)) invalid = true;
                    active["input"] = std::move(input);
                } catch (const Failure &) {
                    // A length stop can close a partial tool block. Never execute it.
                    invalid = true;
                }
            }
            complete.push_back(std::move(active));
        }
        active = nullptr;
        args.clear();
    }

    void append_to(J &messages, bool beta) {
        if (complete.empty()) return;
        if (beta && !messages.empty()) {
            auto &parts = messages.back().at("content");
            require(complete.size() <= max_blocks - parts.size(), "limit");
            for (auto &item : complete)
                parts.push_back(std::move(item));
        } else {
            J item = {{"role", "assistant"}};
            item["content"] = std::move(complete);
            messages.push_back(std::move(item));
        }
    }
};

inline J client_calls(const J &messages) {
    J calls = J::array();
    std::set<String> seen;
    size_t count = 0;
    for (const auto &message : messages) {
        for (const auto &part : message.at("content")) {
            require(++count <= max_blocks, "limit");
            if (str(part, "type") != "tool_use") continue;
            require(calls.size() < max_calls && get(part, "input").is_object(), "invalid_calls");
            const auto id = str(part, "id");
            require(seen.insert(id).second, "duplicate_call");
            calls.push_back(call(id, str(part, "name"), part.at("input")));
        }
    }
    return calls;
}

// Return a conservative byte charge for the assistant sequence and grant.
// Only a context that issued this exact request can receive a resume signal.
inline size_t complete(Blocks &frame, const ContextPtr &ctx, View reason, J &calls, bool &refused,
                       bool &truncated) {
    MessageTurn *turn = ctx ? &ctx->messages : nullptr;
    const bool beta = turn && turn->beta;
    const bool pause = one_of(reason, {"max_tokens", "server_timeout", "pause_turn"});
    refused |= frame.fallback;
    const bool invalid = frame.invalid || !frame.active.is_null() || frame.shown != frame.replay.size();
    truncated |= pause || invalid;
    if (frame.incomplete && (!pause || !beta || reason == "pause_turn")) truncated = true;
    if (!refused && !invalid && (pause || (reason == "tool_use" && !truncated))) {
        const bool grant = beta
                               ? !frame.token.empty() && !(reason == "pause_turn" && frame.incomplete)
                               : reason == "pause_turn" && !frame.incomplete && !frame.complete.empty();
        if (!pause || (turn && grant)) {
            J wire;
            if (turn && !turn->assistant.empty())
                wire = std::move(turn->assistant);
            else
                wire = J::array();
            frame.append_to(wire, beta);
            auto ordered = client_calls(wire);
            if (turn && !frame.container.empty()) turn->container = std::move(frame.container);
            if (pause && (beta || ordered.empty())) {
                const auto bytes = wire.dump().size() + J(frame.token).dump().size() +
                                   frame.incomplete_text.size() + turn->container.size() + 128;
                const RequestStamp marker(beta ? frame.token : wire.back().dump());
                if (turn->requests < max_rounds && bytes <= max_data - ctx->stored &&
                    std::find(turn->prior_tokens.begin(), turn->prior_tokens.end(), marker) ==
                        turn->prior_tokens.end()) {
                    turn->prior_tokens.push_back(marker);
                    turn->assistant = std::move(wire);
                    turn->token = std::move(frame.token);
                    turn->replay = std::move(frame.incomplete_text);
                    turn->expires = Clock::now() + std::chrono::hours(24);
                    turn->phase = Phase::paused;
                    return bytes;
                }
            } else if (!pause && !ordered.empty() && (!turn || turn->requests < max_rounds)) {
                calls = std::move(ordered);
                if (ctx) {
                    if (turn->opted_in) frame.assistant_bytes = wire.dump().size();
                    J state;
                    state["messages"] = std::move(wire);
                    ctx->save(calls, state);
                    turn->result_id = str(calls.front(), "id");
                    turn->result_count = calls.size();
                    turn->phase = Phase::results;
                }
                return 0;
            }
        }
    }
    if (reason == "tool_use" && !refused) truncated = true;
    if (ctx) ctx->close_messages();
    return 0;
}

} // namespace aip::messages
