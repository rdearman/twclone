#ifndef SERVER_RATELIMIT_H
#define SERVER_RATELIMIT_H

#include <stdint.h>
#include <time.h>

/*
 * Connection-independent rate limiting for the game listener.
 *
 * Two dimensions are tracked in a bounded, mutex-protected table:
 *   - per-IP request rate (across all connections from that address), and
 *   - per-IP and per-account authentication failure backoff.
 *
 * Backoff is exponential but bounded and always expires, so a burst of
 * hostile attempts cannot permanently lock a legitimate user out.
 */

/* Returns 1 if the request is allowed, 0 if the source IP is over its
   per-minute request budget (checked across connections). */
int ratelimit_ip_request(uint32_t ip);

/* Returns 1 if authentication from this IP is allowed, or 0 and sets
   *retry_after to the number of seconds until the backoff window ends. */
int ratelimit_ip_auth_check(uint32_t ip, int *retry_after);

/* Record a failed authentication attempt from this IP. */
void ratelimit_ip_auth_failure(uint32_t ip);

/* Record a successful authentication from this IP (clears backoff). */
void ratelimit_ip_auth_success(uint32_t ip);

/* Per-account equivalents, keyed by a caller-supplied stable hash of the
   account name (case-normalised before hashing). */
int ratelimit_account_auth_check(uint64_t account_hash, int *retry_after);
void ratelimit_account_auth_failure(uint64_t account_hash);
void ratelimit_account_auth_success(uint64_t account_hash);

/* FNV-1a 64-bit hash helper for the per-account key. */
uint64_t ratelimit_account_hash(const char *name);

#endif /* SERVER_RATELIMIT_H */
