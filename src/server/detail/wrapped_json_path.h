// Copyright 2022, DragonflyDB authors.  All rights reserved.
// See LICENSE for licensing terms.
//

#pragma once

#include <string_view>
#include <utility>
#include <variant>

#include "base/logging.h"
#include "common/string_or_view.h"
#include "core/json/json_object.h"
#include "core/json/path.h"
#include "facade/op_status.h"

namespace dfly {

using facade::OpResult;
using facade::OpStatus;
using Nothing = std::monostate;
using JsonExpression = jsoncons::jsonpath::jsonpath_expression<JsonType>;

namespace details {
template <typename T>
void OptionalEmplace(bool keep_defined, std::optional<T> src, std::optional<T>* dest);

template <typename T> void OptionalEmplace(bool keep_defined, T src, T* dest);
}  // namespace details

template <typename T>
using JsonPathReadOnlyCallback = absl::FunctionRef<T(std::string_view, const JsonType&)>;

template <typename T = Nothing> struct MutateCallbackResult {
  bool should_be_deleted = false;
  std::optional<T> value;
};

template <typename T>
using JsonPathMutateCallback = absl::FunctionRef<MutateCallbackResult<T>(JsonType*)>;

using JsonPathCheckCallback = absl::FunctionRef<OpStatus(const JsonType&)>;

enum class JsonPathType { kV2, kLegacy /*Or V1*/ };
constexpr JsonPathType kDefaultJsonPathType = JsonPathType::kV2;

struct CallbackResultOptions {
 public:
  enum class SavingOrder { kSaveFirst, kSaveLast };
  enum class OnEmpty { kSendNil, kSendWrongType };

  // Default options for WrappedJsonPath::ExecuteReadOnlyCallback
  static CallbackResultOptions DefaultReadOnlyOptions(
      SavingOrder saving_order = SavingOrder::kSaveLast);
  // Default options for WrappedJsonPath::ExecuteMutateCallback
  static CallbackResultOptions DefaultMutateOptions();

  OnEmpty on_empty;
  SavingOrder saving_order{SavingOrder::kSaveLast};
  std::optional<JsonPathType> path_type{std::nullopt};
};

template <typename T> class JsonCallbackResult {
 private:
  template <typename V> struct is_optional : std::false_type {};

  template <typename V> struct is_optional<std::optional<V>> : std::true_type {};

 public:
  using SavingOrder = CallbackResultOptions::SavingOrder;
  using OnEmpty = CallbackResultOptions::OnEmpty;

  JsonCallbackResult() = default;

  explicit JsonCallbackResult(CallbackResultOptions options);

  void AddValue(T value);

  // Replaces the values of a V2 result.
  void SetValues(std::vector<T> values);

  bool Empty() const;

  bool IsV1() const;
  const T& AsV1() const;
  const auto& AsV2() const;

  bool ShouldSendNil() const;
  bool ShouldSendWrongType() const;

 private:
  std::vector<T> result_;
  CallbackResultOptions options_{OnEmpty::kSendWrongType, SavingOrder::kSaveLast,
                                 kDefaultJsonPathType};
};

class WrappedJsonPath {
 public:
  static constexpr std::string_view kV1PathRootElement = ".";
  static constexpr std::string_view kV2PathRootElement = "$";

  WrappedJsonPath(json::Path json_path, cmn::StringOrView path, JsonPathType path_type);

  WrappedJsonPath(JsonExpression expression, cmn::StringOrView path, JsonPathType path_type);

  template <typename T>
  JsonCallbackResult<T> ExecuteReadOnlyCallback(const JsonType* json_entry,
                                                JsonPathReadOnlyCallback<T> cb,
                                                CallbackResultOptions options) const;

  // Calls `cb` for every match, an inner match before the one that holds it. Nothing is changed if
  // `check` fails for any of them.
  template <typename T>
  OpResult<JsonCallbackResult<std::optional<T>>> ExecuteMutateCallback(
      JsonType* json_entry, JsonPathMutateCallback<T> cb, CallbackResultOptions options,
      JsonPathCheckCallback check) const;

  // Calls `cb` once with all the matches, which are valid only until it returns.
  OpStatus VisitMatches(JsonType* json_entry, absl::FunctionRef<void(json::PathMatches*)> cb) const;

