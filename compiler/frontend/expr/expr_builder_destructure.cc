#include "compiler/frontend/expr/expr_builder.h"

namespace kura::expr {
void ExprBuilder::Destructure(const cst::Node* pattern, const std::string& source, std::vector<StoreLocalExpr*>& out) {
  const auto bind_elem = [&](const cst::Node* elem, Expr* load) {
    if (const auto* binding = elem->As<cst::BindingPattern>()) {
      const auto local = DeclareLocal(binding->name.span, ScopedName(binding->name));
      unused_tracker_.TrackLocal(local, binding->name);
      out.push_back(StoreLocalExpr::New(local, load));
    } else if (elem->Is<cst::WildcardPattern>()) {
      // discard
    } else if (elem->Is<cst::TuplePattern>() || elem->Is<cst::RecordPattern>()) {
      const auto nested = "%destructure" + std::to_string(pipe_count_++);
      const auto local = DeclareLocal(elem->span, nested);
      out.push_back(StoreLocalExpr::New(local, load));
      Destructure(elem, nested, out);
    } else {
      Unsupported(elem, "a pattern that can fail in a `let`");
    }
  };

  if (const auto* tuple = pattern->As<cst::TuplePattern>()) {
    const size_t total_pat = tuple->elements.size();
    if (tuple->rest_index < 0) {
      for (size_t i = 0; i < total_pat; i++) {
        const auto load =
            IndexExpr::New(LoadName(tuple->elements[i], source), Literal(Int::New(static_cast<int64_t>(i))));
        bind_elem(tuple->elements[i], load);
      }

      return;
    }

    // Prefix elements before `...rest`
    const size_t prefix = static_cast<size_t>(tuple->rest_index);
    const size_t suffix = total_pat - prefix;
    for (size_t i = 0; i < prefix; i++) {
      const auto load =
          IndexExpr::New(LoadName(tuple->elements[i], source), Literal(Int::New(static_cast<int64_t>(i))));
      bind_elem(tuple->elements[i], load);
    }

    // Named `...rest` -> SliceTupleExpr(source, prefix, suffix)
    if (!tuple->rest.missing && !tuple->rest.text.empty()) {
      const auto slice = SliceTupleExpr::New(LoadName(tuple, source), prefix, suffix);
      const auto local = DeclareLocal(tuple->rest.span, tuple->rest.text);
      unused_tracker_.TrackLocal(local, tuple->rest);
      out.push_back(StoreLocalExpr::New(local, slice));
    }

    // Suffix elements after `...rest`
    for (size_t j = 0; j < suffix; j++) {
      const int64_t neg_idx = -static_cast<int64_t>(suffix - j);
      const auto load = IndexExpr::New(LoadName(tuple->elements[prefix + j], source), Literal(Int::New(neg_idx)));
      bind_elem(tuple->elements[prefix + j], load);
    }

    return;
  }

  if (const auto* tuple = pattern->As<cst::TuplePattern>()) {
    for (size_t i = 0; i < tuple->elements.size(); i++) {
      const auto* elem = tuple->elements[i];
      const auto load = IndexExpr::New(LoadName(elem, source), Literal(Int::New(static_cast<int64_t>(i))));
      if (const auto* binding = elem->As<cst::BindingPattern>()) {
        const auto local = DeclareLocal(binding->name.span, binding->name.text);
        unused_tracker_.TrackLocal(local, binding->name);
        out.push_back(StoreLocalExpr::New(local, load));
      } else if (elem->Is<cst::WildcardPattern>()) {
        continue;
      } else if (elem->Is<cst::TuplePattern>() || elem->Is<cst::RecordPattern>()) {
        const auto nested = "%destructure" + std::to_string(pipe_count_++);
        const auto local = DeclareLocal(elem->span, nested);
        out.push_back(StoreLocalExpr::New(local, load));
        Destructure(elem, nested, out);
      } else {
        Unsupported(elem, "a pattern that can fail in a `let`");
      }
    }

    return;
  }

  const auto* record = pattern->As<cst::RecordPattern>();
  if (record == nullptr)
    Unsupported(pattern, "a pattern that can fail in a `let`");

  if (record->has_type)
    Unsupported(pattern, "a type name in a destructuring `let`");

  if (record->has_rest)
    Unsupported(pattern, "`...rest` in a destructuring `let`");

  for (const auto* field_node : record->fields) {
    const auto* field = field_node->As<cst::FieldPattern>();
    const auto property = Property::FindOrCreate(String::New(field->name.text), Type::NoneType());
    const auto load = GetPropertyExpr::New(LoadName(field, source), property);

    if (field->pattern == nullptr) {
      const auto local = DeclareLocal(field->name.span, field->name.text);
      unused_tracker_.TrackLocal(local, field->name);
      out.push_back(StoreLocalExpr::New(local, load));
    } else if (const auto* binding = field->pattern->As<cst::BindingPattern>()) {
      const auto local = DeclareLocal(binding->name.span, binding->name.text);
      unused_tracker_.TrackLocal(local, binding->name);
      out.push_back(StoreLocalExpr::New(local, load));
    } else if (field->pattern->Is<cst::WildcardPattern>()) {
      continue;
    } else if (field->pattern->Is<cst::RecordPattern>() || field->pattern->Is<cst::TuplePattern>()) {
      const auto nested = "%destructure" + std::to_string(pipe_count_++);
      out.push_back(StoreLocalExpr::New(DeclareLocal(field->span, nested), load));
      Destructure(field->pattern, nested, out);
    } else {
      Unsupported(field->pattern, "a pattern that can fail in a `let`");
    }
  }
}
}  // namespace kura::expr
