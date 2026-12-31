// The port owner is the only writer. Every installation path must respect the
// deadline, including requests from settings and the Hyperkey health check.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifndef TAP_COOLDOWN_NS
#define TAP_COOLDOWN_NS 5000000000ull
#endif
#define TAP_COOLDOWN_MAX_NS (60 * TAP_COOLDOWN_NS)
#define TAP_HEALTHY_NS 60000000000ull

// Every timeout gets a delayed retry, so a slow machine never loses its keys for good. Another one
// within a minute of the last retry doubles the wait in `*wait`, up to TAP_COOLDOWN_MAX_NS, so a tap
// that keeps failing cannot spin. An explicit user disable leaves input alone for the rest of this
// process.
static inline uint64_t tap_retry_deadline(uint64_t previous, uint64_t now, bool timeout, uint64_t *wait) {
    if (!timeout || previous == UINT64_MAX) return UINT64_MAX;
    bool again = previous && (now < previous || now - previous < TAP_HEALTHY_NS);
    *wait = !again || !*wait ? TAP_COOLDOWN_NS
          : *wait >= TAP_COOLDOWN_MAX_NS / 2 ? TAP_COOLDOWN_MAX_NS : *wait * 2;
    return now + *wait;
}
