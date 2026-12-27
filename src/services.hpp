// SPDX-License-Identifier: MIT
#pragma once

#include "decoder.hpp"
#include "request.hpp"

namespace aip {
inline J models_request(Provider p, const J &o) {
    require(p != Provider::Search, "unsupported_operation");
    if (p == Provider::Transcription) return http(p, o, "/v1/models");
    if (p == Provider::Gemini || p == Provider::GeminiLive || p == Provider::Video) {
        auto cursor = str(o, "nextPageToken");
        require(cursor.empty() || token(cursor, "-_.=", 2048), "invalid_cursor");
        return http(p, o,
                    "/models?pageSize=1000" + (cursor.empty() ? String() : "&pageToken=" + cursor));
    }
    if (o.contains("after")) {
        auto id = mandatory(o, "after");
        require(token(id), "invalid_cursor");
        return http(p, o, "/models?" + String(p == Provider::Messages ? "after_id=" : "after=") + id);
    }
    return http(p, o, "/models");
}
inline J models_response(Provider provider, const J &d) {
    J models = J::array();
    std::set<String> seen;
    auto add = [&](String id) {
        if (starts(id, "models/")) id.erase(0, 7);
        if (id.empty() || id.size() > 512 || std::any_of(id.begin(), id.end(), control)) return;
        if (seen.insert(id).second) models.push_back(std::move(id));
    };
    if (d.is_array()) {
        require(provider == Provider::Chat || provider == Provider::Speech, "invalid_response");
        for (const auto &m : d) {
            if (!m.is_object() || !get(m, "error").is_null()) continue;
            if (provider == Provider::Chat) {
                // A mixed array can include embeddings and speech models. A serverless
                // entry may be callable even if a persistent deployment is not running.
                if (m.contains("type") && get(m, "type") != "chat") continue;
                if (get(m, "id").is_string()) add(str(m, "id"));
            } else if (flag(m, "can_do_text_to_speech", true)) {
                add(str(m, "model_id"));
            }
        }
    } else {
        const char *field = d.contains("models") ? "models" : d.contains("stt") ? "stt" : "data";
        const auto &rows = get(d, field);
        require(rows.is_array(), "invalid_response");
        for (const auto &m : rows) {
            if (!m.is_object() || !get(m, "error").is_null()) continue;
            if (provider == Provider::Chat && get(m, "supports_chat") == false) continue;
            const char *key = d.contains("models") ? "name" : d.contains("stt") ? "canonical_name" : "id";
            if (!m.contains(key)) key = d.contains("models") ? "id" : "name";
            if (get(m, key).is_string()) add(str(m, key));
        }
    }
    J result = {{"ok", true}, {"models", std::move(models)}};
    if (d.contains("nextPageToken")) result["nextPageToken"] = str(d, "nextPageToken");
    if (flag(d, "has_more")) result["after"] = str(d, "last_id");
    return result;
}

inline String checked_model(const J &o, const String &fallback = {}) {
    auto model = str(o, "model", fallback);
    require(token(model), "invalid_model");
    return model;
}
inline J build_image(Provider p, const J &o) {
    J body = {{"model", checked_model(o)}, {"prompt", mandatory(o, "prompt")}};
    copy_key(o, body, "size");
    copy_key(o, body, "quality");
    copy_key(o, body, "complexity");
    copy_key(o, body, "format", "output_format");
    bool edit = o.contains("images");
    if (edit) {
        const auto &images = o.at("images");
        require(images.is_array() && !images.empty() && images.size() <= 16, "invalid_media");
        for (const auto &part : images) {
            require(one_of(str(part, "mimeType"), {"image/png", "image/jpeg", "image/webp"}),
                    "invalid_media");
            auto item = media_part(Provider::Responses, part);
            body["images"].push_back({{"image_url", item.at("image_url")}});
        }
        body["store"] = false;
    }
    apply_params(o, body);
    return http(p, o, edit ? "/images/edits" : "/images/generations", std::move(body));
}

inline J build_video(Provider p, const J &o) {
    auto model = checked_model(o);
    auto prompt = mandatory(o, "prompt");
    if (starts(model, "veo-")) {
        J body = {{"instances", J::array({{{"prompt", prompt}}})}};
        if (o.contains("aspectRatio")) body["parameters"]["aspectRatio"] = str(o, "aspectRatio");
        if (o.contains("seconds"))
            body["parameters"]["durationSeconds"] = integer(o, "seconds", 8, 1, 60);
        apply_params(o, body);
        return http(p, o, "/models/" + model + ":predictLongRunning", std::move(body));
    }
    require(starts(model, "gemini-omni"), "invalid_model");
    bool hosted = flag(o, "hosted");
    J body = {{"model", model},
              {"input", prompt},
              {"store", hosted},
              {"response_format", {{"type", "video"}}}};
    if (hosted) body["response_format"]["delivery"] = "uri";
    if (o.contains("aspectRatio")) body["response_format"]["aspect_ratio"] = str(o, "aspectRatio");
    if (o.contains("seconds")) {
        const bool flash = model == "gemini-omni-1.2-flash";
        const int duration = integer(o, "seconds", 8, flash ? 3 : 1, flash ? 15 : 30);
        body["response_format"]["duration"] = std::to_string(duration) + "s";
    }
    apply_params(o, body);
    return http(p, o, "/interactions", std::move(body));
}
inline J video_poll(Provider p, const J &o) {
    require(p == Provider::Video, "unsupported_operation");
    auto name = mandatory(o, "name");
    if (starts(name, "files/")) {
        require(token(View(name).substr(6)), "invalid_resource");
        return http(p, o, "/" + name + (flag(o, "download") ? ":download?alt=media" : ""));
    }
    if (starts(name, "models/")) {
        auto split = name.find("/operations/");
        require(split != String::npos && token(View(name).substr(7, split - 7)) &&
                    token(View(name).substr(split + 12)),
                "invalid_resource");
    } else
        require(starts(name, "operations/") && token(View(name).substr(11)), "invalid_resource");
    return http(p, o, "/" + name);
}

inline J build_live(Provider p, const J &o) {
    auto model = checked_model(o);
    auto system = str(o, "system");
    auto voice = str(o, "voice");
    J hello;
    String path;
    if (p == Provider::GPTLive) {
        path = "/live/sessions";
        if (voice.empty()) voice = "marin";
        J session = {
            {"model", model},
            {"audio",
             {{"format", {{"type", "audio/pcm"}, {"rate", 24000}}}, {"output", {{"voice", voice}}}}},
            {"delegation", {{"type", "client"}}}};
        if (!system.empty()) session["instructions"] = std::move(system);
        hello = {{"type", "session.start"}, {"session", std::move(session)}};
    } else {
        path = "/interactions/live";
        hello = {{"event_type", "interaction.create"}, {"model", model}, {"store", false}};
        if (!system.empty()) hello["system_instruction"] = std::move(system);
        if (!voice.empty())
            hello["generation_config"]["speech_config"] = J::array({{{"voice", std::move(voice)}}});
        auto tools = tools_for(p, o);
        if (!tools.empty()) hello["tools"] = std::move(tools);
        if (o.contains("interactionID")) {
            auto id = mandatory(o, "interactionID");
            valid_id(id);
            hello = {{"event_type", "interaction.connect"}, {"id", id}};
        }
    }
    auto result = socket(p, o, path, std::move(hello));
    result["inputRate"] = p == Provider::GPTLive ? 24000 : 16000;
    result["outputRate"] = 24000;
    result["encoding"] = "pcm_s16le_mono";
    return result;
}
inline J live_event(Provider p, const J &o) {
    auto action = mandatory(o, "action");
    bool gpt = p == Provider::GPTLive;
    require(gpt || p == Provider::GeminiLive, "unsupported_operation");
    J event;
    if (action == "audio" || (action == "video" && !gpt)) {
        auto data = mandatory(o, "data");
        require(data.size() <= max_event, "limit");
        if (gpt)
            event = {{"type", "session.input_audio.append"}, {"audio", data}};
        else if (action == "audio")
            event = {{"event_type", "input.audio.append"}, {"data", data}};
        else
            event = {{"event_type", "input.video.append"}, {"mime_type", "image/jpeg"}, {"data", data}};
    } else if (action == "close") {
        if (gpt)
            event = {{"type", "session.close"}};
        else
            event = {{"event_type", "interaction.complete"}};
    } else if (!gpt && action == "tool") {
        event = {{"event_type", "function_result"},
                 {"call_id", mandatory(o, "id")},
                 {"name", mandatory(o, "name")},
                 {"is_error", flag(o, "isError")},
                 {"result", o.at("result")}};
    } else if (gpt && one_of(action, {"mute", "unmute"})) {
        event = {{"type", "session.input_audio." + action}};
    } else
        throw Failure{"unsupported_operation"};
    return {{"ok", true}, {"event", std::move(event)}};
}

inline J build_transcription(Provider p, const J &o) {
    auto model = checked_model(o, "nova-3");
    const bool flux = starts(model, "flux-");
    const bool stream = flag(o, "stream", flux);
    require(!flux || stream, "stream_required");
    auto path = String(flux ? "/v2/listen?model=" : "/v1/listen?model=") + model;
    auto language = str(o, "language");
    if (!language.empty()) {
        require(token(language, "-_"), "invalid_language");
        path += String(flux ? "&language_hint=" : "&language=") + language;
    } else if (!flux && !stream)
        path += "&detect_language=true";
    if (!flux) path += "&smart_format=true";
    if (stream) {
        int rate = integer(o, "sampleRate", 16000, 8000, 48000);
        path += "&encoding=linear16&sample_rate=" + std::to_string(rate);
        auto result = socket(p, o, path);
        result["inputRate"] = rate;
        result["encoding"] = "pcm_s16le_mono";
        return result;
    }
    auto mime = str(o, "mimeType", "audio/wav");
    require(one_of(mime, {"audio/wav", "audio/x-wav", "audio/flac", "audio/mpeg", "audio/mp4",
                          "audio/ogg", "audio/webm", "audio/aac", "audio/x-m4a"}),
            "invalid_media");
    auto result = http(p, o, path);
    result["method"] = "POST";
    result["bodyType"] = "bytes";
    result["headers"]["Content-Type"] = mime;
    return result;
}
inline J build_service(Provider p, const J &o) {
    switch (p) {
    case Provider::Image:
        return build_image(p, o);
    case Provider::Video:
        return build_video(p, o);
    case Provider::GPTLive:
    case Provider::GeminiLive:
        return build_live(p, o);
    case Provider::Transcription:
        return build_transcription(p, o);
    case Provider::Speech: {
        auto voice = mandatory(o, "voice");
        auto format = str(o, "format", "mp3_44100_128");
        require(token(voice) && token(format), "invalid_voice");
        auto path = "/text-to-speech/" + voice + (flag(o, "stream") ? "/stream" : "") +
                    "?output_format=" + format;
        J body = {{"model_id", checked_model(o)}, {"text", mandatory(o, "text")}};
        copy_key(o, body, "voiceSettings", "voice_settings");
        apply_params(o, body);
        auto result = http(p, o, path, std::move(body));
        result["responseType"] = "bytes";
        return result;
    }
    case Provider::Search: {
        J body = {{"query", mandatory(o, "query")},
                  {"type", str(o, "model", "auto")},
                  {"numResults", integer(o, "limit", 5, 1, 100)}};
        if (flag(o, "highlights", true)) body["contents"]["highlights"] = true;
        copy_key(o, body, "includeDomains");
        copy_key(o, body, "excludeDomains");
        apply_params(o, body);
        return http(p, o, "/search", std::move(body));
    }
    default:
        throw Failure{"unsupported_operation"};
    }
}

inline J service_response(Provider p, const J &d) {
    require(d.is_object(), "invalid_response");
    if (!get(d, "error").is_null() || !get(d, "err_code").is_null()) throw Failure{"provider_error"};
    J out = normalized_result();
    out["done"] = true;
    if (p == Provider::Search) {
        const auto &results = get(d, "results");
        require(results.is_array(), "invalid_response");
        out["results"] = J::array();
        for (const auto &r : results) {
            auto url = str(r, "url");
            if (!starts(url, "https://") && !starts(url, "http://")) continue;
            J item = {{"title", str(r, "title")}, {"url", url}};
            for (auto k : {"publishedDate", "highlights", "text", "author", "summary"})
                copy_key(r, item, k);
            out["results"].push_back(std::move(item));
        }
    } else if (p == Provider::Transcription) {
        if (d.contains("results")) {
            const auto &channels = d.at("results").at("channels");
            out["text"] = str(channels.at(0).at("alternatives").at(0), "transcript");
            out["final"] = true;
        } else if (str(d, "type") == "TurnInfo") {
            out["text"] = str(d, "transcript");
            out["event"] = str(d, "event");
            out["final"] = str(d, "event") == "EndOfTurn";
            out["done"] = false;
        } else if (d.contains("channel")) {
            out["text"] = str(d.at("channel").at("alternatives").at(0), "transcript");
            out["final"] = flag(d, "is_final");
            out["done"] = false;
        } else if (str(d, "type") == "Error")
            throw Failure{"provider_error"};
        else {
            out["event"] = mandatory(d, "type");
            out["done"] = false;
        }
    } else if (p == Provider::GPTLive || p == Provider::GeminiLive) {
        auto type = mandatory(d, p == Provider::GPTLive ? "type" : "event_type");
        require(type != "error" && str(d, "status") != "failed", "provider_error");
        out["event"] = type;
        out["ready"] =
            one_of(type, {"session.started", "interaction.created", "interaction.connected"});
        out["done"] =
            one_of(type, {"session.closed", "interaction.completed", "interaction.cancelled"});
        if (type == "output.audio.append") out["audio"] = str(d, "data");
        if (type == "session.output_audio.delta") out["audio"] = str(d, "delta");
        if (type == "output.transcript.delta") {
            out["text"] = str(d, "text");
            out["source"] = str(d, "source");
            copy_key(d, out, "transcript_id", "transcriptID");
            out["final"] = str(d, "transcription_type") == "final";
        }
        if (type == "session.output_transcript.delta" || type == "session.input_transcript.delta") {
            out["text"] = str(d, "delta");
            out["source"] = starts(type, "session.input") ? "user" : "model";
        }
        if (type == "function_call")
            out["calls"].push_back(call(str(d, "call_id"), str(d, "name"), get(d, "arguments")));
        if (type == "interaction.requires_reconnection") out["reconnect"] = true;
        if (type == "output.interrupted") out["interrupted"] = true;
        copy_key(d, out, "interaction_id", "interactionID");
        const auto &usage = get(d, "usage");
        record_usage(usage, out["usage"]);
        // GPT-Live sends cumulative duration. Never sum successive updates.
        if (p == Provider::GPTLive && one_of(type, {"session.usage.updated", "session.closed"})) {
            const auto &seconds = get(usage, "seconds");
            if (seconds.is_number() && seconds >= 0 && seconds <= (std::numeric_limits<int64_t>::max)())
                out["usage"]["durationSeconds"] = seconds;
        }
    } else if (p == Provider::Image) {
        require(get(d, "data").is_array(), "invalid_response");
        out["images"] = J::array();
        for (const auto &item : d.at("data")) {
            J image = J::object();
            copy_key(item, image, "b64_json", "data");
            copy_key(item, image, "url");
            require(!image.empty(), "invalid_response");
            out["images"].push_back(std::move(image));
        }
        record_usage(get(d, "usage"), out["usage"]);
    } else if (p == Provider::Video) {
        // Raw Interactions responses put media inside model_output steps.
        // Some clients expose the latest turn's video as output_video.
        const J *clip = d.contains("output_video") ? &d.at("output_video") : nullptr;
        if (d.contains("steps")) {
            clip = nullptr;
            for (const auto &step : get(d, "steps")) {
                auto kind = str(step, "type");
                if (kind == "user_input") clip = nullptr;
                if (kind == "model_output") {
                    for (const auto &part : get(step, "content"))
                        if (str(part, "type") == "video") clip = &part;
                }
            }
        }
        if (clip) {
            copy_key(*clip, out, "data");
            copy_key(*clip, out, "uri");
            copy_key(*clip, out, "mime_type", "mimeType");
            require(out.contains("data") || out.contains("uri"), "invalid_response");
        } else if (d.contains("name")) {
            out["name"] = str(d, "name");
            if (starts(str(d, "name"), "files/")) {
                auto status = str(d, "state");
                require(status != "FAILED", "provider_error");
                out["done"] = status == "ACTIVE";
            } else {
                out["done"] = flag(d, "done");
                if (flag(d, "done")) {
                    const auto &samples =
                        d.at("response").at("generateVideoResponse").at("generatedSamples");
                    out["uri"] = mandatory(samples.at(0).at("video"), "uri");
                }
            }
        } else
            throw Failure{"invalid_response"};
    } else
        throw Failure{"unsupported_operation"};
    return out;
}
} // namespace aip
