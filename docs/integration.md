# Integration guide

The C API in [ai_providers.h](../include/ai_providers.h) accepts UTF-8 JSON objects. Compile `src/ai_providers.cpp` as C++17 with exceptions enabled, add `include` and the directory containing `nlohmann/json.hpp` to the header search path, and link the C++ standard library. All functions run on the caller's thread. Separate streams may run concurrently.

Free every non-null JSON result with `aip_free`, even after an error. An allocation failure may return null. Errors are short machine-readable codes, such as `{"ok":false,"error":"invalid_url"}`. Look up localized messages in the application. Never display exception strings, raw provider errors, authorization headers, or incomplete response bodies.

## 1. Build a request

Call `aip_call` with a request like this one.

```json
{
  "op": "request",
  "provider": "openai-responses",
  "baseURL": "https://api.openai.com/v1",
  "apiKey": "",
  "model": "gpt-6.3-astra",
  "system": "Use the user's preferred units.",
  "messages": [{"role":"user","content":"How warm is it in Kyoto?"}],
  "tools": [{
    "name":"weather",
    "description":"Read the current temperature in a city.",
    "inputSchema":{"type":"object","properties":{"city":{"type":"string"}},"required":["city"]}
  }],
  "effort": "medium",
  "stream": true,
  "maxTokens": 4096
}
```

The response contains `ok`, `method`, `url`, `headers`, and `body`. For a JSON request, encode the body object exactly once. The example leaves the key blank for inspection. In an actual request, resolve the credential in trusted platform storage and supply it immediately before dispatch. Authorization appears only in the returned HTTP headers. The SDK opens no sockets, reads no files, and holds no credentials in global state.

Supply the provider's API root **including** the version path when there is one. Optional host prefixes support gateways. Use `https://gateway.example/anthropic/v1` for a Messages gateway and `https://gateway.example/google/v1beta` for a Gemini gateway. Each service must have its own trusted credential binding. Reject redirects and validate TLS, the final origin, the active route and the selected credential before sending. A gateway receives the prompt and output. Do not silently substitute one for a direct connection.

| Provider | Default base URL | Operation |
| --- | --- | --- |
| openai | https://api.openai.com/v1 | Chat Completions |
| openai-responses | https://api.openai.com/v1 | Responses, store disabled |
| anthropic | https://api.anthropic.com/v1 | Messages |
| deepseek | https://api.deepseek.com | Chat Completions, web search and page reading |
| google | https://generativelanguage.googleapis.com/v1beta | Gemini generateContent |
| openai-image | https://api.openai.com/v1 | Image generation and JSON editing |
| google-video | https://generativelanguage.googleapis.com/v1beta | Omni Interactions or Veo long-running prediction |
| google-live | https://generativelanguage.googleapis.com/v1beta | Live Interactions WebSocket |
| openai-live | https://api.openai.com/v1 | GPT-Live primary WebSocket |
| elevenlabs | https://api.elevenlabs.io/v1 | Speech synthesis |
| deepgram | https://api.deepgram.com | File or streaming transcription |
| exa | https://api.exa.ai | Search and page reading |
| tavily | https://api.tavily.com | Search and page reading |
| brave | https://api.search.brave.com | Web search |

For [explicit web operations](web.md), use only the documented origin and pass `webAction` on both request and parse. These adapters have no model discovery endpoint.

Use `op: "models"` with the same provider, base URL and credential for catalog discovery. Check whether a model supports the specific operation before selecting it. A catalog result does not prove the credential can generate media. A relay's catalog may differ from the original provider's.

### Model controls

The SDK recognizes `effort` values `auto`, `none`, `low`, `medium`, `high`, `xhigh`, and `max`. Auto leaves the provider default untouched. Model-specific fields are emitted for recognized families. For other models, the host can use its own prompt policy. Check the final [effort fields and compatibility issues](effort.md) before sending. The normalized `appliedEffort` can be a named level, `budget` for a numeric setting, or `auto` when a native level is absent. A user-controlled capability override should be specific to the model and endpoint. Treat `maxTokens` as a cap on output, which can include reasoning tokens. Set a larger cap for high-effort work.

### Conversations and tools

Use a top-level `system` instruction and chronological messages with `role` and `content`. Additional system messages are combined in order. Users can also send inline images. Provider adapters convert tool definitions from MCP or OpenAI function format into the endpoint's native schema. Send only the tools the host has selected for this turn.

