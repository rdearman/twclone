#include "server_ratelimit.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RL_MAX_ENTRIES 4096
#define RL_REQ_WINDOW_SEC 60
#define RL_MAX_REQ_PER_WINDOW 1000
#define RL_AUTH_FAIL_THRESHOLD 10
#define RL_BACKOFF_BASE_SEC 30
#define RL_BACKOFF_MAX_SEC 3600

typedef struct
{
  uint32_t ip;               /* 0 when the entry is account-keyed */
  uint64_t account_hash;     /* 0 when the entry is ip-keyed */
  time_t req_window_start;
  int req_count;
  int auth_failures;
  time_t blocked_until;      /* absolute time; 0 when not blocked */
  time_t last_seen;
  int used;
} rl_entry_t;

static rl_entry_t g_rl[RL_MAX_ENTRIES];
static pthread_mutex_t g_rl_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_enabled = -1;   /* -1 = unset */

/* TWCLONE_RL_ENABLED=0 disables connection-independent rate limiting entirely
   (used by the disposable QA/regression harness). Default: enabled. */
static int
ratelimit_enabled(void)
{
  if (g_enabled < 0)
    {
      const char *v = getenv("TWCLONE_RL_ENABLED");
      g_enabled = (v && (strcmp(v, "0") == 0 || strcmp(v, "off") == 0
                         || strcmp(v, "false") == 0)) ? 0 : 1;
    }
  return g_enabled;
}

static rl_entry_t *
find_entry(uint32_t ip, uint64_t account_hash, time_t now, int create)
{
  rl_entry_t *victim = NULL;
  time_t oldest = now;

  for (int i = 0; i < RL_MAX_ENTRIES; i++)
    {
      rl_entry_t *e = &g_rl[i];
      if (!e->used)
        {
          if (create && !victim)
            victim = e;
          continue;
        }
      if (ip != 0 && e->ip == ip && e->account_hash == 0)
        {
          e->last_seen = now;
          return e;
        }
      if (account_hash != 0 && e->account_hash == account_hash && e->ip == 0)
        {
          e->last_seen = now;
          return e;
        }
      /* Track least-recently-seen slot for eviction. */
      if (e->last_seen < oldest)
        {
          oldest = e->last_seen;
          victim = e;
        }
    }

  if (!create || !victim)
    return NULL;

  memset(victim, 0, sizeof(*victim));
  victim->used = 1;
  victim->ip = ip;
  victim->account_hash = account_hash;
  victim->last_seen = now;
  victim->req_window_start = now;
  return victim;
}

/* Compute the backoff duration for `failures` consecutive failures. */
static int
backoff_seconds(int failures)
{
  long long s = RL_BACKOFF_BASE_SEC;
  for (int i = RL_AUTH_FAIL_THRESHOLD; i < failures; i++)
    {
      s *= 2;
      if (s >= RL_BACKOFF_MAX_SEC)
        return RL_BACKOFF_MAX_SEC;
    }
  return (int)s;
}

int
ratelimit_ip_request(uint32_t ip)
{
  int allow = 1;
  if (!ratelimit_enabled())
    return 1;
  pthread_mutex_lock(&g_rl_mu);
  time_t now = time(NULL);
  rl_entry_t *e = find_entry(ip, 0, now, 1);
  if (e)
    {
      if (now - e->req_window_start >= RL_REQ_WINDOW_SEC)
        {
          e->req_window_start = now;
          e->req_count = 0;
        }
      if (e->req_count >= RL_MAX_REQ_PER_WINDOW)
        allow = 0;
      else
        e->req_count++;
    }
  pthread_mutex_unlock(&g_rl_mu);
  return allow;
}

int
ratelimit_ip_auth_check(uint32_t ip, int *retry_after)
{
  int allow = 1;
  if (retry_after)
    *retry_after = 0;
  if (!ratelimit_enabled())
    return 1;
  pthread_mutex_lock(&g_rl_mu);
  time_t now = time(NULL);
  rl_entry_t *e = find_entry(ip, 0, now, 0);
  if (e && e->blocked_until > now)
    {
      allow = 0;
      if (retry_after)
        *retry_after = (int)(e->blocked_until - now);
    }
  pthread_mutex_unlock(&g_rl_mu);
  return allow;
}

void
ratelimit_ip_auth_failure(uint32_t ip)
{
  if (!ratelimit_enabled())
    return;
  pthread_mutex_lock(&g_rl_mu);
  time_t now = time(NULL);
  rl_entry_t *e = find_entry(ip, 0, now, 1);
  if (e)
    {
      e->auth_failures++;
      if (e->auth_failures >= RL_AUTH_FAIL_THRESHOLD)
        e->blocked_until = now + backoff_seconds(e->auth_failures);
    }
  pthread_mutex_unlock(&g_rl_mu);
}

void
ratelimit_ip_auth_success(uint32_t ip)
{
  if (!ratelimit_enabled())
    return;
  pthread_mutex_lock(&g_rl_mu);
  rl_entry_t *e = find_entry(ip, 0, time(NULL), 0);
  if (e)
    {
      e->auth_failures = 0;
      e->blocked_until = 0;
    }
  pthread_mutex_unlock(&g_rl_mu);
}

int
ratelimit_account_auth_check(uint64_t account_hash, int *retry_after)
{
  int allow = 1;
  if (retry_after)
    *retry_after = 0;
  if (!ratelimit_enabled())
    return 1;
  pthread_mutex_lock(&g_rl_mu);
  time_t now = time(NULL);
  rl_entry_t *e = find_entry(0, account_hash, now, 0);
  if (e && e->blocked_until > now)
    {
      allow = 0;
      if (retry_after)
        *retry_after = (int)(e->blocked_until - now);
    }
  pthread_mutex_unlock(&g_rl_mu);
  return allow;
}

void
ratelimit_account_auth_failure(uint64_t account_hash)
{
  if (!ratelimit_enabled())
    return;
  pthread_mutex_lock(&g_rl_mu);
  time_t now = time(NULL);
  rl_entry_t *e = find_entry(0, account_hash, now, 1);
  if (e)
    {
      e->auth_failures++;
      if (e->auth_failures >= RL_AUTH_FAIL_THRESHOLD)
        e->blocked_until = now + backoff_seconds(e->auth_failures);
    }
  pthread_mutex_unlock(&g_rl_mu);
}

void
ratelimit_account_auth_success(uint64_t account_hash)
{
  if (!ratelimit_enabled())
    return;
  pthread_mutex_lock(&g_rl_mu);
  rl_entry_t *e = find_entry(0, account_hash, time(NULL), 0);
  if (e)
    {
      e->auth_failures = 0;
      e->blocked_until = 0;
    }
  pthread_mutex_unlock(&g_rl_mu);
}

uint64_t
ratelimit_account_hash(const char *name)
{
  uint64_t h = 1469598103934665603ULL;
  if (!name)
    return h;
  for (const unsigned char *p = (const unsigned char *)name; *p; p++)
    {
      unsigned char c = *p;
      if (c >= 'A' && c <= 'Z')
        c = (unsigned char)(c + ('a' - 'A'));
      h ^= (uint64_t)c;
      h *= 1099511628211ULL;
    }
  return h;
}
