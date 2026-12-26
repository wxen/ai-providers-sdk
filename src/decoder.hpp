// SPDX-License-Identifier: MIT
#pragma once

#include "common.hpp"
#include "message_response.hpp"
#include <atomic>

namespace aip {
inline J normalized_result() {
    return {{"ok", true}, {"text", ""}, {"calls", J::array()}, {"done", false}, {"usage", J::object()}};
}
inline void usage_from(const J &source, J &target) {
    for (auto [source_key, target_key] : {std::pair{"input_tokens", "inputTokens"},
                                          {"prompt_tokens", "inputTokens"},
                                          {"promptTokenCount", "inputTokens"},
                                          {"completion_tokens", "outputTokens"},
                                          {"output_tokens", "outputTokens"},
                                          {"candidatesTokenCount", "outputTokens"},
                                          {"total_tokens", "totalTokens"},
                                          {"totalTokenCount", "totalTokens"},
                                          {"cachedContentTokenCount", "cachedTokens"},
                                          {"cache_read_input_tokens", "cachedTokens"},
                                          {"cache_creation_input_tokens", "cacheWriteTokens"},
                                          {"prompt_cache_hit_tokens", "cachedTokens"},
                                          {"thoughtsTokenCount", "reasoningTokens"},
                                          {"reasoning_tokens", "reasoningTokens"},
                                          {"cached_tokens", "cachedTokens"}}) {
        const auto &v = get(source, source_key);
        if (v.is_number_integer() && v >= 0) target[target_key] = v;
    }
}
inline void record_usage(const J &source, J &target) {
    usage_from(source, target);
    for (auto nested : {"input_tokens_details", "output_tokens_details", "prompt_tokens_details",
                        "completion_tokens_details"})
        usage_from(get(source, nested), target);
    // An explicit provider split supersedes a generic compatibility alias in the same frame.
    // Missing values remain missing. In particular, a cache write is not a cache miss.
    for (auto [key, normalized] : {std::pair{"prompt_cache_hit_tokens", "cachedTokens"},
                                   {"prompt_cache_miss_tokens", "cacheMissTokens"}}) {
        const auto &value = get(source, key);
        if (value.is_number_integer() && value >= 0) target[normalized] = value;
    }
}
inline String local_id() {
    static std::atomic<uint64_t> next{1};
    return "aip_generated_" + std::to_string(next.fetch_add(1, std::memory_order_relaxed));
}
struct Pending {
    String id, name, args;
    bool complete = false;
};

// One decoder per response. Explicit completion signals delimit calls.
// There is no speculative JSON parsing in the argument-delta hot path.
class Decoder {
    Provider p;
    bool early;
    ContextPtr context;
    std::map<int, Pending> pending;
    std::set<String> ids;
    J calls = J::array();
    J state = J::object();
    J usage = J::object();
    std::unique_ptr<messages::Blocks> message_frame;
    size_t continuation_bytes = 0;
    J out = normalized_result();
    String chunk, stop;
    // Wait for at most a short ambiguous prefix. Never interpret unstructured
    // provider control markup as an executable tool call or a visible answer.
    bool inspecting_prefix = true;
    size_t leading = 0;
    bool done = false, refused = false, truncated = false, any_text = false, sealed = false;
    size_t charged = 0;

