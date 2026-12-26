# Continuing Claude Messages within one exchange

A model can return several HTTP responses for one assistant turn. The provider codec reconstructs those responses locally. The host decides whether to authorize, pay for and send another request. Creating a packet never opens a connection.

## Capability and activation

A request for `provider: "anthropic"` reports `resumptionSupported` as a boolean in the returned packet. This is a local compatibility check. It cannot confirm account permissions, model availability, gateway behavior or whether a particular response will include a token.

Use the official API root `https://api.anthropic.com` or its versioned form ending in `/v1`. The allowlist covers Opus 4.8, 5, 5.5 and 5.6, Sonnet 5, 5.5 and 5.6, Haiku 5.5, Fable 5 through 5.2 and Mythos 5 through 5.2, including recognized dated IDs. Unknown models, other origins, message threads, server fallback configuration, explicit stop sequences, strict tools, structured output formats and other unsupported combinations stay on ordinary wire settings. The SDK does not enable hosted tools, remote MCP servers or a different service.

Set the top-level codec control `resumable: true` on the original request to opt in. On an eligible request the codec adds the `anthropic-beta` header for `resumption-2026-10-08`, enables `resumption` in the body and selects a 15-minute provider timeout. This setting is independent of client transport deadlines. A shorter client deadline may end a request before the provider can issue a continuation. An unsupported endpoint returns `resumptionSupported: false` with its ordinary request body and headers. A request with no opt-in likewise keeps the ordinary wire shape. The `params.resumption` override is reserved.

The eligibility check follows the [provider's beta documentation](https://platform.claude.com/docs/en/build-with-claude/resumption). This implementation uses a conservative subset of its [limits and editable fields](https://platform.claude.com/docs/en/build-with-claude/resumption-requests). Verify endpoint support again before changing these defaults.

## Host loop

1. Create one `aip_context` for one approved service, model, scope, credential revision and exchange. Build each request through `aip_context_call`. A stateless `aip_call` can preview a request but has no way to resume.
2. Parse the buffered response through the same context or create a fresh `aip_context_stream_new` for this response. Deliver only normalized text deltas. Feed the final EOF and free the stream before creating any further request. An abandoned stream cannot supply a continuation.
3. On a completed response, process refusal first. Then inspect `resumable` before interpreting empty text or truncation. If it is true, there are no executable client calls. Preserve the text already displayed. Check cancellation, revocable inputs, the exact approved recipient and remaining time, bytes, context and request count. Count the current response's usage once.
4. To continue, send the original codec request for this step with `resume: true` added. Keep the original `resumable` choice. The host may adjust `maxTokens`. Keep the original conversation, instructions, schemas, stream setting, service root, model and other settings unchanged. Do not append an artificial user message or expose the token to the caller. Constructing the next packet consumes the grant once. The SDK makes no retry or credential switch.
5. On a genuine `tool_use` stop, validate the emitted client calls against the approved menu and permissions. Resolve each exactly once. Append one normalized assistant message with the **concatenated visible text of the entire batch** and its calls. Append the corresponding tool results. Remove `resume`, keep the same `resumable` setting and send through the same context. The codec restores the provider's complete ordered assistant blocks. An answer-only final request must respect the provider's existing tool definitions.
6. On a terminal result, cancellation, unresumable truncation or failed transport, stop and release the exchange. A user-visible partial result is incomplete. An application should report it as such and avoid committing it as a final answer or automatically repeating paid work.

`done: true` describes this response. For a valid pause the codec also emits `resumable: true`, `truncated: true`, the provider `finishReason` and `continuationBytes`. The truncation flag protects older callers that lack continuation support. Handle the pause before their truncation path. For an unavailable, invalid or missing grant, no resume is offered and no incomplete tool runs. A malformed response can instead yield a fixed error code. Do not rely on a nonempty chunk as completion evidence.

| Normalized field | Accounting rule |
|---|---|
| `continuationBytes` | A conservative cumulative allowance for the paused assistant batch, current grant, replay prefix, container and framing. Use the latest value or a running maximum for that batch. |
| `assistantWireBytes` | For a true tool stop with an opted-in context, the compact serialized size of this batch's assistant-message array including its two brackets. Includes completed pauses of this batch and excludes earlier resolved tool batches. Also applies on an opted-in compatible endpoint using the ordinary wire format. |

These are byte bounds, not provider token counts. Use the larger applicable allowance before charging tool results. Do not add each repeated SSE metadata frame to the total. Reset batch-local accounting after the resolved batch has been charged.

## Replay and privacy

With the beta enabled, only `max_tokens`, `server_timeout` or `pause_turn` with an available grant can resume. The provider may finish between blocks or inside a block. Only complete blocks are appended to the same assistant message. A resumed response reconstructs the incomplete block from the beginning. The SDK suppresses only an exact already-displayed prefix, checks SSE replay indicators and ignores incomplete calls. Calls completed before a pause stay inside the context until an actual `tool_use` stop, even when the last response supplies no new call. Refusal and unsupported fallback blocks cannot release actions. See [stream events](https://platform.claude.com/docs/en/build-with-claude/resumption-responses) and [client and server tools](https://platform.claude.com/docs/en/build-with-claude/resumption-special-cases).

For [ordinary server-tool pauses](https://platform.claude.com/docs/en/build-with-claude/handling-stop-reasons), an existing context may also offer `resumable: true` after `pause_turn` with complete blocks, no incomplete client work and no beta activation. It appends the unchanged assistant response as a distinct message, preserves the latest container when provided and sends no synthetic user action. A regular output-length stop cannot be resumed in that mode.

The SDK enforces a 128-request ceiling per Messages exchange, an 8 MiB serialized continuity budget, 4,096 content blocks per assistant batch, 128 client calls per batch, a 1 MiB streamed tool argument limit and a 2 MiB individual SSE event limit. A beta grant expires locally after 24 hours. The provider can reject it sooner. Hosts should enforce tighter limits and check their aggregate input and output budget independently.

The [streaming protocol](https://platform.claude.com/docs/en/build-with-claude/streaming) uses cumulative output counts. A Messages stream exposes `usage.outputTokens` only at completion with a valid terminal count. An opening estimate, an interim delta or a decreasing count cannot fund a continuation. Input and cache counters may arrive earlier. A host with a hard budget must stop further operations when final usage is missing, zero or outside its allowance, even when the service supplies a valid continuation.

No credential, original prompt, raw response envelope or continuation state belongs in logs, checkpoints, progress summaries, durable memory, exports or sync. The provider request includes sensitive state and headers. Send it only to the bound destination. Keep serialized object order stable for the provider's tool and output configuration. Context fingerprints use byte length and a process-local standard-library hash to catch accidental caller drift. These checks cannot replace host authorization, TLS or revalidation after a wait. Destroying the context ends its logical lifetime. No secure-erasure guarantee is made for process memory.

## Verification

Build with `AIP_BUILD_TESTS=ON` and a local verified JSON include tree. The `resumption` CTest target uses synthetic UTF-8, ordinary and beta response fragments, server and client blocks, multiple tool batches, rejected transitions, stream abandonment and limits. No live request is required. The tests validate the local protocol implementation. They cannot establish provider support or model quality.
