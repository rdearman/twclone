#include "server_log.h"

#include <stdio.h>
#include <string.h>

int
main(void)
{
  char out[128];

  server_log_sanitize("hello\nworld\x1b[31m", out, sizeof out);
  if (strstr(out, "\n") != NULL)
    return 1;                    /* no raw newline may survive */
  if (strstr(out, "\\x0a") == NULL)
    return 2;                    /* newline escaped */
  if (strstr(out, "\\x1b") == NULL)
    return 3;                    /* ESC escaped */
  if (strstr(out, "[31m") == NULL)
    return 4;                    /* printable content preserved */

  server_log_sanitize("normal", out, sizeof out);
  if (strcmp(out, "normal") != 0)
    return 5;

  server_log_sanitize(NULL, out, sizeof out);
  if (out[0] != '\0')
    return 6;

  puts("log_sanitize: control chars escaped, plain text and NULL handled.");
  return 0;
}
