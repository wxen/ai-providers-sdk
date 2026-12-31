# Provider operations

Every example is a request to `aip_call`. Resolve `apiKey` and optional `baseURL` from the active service in the host. These examples omit credentials. See the [integration guide](integration.md) for memory ownership and the shared message format.

## Discovering capabilities

Build a GET request with `{"op":"models","provider":"google"}`. Feed the response into `{"op":"parseModels","provider":"google","data":{...}}` to get `{"ok":true,"models":[...]}`. Pass a returned `nextPageToken` (Gemini) or `after` (OpenAI and Anthropic) into the next discovery request. A model list can be public, incomplete, stale, or independent of a subscription. Verify the intended operation before marking a route healthy. The web adapters have no model list.

An OpenAI-compatible chat catalog can be a root array. The decoder accepts rows with an ID and either a chat type or no type. A wrapper with `data` or `models` remains supported. Duplicate IDs are collapsed in the original order. Rows with an error or an explicit lack of chat support are excluded. A deployment status such as `running` does not prove whether a model can serve a request. The speech adapter keeps its separate model ID and synthesis capability checks. Verify a selected endpoint with a small request before using it in a workflow.

## Messages prompt caching

The native Messages adapter accepts a host-only `messageCache` field on a chat request. Omit the field to preserve existing wire behavior. A compatible URL alone does not establish support. Test the chosen endpoint and check its reported usage before enabling a mode.

| Mode | Requested boundary |
| --- | --- |
| `off` or absent | The SDK adds no cache controls. |
| `prefix` | Mark the final system block with `{"type":"ephemeral"}`. This also covers tools that precede it. If there is no system text, mark only the last tool. With neither, leave the messages untouched. |
| `conversation` | Keep the prefix boundary and request automatic caching with a top-level ephemeral marker. This can include messages, attachments and tool results. |

For example, the host can supply the following object after resolving its own service configuration.

```json
{"op":"request","provider":"anthropic","model":"claude-opus-5-6","system":"Explain the main constraint.","messages":[{"role":"user","content":"Compare these options."}],"messageCache":"prefix"}
```

Keep the selected policy stable during a tool exchange. Explicit cache parameters in `params` cannot be mixed with either active mode. Other providers reject active modes. The SDK never forwards `messageCache` itself. It does not enable an extended lifetime, add filler, resubmit a rejected POST or infer a cache hit.

The host decides which content may be cached and should skip cache requests for private turns. Tool schemas and system text can contain user-defined material. Review the scope when an account, model or destination changes. New writes may be billed at a different rate. The provider can enforce model-specific size thresholds, authorization or retention behavior. A read count of zero on a request that wrote a prefix can be expected.