  bool IsLegacyModePath() const;

  bool RefersToRootElement() const;

  // Returns true if this is internal implementation of json path
  // Check AsJsonPath
  bool HoldsJsonPath() const;

  // Internal implementation of json path
  const json::Path& AsJsonPath() const;
  // Jsoncons implementation of json path
  const JsonExpression& AsJsonExpression() const;

  // Returns the path as a string_view.
  std::string_view Path() const;

 private:
  CallbackResultOptions InitializePathType(CallbackResultOptions options) const;

 private:
  std::variant<json::Path, JsonExpression> parsed_path_;
  cmn::StringOrView path_;
  JsonPathType path_type_ = kDefaultJsonPathType;
};

// Implementation
/******************************************************************/
namespace details {

template <typename T>
void OptionalEmplace(bool keep_defined, std::optional<T> src, std::optional<T>* dest) {
  if (!keep_defined || !dest->has_value()) {
    dest->swap(src);
  }
}

template <typename T> void OptionalEmplace(bool keep_defined, T src, T* dest) {
  if (!keep_defined) {
    *dest = std::move(src);
  }
}

}  // namespace details

inline CallbackResultOptions CallbackResultOptions::DefaultReadOnlyOptions(
    SavingOrder saving_order) {
  return CallbackResultOptions{OnEmpty::kSendNil, saving_order};
}

inline CallbackResultOptions CallbackResultOptions::DefaultMutateOptions() {
  return CallbackResultOptions{OnEmpty::kSendWrongType};
}

template <typename T>
JsonCallbackResult<T>::JsonCallbackResult(CallbackResultOptions options) : options_(options) {
}

template <typename T> void JsonCallbackResult<T>::AddValue(T value) {
  if (result_.empty() || !IsV1()) {
    result_.push_back(std::move(value));
    return;
  }

  details::OptionalEmplace(options_.saving_order == SavingOrder::kSaveFirst, std::move(value),
                           &result_.front());
}

template <typename T> void JsonCallbackResult<T>::SetValues(std::vector<T> values) {
  DCHECK(!IsV1());
  result_ = std::move(values);
}

template <typename T> bool JsonCallbackResult<T>::Empty() const {
  return result_.empty();
}

template <typename T> bool JsonCallbackResult<T>::IsV1() const {
  return options_.path_type == JsonPathType::kLegacy;
}

template <typename T> const T& JsonCallbackResult<T>::AsV1() const {
  return result_.front();
}

template <typename T> const auto& JsonCallbackResult<T>::AsV2() const {
  return result_;
}

template <typename T> bool JsonCallbackResult<T>::ShouldSendNil() const {
  return IsV1() && options_.on_empty == OnEmpty::kSendNil && result_.empty();
}

template <typename T> bool JsonCallbackResult<T>::ShouldSendWrongType() const {
  if (IsV1()) {
    if (result_.empty() && options_.on_empty == OnEmpty::kSendWrongType)
      return true;

    if constexpr (is_optional<T>::value) {
      return !result_.front().has_value();
    }
  }
  return false;
}

inline WrappedJsonPath::WrappedJsonPath(json::Path json_path, cmn::StringOrView path,
                                        JsonPathType path_type)
    : parsed_path_(std::move(json_path)), path_(std::move(path)), path_type_(path_type) {
}

inline WrappedJsonPath::WrappedJsonPath(JsonExpression expression, cmn::StringOrView path,
                                        JsonPathType path_type)
    : parsed_path_(std::move(expression)), path_(std::move(path)), path_type_(path_type) {
}

template <typename T>
JsonCallbackResult<T> WrappedJsonPath::ExecuteReadOnlyCallback(
    const JsonType* json_entry, JsonPathReadOnlyCallback<T> cb,
    CallbackResultOptions options) const {
  JsonCallbackResult<T> read_result{InitializePathType(options)};

  auto eval_callback = [&cb, &read_result](std::string_view path, const JsonType& val) {
    read_result.AddValue(cb(path, val));
  };

  if (HoldsJsonPath()) {
    const auto& json_path = AsJsonPath();
    json::EvaluatePath(json_path, *json_entry,
                       [&eval_callback](std::optional<std::string_view> key, const JsonType& val) {
                         eval_callback(key ? *key : std::string_view{}, val);
                       });
  } else {
    const auto& json_expression = AsJsonExpression();
    json_expression.evaluate(*json_entry, eval_callback);
  }

  return read_result;
}

template <typename T>
OpResult<JsonCallbackResult<std::optional<T>>> WrappedJsonPath::ExecuteMutateCallback(
    JsonType* json_entry, JsonPathMutateCallback<T> cb, CallbackResultOptions options,
    JsonPathCheckCallback check) const {
  JsonCallbackResult<std::optional<T>> mutate_result{InitializePathType(options)};
  OpStatus check_status = OpStatus::OK;

  OpStatus status = VisitMatches(json_entry, [&](json::PathMatches* matches) {
    for (const json::PathMatch& match : *matches) {
      check_status = check(*match.val);
      if (check_status != OpStatus::OK)
        return;
    }

    // The matches are changed in another order than the reply lists them.
    std::vector<std::optional<T>> values(matches->size());
    json::MutateInnerFirst(
        matches, [&](const json::PathMatch& match) { values[match.pos] = cb(match.val).value; });

    if (!mutate_result.IsV1()) {
      mutate_result.SetValues(std::move(values));
      return;
    }

    for (std::optional<T>& value : values) {
      if (value)
        mutate_result.AddValue(std::move(value));
    }
  });

  if (status != OpStatus::OK)
    return status;
  if (check_status != OpStatus::OK)
    return check_status;
  return mutate_result;
}

inline OpStatus WrappedJsonPath::VisitMatches(
    JsonType* json_entry, absl::FunctionRef<void(json::PathMatches*)> cb) const {
  if (HoldsJsonPath()) {
    json::PathMatches matches = json::FindMatches(AsJsonPath(), json_entry);
    cb(&matches);
    return OpStatus::OK;
  }

  using namespace jsoncons::jsonpath;
  using namespace jsoncons::jsonpath::detail;
  using Evaluator = jsonpath_evaluator<JsonType, JsonType&>;
  using ValueType = Evaluator::value_type;
  using Reference = Evaluator::reference;
  using JsonSelector = Evaluator::path_expression_type;

  custom_functions<JsonType> funcs = custom_functions<JsonType>();

  std::error_code ec;
  static_resources static_res(funcs);
  Evaluator e;

  JsonSelector expr = e.compile(static_res, path_.view(), ec);
  if (ec) {
    VLOG(1) << "Failed to mutate json with error: " << ec.message();
    return OpStatus::SYNTAX_ERR;
  }

  // Also owns the temporary values that a path like $.arr.length matches.
  eval_context<ValueType, Reference> resources;

  json::PathMatches matches;
  auto f = [&matches](const basic_path_node<char>& path, JsonType& val) {
    uint32_t level = path.size(), pos = matches.size();
    matches.push_back({&val, level, pos});
  };

  expr.evaluate(resources, *json_entry, JsonSelector::path_node_type{}, *json_entry, std::move(f),
                result_options::nodups | result_options::path);
  cb(&matches);
  return OpStatus::OK;
}

inline bool WrappedJsonPath::IsLegacyModePath() const {
  return path_type_ == JsonPathType::kLegacy;
}

inline bool WrappedJsonPath::RefersToRootElement() const {
  auto path = path_.view();
  return path.empty() || path == kV1PathRootElement || path == kV2PathRootElement;
}

inline bool WrappedJsonPath::HoldsJsonPath() const {
  return std::holds_alternative<json::Path>(parsed_path_);
}

inline const json::Path& WrappedJsonPath::AsJsonPath() const {
  return std::get<json::Path>(parsed_path_);
}

inline const JsonExpression& WrappedJsonPath::AsJsonExpression() const {
  return std::get<JsonExpression>(parsed_path_);
}

inline std::string_view WrappedJsonPath::Path() const {
  return path_.view();
}

inline CallbackResultOptions WrappedJsonPath::InitializePathType(
    CallbackResultOptions options) const {
  if (!options.path_type) {
    options.path_type = path_type_;
  }
  return options;
}

}  // namespace dfly
