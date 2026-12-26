/* SPDX-License-Identifier: MIT
 * Transport-independent provider codecs. See docs/integration.md for the JSON contract. */
#ifndef AI_PROVIDERS_H
#define AI_PROVIDERS_H

#include <stddef.h>

#if defined(_WIN32) && defined(AIP_SHARED)
#if defined(AIP_BUILDING)
#define AIP_API __declspec(dllexport)
#else
#define AIP_API __declspec(dllimport)
#endif
#elif defined(__GNUC__) && defined(AIP_SHARED)
#define AIP_API __attribute__((visibility("default")))
#else
#define AIP_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define AIP_API_VERSION 1

/* UTF-8 JSON in and out. Each non-null return is owned by the caller.
 * Use aip_free even when "ok" is false. A null return means allocation failed.
 * The request operation's response includes secrets. Never log it. */
AIP_API char *aip_call(const char *request_json);
AIP_API void aip_free(char *response_json);

/* Each stream belongs to one response. Calls on the same handle must be serialized.
 * settings_json contains provider and optionally incrementalTools. NULL means invalid
 * settings or an allocation failure. Do not pass credentials to the stream parser. */
typedef struct aip_stream aip_stream;
AIP_API aip_stream *aip_stream_new(const char *settings_json);

/* Supply unmodified SSE bytes, including their line endings. Set end to 1 at EOF.
 * Text and completed tool calls are incremental, flags and byte counts may
 * repeat at EOF. Always check done, refused, truncated and resumable before
 * treating a provider response as a completed assistant turn.
 * Reaching EOF without a provider finish signal is an error. */
AIP_API char *aip_stream_push(aip_stream *stream, const void *bytes, size_t size, int end);
AIP_API void aip_stream_free(aip_stream *stream);

/* Optional provider-bound continuity for a single multi-step tool loop.
 * Create an empty context. Build the request first to bind it to provider, URL,
 * model and the caller's optional non-secret scope. Keep one context per task
 * and credential. Never use one context concurrently. Drop it when switching
 * services or when a task completes, including cancellation.
 * Messages continuation uses the same context and unchanged request with
 * resume:true only after a normalized resumable:true response. Free its
 * finished stream first. See docs/resumption.md for eligibility and limits. */
typedef struct aip_context aip_context;
AIP_API aip_context *aip_context_new(void);
AIP_API char *aip_context_call(aip_context *context, const char *request_json);
AIP_API aip_stream *aip_context_stream_new(aip_context *context, const char *settings_json);
AIP_API void aip_context_free(aip_context *context);

#ifdef __cplusplus
}
#endif
#endif
