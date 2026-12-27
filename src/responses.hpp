// SPDX-License-Identifier: MIT
#pragma once

#include "common.hpp"

namespace aip::responses {

// Only classify provider error envelopes. Never search output items,
// free-form messages or other application data for a balance indicator.
inline const char *failure_code(const J &packet) {
    const auto &type = get(packet, "type");
    const auto &status = get(packet, "status");
    if ((!type.is_null() && type != "response" && type != "error" && type != "response.failed") ||
        (!status.is_null() && status != "failed"))
        return "provider_error";
    // A mixed response with usable output or user data cannot be a
    // replayable quota failure, even if a gateway attached an error object.
    auto mixed = [](const J &value) {
        for (auto key : {"choices", "candidates", "messages", "input", "input_text", "role", "content",
                         "refusal", "text", "output_text", "tool_calls", "data", "models", "delta", "prompt"})
            if (value.contains(key)) return true;
        const auto &message = get(value, "message");
        if (!message.is_null() && !message.is_string()) return true;
        const auto &object = get(value, "object");
        if (!object.is_null() && object != "response" && object != "error") return true;
        const auto &output = get(value, "output");
        return !output.is_null() && !(output.is_array() && output.empty());
    };
    if (mixed(packet) || (type != "response.failed" && packet.contains("response"))) return "provider_error";
    if (packet.contains("error") && !get(packet, "code").is_null()) return "provider_error";
    auto exhausted = [&](const J &error) {
        if (!error.is_object() || mixed(error)) return false;
        const auto &code = get(error, "code"), &kind = get(error, "type");
        auto recognized = [](const J &value) {
            return value == "insufficient_quota" || value == "credit_balance_exhausted";
        };
        return (recognized(code) && (kind.is_null() || recognized(kind))) ||
               (recognized(kind) && code.is_null());
    };
    if (type == "response.failed") {
        const auto &response = get(packet, "response");
        const auto &state = get(response, "status");
        if ((!state.is_null() && state != "failed") || mixed(response) ||
            (!response.is_null() && !response.is_object())) return "provider_error";
        if (!get(response, "error").is_null()) {
            if (!get(packet, "error").is_null()) return "provider_error";
            return exhausted(get(response, "error")) ? "quota" : "provider_error";
        }
    }
    if (exhausted(get(packet, "error"))) return "quota";
    if (type == "error" && !packet.contains("error") &&
        (get(packet, "code") == "insufficient_quota" || get(packet, "code") == "credit_balance_exhausted"))
        return "quota";
    return "provider_error";
}

// Continuity is local to a single tool loop. No response/session identifiers,
// headers or credentials are saved. Only the approved history may be extended.
inline void close(const ContextPtr &ctx) {
    if (!ctx || ctx->kind != Provider::Responses) return;
    ctx->responses = ResponseTurn{};
    ctx->responses.closed = true;
    ctx->rounds.clear();
    ctx->stored = 0;
}

inline void check_source(const ContextPtr &ctx, const J &o) {
    ctx->check(Provider::Responses);
    const auto &turn = ctx->responses;
    require(!ctx->active_streams, "context_busy");
    require(turn.awaiting && !turn.closed && (!o.contains("scope") || str(o, "scope") == ctx->scope) &&
                (!o.contains("model") || str(o, "model") == ctx->model) &&
                (!o.contains("baseURL") || base_url(Provider::Responses, o) == ctx->endpoint) &&
                (!o.contains("apiKey") || RequestStamp(str(o, "apiKey")) == turn.credential),
            "context_mismatch");
}

inline void prepare(const ContextPtr &ctx, const J &o, bool developer_prefix) {
    if (!ctx) return;
    auto &turn = ctx->responses;
    require(!turn.closed, "context_closed");
    const auto &rows = o.at("messages");
    const RequestStamp credential(str(o, "apiKey")), instructions(str(o, "system"));
    const size_t prior = turn.history.size();
    if (prior) {
        require(credential == turn.credential && instructions == turn.instructions &&
                    developer_prefix == turn.developer_prefix,
                "context_mismatch");
        const size_t extra = turn.awaiting ? 0 : turn.count + 1;
        require(rows.size() == prior + extra, "context_mismatch");
        for (size_t i = 0; i < prior; ++i)
            require(turn.history[i] == RequestStamp(rows[i].dump()), "context_mismatch");
        if (extra) {
            const auto &assistant = rows[prior];
            const auto calls = normalized_calls(assistant);
            require(str(assistant, "role") == "assistant" && calls.size() == turn.count &&
                        !calls.empty() && str(calls.front(), "id") == turn.first &&
                        ctx->lookup(calls).contains("response_items"),
                    "context_mismatch");
            for (size_t i = prior + 1; i < rows.size(); ++i)
                require(str(rows[i], "role") == "tool", "context_mismatch");
        }
    }
    // An earlier public transcript may already contain a tool exchange. Never
    // attach this turn's private replay layout to one of its old call IDs.
    if (!prior) {
        std::set<String> historic;
        size_t bytes = 0;
        for (const auto &row : rows) {
            if (str(row, "role") != "tool") continue;
            const auto id = mandatory(row, "tool_call_id");
            bytes += id.size();
            require(bytes <= max_data && historic.size() < max_calls * max_rounds, "limit");
            historic.insert(id);
        }
        turn.ids.swap(historic);
    }
    std::vector<RequestStamp> next;
    next.reserve(rows.size());
    for (const auto &entry : rows)
        next.emplace_back(entry.dump());
    turn.history.swap(next);
    turn.credential = credential;
    turn.instructions = instructions;
    turn.developer_prefix = developer_prefix;
    turn.awaiting = true;
}

// Only the typed projection below enters a subsequent stateless input. The
// flattened assistant text must still agree with the public message sequence.
inline void restore(J &input, const J &ordered, const J &content) {
    String visible;
    for (const auto &item : ordered)
        if (str(item, "type") == "message") append(visible, str(item, "content"), max_data);
    require((content.is_null() && visible.empty()) ||
                (content.is_string() && visible == content.get_ref<const String &>()),
            "context_mismatch");
    for (const auto &item : ordered)
        input.push_back(item);
}

struct Part {
    String type, text;
    size_t shown = 0;
    bool complete = false;
};
struct Item {
    String kind, key, phase, id, name, args;
    std::map<int, Part> parts;
    size_t next_part = 0;
    J opaque;
    bool complete = false;
    size_t proposal = 0; // One-based completion position, zero while collecting.
};

class Frame {
    static constexpr size_t max_items = 4096;
    std::map<int, Item> items;
    std::set<String> ids, item_ids;
    J proposals = J::array();
    int cursor = 0;
    size_t charged = 0, parts = 0;