    void charge(size_t n) {
        require(n <= max_data && charged <= max_data - n, "limit");
        charged += n;
    }
    void text(const String &s) {
        append(chunk, s, max_input);
        any_text = any_text || !s.empty();
        if (inspecting_prefix && p == Provider::DeepSeek) {
            while (leading < chunk.size() && leading < 128 &&
                   (chunk[leading] == ' ' || chunk[leading] == '\n' || chunk[leading] == '\t' ||
                    chunk[leading] == '\r'))
                ++leading;
            const View value = View(chunk).substr(leading);
            bool partial = false;
            for (View marker : {"<｜｜DSML｜｜ calls>", "<｜DSML｜function_calls>", "<｜DSML｜calls>",
                                "<||DSML|| calls>", "<|DSML|function_calls>", "<|DSML|calls>"}) {
                require(!starts(value, marker), "unparsed_tool_markup");
                partial = partial || starts(marker, value);
            }
            inspecting_prefix = leading < 128 && partial;
        }
    }
    void emit(const J &c, bool may_send) {
        require(calls.size() < max_calls, "limit");
        require(ids.insert(str(c, "id")).second, "duplicate_call");
        calls.push_back(c);
        if (early && may_send) out["calls"].push_back(c);
    }
    Pending &slot(int index) {
        require(index >= 0 && (pending.count(index) || pending.size() < max_calls), "limit");
        return pending[index];
    }
    void identify(Pending &part, String id, String name) {
        if (!id.empty()) {
            valid_id(id);
            require(part.id.empty() || part.id == id, "conflicting_call");
            part.id = std::move(id);
        }
        if (!name.empty()) {
            require(token(name, "-_.:", 128), "invalid_tool_name");
            require(part.name.empty() || part.name == name, "conflicting_call");
            part.name = std::move(name);
        }
    }
    void add_args(Pending &part, const String &s) {
        require(!part.complete, "conflicting_call");
        charge(s.size());
        append(part.args, s, max_arguments);
    }
    void complete(Pending &part, const String &all = {}, bool may_send = true) {
        if (!all.empty()) {
            if (part.args.empty())
                add_args(part, all);
            else if (all != part.args)
                require(args_object(part.args) == args_object(all), "conflicting_call");
        }
        if (part.complete) return;
        auto c = call(part.id, part.name, part.args);
        emit(c, may_send);
        part.complete = true;
    }
    void finish(String reason, bool allow_calls = true) {
        if (done) return;
        stop = std::move(reason);
        if (!refused && !truncated && allow_calls) {
            for (auto &[index, part] : pending)
                if (!part.complete) complete(part, {}, p != Provider::Messages);
            if (context) context->save(calls, state);
            if (!early || p == Provider::Messages) out["calls"] = calls;
        } else {
            out["calls"] = J::array();
        }
        done = true;
    }
    void reject_or_limit(const String &reason) {
        if (one_of(reason, {"refusal", "content_filter", "SAFETY", "RECITATION", "BLOCKLIST",
                            "PROHIBITED_CONTENT", "SPII", "IMAGE_SAFETY", "IMAGE_PROHIBITED_CONTENT"}))
            refused = true;
        if (one_of(reason, {"length", "max_tokens", "model_context_window_exceeded", "MAX_TOKENS",
                            "incomplete"}))
            truncated = true;
    }

    void chat(const J &j) {
        record_usage(get(j, "usage"), usage);
        const auto &choices = get(j, "choices");
        require(choices.is_array(), "invalid_response");
        if (choices.empty()) return;
        const auto &choice = choices.at(0);
        if (integer(choice, "index", 0, 0, 1000000) != 0) return;
        const bool full = choice.contains("message");
        const auto &part = full ? get(choice, "message") : get(choice, "delta");
        require(part.is_object() || !str(choice, "finish_reason").empty(), "invalid_response");
        text(str(part, "content"));
        auto refusal = str(part, "refusal");
        if (!refusal.empty()) {
            refused = true;
            text(refusal);
        }
        if (context && p == Provider::DeepSeek && get(part, "reasoning_content").is_string()) {
            if (!state.contains("reasoning_content")) state["reasoning_content"] = "";
            const auto &s = part.at("reasoning_content").get_ref<const String &>();
            charge(s.size());
            append(state["reasoning_content"].get_ref<String &>(), s, max_data);
        }
        const auto &list = get(part, "tool_calls");
        if (!list.is_null()) {
            require(list.is_array() && list.size() <= max_calls, "invalid_calls");
            int ordinal = 0;
            for (const auto &c : list) {
                auto &target = slot(integer(c, "index", ordinal++, 0, 1000000));
                const auto &fn = get(c, "function");
                identify(target, str(c, "id"), str(fn, "name"));
                if (const auto &a = get(fn, "arguments"); !a.is_null())
                    add_args(target, a.is_object() ? a.dump() : str(fn, "arguments"));
            }
        }
        auto reason = str(choice, "finish_reason");
        if (!reason.empty() || full) {
            reject_or_limit(reason);
            if (reason.empty()) reason = pending.empty() ? "stop" : "tool_calls";
            finish(reason, reason == "tool_calls" || pending.empty());
        }
    }
    void finish_messages() {
        require(!stop.empty(), "truncated_stream");
        if (!one_of(stop, {"end_turn", "stop_sequence", "tool_use", "max_tokens", "pause_turn",
                           "server_timeout", "model_context_window_exceeded", "refusal", "content_filter",
                           "length", "incomplete", "stop"})) {
            stop = "unsupported_stop";
            message_frame->invalid = true;
        }
        reject_or_limit(stop);
        continuation_bytes = messages::complete(*message_frame, context, stop, calls, refused, truncated);
        if (!truncated && !refused && stop == "tool_use") out["calls"] = calls;
        done = true;
    }

