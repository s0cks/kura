#include "mcp/prompts.h"

#include <jansson.h>

namespace kura::mcp {
void PromptArgument::ToJson(json_t* doc) const {
  json_object_set_new(doc, "name", json_string(name.data()));
  json_object_set_new(doc, "description", json_string(description.data()));
  json_object_set_new(doc, "required", json_boolean(required));
}

void PromptInfo::ToJson(json_t* doc) const {
  json_object_set_new(doc, "name", json_string(name.data()));
  json_object_set_new(doc, "title", json_string(title.data()));
  json_object_set_new(doc, "description", json_string(description.data()));

  if (auto* args = json_array()) {
    for (const auto& arg : arguments) {
      if (auto* arg_node = json_object()) {
        arg.ToJson(arg_node);
        json_array_append_new(args, arg_node);
      }
    }
    json_object_set_new(doc, "arguments", args);
  }
}

void PromptMessage::ToJson(json_t* doc) const {
  switch (role) {
    case kUser:
      json_object_set_new(doc, "role", json_string("user"));
      break;
    case kAssistant:
      json_object_set_new(doc, "role", json_string("assistant"));
      break;
  }
}

void PromptGetResult::ToJson(json_t* doc) const {
  json_object_set_new(doc, "description", json_string(description.data()));

  if (auto* messages_node = json_array()) {
    for (const auto& msg : messages) {
      if (auto* msg_node = json_object()) {
        msg.ToJson(msg_node);
        json_array_append_new(messages_node, msg_node);
      }
    }
    json_object_set_new(doc, "messages", messages_node);
  }
}

void PromptInfoList::ToJson(json_t* doc) const {
  json_object_set_new(doc, "ttlMs", json_integer(ttl_ms));
  json_object_set_new(doc, "cacheScope", json_string(Name(cache_scope).data()));
  json_object_set_new(doc, "resultType", json_string(Name(result_type).data()));

  if (auto* prompts_node = json_array()) {
    for (const auto& resource : prompts) {
      if (auto* prompt_node = json_object()) {
        resource.ToJson(prompt_node);
        json_array_append_new(prompts_node, prompt_node);
      }
    }

    json_object_set_new(doc, "prompts", prompts_node);
  }
}

static std::vector<PromptInfo> prompts_{};

void InitPrompts() {
  prompts_.push_back({
      .name = "scaffold-mvu",
      .title = "Scaffold MVU",
      .description = "",
  });
  prompts_.push_back({
      .name = "write-tests",
      .title = "Write Tests",
      .description = "",
  });
  prompts_.push_back({
      .name = "add-contracts",
      .title = "Add Contracts",
      .description = "",
  });
  prompts_.push_back({
      .name = "fix-diagnostic",
      .title = "Fix Diagnostics",
      .description = "",
  });
}

void GetAvailablePrompts(std::vector<PromptInfo>& rhs) {
  rhs.append_range(prompts_);
}
}  // namespace kura::mcp
