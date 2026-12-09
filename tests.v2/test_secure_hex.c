#include "secure_hex.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
  char a[33], b[33];

  /* 1. Two valid, distinct tokens. */
  if (tw_secure_hex32(a, sizeof a) != 0)
    return 1;
  if (tw_secure_hex32(b, sizeof b) != 0)
    return 2;
  if (!is_hex32(a) || !is_hex32(b))
    return 3;
  if (strcmp(a, b) == 0)
    return 4;

  /* 2. Fail closed on an undersized buffer. */
  char small[16];
  small[0] = 'x';
  if (tw_secure_hex32(small, sizeof small) != -1)
    return 5;
  if (small[0] != '\0')
    return 6;

  /* 3. Fail closed on a NULL buffer. */
  if (tw_secure_hex32(NULL, 33) != -1)
    return 7;

  /* 4. Tokens must not be reproducible from the libc rand() PRNG
     (regression for the predictable-session-token vulnerability). */
  srand(42);
  if (tw_secure_hex32(a, sizeof a) != 0)
    return 8;
  srand(42);
  const char *hex = "0123456789abcdef";
  char predicted[33];
  for (int i = 0; i < 32; i++)
    predicted[i] = hex[rand() % 16];
  predicted[32] = '\0';
  if (strcmp(a, predicted) == 0)
    return 9;

  puts("secure_hex32: distinct tokens, fail-closed buffers, and non-rand() derivation passed.");
  return 0;
}