    void charge(size_t n) {
        require(n <= max_data && charged <= max_data - n, "limit");
        charged += n;
    }
    void assign(String &slot, const String &value) {
        if (value.empty()) return;
        require(slot.empty() || value == slot, "conflicting_call");
        if (slot.empty()) {
            charge(value.size());
            slot = value;
        }
    }
    Item &at(int index, const String &kind, const String &key) {
        require(!kind.empty() && kind.size() <= 128, "invalid_response");
        require(items.count(index) || items.size() < max_items, "limit");
        auto &item = items[index];
        assign(item.kind, kind);
        if (!key.empty()) {
            valid_id(key);
            if (item.key.empty())
                require(item_ids.insert(key).second,
                        kind == "function_call" ? "duplicate_call" : "conflicting_content");
            assign(item.key, key);
        }
        return item;
    }

    // Emit only a known prefix. A later output index may finish first.
    void flush(String &chunk, bool final) {
        auto next = items.lower_bound(cursor);
        for (; next != items.end(); ++next) {
            if (next->first != cursor && !final) return;
            auto &item = next->second;
            if (item.kind == "message") {
                while (item.next_part < item.parts.size()) {
                    auto it = item.parts.find(int(item.next_part));
                    if (it == item.parts.end()) {
                        require(!item.complete && !final, "invalid_response");
                        return;
                    }
                    auto &part = it->second;
                    append(chunk, View(part.text).substr(part.shown), max_input);
                    part.shown = part.text.size();
                    if (!part.complete && !item.complete && !final) return;
                    ++item.next_part;
                }
                if (!item.complete && !final) return;
            }
            cursor = next->first + 1;
        }
    }

