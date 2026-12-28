// libclang.so / liblld.so: the names the app's preparation script starts. Both run libzig.so, a static arm64 binary
// that holds LLVM's clang and lld, installed beside them (an app may only start executables from that folder).
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef TOOL
#error "TOOL: clang or ld.lld"
#endif

int main(int argc, char **argv) {
  char self[PATH_MAX], zig[PATH_MAX + 16];
  const ssize_t length = readlink("/proc/self/exe", self, sizeof self - 1);
  if (length < 0) return perror("launcher: /proc/self/exe"), 127;
  self[length] = 0;
  snprintf(zig, sizeof zig, "%s/libzig.so", dirname(self));
  char **args = calloc(argc + 2, sizeof *args);
  if (!args) return 127;
  args[0] = zig, args[1] = TOOL;
  memcpy(args + 2, argv + 1, argc * sizeof *args); // the final NULL too
  unsetenv("LD_LIBRARY_PATH");                      // Python's libraries, not for a static program
  execv(zig, args);
  perror(zig);
  return 127;
}
