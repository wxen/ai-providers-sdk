// SPDX-License-Identifier: MIT
#pragma once

#include "common.hpp"

namespace aip {
// Called only for complete non-success HTTP bodies from model requests.
// Return an enum alone. An explicit balance diagnosis cannot authorize replay.
inline bool balance_rejection(int status, const J &data) {
    if (status != 400 && status != 402 && status != 403 && status != 429) return false;
    if (!data.is_string()) return false;
    const auto &raw = data.get_ref<const String &>();
    if (raw.empty() || raw.size() > 8192 || raw.find('\0') != String::npos) return false;
    J packet;
    try {
        packet = parse_json(raw, 8192);
    } catch (const Failure &) {
        return false;
    }
    const auto &error = get(packet, "error");
    if (!packet.is_object() || !error.is_object()) return false;
    // Exact, closed envelopes exclude successful responses, prompts, model
    // catalogs, tool payloads, quoted error text and conflicting status fields.
    for (const auto &item : packet.items()) {
        const auto &key = item.key();
        const auto &value = item.value();
        if (key == "error") continue;
        if ((key == "type" || key == "object") && value == "error") continue;
        if (key == "status" && (value == "failed" || (value.is_number_integer() && value == status)))
            continue;
        if (one_of(key, {"request_id", "requestId", "trace_id"}) && value.is_string()) continue;
        return false;
    }
    for (const auto &item : error.items()) {
        if (!one_of(item.key(), {"type", "code", "param", "message", "request_id", "requestId", "trace_id"}) ||
            (!item.value().is_null() && !item.value().is_string()))
            return false;
    }
    const auto code = str(error, "code"), type = str(error, "type");
    if (status == 400)
        return code == "Arrearage" && one_of(type, {"", "Arrearage", "invalid_request_error"});
    if (status == 403)
        return code == "insufficient_balance" &&
               one_of(type, {"", "insufficient_balance", "insufficient_balance_error", "invalid_request_error"});
    if (status == 402)
        return type == "insufficient_balance_error" &&
               one_of(code, {"", "insufficient_balance", "insufficient_balance_error"});
    return (code == "credit_balance_exhausted" && one_of(type, {"", "insufficient_quota", "credit_balance_exhausted"})) ||
           (type == "credit_balance_exhausted" && one_of(code, {"", "insufficient_quota"}));
}

// Stateless so the host can bind every retry to the original user action,
// its deadline, cancellation signal and the applicable provider budget.
inline J route(const J &o) {
    auto status = integer(o, "status", 0, 0, 599);
    auto failure = str(o, "failure");
    const bool can_switch = flag(o, "allowProviderFallback") && flag(o, "hasNextProvider");
    int elapsed = integer(o, "attempt", 1, 1, 128);
    int cap = integer(o, "maxAttempts", 3, 1, 128);
    auto decide = [&](const char *action, const char *reason, int wait = 0) -> J {
        return {{"ok", true}, {"action", action}, {"reason", reason}, {"delayMs", wait}};
    };
    if (flag(o, "cancelled") || failure == "cancelled") return decide("stop", "cancelled");
    if (flag(o, "refused") || one_of(failure, {"refusal", "policy", "content_filter"}))
        return decide("stop", "refusal");
    if (status >= 200 && status < 300 && failure.empty()) return decide("accept", "success");
    if (flag(o, "outputStarted") || flag(o, "toolStarted") || flag(o, "unsafeReplay"))
        return decide("stop", "replay_unsafe");
    if (elapsed >= cap) return decide("stop", "attempt_limit");
    if (one_of(failure, {"tls", "certificate", "redirect", "invalid_config"}))
        return decide("stop", "transport_policy");
    if (failure == "balance_rejected") return decide("stop", "balance_rejected");
    if (status == 407 || failure == "proxy_auth") {
        // Only explicit tunnel rejection qualifies. A 407 received inside an
        // already established tunnel must not trigger direct egress.
        if (flag(o, "proxyHandshake") && flag(o, "allowDirectOnProxyAuth") && !flag(o, "directTried"))
            return decide("direct", "proxy_auth");
        return decide("stop", "proxy_auth");
    }
    if (status == 401 || status == 403 || failure == "auth")
        return decide("stop", "credential_or_permission");
    const bool quota = (status == 429 || failure == "quota" || failure == "rate_limit");
    if (quota && flag(o, "hasNextKey")) return decide("next_key", "limit");
    if (quota || status == 408 || status == 425 || status == 500 || status == 502 || status == 503 ||
        status == 504 || status == 529 ||
        one_of(failure, {"timeout", "connection", "model_unavailable"})) {
        if (can_switch) return decide("next_provider", quota ? "limit" : "unavailable");
        if (failure == "quota" || failure == "model_unavailable") return decide("stop", "unavailable");
        int wait = integer(o, "retryAfterMs", 0, 0, 86400000);
        if (!wait) wait = std::min(30000, 500 << std::min(elapsed - 1, 6));
        if (wait > integer(o, "remainingMs", 30000, 0, 86400000)) return decide("stop", "deadline");
        return decide("retry", "transient", wait);
    }
    return decide("stop", "non_retryable");
}
} // namespace aip