    void visible(Item &item, int index, const String &kind, const String &value, bool whole) {
        require(one_of(kind, {"output_text", "refusal"}), "invalid_response");
        if (!item.parts.count(index)) {
            require(!item.complete || whole, "invalid_response");
            require(++parts <= max_items, "limit");
        }
        auto &part = item.parts[index];
        assign(part.type, kind);
        if (kind == "refusal") refused = true;
        if (whole) {
            require(part.complete ? value == part.text : starts(value, part.text),
                    "conflicting_content");
            charge(value.size() - part.text.size());
            part.text = value;
            part.complete = true;
        } else {
            require(!part.complete && !item.complete, "conflicting_content");
            charge(value.size());
            append(part.text, value, max_data);
        }
    }

    void identify(Item &part, const J &payload) {
        const auto id = str(payload, "call_id"), name = str(payload, "name");
        if (!id.empty()) valid_id(id);
        if (!name.empty()) require(token(name, "-_.:", 128), "invalid_tool_name");
        assign(part.id, id);
        assign(part.name, name);
    }
    void arguments(Item &part, const String &value) {
        require(!part.proposal && !part.complete, "conflicting_call");
        charge(value.size());
        append(part.args, value, max_arguments);
    }

    void propose(Item &part, const String &whole, const ContextPtr &ctx, bool early, J &output) {
        if (truncated || refused) return;
        if (!whole.empty()) {
            if (part.args.empty())
                arguments(part, whole);
            else if (whole != part.args) {
                require(args_object(part.args).dump() == args_object(whole).dump(), "conflicting_call");
                if (whole.size() > part.args.size()) charge(whole.size() - part.args.size());
                part.args = whole;
            }
        }
        if (part.proposal) return;
        require(ids.size() < max_calls, "limit");
        auto proposal = call(part.id, part.name, part.args);
        require(ids.insert(part.id).second && (!ctx || !ctx->responses.ids.count(part.id)),
                "duplicate_call");
        proposals.push_back(proposal);
        part.proposal = proposals.size();
        if (early) output.push_back(std::move(proposal));
    }

    void ingest(int index, const J &item, bool whole, const ContextPtr &ctx, bool early, J &output) {
        const auto kind = mandatory(item, "type");
        auto &part = at(index, kind, str(item, "id"));
        const auto status = str(item, "status");
        if (whole && !status.empty() && status != "completed") truncated = true;
        if (one_of(status, {"incomplete", "failed", "cancelled"})) truncated = true;
        if (kind == "message") {
            require(str(item, "role", "assistant") == "assistant", "invalid_role");
            const auto phase = str(item, "phase");
            if (!phase.empty()) {
                require(one_of(phase, {"commentary", "final_answer"}), "invalid_phase");
                assign(part.phase, phase);
            }
            if (!whole) return;
            const auto &content = get(item, "content");
            require(content.is_array() && content.size() <= max_items, "invalid_content");
            require((part.complete && content.size() == part.parts.size()) ||
                        (!part.complete && content.size() >= part.parts.size()),
                    "conflicting_content");
            int n = 0;
            for (const auto &v : content) {
                auto type = str(v, "type");
                visible(part, n++, type, str(v, type == "refusal" ? "refusal" : "text"), true);
            }
        } else if (kind == "function_call") {
            identify(part, item);
            if (whole) {
                if (!truncated && !refused) {
                    const auto args = str(item, "arguments");
                    require(!args.empty(), "invalid_tool_arguments");
                    propose(part, args, ctx, early, output);
                }
            } else {
                const auto args = str(item, "arguments");
                if (!args.empty()) arguments(part, args);
            }
        } else if (kind == "reasoning" || kind == "compaction") {
            if (ctx && whole && !get(item, "encrypted_content").is_null()) {
                const auto blob = mandatory(item, "encrypted_content");
                J wire{{"type", kind}, {"encrypted_content", blob}};
                if (kind == "reasoning") wire["summary"] = J::array();
                if (!part.key.empty()) wire["id"] = part.key;
                if (part.opaque.is_null()) {
                    charge(blob.size());
                    part.opaque = std::move(wire);
                } else
                    require(wire == part.opaque, "conflicting_content");
            }
        }
        if (whole) part.complete = true;
    }

