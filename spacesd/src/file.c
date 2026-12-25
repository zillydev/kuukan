// file.c — see file.h.
#include "file.h"
#include <errno.h>
#include <stdio.h>
#include <unistd.h>

bool file_replace(const char* path, const char* text) {
  char tmp[560];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  FILE* f = fopen(tmp, "w");
  if (!f) return false;
  // stdio buffers the text, so a full disk can surface as late as fclose.
  bool ok = fputs(text, f) >= 0;
  if (fclose(f) != 0) ok = false;
  if (ok && rename(tmp, path) == 0) return true;
  int saved = errno;
  unlink(tmp);
  errno = saved;
  return false;
}
