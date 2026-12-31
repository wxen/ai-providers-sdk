// SPDX-License-Identifier: MIT
#pragma once

#include "common.hpp"
#include "message_response.hpp"
#include "responses.hpp"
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
// Responses cache reads and writes partition the reported input. Messages
// reports its cache counts in addition to input_tokens, so never apply this
// calculation to a Messages response. Absent counters must stay absent.
inline void response_usage(const J &source, J &target) {
    record_usage(source, target);
    const auto &details = get(source, "input_tokens_details");
    auto count = [](const J &value) -> int64_t {
        return value.is_number_integer() && value >= 0 &&
                       value <= (std::numeric_limits<int64_t>::max)()
                   ? value.get<int64_t>()
                   : -1;
    };
    const auto total = count(get(source, "input_tokens"));
    const auto reads = count(get(details, "cached_tokens"));
    const auto writes = count(get(details, "cache_write_tokens"));
    if ((details.contains("cached_tokens") && reads < 0) || (total >= 0 && reads > total)) {
        target.erase("cachedTokens");
        return;
    }
    if (writes < 0 || (total >= 0 && writes > total - (reads < 0 ? 0 : reads))) return;
    target["cacheWriteTokens"] = writes;
    if (total >= 0 && reads >= 0) target["uncachedInputTokens"] = total - reads - writes;
    const auto &lifetimes = get(details, "cache_write_tokens_details");
    const auto short_write = count(get(lifetimes, "ttl_30m_tokens"));
    const auto long_write = count(get(lifetimes, "ttl_12h_tokens"));
    if (short_write >= 0 && long_write >= 0 && writes - short_write == long_write) {
        target["cacheWrite30mTokens"] = short_write;
        target["cacheWrite12hTokens"] = long_write;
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
    J native_message_input;
    uint64_t message_output = 0;
    bool decreasing_output = false;
    std::unique_ptr<messages::Blocks> message_frame;
    std::unique_ptr<responses::Frame> response_frame;
    size_t continuation_bytes = 0;
    J out = normalized_result();
    String chunk, stop;
    // Wait for at most a short ambiguous prefix. Never interpret unstructured
    // provider control markup as an executable tool call or a visible answer.
    bool inspecting_prefix = true;
    size_t leading = 0;
    bool done = false, refused = false, truncated = false, any_text = false, sealed = false;
    // A length stop clears outgoing calls even for a partial function. Keep
    // ambiguity sticky across takes. A normal tool fragment also leaves a slot.
    bool unambiguous_chat = true;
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
        if (integer(choice, "index", 0, 0, 1000000) != 0) {
            unambiguous_chat = false;
            return;
        }
        const bool full = choice.contains("message");
        const auto &part = full ? get(choice, "message") : get(choice, "delta");
        require(part.is_object() || !str(choice, "finish_reason").empty(), "invalid_response");
        if (p == Provider::DeepSeek && unambiguous_chat &&
            (choices.size() != 1 || !part.is_object() || (full && choice.contains("delta")) ||
             !get(part, "function_call").is_null() || !get(part, "tool_call").is_null() ||
             !get(choice, "tool_calls").is_null() || !get(choice, "function_call").is_null()))
            unambiguous_chat = false;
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
    // Messages reports ordinary input, reads and writes separately. A relay can
    // also send a total prompt count or a generic zero in the same or a later
    // frame. Keep each native count for this response, including an explicit
    // zero. Later native readings can still update it.
    void record_message_usage(const J &source) {
        record_usage(source, usage);
        for (auto [key, name] : {std::pair{"input_tokens", "inputTokens"},
                                 {"cache_read_input_tokens", "cachedTokens"},
                                 {"cache_creation_input_tokens", "cacheWriteTokens"}}) {
            const auto &value = get(source, key);
            if (value.is_number_integer() && value >= 0) native_message_input[name] = value;
        }
        if (!native_message_input.empty()) usage.update(native_message_input);
    }

    // message_start can already report one generated token. Clients merge
    // incremental usage, so publishing that value even once can make a missing
    // final receipt look like a cheap, fully metered server pause.
    void message_usage(const J &source, bool terminal) {
        record_message_usage(source);
        usage.erase("outputTokens");
        const auto &n = get(source, "output_tokens");
        if (!n.is_number_integer() || n < 0) return;
        const auto value = n.get<uint64_t>();
        if (value < message_output) decreasing_output = true;
        message_output = value;
        if (terminal && !decreasing_output && value <= uint64_t(std::numeric_limits<int64_t>::max()))
            usage["outputTokens"] = value;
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
            record_message_usage(get(j, "usage"));
            finish_messages();
        } else if (type == "message_start") {
            require(!frame.started && frame.index < 0, "invalid_response");
            frame.started = true;
            frame.metadata(get(j, "message"), false);
            message_usage(get(get(j, "message"), "usage"), false);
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
            message_usage(get(j, "usage"), !stop.empty());
        } else if (type == "message_stop") {
            finish_messages();
        } else
            require(!type.empty(), "invalid_response");
    }

    void responses(const J &j) {
        auto &frame = *response_frame;
        frame.event(j, context, early, out["calls"], chunk);
        if (!frame.terminal.empty()) {
            const auto &response = j.contains("response") ? j.at("response") : j;
            response_usage(get(response, "usage"), usage);
            stop = frame.terminal;
            done = true;
        }
        refused = frame.refused;
        truncated = frame.truncated;
    }

    void gemini_usage(const J &metadata, bool terminal) {
        // GenerateContent has separate candidate and thought counts. Other
        // providers already include reasoning in their reported output.
        record_usage(metadata, usage);
        usage.erase("outputTokens");
        if (!terminal) return;
        static constexpr uint64_t limit = 9007199254740991ULL;
        const auto valid = [](const J &v) {
            return v.is_number_integer() && v >= 0 && v.get<uint64_t>() <= limit;
        };
        const auto &candidates = get(metadata, "candidatesTokenCount");
        if (!valid(candidates)) return;
        auto generated = candidates.get<uint64_t>();
        if (metadata.contains("thoughtsTokenCount")) {
            const auto &thoughts = metadata.at("thoughtsTokenCount");
            if (!valid(thoughts) || thoughts.get<uint64_t>() > limit - generated) return;
            generated += thoughts.get<uint64_t>();
        } else if (usage.contains("reasoningTokens") && usage.at("reasoningTokens") != 0) {
            // A partial count on a previous chunk is not a final receipt.
            return;
        }
        if (metadata.contains("totalTokenCount") && metadata.contains("promptTokenCount")) {
            const auto &total = metadata.at("totalTokenCount"), &prompt = metadata.at("promptTokenCount");
            if (!valid(total) || !valid(prompt)) return;
            uint64_t sum = prompt.get<uint64_t>() + generated;
            if (metadata.contains("toolUsePromptTokenCount")) {
                const auto &tool = metadata.at("toolUsePromptTokenCount");
                if (!valid(tool)) return;
                sum += tool.get<uint64_t>();
            }
            if (sum != total.get<uint64_t>()) return;
        }
        usage["outputTokens"] = generated;
    }

    void gemini(const J &j) {
        const auto &metadata = get(j, "usageMetadata");
        if (!str(get(j, "promptFeedback"), "blockReason").empty()) {
            gemini_usage(metadata, true);
            refused = true;
            finish("blocked", false);
            return;
        }
        auto &candidates = get(j, "candidates");
        if (candidates.empty()) {
            require(j.contains("usageMetadata"), "invalid_response");
            gemini_usage(metadata, false);
            return;
        }
        require(candidates.is_array(), "invalid_response");
        auto &candidate = candidates.at(0);
        auto reason = str(candidate, "finishReason");
        gemini_usage(metadata, !reason.empty());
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
        if (p == Provider::Responses) response_frame = std::make_unique<responses::Frame>();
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
        if (!get(j, "error").is_null() || str(j, "type") == "error")
            throw Failure{p == Provider::Responses && !done ? responses::failure_code(j) : "provider_error"};
        if (done) {
            // Some chat-compatible providers send a usage-only chunk after
            // the final choice. Do not process a second assistant response.
            if ((p == Provider::Chat || p == Provider::DeepSeek) && get(j, "choices").empty() &&
                j.contains("usage")) {
                record_usage(get(j, "usage"), usage);
                return;
            }
            if (p == Provider::Gemini && j.contains("usageMetadata") && get(j, "candidates").empty()) {
                gemini_usage(get(j, "usageMetadata"), true);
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
    J take(bool more_frames = false) {
        if (p != Provider::DeepSeek || !inspecting_prefix || done) {
            out["text"] = std::move(chunk);
            chunk.clear();
            leading = 0;
        }
        out["done"] = done;
        if (!stop.empty() && (done || p != Provider::Messages)) out["finishReason"] = stop;
        if (truncated) out["truncated"] = true;
        if (p == Provider::DeepSeek && done && truncated && stop == "length" && !refused &&
            unambiguous_chat && pending.empty() && calls.empty())
            out["textOnlyLimit"] = true;
        if (continuation_bytes) {
            out["resumable"] = true;
            out["continuationBytes"] = continuation_bytes;
        }
        if (message_frame && message_frame->assistant_bytes)
            out["assistantWireBytes"] = message_frame->assistant_bytes;
        if (response_frame && response_frame->assistant_bytes)
            out["assistantWireBytes"] = response_frame->assistant_bytes;
        if (refused) out["refused"] = true;
        out["usage"] = usage;
        if ((p == Provider::Messages && !done) || (p == Provider::Gemini && more_frames))
            out["usage"].erase("outputTokens");
        auto result = std::move(out);
        out = normalized_result();
        return result;
    }
};
} // namespace aip