    void finish(const ContextPtr &ctx, bool early, J &output) {
        // Never invent a missing output index when the terminal envelope
        // omits its array. Only completed items can authorize a new batch.
        if (!proposals.empty() && size_t(items.rbegin()->first) + 1 != items.size()) truncated = true;
        for (const auto &entry : items) {
            const auto &item = entry.second;
            if (item.kind == "function_call" && (!item.proposal || !item.complete)) truncated = true;
            if (ctx && !proposals.empty() &&
                (!item.complete ||
                 !one_of(item.kind, {"message", "function_call", "reasoning", "compaction"})))
                truncated = true;
            // A required encrypted payload cannot be recreated from a summary.
            if (ctx && !proposals.empty() && one_of(item.kind, {"reasoning", "compaction"}) &&
                item.opaque.is_null())
                truncated = true;
        }
        if (refused || truncated || proposals.empty()) {
            output = J::array();
            close(ctx);
            return;
        }
        J ordered = J::array(), calls = J::array();
        for (const auto &[index, item] : items) {
            if (item.kind == "function_call") {
                if (!early) calls.push_back(std::move(proposals.at(item.proposal - 1)));
                if (ctx)
                    ordered.push_back({{"type", "function_call"},
                                       {"call_id", item.id},
                                       {"name", item.name},
                                       {"arguments", item.args}});
            } else if (ctx && item.kind == "message") {
                String text;
                for (const auto &v : item.parts)
                    append(text, v.second.text, max_data);
                if (text.empty()) continue;
                J message{{"type", "message"}, {"role", "assistant"}, {"content", std::move(text)}};
                if (!item.phase.empty()) message["phase"] = item.phase;
                ordered.push_back(std::move(message));
            } else if (ctx && !item.opaque.is_null())
                ordered.push_back(item.opaque);
        }
        if (!early) output = calls;
        if (ctx) {
            const auto &public_calls = early ? proposals : calls;
            assistant_bytes = ordered.dump().size();
            ctx->save(public_calls, {{"response_items", std::move(ordered)}});
            auto &turn = ctx->responses;
            turn.count = public_calls.size();
            turn.first = str(public_calls.front(), "id");
            turn.ids.insert(ids.begin(), ids.end());
            turn.awaiting = false;
        }
    }