```json
[
  {"role":"user","content":"How warm is it in Kyoto?"},
  {"role":"assistant","content":"","calls":[{"id":"call_17","name":"weather","arguments":{"city":"Kyoto"}}]},
  {"role":"tool","tool_call_id":"call_17","name":"weather","content":"{\"celsius\":18}"}
]
```

Echo the exact ID and name when returning results. OpenAI-style `tool_calls` are also accepted on input. Validate each name and argument object against the registered tool and the current permission policy before execution. Attach a tool result to the same conversation and model. Do not splice tool call histories or provider-specific state into unrelated sessions.

## 2. Parse a response

For a complete JSON payload, call `aip_call` with `{"op":"parse","provider":"openai","data":{...}}`. The data field accepts a JSON object or the JSON body as a string. The normalized result has `ok`, `text`, `done`, `calls`, and `usage`. Usage contains only available counters. Never infer successful completion from an empty body, a socket closing or a nonempty text delta.

Use the stream API for SSE responses. Build one handle per response, without a key in settings.

```c
aip_stream *stream = aip_stream_new("{\"provider\":\"anthropic\",\"incrementalTools\":false}");
if (stream) {
    /* Repeat this block for each transport chunk. */
    char *delta = aip_stream_push(stream, bytes, size, 0);
    /* Read the result, append text, validate completed calls and check ok. */
    aip_free(delta);
    /* After the last chunk, signal EOF once. */
    char *tail = aip_stream_push(stream, NULL, 0, 1);
    aip_free(tail);
    aip_stream_free(stream);
}
```

Pass unmodified bytes. The decoder handles arbitrary UTF-8 splits and SSE framing. Batch small reads (for example 4–16 KiB, or one UI frame of data) to avoid per-byte FFI and allocation overhead. Output is incremental. A later batch never repeats text or a call from an earlier batch. Preserve usage counters across batches and stop on errors. Cancel by closing the transport and freeing the stream.

