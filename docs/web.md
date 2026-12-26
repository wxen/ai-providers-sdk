# Web search and page reading

Use `aip_call` to build one request and parse its response. The SDK makes no network calls. A host can adopt these operations separately. Existing Exa calls without `webAction` retain their [original contract](providers.md#search), including their result fields, URL policy and limits.

## Choose a service

| `provider` | `webAction: "search"` | `webAction: "read"` | Exact origin | Credential header |
| --- | --- | --- | --- | --- |
| `exa` | [POST /search](https://exa.ai/docs/reference/search) | [POST /contents](https://exa.ai/docs/reference/get-contents) | `https://api.exa.ai` | `x-api-key` |
| `tavily` | [POST /search](https://docs.tavily.com/documentation/api-reference/endpoint/search) | [POST /extract](https://docs.tavily.com/documentation/api-reference/endpoint/extract) | `https://api.tavily.com` | `Authorization: Bearer …` |
| `brave` | [GET /res/v1/web/search](https://api-dashboard.search.brave.com/api-reference/web/search/get) | Unsupported | `https://api.search.brave.com` | `X-Subscription-Token` |
| `deepseek` | [POST /v1/tools/search](https://api-docs.deepseek.com/guides/search/) | [POST /v1/tools/fetch](https://api-docs.deepseek.com/guides/fetch/) | `https://api.deepseek.com` | `Authorization: Bearer …` |

Omit `baseURL` or provide exactly the origin shown, without a trailing slash. Resolve `apiKey` in the host and pass it only to `request`. An explicit web operation rejects gateways, arbitrary `params`, unrecognized fields, null options and chat contexts.

[Tavily keyless access](https://docs.tavily.com/documentation/keyless) requires `"keyless":true` and an omitted or empty `apiKey`. This adds `X-Tavily-Access-Mode: keyless` and omits authorization. All other requests require a nonempty key. Keyless access still sends the query or URL to Tavily. The SDK never changes services or switches billing modes.

## Search

Build a search with a nonblank `query` up to 4,096 UTF-8 bytes. Brave also allows at most 600 Unicode code points and 75 whitespace-separated words. Controls and invisible direction overrides are rejected. Set `limit` to an integer from 1 to 20, default 5.

```json
{"op":"request","provider":"tavily","webAction":"search","keyless":true,"query":"C++ reference","includeDomains":["example.org"],"limit":3}
```

* Exa uses `model` for the search type, default `auto`. It also accepts `lite`, `deep-lite`, `deep` and the documented legacy types `instant`, `fast` and `deep-reasoning`. Check pricing before selecting a research mode. This operation returns source excerpts and discards generated answers.
* Tavily uses basic search depth. Exa and Tavily accept `includeDomains` and `excludeDomains`. Supply 1–100 distinct hostnames per list. The SDK rejects duplicates across lists, paths and wildcard rules. Tavily inclusions use `restrict`. Brave and DeepSeek reject both filters. Only Exa search accepts `model`.
* DeepSeek sends `type: "text"`, the original `query`, `count` from `limit` and `need_content: false`. The parser requires a `text` response and reads only `snippet` for the excerpt. It discards `summary`, page content and ranking metadata. Calls without `webAction` keep the existing DeepSeek chat contract.
* A successful request descriptor contains `ok`, `method`, `url`, `headers` and `body`. Serialize the POST body once. For Brave, the query is already encoded in the URL. Send GET with no body when `body` is null.

Check HTTP status and the complete response size in the transport. Parse only a successful JSON response. Pass the same `provider`, `webAction` and `limit`. The `data` field accepts the JSON body as a string or an object. Prefer a string to preserve duplicate-key checks on untrusted data.

```json
{"op":"parse","provider":"tavily","webAction":"search","limit":3,"data":{"results":[{"title":"Reference","url":"https://example.org/a","content":"An excerpt."}]}}
```

## Read a page

Use a single approved `url` with Exa, Tavily or DeepSeek. This example uses a synthetic key for offline inspection.

```json
{"op":"request","provider":"exa","webAction":"read","apiKey":"fixture","url":"https://example.org/a"}
```

Exa requests up to 12,001 characters to detect local clipping at 12,000 UTF-8 bytes. Tavily requests plain text at basic extraction depth. DeepSeek sends only `{"url":"…"}` and receives one object with `title` and Markdown `content`. Any service may return cached, partial or outdated material.

Repeat the original URL exactly on `parse`. A different URL, including a changed path or query, cannot supply evidence for the original page. An explicit Exa status failure or a Tavily `failed_results` entry for the requested URL overrides conflicting content, even on HTTP 200.

```json
{"op":"parse","provider":"exa","webAction":"read","url":"https://example.org/a","data":{"results":[{"url":"https://example.org/a","text":"Page text."}],"statuses":[{"id":"https://example.org/a","status":"success"}]}}
```

The SDK returns the following normalized response for this fixture.

```json
{"ok":true,"done":true,"calls":[],"text":"","usage":{},"results":[{"title":"","url":"https://example.org/a","text":"Page text."}],"truncated":false,"failedCount":0}
```

DeepSeek Fetch normally omits the URL. The host must pair each response with its original request. The SDK binds the page to the supplied `url` and rejects a conflicting or malformed explicit URL, a `results` envelope, an error or blank content. The supplied URL identifies the requested page. It cannot confirm the provider's final redirect destination.

```json
{"op":"parse","provider":"deepseek","webAction":"read","url":"https://example.org/a","data":{"title":"Reference","content":"# Reference\n\nPage text."}}
```

## Interpret evidence

* Each retained result has a `title` (possibly empty), `url` and nonblank `text`. Exa search joins usable highlights with newlines and falls back to `text`. Exa reads use `text`. Tavily maps `content` or `raw_content`. Brave uses `web.results[].description`. Exact URL duplicates keep the first usable item in provider order.
* Optional `publishedDate` preserves the provider's date string up to 128 bytes. DeepSeek search uses `date` when available. DeepSeek Fetch provides no publication date. Tavily `published_date` and Brave `page_age` can reflect an update. Treat these as estimates. Never infer a publication date from relative age, fetch time or a missing field.
* `truncated` marks a clipped title (512 bytes), excerpt (4,096 bytes), page (12,000 bytes), dropped results beyond `limit` or a provider truncation flag. Clipping preserves UTF-8 boundaries. A false flag does not guarantee a complete source.
* `failedCount` counts rejected rows and reported per-item failures. A partial success can include a positive count. An empty search with no failures is valid. A failed read or a nonempty list without usable results returns `ok:false`. Treat a missing failure count as unknown. Error codes such as `provider_error`, `invalid_response`, `invalid_url`, `unsupported_param` and `unsupported_operation` carry no provider message.
* Limit provider responses to 2 MiB after decompression. The codec checks raw string bytes or compact JSON size for an object and inspects at most 100 entries per result or status list. The general outer JSON limit still applies. Route oversized or failed responses to the host's error handling.

## Host responsibilities

The URL check accepts literal `https://`, a multi-label ASCII DNS name, optional `:443`, and valid path and query syntax up to 2,048 bytes total. Encode internationalized domain names as ASCII A-labels. Unicode paths and queries are supported. Read targets cannot contain fragments. The SDK rejects IP literals, user information, common local and special-use suffixes, malformed percent escapes, raw spaces, backslashes and controls.

A syntactically valid name can still resolve to a private address. Check destination policy and resolved addresses before connecting. Reject API redirects, validate TLS and keep credentials bound to their exact origin. A remote provider controls its own fetch and redirect behavior. If a task requires inspecting every hop, the host must use a route it can supervise.

Get permission before disclosing a query or full URL to a provider. Review paths and query strings for sensitive data. Keep request URLs, credentials and raw evidence out of logs. Honor the selected provider's storage terms. Treat all results as untrusted text and revalidate URLs before any follow-up request. The SDK performs no discovery, retry, browsing, persistence or tool execution.

### Linking a search to a read

DeepSeek search results may contain several headings for a single document. A short, plain heading fragment on an otherwise query-free address is removed in the normalized search result. Duplicate document links keep the first valid excerpt and order. The adapter does not strip arbitrary query parameters, router fragments or opaque values to manufacture a readable URL. Hosts should apply their own read restrictions and bind a reader to the exact approved address. Fetch decoding still requires a matching explicit response URL when present.

Treat results as untrusted text. Limit account use before dispatch and share any per-turn allowance between workers and the main reply. Failed requests and proxy retries count towards the host's attempt limits. Avoid logging queries, API keys, raw headers or signed URLs. This SDK does not manage accounts, redirect traffic or impose a paid fallback.