    void messages(const J &j) {
        const auto type = str(j, "type");
        auto &frame = *message_frame;
        auto show = [&](View part, bool streamed = false, bool replayed = false) {
            auto visible = frame.display(part, streamed, replayed);
            if (!visible.empty()) text(String(visible));
        };
        if (type == "message" || (type.empty() && j.contains("content"))) {
            require(!frame.started && frame.index < 0, "invalid_response");
            const auto &content = get(j, "content");
            require(content.is_array() && content.size() <= messages::max_blocks, "invalid_response");
            charge(content.dump().size());
            for (const auto &block : content) {
                auto kind = mandatory(block, "type");
                if (flag(block, "incomplete") || starts(kind, "incomplete_")) frame.invalid = true;
                if (kind == "text") show(str(block, "text"));
                if (kind == "fallback") frame.fallback = true;
            }
            frame.complete = content;
            const auto &partial = get(j, "incomplete_content");
            if (!partial.is_null()) {
                require(partial.is_array() && partial.size() <= 1, "invalid_response");
                if (!partial.empty()) {
                    frame.incomplete = true;
                    if (str(partial.front(), "type") == "incomplete_text") {
                        frame.incomplete_text = str(partial.front(), "text");
                        charge(frame.incomplete_text.size());
                        show(frame.incomplete_text);
                    }
                }
            }
            stop = str(j, "stop_reason");
            frame.metadata(j);
            record_usage(get(j, "usage"), usage);
            finish_messages();
        } else if (type == "message_start") {
            require(!frame.started && frame.index < 0, "invalid_response");
            frame.started = true;
            frame.metadata(get(j, "message"), false);
            record_usage(get(get(j, "message"), "usage"), usage);
        } else if (type == "content_block_start") {
            require(stop.empty(), "after_finish");
            charge(get(j, "content_block").dump().size());
            frame.begin(j);
            if (str(frame.active, "type") == "text") show(str(frame.active, "text"), true);
        } else if (type == "content_block_delta") {
            require(stop.empty(), "after_finish");
            const auto &delta = get(j, "delta");
            charge(delta.dump().size());
            frame.add(j);
            if (str(delta, "type") == "text_delta" && str(frame.active, "type") == "text")
                show(str(delta, "text"), true, flag(j, "replayed"));
        } else if (type == "content_block_stop") {
            require(stop.empty(), "after_finish");
            frame.end(j);
        } else if (type == "message_delta") {
            const auto &delta = get(j, "delta");
            auto reason = str(delta, "stop_reason");
            frame.metadata(j, false);
            frame.metadata(delta, !reason.empty());
            if (!reason.empty()) {
                require(stop.empty(), "after_finish");
                stop = reason;
            }
            record_usage(get(j, "usage"), usage);
        } else if (type == "message_stop") {
            finish_messages();
        } else
            require(!type.empty(), "invalid_response");
    }

