#include "server_ratelimit.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef RL_MAX_ENTRIES
#define RL_MAX_ENTRIES 4096
#endif
#ifndef RL_ENTRY_IDLE_TTL_SEC
#define RL_ENTRY_IDLE_TTL_SEC 7200
#endif
#define RL_REQ_WINDOW_SEC 60
#define RL_MAX_REQ_PER_WINDOW 1000
#define RL_AUTH_FAIL_THRESHOLD 10
#define RL_BACKOFF_BASE_SEC 30
#define RL_BACKOFF_MAX_SEC 3600
#define RL_CAPACITY_RETRY_SEC 60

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
static pthread_once_t g_enabled_once = PTHREAD_ONCE_INIT;

#ifdef TWCLONE_RATELIMIT_TESTING
static time_t g_test_now = 10000;

void
ratelimit_test_set_time(time_t now)
{
  pthread_mutex_lock (&g_rl_mu);
  g_test_now = now;
  pthread_mutex_unlock (&g_rl_mu);
}
#endif

static time_t
ratelimit_now (void)
{
#ifdef TWCLONE_RATELIMIT_TESTING
  return g_test_now;
#else
  struct timespec ts;
  if (clock_gettime (CLOCK_MONOTONIC, &ts) == 0)
    return ts.tv_sec;
  /* A failed monotonic clock read is unusual; a wall-clock fallback keeps
     throttling functional rather than disabling it. */
  return time (NULL);
#endif
}

static void
prune_expired_entries (time_t now)
{
  for (int i = 0; i < RL_MAX_ENTRIES; i++)
    {
      rl_entry_t *e = &g_rl[i];
      if (!e->used || e->blocked_until > now || now < e->last_seen)
        continue;
      if (now - e->last_seen >= RL_ENTRY_IDLE_TTL_SEC)
        memset (e, 0, sizeof (*e));
    }
}

static int
has_capacity (time_t now)
{
  prune_expired_entries (now);
  for (int i = 0; i < RL_MAX_ENTRIES; i++)
    if (!g_rl[i].used)
      return 1;
  return 0;
}

static void
initialize_rate_limit (void)
{
  const char *v = getenv ("TWCLONE_RL_ENABLED");
  g_enabled = (v && (strcmp (v, "0") == 0 || strcmp (v, "off") == 0
                     || strcmp (v, "false") == 0)) ? 0 : 1;
}

/* TWCLONE_RL_ENABLED=0 disables connection-independent rate limiting entirely
   (used by the disposable QA/regression harness). Default: enabled. */
static int
ratelimit_enabled(void)
{
  pthread_once (&g_enabled_once, initialize_rate_limit);
  return g_enabled;
}

static rl_entry_t *
find_entry(uint32_t ip, uint64_t account_hash, time_t now, int create)
{
  rl_entry_t *free_slot = NULL;

  prune_expired_entries (now);

  for (int i = 0; i < RL_MAX_ENTRIES; i++)
    {
      rl_entry_t *e = &g_rl[i];
      if (!e->used)
        {
          if (create && !free_slot)
            free_slot = e;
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
    }

  /* Never evict a live identity: doing so would silently erase its request
     budget or authentication backoff. Callers fail closed when the bounded
     table is full, and idle entries are reclaimed after their TTL. */
  if (!create || !free_slot)
    return NULL;

  memset (free_slot, 0, sizeof (*free_slot));
  free_slot->used = 1;
  free_slot->ip = ip;
  free_slot->account_hash = account_hash;
  free_slot->last_seen = now;
  free_slot->req_window_start = now;
  return free_slot;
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
  if (ip == 0)
    return 0;
  pthread_mutex_lock(&g_rl_mu);
  time_t now = ratelimit_now ();
  rl_entry_t *e = find_entry(ip, 0, now, 1);
  if (!e)
    allow = 0;
  else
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
  if (ip == 0)
    {
      if (retry_after)
        *retry_after = RL_CAPACITY_RETRY_SEC;
      return 0;
    }
  pthread_mutex_lock(&g_rl_mu);
  time_t now = ratelimit_now ();
  rl_entry_t *e = find_entry(ip, 0, now, 0);
  if (e && e->blocked_until > now)
    {
      allow = 0;
      if (retry_after)
        *retry_after = (int)(e->blocked_until - now);
    }
  else if (!e && !has_capacity (now))
    {
      allow = 0;
      if (retry_after)
        *retry_after = RL_CAPACITY_RETRY_SEC;
    }
  pthread_mutex_unlock(&g_rl_mu);
  return allow;
}

void
ratelimit_ip_auth_failure(uint32_t ip)
{
  if (!ratelimit_enabled())
    return;
  if (ip == 0)
    return;
  pthread_mutex_lock(&g_rl_mu);
  time_t now = ratelimit_now ();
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
  rl_entry_t *e = find_entry(ip, 0, ratelimit_now (), 0);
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
  if (account_hash == 0)
    {
      if (retry_after)
        *retry_after = RL_CAPACITY_RETRY_SEC;
      return 0;
    }
  pthread_mutex_lock(&g_rl_mu);
  time_t now = ratelimit_now ();
  rl_entry_t *e = find_entry(0, account_hash, now, 0);
  if (e && e->blocked_until > now)
    {
      allow = 0;
      if (retry_after)
        *retry_after = (int)(e->blocked_until - now);
    }
  else if (!e && !has_capacity (now))
    {
      allow = 0;
      if (retry_after)
        *retry_after = RL_CAPACITY_RETRY_SEC;
    }
  pthread_mutex_unlock(&g_rl_mu);
  return allow;
}

void
ratelimit_account_auth_failure(uint64_t account_hash)
{
  if (!ratelimit_enabled())
    return;
  if (account_hash == 0)
    return;
  pthread_mutex_lock(&g_rl_mu);
  time_t now = ratelimit_now ();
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
  if (account_hash == 0)
    return;
  pthread_mutex_lock(&g_rl_mu);
  rl_entry_t *e = find_entry(0, account_hash, ratelimit_now (), 0);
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
  if (h == 0)
    h = 1;
  return h;
}
