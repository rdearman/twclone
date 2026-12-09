/*
 * Deterministic fault-injection tests for the secure token generator.
 *
 * Interposes getrandom(2), open(2) and read(2) at link time so the real
 * secure_hex.c loops are exercised against injected EINTR, partial-read and
 * hard-failure conditions. This is a regression guard for SEC-001.
 */
#include "secure_hex.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

enum scenario {
  SCEN_GETRANDOM_EINTR_PARTIAL, /* EINTR once, then 1 byte per call, completes */
  SCEN_GETRANDOM_FAIL,          /* getrandom always EAGAIN -> /dev/urandom path */
  SCEN_BOTH_FAIL,               /* getrandom fails and /dev/urandom open fails */
  SCEN_URANDOM_EINTR_PARTIAL    /* getrandom fails; urandom read EINTR + partial */
};

static int g_scenario = SCEN_GETRANDOM_EINTR_PARTIAL;
static int g_getrandom_calls = 0;
static int g_read_calls = 0;

ssize_t getrandom(void *buf, size_t buflen, unsigned int flags)
{
  (void)flags;
  if (g_scenario == SCEN_GETRANDOM_EINTR_PARTIAL)
    {
      g_getrandom_calls++;
      if (g_getrandom_calls == 1)
        {
          errno = EINTR;
          return -1;
        }
      ((unsigned char *)buf)[0] = (unsigned char)(0x40 + g_getrandom_calls);
      return 1;
    }
  if (g_scenario == SCEN_GETRANDOM_FAIL || g_scenario == SCEN_BOTH_FAIL
      || g_scenario == SCEN_URANDOM_EINTR_PARTIAL)
    {
      errno = EAGAIN;
      return -1;
    }
  return (ssize_t)syscall(SYS_getrandom, buf, buflen, flags);
}

int open(const char *path, int flags, ...)
{
  if (g_scenario == SCEN_BOTH_FAIL && strcmp(path, "/dev/urandom") == 0)
    {
      errno = ENOENT;
      return -1;
    }
  return (int)syscall(SYS_openat, AT_FDCWD, path, flags, 0);
}

ssize_t read(int fd, void *buf, size_t count)
{
  (void)fd;
  if (g_scenario == SCEN_URANDOM_EINTR_PARTIAL)
    {
      g_read_calls++;
      if (g_read_calls == 1)
        {
          errno = EINTR;
          return -1;
        }
      ((unsigned char *)buf)[0] = (unsigned char)(0x80 + g_read_calls);
      return 1;
    }
  return (ssize_t)syscall(SYS_read, fd, buf, count);
}

static int
is_hex32(const char *s)
{
  if (!s || strlen(s) != 32)
    return 0;
  for (int i = 0; i < 32; i++)
    {
      char c = s[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
        return 0;
    }
  return 1;
}

int
main(void)
{
  char out[33];

  /* 1. getrandom: EINTR then 1 byte/call -> deterministic 16 bytes (0x42..0x51). */
  g_scenario = SCEN_GETRANDOM_EINTR_PARTIAL;
  g_getrandom_calls = 0;
  g_read_calls = 0;
  if (tw_secure_hex32(out, sizeof out) != 0)
    return 1;
  if (strcmp(out, "42434445464748494a4b4c4d4e4f5051") != 0)
    return 2;

  /* 2. getrandom hard-fails -> /dev/urandom fallback still yields a token. */
  g_scenario = SCEN_GETRANDOM_FAIL;
  if (tw_secure_hex32(out, sizeof out) != 0)
    return 3;
  if (!is_hex32(out))
    return 4;

  /* 3. Both sources fail -> fail closed (return -1, empty string). */
  g_scenario = SCEN_BOTH_FAIL;
  out[0] = 'x';
  if (tw_secure_hex32(out, sizeof out) != -1)
    return 5;
  if (out[0] != '\0')
    return 6;

  /* 4. /dev/urandom read: EINTR then 1 byte/call -> deterministic (0x82..0x91). */
  g_scenario = SCEN_URANDOM_EINTR_PARTIAL;
  g_getrandom_calls = 0;
  g_read_calls = 0;
  if (tw_secure_hex32(out, sizeof out) != 0)
    return 7;
  if (strcmp(out, "82838485868788898a8b8c8d8e8f9091") != 0)
    return 8;

  puts("secure_hex32 fault-injection: EINTR/partial reads and hard-failure fallback/fail-closed passed.");
  return 0;
}