For native Messages, `inputTokens` counts ordinary input only. When all three counters are present, total input equals `inputTokens + cachedTokens + cacheWriteTokens`. A missing counter means unknown. Other providers may already include cached tokens in their input totals. See the [Anthropic SDK request type](https://github.com/anthropics/anthropic-sdk-python/blob/main/src/anthropic/types/message_create_params.py) and [usage type](https://github.com/anthropics/anthropic-sdk-python/blob/main/src/anthropic/types/usage.py).

### Conflicting usage counters

The [Messages usage fields](https://github.com/anthropics/anthropic-sdk-python/blob/main/src/anthropic/types/usage.py) and [stream updates](https://github.com/anthropics/anthropic-sdk-python/blob/main/src/anthropic/types/message_delta_usage.py) carry separate counts. Within one response, the decoder gives each valid native field precedence over a compatibility alias. A later valid native value for the same counter replaces the earlier one, including a correction to zero. An alias can still supply a missing counter. Output still needs a valid final reading on a stream.

For instance, a response can report 100 ordinary input tokens, 1,024 cache reads and 12 cache writes alongside a total of 1,136 prompt tokens and a generic cached count of zero. The decoder preserves 100, 1,024 and 12. The host can sum them once. No charge or cache hit is inferred from a request. See the [buffered and streamed examples](../tests/messages_usage.cpp).

## Images

```json
{"op":"request","provider":"openai-image","model":"gpt-image-2.6-sunburst","prompt":"A fern beside a window","format":"png","complexity":"high"}
```

Add `"images":[{"mimeType":"image/png","data":"<base64>"}]` for a JSON edit. Use PNG, JPEG or WebP input. This selects the edits endpoint and requests `store:false`. Parse the response with `op:"parse"` for an `images` array. Each item contains `data` (base64) or `url`. Enforce pixel and byte budgets before rendering. Do not send an API key to a returned download URL.

## Video

```json
{"op":"request","provider":"google-video","model":"gemini-omni-1.2-flash","prompt":"A fern in a light breeze","aspectRatio":"16:9","seconds":8}
```

For `gemini-omni-1.2-flash`, an explicit `seconds` must be an integer from 3 through 15. Omitting it preserves the service default. See [Omni duration](https://aistudio.google.com/docs/omni#control-video-duration).

Omni uses the Interactions endpoint with inline output and `store:false` by default. Parsing exposes `data`, `mimeType` or `uri`. Larger outputs can require remote file delivery. After the user opts into provider storage, set `hosted:true` to request URI delivery. Validate the returned resource URL against the trusted provider origin and extract only the file handle. Never follow an arbitrary URL with a credential.

* Poll a file with `{"op":"poll","provider":"google-video","name":"files/<id>"}`. After `done:true`, add `"download":true` to get a bytes request for the same file.
* A `veo-` model uses a long-running prediction. The parser returns the operation name and a `done` flag. Poll the operation with `op:"poll"` and its exact `name`. Download from the validated output resource after completion. Availability depends on the gateway and API version.
* Implement cancellation, backoff and a polling deadline in the transport. Do not resubmit a billable job when a poll fails.

## Speech

```json
{"op":"request","provider":"elevenlabs","model":"eleven_v4","voice":"<voice-id>","text":"Read the next sentence.","format":"mp3_44100_128"}
```

Supply a voice ID from the selected account. With `stream:true` the request uses the streaming synthesis path. In either mode `responseType:"bytes"` tells the host to decode audio directly. Do not call the JSON response parser for binary content.

For a file, build `{"op":"request","provider":"deepgram","model":"nova-3","mimeType":"audio/wav"}` and attach the original bytes as the request body when `bodyType:"bytes"`. The transcript appears in `text`. The file route requests language detection if `language` is absent.

Flux uses a different WebSocket endpoint. Pass `{"op":"request","provider":"deepgram","model":"flux-general-multi","stream":true,"language":"ja","sampleRate":16000}`. Supply raw signed 16-bit mono PCM frames at the returned input rate. On `TurnInfo`, replace the provisional transcript for the current turn, then commit it on `final:true`. A resumed turn can supersede a tentative end.

## Live voice

```json
{"op":"request","provider":"google-live","model":"gemini-live-duplex-1","system":"Speak in short sentences."}
```

The equivalent OpenAI request uses `provider:"openai-live"` and `model:"gpt-live-1.2"`. Open the returned `wss` URL using the supplied headers on a trusted transport. Send the `initial` object exactly once as a JSON text frame, then wait for `ready:true`. Use the indicated PCM rates. The Google input rate is 16 kHz. GPT-Live input and both outputs use 24 kHz. No audio is generated by this SDK.

| Host operation | JSON input or normalized response |
| --- | --- |
| Encode a microphone frame | `{"op":"event","provider":"google-live","action":"audio","data":"<base64-pcm>"}` returns an `event` object to send. |
| Send a camera frame | Use `action:"video"` with base64 JPEG for Gemini Live. Limit capture to one frame per second and display the active indicator. GPT-Live camera streaming uses WebRTC outside this adapter. |
| Process an incoming frame | `{"op":"parse","provider":"google-live","data":{...}}` returns `event` and optional `audio`, `text`, `source`, `calls`, `reconnect`, `interrupted`, `ready` or `done`. |
| Return a Gemini tool result | `op:"event"`, `action:"tool"`, `id`, `name`, `result`, optional `isError`. |
| Complete a call | Stop capture and playback, send `action:"close"` once, then wait a bounded time for the terminal receipt before releasing the socket. |

Stop capture when permission is revoked or when the user ends the call. A Gemini duplex WebSocket needs a continuous input timeline while active, including silent frames between turns. On a reconnect event, wait for the existing socket to close and then use `interactionID` from the same service to attach. GPT-Live delegation requires a separate handler in the host.

For GPT-Live, `usage.durationSeconds` is the provider's cumulative duration from a `session.usage.updated` or `session.closed` event. Replace earlier snapshots instead of adding them. A confirmed close needs the terminal event. The app can stop playing immediately while it finishes the exchange. Count a missing receipt separately and never infer billable time from the local clock. See [GPT-Live usage and graceful close](https://developers.openai.com/api/docs/guides/live-conversations#usage-and-graceful-close).

## Search

Use [web search and page reading](web.md) for new integrations. These operations select a task with `webAction` and use a common bounded result format. Existing Exa callers can continue to omit `webAction` as shown below.

```json
{"op":"request","provider":"exa","model":"auto","query":"Model Context Protocol specification","limit":3,"highlights":true}
```

The response parser returns `results` with HTTP(S) URLs and the available titles, dates, highlights or text. Treat them as untrusted external data. A link in a result cannot authorize a follow-up request, tool execution or credential forwarding.

## Model rejection diagnostics

Call `classifyModelRejection` only on a complete HTTP rejection body from a chat or model listing request. Pass the integer status and the original UTF-8 response as the string `data`. Limit collection to 8,192 bytes. If a transfer is incomplete, malformed or too large, retain the HTTP error. Do not log bodies or use user or assistant text for this check.

| HTTP status | Structured credit signal |
| --- | --- |
| 400 | `error.code` equals `Arrearage` |
| 402 | `error.type` equals `insufficient_balance_error` |
| 403 | `error.code` equals `insufficient_balance` |
| 429 | `error.code` or `error.type` equals `credit_balance_exhausted` |

The classifier requires a recognized envelope and compatible companion fields. It returns `reason: balance_rejected` on a match. All other supported inputs return `reason: http`. A 200 response containing both an error and usable output cannot be used to justify a new request. Treat a failed catalog as a failed connection test.

This operation never chooses a retry. Routing with `failure: balance_rejected` stops. A host that already handles an HTTP 429 through a user-configured backup can preserve that policy independently. Never create a new fallback for an authentication or billing error.

## Routing

```json
{"op":"route","status":429,"hasNextKey":true,"attempt":1,"maxAttempts":3}
```

The result contains `action`, `reason` and `delayMs`. In this example the action is `next_key`. The host owns all indices and credentials.

| Action | When to apply it |
| --- | --- |
| accept | A successful status without an application-level failure. |
| next_key | Quota or rate limiting with an explicitly configured alternate key on the same provider. |
| next_provider | Eligible service failure when both `allowProviderFallback` and `hasNextProvider` are true. Start a new context. |
| retry | Transient failure. Honor the greater host deadline policy and applicable provider guidance. Set `retryAfterMs` and `remainingMs` to override defaults. |
| direct | Proxy authentication failure during CONNECT, only when the user enabled `allowDirectOnProxyAuth`, the host verified `proxyHandshake`, and `directTried` is false. This changes the visible source IP. |
| stop | Cancellation, refusal, permission denial, TLS failure, unsafe replay, exhausted attempts or any unrecognized failure. |

For `openai-responses`, a failed JSON response or SSE event can exhaust the account even when HTTP reports 200. The parser returns `{"ok":false,"error":"quota"}` for an explicit `insufficient_quota` or `credit_balance_exhausted` marker in a consistent provider failure envelope. This includes `response.failed` with a nested `response.error` and a top-level `error` event with its own `code`. The parser ignores message text and model output when classifying errors. Cancellation and rate limits keep their existing behavior. No provider message enters the error result.

Pass `"failure":"quota"` to `route` alongside the original HTTP status. Discard the failed stream and context. With no eligible alternate route, the decision is `stop`. Supply `rate_limit` separately for a verified transient limit. HTTP 429 alone does not establish an exhausted balance.

Set `outputStarted`, `toolStarted`, or `unsafeReplay` to prevent a duplicate request after work has begun. The SDK does not infer whether an ambiguous timeout occurred before a charge. Mark potentially billable operations as unsafe to repeat. A status of 407 from an origin inside a completed tunnel cannot authorize a direct connection.

## DeepSeek length stops

A completed DeepSeek chat response can include the optional boolean `textOnlyLimit`. The decoder emits `true` on an explicit `length` stop with no refusal, no ambiguous choice and no structured tool fragment in the selected message or earlier stream deltas. It remains present on later usage batches and the final take for that response. The wire field is never trusted. A missing field is inconclusive, including on older SDKs. Empty outgoing calls alone are insufficient because truncation discards incomplete calls.

Keep diagnostics local to the request. The signal does not prove why output ran out or how much was spent on reasoning. Check measured usage, the effective request cap, the absence of visible content and earlier tool activity separately. Preserve the original error and any partial text. Never retry or raise a spending limit from this signal.
