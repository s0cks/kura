#ifndef KURA_CLI_H
#define KURA_CLI_H

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace kura::cli {
static inline auto GetTerminalWidth(void) -> int {
#ifdef _WIN32

  CONSOLE_SCREEN_BUFFER_INFO csbi;
  if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi))
    return csbi.srWindow.Right - csbi.srWindow.Left + 1;

#else

  struct winsize ws;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
    return ws.ws_col;

#endif

  return 80;
}
}  // namespace kura::cli

#endif  // KURA_CLI_H
