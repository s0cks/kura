#include "kura/build_tags.h"

#include "llvm/TargetParser/Triple.h"

namespace kura {
void GetBuildTags(const llvm::Triple& triple, BuildTagSet& rhs) {
  switch (triple.getOS()) {
    case llvm::Triple::Linux:
      rhs.insert({"linux", "unix", "posix"});
      break;
    case llvm::Triple::Darwin:
    case llvm::Triple::MacOSX:
      rhs.insert({"darwin", "macos", "unix", "posix"});
      break;
    case llvm::Triple::Win32:
      rhs.insert("windows");
      break;
    case llvm::Triple::FreeBSD:
      rhs.insert({"freebsd", "unix", "posix"});
      break;
    case llvm::Triple::WASI:
      rhs.insert({"wasi", "wasm32"});
      break;
    default:
      break;
  }

  switch (triple.getArch()) {
    case llvm::Triple::x86_64:
      rhs.insert({"x86_64", "amd64"});
      break;
    case llvm::Triple::aarch64:
      rhs.insert({"aarch64", "arm64"});
      break;
    case llvm::Triple::wasm32:
      rhs.insert("wasm32");
      break;
    case llvm::Triple::wasm64:
      rhs.insert("wasm64");
      break;
    default:
      break;
  }
}
}  // namespace kura