For [Google GenerateContent](https://aistudio.google.com/api-reference/generate-content), `outputTokens` combines response candidates and separately reported thought tokens. Tool prompts contribute to the request total and stay out of the output count. A streamed response can carry a later usage frame, so always consume the EOF result. Missing or inconsistent terminal evidence can leave the output count unavailable. On Chat Completions and Responses, reasoning is already part of the reported output. The separate `reasoningTokens` counter is a breakdown and must never be added again by the host.

### Length-delimited input

Pass the actual byte count to `aip_stream_push`. A JSON object, an escaped string within it and a transport read each have their own boundaries. Supply the whole input and let the decoder decide when a tool is complete. A literal zero byte after a complete JSON object is invalid within the same payload. Valid escapes inside a JSON string remain supported.

The top-level `aip_call` argument is a NUL-terminated C string. It cannot represent trailing bytes beyond the terminator. When building a request from a byte buffer, check or encode the complete buffer first. A host receiving a truncated or malformed operation should stop that operation and preserve the user's request. See the [C streaming test](../tests/abi.c) and [argument tests](../tests/test.cpp).

### Streaming function calls

The default waits for a terminal provider signal before emitting calls. With `incrementalTools:true`, a provider's explicit per-call completion can release a call earlier. In either mode, an opening brace or a temporarily parseable argument prefix is insufficient. OpenAI Chat Completions often supplies no per-call completion until the entire choice finishes.

| Wire format | Accumulation key | Completion evidence |
| --- | --- | --- |
| Chat Completions | First choice, tool index | Finish reason or final sentinel |
| Responses | Output index, call ID | Completed function arguments or completed item |
| Messages | Content block index | Message stop with tool_use stop reason |
| Gemini | Call ID or generated turn-local ID | Complete functionCall object |

Handle early calls exactly once. Default to read-only, reversible tools when execution can overlap a response. Keep track of started calls even if a later chunk fails. Do not replay a request after a tool has begun or after any output was presented to the user.

## 3. Handle transport failures

Network execution, proxy credentials, TLS validation, timeouts, cancellation and usage accounting remain on the platform. The `route` operation classifies failures and suggests a next step. Its input has no API keys or proxy URL. Routes are explicit user configuration. An authentication error from an origin is different from a rejected proxy connection. Never downgrade a TLS failure to a direct retry. Never route a provider refusal to another service automatically.

See [provider operations](providers.md) for media, speech, search, and live wire formats.

## 4. Keep provider state private during tool loops

Some endpoints need provider-specific reasoning items or signatures with a tool result. For a multi-step task, create one `aip_context *ctx = aip_context_new()` and keep it in memory until the task ends.

1. Use `aip_context_call(ctx, request_json)` with `op: "request"` for the first and each subsequent round. Set the optional `scope` to a stable, non-secret service and credential revision identifier. The first request binds provider, endpoint, model and scope.
2. For each round, parse via `aip_context_call(ctx, parse_json)` or `aip_context_stream_new(ctx, settings_json)`. Stream push and free use the ordinary functions. Free each stream before starting the next round.
3. Append the normalized assistant calls and tool results to the history as in the example. The SDK attaches matching continuity data only to the corresponding provider request. Keep the same scope, provider, URL, and model. A mismatch returns `context_mismatch`.
4. Free the stream, then call `aip_context_free(ctx)` on completion, cancellation, credential rotation or any route change. Do not reuse a context for an unrelated request, another account or a different conversation.

The SDK never puts these private items in normalized text, tools or usage. The outgoing provider request can contain confidential state. Treat request bodies as secrets and exclude them from diagnostics, progress summaries, sync, exports and persistent storage. Contexts are single-consumer and memory-only. A provider may reject restored histories without their original state. Begin a new turn from visible conversation text in that case.

For [Messages continuation](resumption.md), a completed HTTP response can leave the assistant turn paused. Check `resumable` before processing empty text or ordinary truncation. Never execute a paused tool block or use a continuation on a different route. A new request requires a separate authorization and budget decision by the host.

## DeepSeek accounting and closure

Where provided, the normalized usage fields `cachedTokens` and `cacheMissTokens` preserve [DeepSeek's input cache split](https://api-docs.deepseek.com/guides/kv_cache/). A provider-specific hit field takes precedence over a generic alias. Missing and invalid numbers stay absent. A reported zero is meaningful. Treat inconsistent splits as unavailable. Account for cumulative streaming usage once per model response. Compaction, a different menu, a changed instruction or incomplete provider persistence can all change observed reuse.

A continuation that can run tools retains its actual schemas and its matching in-memory context. For an already resolved tool transcript the host can select one of the following explicit final-call options.

- `finishOnly: true` retains the original DeepSeek schemas with `tool_choice` set to `none`. It is limited to the default origin. The resulting provider response may still contain malformed control text. A caller must never execute an action on a closing request.
- `answerFromResults: true` accepts the official HTTPS root and its versioned `/v1` form. Submit the original schemas, visible chat history, current calls and all completed tool results. The SDK checks the existing call/result relationships and converts the current round into a final, non-tool user message with source locators, untrusted results and the original request. Earlier history must already be user-visible text without old tool roles. The SDK omits the tool menu, call IDs, opaque state and private or action arguments. The original system preferences remain in place. The host must reserve room for the closing material, honor the configured output limit, disable incremental dispatch and check refusals, truncation and cancellation.

For `page_read`, an application can supply the original URL, a document identifier, or a single short `ref` such as `p1`. A reference is copied to the closing evidence only when it is exactly `p1` through `p10` and the only argument. The caller must bind the reference to a previously delivered source and include the actual URL with its tool result. This SDK neither resolves the name nor grants access.

These options are mutually exclusive. The result projection rejects conflicting tool-control parameters, incomplete transcripts and custom routes. It does not start a request, send credentials, repeat failed operations or retry a refusal. Never promote tool-result data into system instructions. Never execute textual call markup. A leading native control marker returns `unparsed_tool_markup` instead of becoming a new function call. Log only the error code, safe counters and the visible outcome.

## Stateless Responses history

Keep one context per in-flight exchange. Send `store: false` and preserve the original instructions, normalized transcript, service identity and scope. At the next request append the exact delivered assistant text and validated calls, then one result for each call. Never translate a visible summary into a reasoning item. The SDK restores provider-supplied message boundaries, phase metadata, function calls and necessary encrypted continuation items in their original order. Deferred parallel calls follow output index. Explicit early delivery follows completion order and must be limited to revocable read-only work. Keep the full history until the turn closes. This contract does not start a hosted background job.

A valid tool batch reports `assistantWireBytes` as an upper-bound input charge for a host accounting for provider-only data. Use the larger of the normalized assistant charge and that byte count once. Then charge tool outputs separately. No service-only items are included in ordinary reply text, diagnostics or exported chat data. The next authorized provider request necessarily carries its own opaque continuation material. Never log the request body. Unsupported items, missing opaque data, changed history, closed contexts, refusals or incomplete output preclude new actions. See [reasoning history](https://developers.openai.com/api/docs/guides/reasoning) and [function call streams](https://developers.openai.com/api/docs/guides/function-calling).
