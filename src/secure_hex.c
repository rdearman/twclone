#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "secure_hex.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#endif

/*
 * Draw 16 bytes from a cryptographically secure source and render them as 32
 * lowercase hex characters. Unlike the previous implementation (which used the
 * libc `rand()` PRNG seeded with `time(NULL)`), this uses getrandom(2) with a
 * /dev/urandom fallback so tokens are not predictable.
 */
int
tw_secure_hex32(char *out, size_t out_size)
{
  if (!out || out_size < 33)
    {
      if (out && out_size > 0)
        out[0] = '\0';
      return -1;
    }

  static const char hex_chars[] = "0123456789abcdef";
  unsigned char raw[16];
  int have_entropy = 0;

#if defined(__linux__)
  {
    size_t done = 0;
    while (done < sizeof(raw))
      {
        ssize_t n = getrandom(raw + done, sizeof(raw) - done, 0);
        if (n > 0)
          {
            done += (size_t)n;
            continue;
          }
        if (n < 0 && errno == EINTR)
          continue;
        break;
      }
    have_entropy = (done == sizeof(raw));
  }
#endif

  if (!have_entropy)
    {
      int fd = open("/dev/urandom", O_RDONLY
#ifdef O_CLOEXEC
                    | O_CLOEXEC
#endif
      );
      if (fd < 0)
        {
          out[0] = '\0';
          return -1;
        }
      size_t off = 0;
      while (off < sizeof(raw))
        {
          ssize_t r = read(fd, raw + off, sizeof(raw) - off);
          if (r > 0)
            {
              off += (size_t)r;
              continue;
            }
          if (r < 0 && errno == EINTR)
            continue;
          close(fd);
          out[0] = '\0';
          return -1;
        }
      close(fd);
    }

  for (size_t i = 0; i < sizeof(raw); i++)
    {
      out[2 * i] = hex_chars[(raw[i] >> 4) & 0x0F];
      out[2 * i + 1] = hex_chars[raw[i] & 0x0F];
    }
  out[32] = '\0';
  return 0;
}
