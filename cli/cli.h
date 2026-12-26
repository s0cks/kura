#ifndef KURA_CLI_H
#define KURA_CLI_H

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace kura::cli {

static inline bool IsTty(FILE* stream = stdout) {
  return isatty(fileno(stream)) != 0;
}

static inline size_t GetTerminalHeight() {
  if (const char* lines = std::getenv("LINES")) {
    int val = std::atoi(lines);
    if (val >= 10)
      return static_cast<size_t>(val);
  }

#if defined(_WIN32)

  CONSOLE_SCREEN_BUFFER_INFO csbi;
  if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi)) {
    size_t h = static_cast<size_t>(csbi.srWindow.Bottom - csbi.srWindow.Top + 1);
    if (h >= 10)
      return h;
  }

#else

  struct winsize ws{};
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row >= 10)
    return ws.ws_row;

#endif

  return 24;
}

static inline auto GetTerminalWidth(void) -> int {
  if (const char* cols = std::getenv("COLUMNS")) {
    int val = std::atoi(cols);
    if (val >= 40)
      return std::min<size_t>(static_cast<size_t>(val), 100);
  }

#ifdef _WIN32

  CONSOLE_SCREEN_BUFFER_INFO csbi;
  if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi)) {
    size_t w = static_cast<size_t>(csbi.srWindow.Right - csbi.srWindow.Left + 1);
    if (w >= 40)
      return std::min<size_t>(w, 100);
  }

#else

  struct winsize ws{};
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 40)
    return std::min<size_t>(ws.ws_col, 100);

#endif

  return 80;
}
}  // namespace kura::cli

#endif  // KURA_CLI_H
