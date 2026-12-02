//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/script_auxiliary.h>
#include <string_view>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/dict/auxiliary_db.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/auxiliary_matcher.h>
#include <rime/gear/script_translation.h>
#include <rime/gear/script_translator.h>

namespace rime {

bool DirectWordAuxiliary::Matches(const DictEntry& entry) const {
  return entry.IsExactMatch() && entry.remaining_code_length == 0 &&
         matcher->MatchWord(entry.text, code);
}

namespace {

// Keep the normal translation lazy. Only when a matching word-AUX branch
// exists do we distinguish a complete final syllable from a weak spelling.
// Defer weak full-span candidates only if the graph has a possible complete
// tail, so a high-weight abbreviation cannot hide a complete match.
class DirectWordAuxiliaryTranslation : public Translation {
 public:
  DirectWordAuxiliaryTranslation(
      an<Translation> ordinary,
      an<Translation> auxiliary,
      size_t end,
      bool can_have_complete_tail,
      function<bool(const Phrase&)> has_complete_tail)
      : ordinary_(std::move(ordinary)),
        auxiliary_(std::move(auxiliary)),
        end_(end),
        can_have_complete_tail_(can_have_complete_tail),
        has_complete_tail_(std::move(has_complete_tail)) {}

  bool Next() override {
    switch (Select()) {
      case kOrdinary:
        ordinary_->Next();
        break;
      case kAuxiliary:
        auxiliary_->Next();
        break;
      case kDeferred:
        deferred_.pop_front();
        break;
      case kUnselected:
        return false;
    }
    source_ = kUnselected;
    set_exhausted(ordinary_->exhausted() && auxiliary_->exhausted() &&
                  deferred_.empty());
    return !exhausted();
  }

  an<Candidate> Peek() override {
    switch (Select()) {
      case kOrdinary:
        return ordinary_->Peek();
      case kAuxiliary:
        return auxiliary_->Peek();
      case kDeferred:
        return deferred_.front();
      case kUnselected:
        return nullptr;
    }
    return nullptr;
  }

 private:
  enum Source { kUnselected, kOrdinary, kAuxiliary, kDeferred };

  Source Select() {
    if (source_ != kUnselected)
      return source_;
    if (!auxiliary_->exhausted()) {
      if (can_have_complete_tail_) {
        while (!ordinary_->exhausted()) {
          auto candidate = ordinary_->Peek();
          // ScriptTranslation emits full-span buckets before shorter ones.
          // Never scan the rest of the normal candidate stream.
          if (!candidate || candidate->end() != end_)
            break;
          const auto phrase =
              As<Phrase>(Candidate::GetGenuineCandidate(candidate));
          if (phrase && phrase->is_exact_match() &&
              phrase->entry().remaining_code_length == 0 &&
              (phrase->type() == "phrase" || phrase->type() == "user_phrase") &&
              has_complete_tail_(*phrase)) {
            return source_ = kOrdinary;
          }
          deferred_.push_back(std::move(candidate));
          ordinary_->Next();
        }
        can_have_complete_tail_ = false;
      }
      return source_ = kAuxiliary;
    }
    if (!deferred_.empty())
      return source_ = kDeferred;
    return source_ = ordinary_->exhausted() ? kUnselected : kOrdinary;
  }

  an<Translation> ordinary_;
  an<Translation> auxiliary_;
  size_t end_;
  bool can_have_complete_tail_;
  function<bool(const Phrase&)> has_complete_tail_;
  deque<an<Candidate>> deferred_;
  Source source_ = kUnselected;
};

}  // namespace

an<Translation> MergeDirectWordAuxiliary(
    const an<Translation>& ordinary,
    const an<Translation>& auxiliary,
    size_t end,
    bool can_have_complete_tail,
    function<bool(const Phrase&)> has_complete_tail) {
  return New<DirectWordAuxiliaryTranslation>(ordinary, auxiliary, end,
                                             can_have_complete_tail,
                                             std::move(has_complete_tail));
}

an<Translation> ScriptTranslator::QueryDirectWordAuxiliary(
    const string& input,
    size_t start,
    const DictTextFilter& charset) {
  auto words = New<UnionTranslation>();
  const std::string_view raw(input);
  for (size_t length = 1; length < raw.size(); ++length) {
    const size_t split = raw.size() - length;
    const auto code = raw.substr(split);
    if (!auxiliary_db_->HasCode(code))
      continue;
    auto auxiliary = New<DirectWordAuxiliary>(
        DirectWordAuxiliary{string(code), auxiliary_matcher_});
    auto branch = New<ScriptTranslation>(this, nullptr, nullptr, input, start,
                                         start + raw.size(), 0, 0.0, false,
                                         string{}, charset, auxiliary);
    auto* user_dict = user_dict_ && user_dict_->loaded() &&
                              !IsUserDictDisabledFor(input.substr(0, split))
                          ? user_dict_.get()
                          : nullptr;
    if (branch->Evaluate(dict_.get(), user_dict))
      *words += branch;
  }
  return words->exhausted() ? nullptr : words;
}

ScriptTranslator::DirectAuxMode ScriptTranslator::GetDirectAuxMode() const {
  if (direct_aux_setting_.empty())
    return direct_aux_mode_;
  const auto& values = engine_->context()->setting_values(direct_aux_setting_);
  if (!values.empty()) {
    if (values.front() == "char")
      return DirectAuxMode::kChar;
    if (values.front() == "word")
      return DirectAuxMode::kWord;
  }
  return DirectAuxMode::kOff;
}

bool ScriptTranslator::PrepareAuxiliary(const string& value) {
  if (auxiliary_databases_.count(value))
    return true;
  auto database = AuxiliaryDb::OpenShared(value);
  if (!database)
    return false;
  auxiliary_databases_.emplace(value, std::move(database));
  return true;
}

bool ScriptTranslator::LoadAuxiliaryMatcher() {
  string selected = auxiliary_type_;
  if (!auxiliary_setting_.empty()) {
    const auto& values = engine_->context()->setting_values(auxiliary_setting_);
    selected = values.empty() ? string() : values.front();
  }
  if (selected != active_auxiliary_type_) {
    auxiliary_matcher_.reset();
    auxiliary_db_.reset();
    active_auxiliary_type_ = selected;
  }
  if (auxiliary_matcher_)
    return true;
  if (selected.empty())
    return false;
  if (!auxiliary_db_) {
    if (!auxiliary_setting_.empty()) {
      if (!PrepareAuxiliary(selected))
        return false;
      auxiliary_db_ = auxiliary_databases_.at(selected);
    } else {
      auxiliary_db_ = AuxiliaryDb::OpenShared(selected);
      if (!auxiliary_db_)
        return false;
    }
  }
  auxiliary_matcher_ =
      std::make_shared<AuxiliaryMatcher>(dict_.get(), auxiliary_db_);
  return true;
}

}  // namespace rime
