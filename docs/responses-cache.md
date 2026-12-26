# Responses prompt cache

## Request placement

With `developerPrefix: true` in the SDK request, a nonempty system paragraph is sent once as the first developer message on the direct OpenAI Responses endpoint for GPT-6.2 Astra, GPT-6.2 Sol and GPT-6.3 Astra, including their dated snapshots. Its text becomes one `input_text` part. All tool definitions and the rest of the message history keep their order. Calls to compatible gateways, unrecognized models and applications that omit the flag keep the previous instructions field. Switching placement mid-exchange fails the same continuity check as changing the instructions.

The [OpenAI prompt caching guide](https://developers.openai.com/api/docs/guides/prompt-caching) describes how these models render top-level instructions after the input and bill them as uncached. Moving repeated text into the initial developer block makes it eligible for reuse if enough of the visible prefix matches. The SDK does not insert filler, prewarm, select a lifetime or set an account identifier. An eligible request may still miss. The request keeps `store` disabled.

## Usage receipts

| Field | Meaning |
| --- | --- |
| `inputTokens` | All input tokens reported on the Responses request |
| `cachedTokens` | Input read from an existing entry |
| `cacheWriteTokens` | New input written to the cache |
| `cacheWrite30mTokens`, `cacheWrite12hTokens` | Optional, non-overlapping parts of the write count. Both are omitted if either is missing or inconsistent. |
| `uncachedInputTokens` | Ordinary input after subtracting reads and writes, only when the full split is known |

Use the current [model and tier prices](https://developers.openai.com/api/docs/pricing/). A write replaces the ordinary price for those tokens. A cost calculation must never charge the full input again, add the lifetime buckets to the write total or treat missing values as zero. A valid total write count may be available without enough lifetime data to price it.

Messages API and DeepSeek cache accounting follow their own contracts. In particular, the input on a Messages response excludes its reads and writes. Do not infer a write from a DeepSeek miss.

## Verification

Run the `response_history` CTest to check both whole and byte-split final usage, replay consistency, mixed token classes, zero, missing, overflow and malformed counters. The opt-in flag does not change the C ABI.
