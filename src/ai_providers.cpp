// SPDX-License-Identifier: MIT
#include "ai_providers.h"
#include "routing.hpp"
#include "services.hpp"
#include "stream.hpp"
#include "web.hpp"

namespace {
using namespace aip;

char *copy_json(const J &result) {
    auto data = result.dump();
    auto *out = static_cast<char *>(std::malloc(data.size() + 1));
    if (out) std::memcpy(out, data.c_str(), data.size() + 1);
    return out;
}

char *error(const char *code) noexcept {
    try {
        return copy_json({{"ok", false}, {"error", code}});
    } catch (...) {
        return nullptr;
    }
}

template <class Fn> char *checked(Fn &&f) noexcept {
    try {
        return copy_json(f());
    } catch (const Failure &e) {
        return error(e.code);
    } catch (const std::bad_alloc &) {
        return nullptr;
    } catch (const J::exception &) {
        return error("invalid_structure");
    } catch (...) {
        return error("invalid_input");
    }
}

J execute(const J &o, const ContextPtr &ctx) {
    auto op = mandatory(o, "op");
    if (flag(o, "resume"))
        require(op == "request" && ctx && str(o, "provider") == "anthropic", "invalid_resume");
    if (op == "route") return route(o);
    if (o.contains("webAction")) {
        require(!ctx, "context_mismatch");
        return web::execute(o, op);
    }
    auto p = provider(o);
    if (op == "classifyModelRejection") {
        require(!ctx && is_chat(p), "unsupported_operation");
        const auto status = integer(o, "status", 0, 0, 599);
        const bool rejected = balance_rejection(status, get(o, "data"));
        return {{"ok", true}, {"reason", rejected ? "balance_rejected" : "http"}};
    }
    if (op == "models") return models_request(p, o);
    if (op == "event") return live_event(p, o);
    if (op == "poll") return video_poll(p, o);
    if (op == "request") {
        if (is_chat(p)) return chat_request(p, o, ctx);
        require(!ctx, "context_mismatch");
        return build_service(p, o);
    }
    if (op == "parse" || op == "parseModels") {
        if (ctx && p == Provider::Messages && op == "parse") {
            require(!ctx->active_streams, "context_busy");
            ctx->check_message_source(o);
        }
        if (ctx && p == Provider::Responses && op == "parse") responses::check_source(ctx, o);
        try {
            const auto &source = get(o, "data");
            J decoded;
            if (source.is_string()) {
                const auto &raw = source.get_ref<const String &>();
                if (raw == "[DONE]" && is_chat(p)) {
                    require(p != Provider::Messages && !(ctx && p == Provider::Responses),
                            "truncated_stream");
                    auto out = normalized_result();
                    out["done"] = true;
                    return out;
                }
                decoded = parse_json(raw);
            }
            const auto &d = source.is_string() ? decoded : source;
            require(!d.is_null(), "invalid_response");
            // Responses uses the same typed error handling for JSON and SSE.
            if ((p != Provider::Responses || op != "parse") && !get(d, "error").is_null())
                throw Failure{"provider_error"};
            if (op == "parseModels") return models_response(p, d);
            if (!is_chat(p)) return service_response(p, d);
            require(!ctx || ctx->active_streams == 0, "context_busy");
            Decoder decoder(p, false, ctx);
            decoder.event(d);
            if (ctx && p == Provider::Messages)
                require(str(d, "type") == "message" || (str(d, "type").empty() && d.contains("content")),
                        "invalid_response");
            auto reply = decoder.take();
            if (ctx && p == Provider::Responses) require(flag(reply, "done"), "truncated_stream");
            return reply;
        } catch (...) {
            if (ctx && p == Provider::Messages && op == "parse") ctx->close_messages();
            if (ctx && p == Provider::Responses && op == "parse") responses::close(ctx);
            throw;
        }
    }
    throw Failure{"unknown_operation"};
}
} // namespace

struct aip_context {
    aip::ContextPtr value = std::make_shared<aip::Context>();
};
struct aip_stream {
    aip::EventStream value;
    aip_stream(const aip::J &settings, aip::ContextPtr context) : value(settings, std::move(context)) {}
};

extern "C" {
char *aip_call(const char *json) {
    return checked([&] { return execute(aip::parse_input(json), {}); });
}
void aip_free(char *result) {
    std::free(result);
}
aip_stream *aip_stream_new(const char *settings) {
    try {
        return new aip_stream(aip::parse_input(settings), {});
    } catch (...) {
        return nullptr;
    }
}
char *aip_stream_push(aip_stream *s, const void *bytes, size_t size, int end) {
    return checked([&] {
        aip::require(s && (end == 0 || end == 1));
        return s->value.push(bytes, size, end != 0);
    });
}
void aip_stream_free(aip_stream *s) {
    delete s;
}
aip_context *aip_context_new(void) {
    try {
        return new aip_context;
    } catch (...) {
        return nullptr;
    }
}
char *aip_context_call(aip_context *ctx, const char *json) {
    return checked([&] {
        aip::require(ctx != nullptr);
        return execute(aip::parse_input(json), ctx->value);
    });
}
aip_stream *aip_context_stream_new(aip_context *ctx, const char *settings) {
    if (!ctx) return nullptr;
    try {
        return new aip_stream(aip::parse_input(settings), ctx->value);
    } catch (...) {
        return nullptr;
    }
}
void aip_context_free(aip_context *ctx) {
    delete ctx;
}
}
