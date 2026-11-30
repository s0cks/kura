#include "info/build_info.h"

extern "C" {
const char* kura_build_version(void) {
  return KURA_VERSION_STR;
}

const char* kura_build_git_rev(void) {
  return KURA_GIT_REV_STR;
}

const char* kura_build_git_branch(void) {
  return KURA_GIT_BRANCH_STR;
}

const char* kura_build_schema_hash(void) {
  return KURA_SCHEMA_HASH_STR;
}

const char* kura_build_timestamp(void) {
  return KURA_BUILD_TIMESTAMP_STR;
}

const char* kura_build_cxx_compiler(void) {
  return KURA_CXX_COMPILER_STR;
}

const char* kura_build_target_system(void) {
  return KURA_TARGET_SYSTEM_STR;
}

const char* kura_build_type(void) {
  return KURA_BUILD_TYPE_STR;
}

const char* kura_build_llvm_version(void) {
  return KURA_LLVM_VERSION_STR;
}

int kura_build_llvm_assertions(void) {
  return KURA_LLVM_ASSERTIONS_ENABLED;
}
}  // extern "C"