    void snapshot(const J &response, const ContextPtr &ctx, bool early, J &output, String &chunk,
                  bool terminal_event = false) {
        require(response.is_object(), "invalid_response");
        require(get(response, "error").is_null(), "provider_error");
        const auto status = str(response, "status", "completed");
        if (status == "failed" || status == "cancelled") throw Failure{"provider_error"};
        if (status == "in_progress" || status == "queued") return;
        require(status == "completed" || status == "incomplete", "invalid_response");
        if (status == "incomplete") {
            if (one_of(str(get(response, "incomplete_details"), "reason"),
                       {"content_filter", "refusal"}))
                refused = true;
            else
                truncated = true;
        }
        const auto &all = get(response, "output");
        if (!all.is_null()) {
            require(all.is_array() && all.size() <= max_items, "invalid_response");
            // A completed array is authoritative. An absent or incomplete
            // proposal cannot be synthesized from a parseable argument prefix.
            if (!items.empty() && size_t(items.rbegin()->first) >= all.size()) truncated = true;
            for (const auto &v : all) {
                if (str(v, "status", "completed") != "completed") truncated = true;
                if (str(v, "type") == "function_call" && !terminal_event &&
                    str(response, "status") != "completed" && str(v, "status") != "completed")
                    truncated = true;
                if (str(v, "type") == "message")
                    for (const auto &part : get(v, "content"))
                        if (str(part, "type") == "refusal") refused = true;
            }
            for (size_t i = 0; i < all.size(); ++i)
                ingest(int(i), all[i], true, ctx, early, output);
        }
        flush(chunk, true);
        if (!has_text() && !str(response, "output_text").empty()) {
            const auto summary = str(response, "output_text");
            append(chunk, summary, max_input);
            // An aggregate without message boundaries cannot be placed
            // unambiguously around calls in a stateless replay.
            if (ctx && !proposals.empty()) truncated = true;
        }
        finish(ctx, early, output);
        terminal = status;
    }

    bool has_text() const {
        for (const auto &e : items)
            for (const auto &p : e.second.parts)
                if (!p.second.text.empty()) return true;
        return false;
    }

  public:
    size_t assistant_bytes = 0;
    bool refused = false, truncated = false;
    String terminal;

    void event(const J &j, const ContextPtr &ctx, bool early, J &output, String &chunk) {
        const auto type = str(j, "type");
        if (type == "response.completed" || type == "response.incomplete") {
            if (type == "response.incomplete") truncated = true;
            snapshot(get(j, "response"), ctx, early, output, chunk, true);
            return;
        }
        if (type == "response.failed" || type == "response.cancelled") throw Failure{failure_code(j)};
        const auto position = [&] { return integer(j, "output_index", 0, 0, 1000000); };
        if (type == "response.output_item.added" || type == "response.output_item.done") {
            ingest(position(), get(j, "item"), type == "response.output_item.done", ctx, early, output);
        } else if (one_of(type, {"response.function_call_arguments.delta",
                                 "response.function_call_arguments.done"})) {
            auto &part = at(position(), "function_call", str(j, "item_id"));
            identify(part, j);
            if (type == "response.function_call_arguments.delta")
                arguments(part, str(j, "delta"));
            else {
                if (str(j, "status", "completed") != "completed") truncated = true;
                propose(part, str(j, "arguments"), ctx, early, output);
            }
        } else if (type == "response.content_part.done") {
            const auto &block = get(j, "part");
            const auto kind = str(block, "type");
            if (one_of(kind, {"output_text", "refusal"})) {
                auto &part = at(position(), "message", str(j, "item_id"));
                visible(part, integer(j, "content_index", 0, 0, int(max_items) - 1), kind,
                        str(block, kind == "refusal" ? "refusal" : "text"), true);
            }
        } else if (one_of(type, {"response.output_text.delta", "response.output_text.done",
                                 "response.refusal.delta", "response.refusal.done"})) {
            auto &part = at(position(), "message", str(j, "item_id"));
            const bool whole = ends(type, ".done");
            const bool refusal = starts(type, "response.refusal.");
            visible(part, integer(j, "content_index", 0, 0, int(max_items) - 1),
                    refusal ? "refusal" : "output_text",
                    str(j, whole ? (refusal ? "refusal" : "text") : "delta"), whole);
        } else if (type.empty() || type == "response") {
            require(j.contains("output") || j.contains("output_text") || j.contains("status"),
                    "invalid_response");
            snapshot(j, ctx, early, output, chunk);
            return;
        } else
            require(starts(type, "response."), "invalid_response");
        flush(chunk, false);
        if (truncated || refused) output = J::array();
    }
};

} // namespace aip::responses
