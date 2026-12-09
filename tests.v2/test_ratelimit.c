#include "server_ratelimit.h"

#include <stdint.h>
#include <stdio.h>

int
main(void)
{
  uint32_t ip = 0x01020304;

  /* 1. Per-IP request budget: exactly the window budget is allowed. */
  int allowed = 0;
  for (int i = 0; i < 1000; i++)
    allowed += ratelimit_ip_request(ip);
  if (allowed != 1000)
    return 1;
  if (ratelimit_ip_request(ip))
    return 2;

  /* 2. Auth failure backoff: threshold failures block with a retry window. */
  for (int i = 0; i < 10; i++)
    ratelimit_ip_auth_failure(ip);
  int retry = 0;
  if (ratelimit_ip_auth_check(ip, &retry))
    return 3;
  if (retry <= 0)
    return 4;

  /* 3. Success clears the backoff. */
  ratelimit_ip_auth_success(ip);
  if (!ratelimit_ip_auth_check(ip, &retry))
    return 5;

  /* 4. Account hash is case-insensitive and distinguishes names. */
  if (ratelimit_account_hash("Foo") != ratelimit_account_hash("foo"))
    return 6;
  if (ratelimit_account_hash("Foo") == ratelimit_account_hash("Bar"))
    return 7;

  /* 5. Per-account backoff. */
  uint64_t acct = ratelimit_account_hash("victim");
  for (int i = 0; i < 10; i++)
    ratelimit_account_auth_failure(acct);
  if (ratelimit_account_auth_check(acct, &retry))
    return 8;
  ratelimit_account_auth_success(acct);
  if (!ratelimit_account_auth_check(acct, &retry))
    return 9;

  puts("ratelimit: per-IP budget, auth backoff, clear-on-success and account hash passed.");
  return 0;
}
