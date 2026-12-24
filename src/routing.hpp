// SPDX-License-Identifier: MIT
#pragma once

#include "common.hpp"

namespace aip {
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
