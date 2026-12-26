#ifndef KURA_BUILD_TAGS_H
#define KURA_BUILD_TAGS_H

#include <llvm/TargetParser/Triple.h>
#include <string>
#include <unordered_set>

namespace kura {
using BuildTag = std::string;
using BuildTagSet = std::unordered_set<BuildTag>;

void GetBuildTags(const llvm::Triple& triple, BuildTagSet& rhs);

static inline void GetBuildTags(const std::string triple, BuildTagSet& rhs) {
  return GetBuildTags(llvm::Triple(triple), rhs);
}
}  // namespace kura

#endif  // KURA_BUILD_TAGS_H