    void reasoning_item(const J &item) {
        if (!context || !get(item, "encrypted_content").is_string()) return;
        J r = {{"type", "reasoning"},
               {"encrypted_content", item.at("encrypted_content")},
               {"summary", J::array()}};
        copy_key(item, r, "id");
        charge(r.at("encrypted_content").get_ref<const String &>().size());
        state["reasoning"].push_back(std::move(r));
    }
    void responses_snapshot(const J &response) {
        require(response.is_object(), "invalid_response");
        auto status = str(response, "status", "completed");
        if (status == "failed" || status == "cancelled") throw Failure{"provider_error"};
        if (status == "incomplete") {
            auto reason = str(get(response, "incomplete_details"), "reason");
            reject_or_limit(reason);
            if (!refused) truncated = true;
        }
        const bool need_text = !any_text;
        int index = 0;
        const auto &items = get(response, "output");
        if (!items.is_null()) {
            require(items.is_array(), "invalid_response");
            // The completed snapshot is authoritative for continuity items.
            if (context) state.erase("reasoning");
            for (const auto &item : items) {
                auto kind = str(item, "type");
                if (kind == "message") {
                    for (const auto &part : get(item, "content")) {
                        if (str(part, "type") == "output_text" && need_text) text(str(part, "text"));
                        if (str(part, "type") == "refusal") {
                            refused = true;
                            if (need_text) text(str(part, "refusal"));
                        }
                    }
                } else if (kind == "function_call" && !truncated && !refused) {
                    auto &target = slot(index);
                    identify(target, str(item, "call_id"), str(item, "name"));
                    complete(target, str(item, "arguments"));
                } else if (kind == "reasoning")
                    reasoning_item(item);
                ++index;
            }
        }
        if (!any_text && response.contains("output_text")) text(str(response, "output_text"));
        record_usage(get(response, "usage"), usage);
        if (status == "in_progress" || status == "queued") return;
        require(status == "completed" || status == "incomplete", "invalid_response");
        finish(status);
    }
    void responses(const J &j) {
        auto type = str(j, "type");
        if (type == "response.completed" || type == "response.incomplete") {
            if (type == "response.incomplete") truncated = true;
            responses_snapshot(get(j, "response"));
        } else if (type == "response.failed" || type == "response.cancelled")
            throw Failure{"provider_error"};
        else if (type == "response.output_text.delta")
            text(str(j, "delta"));
        else if (type == "response.refusal.delta") {
            refused = true;
            text(str(j, "delta"));
        } else if (type == "response.output_item.added" || type == "response.output_item.done") {
            auto &item = get(j, "item");
            auto kind = str(item, "type");
            if (kind == "function_call") {
                auto &part = slot(integer(j, "output_index", 0, 0, 1000000));
                identify(part, str(item, "call_id"), str(item, "name"));
                if (type == "response.output_item.done")
                    complete(part, str(item, "arguments"));
                else
                    add_args(part, str(item, "arguments"));
            }
        } else if (type == "response.function_call_arguments.delta" ||
                   type == "response.function_call_arguments.done") {
            auto &part = slot(integer(j, "output_index", 0, 0, 1000000));
            identify(part, str(j, "call_id"), str(j, "name"));
            if (type == "response.function_call_arguments.delta")
                add_args(part, str(j, "delta"));
            else
                complete(part, str(j, "arguments"));
        } else if (j.contains("output") || j.contains("output_text") || j.contains("status"))
            responses_snapshot(j);
        else
            require(starts(type, "response."), "invalid_response");
    }

