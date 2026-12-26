// SPDX-License-Identifier: MIT
#pragma once

#include "decoder.hpp"

namespace aip {
// The transport can split anywhere: in a CRLF pair, a field name, a JSON
// escape sequence or a multi-byte character. Buffer each byte only once and
// parse JSON only at the SSE event boundary.
class EventStream {
    Decoder decoder;
    ContextPtr context;
    String line, data, event_name;
    bool first = true, previous_cr = false, ended = false;

    void dispatch() {
        if (!data.empty()) {
            data.pop_back(); // Strip the last newline added for a data field.
            if (data == "[DONE]")
                decoder.sentinel();
            else if (!data.empty()) {
                J packet = parse_json(data, max_event);
                if (!event_name.empty() && event_name != "message" && packet.is_object() &&
                    !packet.contains("type"))
                    packet["type"] = event_name;
                decoder.event(packet);
            }
        }
        data.clear();
        event_name.clear();
    }
    void process_line() {
        View raw(line);
        if (first) {
            first = false;
            if (starts(raw, "\xef\xbb\xbf")) raw.remove_prefix(3);
        }
        if (raw.empty())
            dispatch();
        else if (raw.front() != ':') {
            auto colon = raw.find(':');
            auto field = raw.substr(0, colon);
            auto value = colon == View::npos ? View("") : raw.substr(colon + 1);
            if (starts(value, " ")) value.remove_prefix(1);
            if (field == "data") {
                append(data, value);
                append(data, "\n");
            } else if (field == "event") {
                require(value.size() <= 256, "limit");
                event_name.assign(value);
            }
        }
        line.clear();
    }

    static Provider stream_provider(const J &settings, const ContextPtr &ctx) {
        const auto p = provider(settings);
        if (ctx) {
            require(ctx->active_streams == 0, "context_busy");
            if (p == Provider::Messages) ctx->check_message_source(settings);
            if (p == Provider::Responses) responses::check_source(ctx, settings);
        }
        return p;
    }

  public:
    EventStream(const J &settings, ContextPtr ctx)
        : decoder(stream_provider(settings, ctx), flag(settings, "incrementalTools"), ctx),
          context(std::move(ctx)) {
        if (context) ++context->active_streams;
    }
    EventStream(const EventStream &) = delete;
    EventStream &operator=(const EventStream &) = delete;
    ~EventStream() {
        if (context) {
            if (context->kind == Provider::Messages && !ended) context->close_messages();
            if (context->kind == Provider::Responses && !ended) responses::close(context);
            --context->active_streams;
        }
    }

    J push(const void *raw, size_t size, bool eof) {
        require(!ended, "stream_closed");
        try {
            return consume(raw, size, eof);
        } catch (...) {
            if (context && context->kind == Provider::Messages) context->close_messages();
            if (context && context->kind == Provider::Responses) responses::close(context);
            throw;
        }
    }

  private:
    J consume(const void *raw, size_t size, bool eof) {
        // Any error consumes the stream. A retry must begin a new response.
        ended = true;
        require(size == 0 || raw != nullptr);
        require(size <= max_input, "limit");
        const auto *bytes = static_cast<const char *>(raw);
        size_t begin = 0;
        for (size_t i = 0; i < size; ++i) {
            const char c = bytes[i];
            if (c != '\r' && c != '\n') {
                previous_cr = false;
                continue;
            }
            append(line, View(bytes + begin, i - begin));
            if (c != '\n' || !previous_cr) process_line();
            previous_cr = c == '\r';
            begin = i + 1;
        }
        if (begin < size) append(line, View(bytes + begin, size - begin));
        if (eof) {
            if (!line.empty()) process_line();
            if (!data.empty()) dispatch();
            decoder.eof();
        }
        auto result = decoder.take(!eof);
        ended = eof;
        return result;
    }
};
} // namespace aip