    void gemini(const J &j) {
        record_usage(get(j, "usageMetadata"), usage);
        if (!str(get(j, "promptFeedback"), "blockReason").empty()) {
            refused = true;
            finish("blocked", false);
            return;
        }
        auto &candidates = get(j, "candidates");
        if (candidates.empty()) {
            require(j.contains("usageMetadata"), "invalid_response");
            return;
        }
        require(candidates.is_array(), "invalid_response");
        auto &candidate = candidates.at(0);
        auto reason = str(candidate, "finishReason");
        if (!reason.empty()) {
            reject_or_limit(reason);
            require(reason == "STOP" || refused || truncated, "invalid_finish_reason");
        }
        for (auto &part : get(get(candidate, "content"), "parts")) {
            if (flag(part, "thought")) continue;
            text(str(part, "text"));
            if (part.contains("functionCall") && !refused && !truncated) {
                auto &fn = part.at("functionCall");
                auto id = str(fn, "id");
                if (id.empty()) id = local_id();
                if (context && part.contains("thoughtSignature")) {
                    auto s = str(part, "thoughtSignature");
                    charge(s.size());
                    state["signatures"][id] = s;
                }
                auto args = fn.contains("args") ? fn.at("args") : J::object();
                charge(args.dump().size());
                emit(call(id, str(fn, "name"), args), true);
            }
        }
        if (!reason.empty()) finish(reason);
    }

  public:
    Decoder(Provider p, bool early, ContextPtr context)
        : p(p), early(early), context(std::move(context)) {
        require(is_chat(p), "unsupported_stream");
        if (this->context) this->context->check(p);
        if (p == Provider::Messages) {
            message_frame = std::make_unique<messages::Blocks>();
            if (this->context) {
                auto &turn = this->context->messages;
                require(!this->context->active_streams && turn.phase == messages::Phase::awaiting,
                        "context_mismatch");
                message_frame->replay = std::move(turn.replay);
            }
        }
    }
    void event(const J &j) {
        require(!sealed, "stream_closed");
        require(j.is_object(), "invalid_response");
        if (!get(j, "error").is_null() || str(j, "type") == "error") throw Failure{"provider_error"};
        if (done) {
            // Some chat-compatible providers send a usage-only chunk after
            // the final choice. Do not process a second assistant response.
            if ((p == Provider::Chat || p == Provider::DeepSeek) && get(j, "choices").empty() &&
                j.contains("usage")) {
                record_usage(get(j, "usage"), usage);
                return;
            }
            if (p == Provider::Gemini && j.contains("usageMetadata") && get(j, "candidates").empty()) {
                record_usage(get(j, "usageMetadata"), usage);
                return;
            }
            throw Failure{"after_finish"};
        }
        switch (p) {
        case Provider::Chat:
        case Provider::DeepSeek:
            chat(j);
            break;
        case Provider::Messages:
            messages(j);
            break;
        case Provider::Responses:
            responses(j);
            break;
        case Provider::Gemini:
            gemini(j);
            break;
        default:
            throw Failure{"unsupported_stream"};
        }
    }
    void sentinel() {
        require(p == Provider::Chat || p == Provider::DeepSeek || p == Provider::Responses,
                "invalid_response");
        if (!done) {
            require(p != Provider::Responses && (any_text || !pending.empty()), "truncated_stream");
            finish("done");
        }
        sealed = true;
    }
    void eof() {
        require(done, "truncated_stream");
        sealed = true;
    }
    J take() {
        if (p != Provider::DeepSeek || !inspecting_prefix || done) {
            out["text"] = std::move(chunk);
            chunk.clear();
            leading = 0;
        }
        out["done"] = done;
        if (!stop.empty() && (done || p != Provider::Messages)) out["finishReason"] = stop;
        if (truncated) out["truncated"] = true;
        if (continuation_bytes) {
            out["resumable"] = true;
            out["continuationBytes"] = continuation_bytes;
        }
        if (message_frame && message_frame->assistant_bytes)
            out["assistantWireBytes"] = message_frame->assistant_bytes;
        if (refused) out["refused"] = true;
        out["usage"] = usage;
        auto result = std::move(out);
        out = normalized_result();
        return result;
    }
};
} // namespace aip
