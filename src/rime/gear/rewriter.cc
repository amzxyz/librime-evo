//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/rewriter.h>

#include <algorithm>
#include <limits>
#include <set>
#include <utility>

#include <rime/candidate.h>
#include <rime/algo/strings.h>
#include <rime/composition.h>
#include <rime/config.h>
#include <rime/config/resource_config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/gear/script_translation.h>
#include <rime/schema.h>
#include <rime/service.h>
#include <rime/translation.h>

namespace rime {
namespace {

void ReadStringList(Config* config, const string& key, vector<string>* values) {
  values->clear();
  const auto item = config->GetItem(key);
  if (auto value = As<ConfigValue>(item)) {
    if (!value->str().empty()) {
      values->push_back(value->str());
    }
    return;
  }
  if (auto list = As<ConfigList>(item)) {
    for (size_t i = 0; i < list->size(); ++i) {
      if (auto value = As<ConfigValue>(list->GetAt(i))) {
        if (!value->str().empty()) {
          values->push_back(value->str());
        }
      }
    }
  }
}
// Repeated keys yield ordered alternatives; the optional third column
// annotates an item and never becomes part of the committed text.
an<Candidate> LookupItem(const RewriteResult& value,
                         const string& type,
                         size_t start,
                         size_t end,
                         const set<string>& disabled_types) {
  const auto tab = value.value.find('\t');
  const auto text = value.value.substr(0, tab);
  const auto comment =
      tab == string::npos ? string() : value.value.substr(tab + 1);
  if (text.empty() || disabled_types.count(comment))
    return nullptr;
  return New<SimpleCandidate>(type, start, end, text, comment, value.preedit);
}
}  // namespace

class RewriterTranslation : public PrefetchTranslation {
 public:
  RewriterTranslation(an<Translation> translation,
                      const Rewriter* rewriter,
                      std::shared_ptr<const Rewriter::RuntimeState> state,
                      size_t segment_start,
                      bool has_segment_range)
      : PrefetchTranslation(translation),
        rewriter_(rewriter),
        state_(std::move(state)),
        segment_start_(segment_start),
        has_segment_range_(has_segment_range) {}

 protected:
  bool Replenish() override {
    auto candidate = translation_->Peek();
    translation_->Next();
    if (!candidate) {
      return false;
    }
    const size_t candidate_rank = candidate_rank_++;
    if (!rewriter_->Transform(*state_, candidate, &cache_, candidate_rank,
                              segment_start_, has_segment_range_)) {
      cache_.push_back(candidate);
    }
    return !cache_.empty();
  }

 private:
  const Rewriter* rewriter_;
  std::shared_ptr<const Rewriter::RuntimeState> state_;
  size_t segment_start_ = 0;
  bool has_segment_range_ = false;
  size_t candidate_rank_ = 0;
};

class RewriterLookupTranslation : public Translation {
 public:
  RewriterLookupTranslation(an<Translation> translation,
                            const Rewriter* rewriter,
                            std::shared_ptr<const Rewriter::RuntimeState> state,
                            Context* context,
                            size_t start,
                            size_t end,
                            size_t page_size)
      : translation_(translation),
        rewriter_(rewriter),
        state_(std::move(state)),
        context_(context),
        start_(start),
        end_(end) {
    BuildInjectedCandidates();
    PrepareLeadingCandidates(page_size);
    PrepareNext();
  }

  an<Candidate> Peek() override { return current_; }

  bool Next() override {
    if (exhausted()) {
      return false;
    }
    if (current_is_injected_) {
      ++injected_index_;
      if (!release_all_ && injected_index_ >= front_limit_) {
        injected_index_ = injected_.size();
      }
    } else {
      ++regular_yielded_;
    }
    current_.reset();
    PrepareNext();
    return !exhausted();
  }

 private:
  void BuildInjectedCandidates() {
    if (!context_ || context_->input().empty()) {
      return;
    }

    if (end_ <= start_ || end_ > context_->input().size()) {
      return;
    }

    const string& context_input = context_->input();
    const std::string_view input(context_input.data() + start_, end_ - start_);
    vector<RewriteResult> values;
    if (!rewriter_->RewriteWithPreedit(*state_, input, &values)) {
      return;
    }
    const auto& options = rewriter_->options_;
    for (const auto& value : values) {
      if (auto item = LookupItem(value, options.candidate_type, start_, end_,
                                 options.disabled_types))
        injected_.push_back(std::move(item));
    }
    front_limit_ = std::min(rewriter_->options_.insert_count, injected_.size());
  }

  void PrepareLeadingCandidates(size_t page_size) {
    const auto& types = rewriter_->options_.promote_on_types;
    if (injected_.empty() || types.empty())
      return;
    // Only inspect the leading group on the first page. A normal match ends
    // the group, and codes without an abbreviation keep the original stream.
    for (size_t i = 0; i < page_size && !translation_->exhausted(); ++i) {
      auto candidate = translation_->Peek();
      if (!candidate)
        break;
      if (candidate->start() == start_ && candidate->end() == end_ &&
          IsCorrectionCandidate(candidate)) {
        corrections_.push_back(std::move(candidate));
      } else if (types.count(candidate->type())) {
        deferred_.push_back(std::move(candidate));
      } else {
        break;
      }
      translation_->Next();
    }
    if (!deferred_.empty()) {
      insertion_started_ = true;
      release_all_ = true;
      front_limit_ = injected_.size();
    }
  }

  void PrepareNext() {
    while (!current_) {
      if (!corrections_.empty()) {
        current_ = std::move(corrections_.front());
        corrections_.pop_front();
        current_is_injected_ = false;
        break;
      }

      if (!injected_.empty() && injected_index_ < injected_.size()) {
        if (release_all_ || insertion_started_) {
          current_ = injected_[injected_index_];
          current_is_injected_ = true;
          break;
        }
        const bool has_regular_candidate =
            regular_yielded_ > 0 || !translation_->exhausted();
        if (has_regular_candidate) {
          const size_t before = rewriter_->options_.insert_position > 0
                                    ? rewriter_->options_.insert_position - 1
                                    : 0;
          if (regular_yielded_ >= before) {
            insertion_started_ = true;
            current_ = injected_[injected_index_];
            current_is_injected_ = true;
            break;
          }
        }
      }

      if (!deferred_.empty()) {
        current_ = std::move(deferred_.front());
        deferred_.pop_front();
        current_is_injected_ = false;
        break;
      }

      if (!translation_->exhausted()) {
        current_ = translation_->Peek();
        translation_->Next();
        current_is_injected_ = false;
        if (current_) {
          break;
        }
        continue;
      }

      if (!insertion_started_ && !injected_.empty()) {
        if (regular_yielded_ == 0) {
          if (!rewriter_->options_.fallback_on_empty) {
            set_exhausted(true);
            break;
          }
          release_all_ = true;
          front_limit_ = injected_.size();
        }
        insertion_started_ = true;
        if (injected_index_ < front_limit_) {
          current_ = injected_[injected_index_];
          current_is_injected_ = true;
          break;
        }
      }

      set_exhausted(true);
      break;
    }
  }

  an<Translation> translation_;
  const Rewriter* rewriter_;
  std::shared_ptr<const Rewriter::RuntimeState> state_;
  Context* context_;
  size_t start_;
  size_t end_;
  vector<an<Candidate>> injected_;
  CandidateQueue corrections_;
  CandidateQueue deferred_;
  an<Candidate> current_;
  size_t injected_index_ = 0;
  size_t front_limit_ = 0;
  size_t regular_yielded_ = 0;
  bool insertion_started_ = false;
  bool release_all_ = false;
  bool current_is_injected_ = false;
};

Rewriter::Rewriter(const Ticket& ticket) : Filter(ticket), TagMatching(ticket) {
  if (name_space_.empty() || name_space_ == "filter") {
    name_space_ = "rewriter";
  }
  LoadConfig();

  if (options_.enable_sentence && engine_ && engine_->context()) {
    Context* context = engine_->context();
    commit_connection_ = context->commit_notifier().connect(
        [this](Context*) { ClearSentenceCache(); });
    abort_connection_ = context->abort_notifier().connect(
        [this](Context*) { ClearSentenceCache(); });
    update_connection_ =
        context->update_notifier().connect([this](Context* ctx) {
          if (!ctx || ctx->input().empty() || !ctx->IsComposing()) {
            ClearSentenceCache();
          }
        });
  }
}

Rewriter::~Rewriter() {
  commit_connection_.disconnect();
  abort_connection_.disconnect();
  update_connection_.disconnect();
  ClearSentenceCache();
}

void Rewriter::LoadConfig() {
  if (!engine_ || !engine_->schema() || !engine_->schema()->config()) {
    return;
  }
  Config* config = engine_->schema()->config();
  string data;
  if (config->GetString(name_space_ + "/data", &data) &&
      ResolveResourceReference(config, "rewrite", &data))
    resource_ = RewriteResource::Require(data);
  if (!resource_)
    LOG(WARNING) << "rewriter@" << name_space_
                 << " has no valid data resource.";

  const auto option_item = config->GetItem(name_space_ + "/option");
  if (auto value = As<ConfigValue>(option_item)) {
    if (value->str() == "true") {
      options_.always_on = true;
    } else if (!value->str().empty() && value->str() != "false") {
      options_.option_names.push_back(value->str());
    }
  } else if (auto list = As<ConfigList>(option_item)) {
    for (size_t i = 0; i < list->size(); ++i) {
      if (auto value = As<ConfigValue>(list->GetAt(i))) {
        if (!value->str().empty()) {
          options_.option_names.push_back(value->str());
        }
      }
    }
  }

  string mode;
  config->GetString(name_space_ + "/mode", &mode);
  if (mode == "replace") {
    options_.mode = Mode::kReplace;
  } else if (mode == "comment") {
    options_.mode = Mode::kComment;
  } else if (mode == "lookup" || mode == "abbrev") {
    options_.mode = Mode::kLookup;
    if (mode == "lookup") {
      options_.candidate_type = name_space_;
      options_.insert_count = std::numeric_limits<size_t>::max();
    } else {
      // The former abbreviation mode only matched the segment input.
      options_.candidate_type = "abbrev";
      options_.source = Options::Source::kInput;
    }
  } else {
    options_.mode = Mode::kDerive;
  }

  string output;
  config->GetString(name_space_ + "/output", &output);
  vector<string> match;
  ReadStringList(config, name_space_ + "/match_source", &match);
  if (output == "aux_menu")
    options_.output = Output::kAuxMenu;
  else if (output == "tips")
    options_.output = Output::kTips;
  else if (!output.empty() && output != "menu") {
    LOG(ERROR) << "invalid rewriter output for " << name_space_;
    resource_.reset();
    return;
  }
  if (match == vector<string>{"input", "candidate"})
    options_.source = Options::Source::kInputThenCandidate;
  else if (match == vector<string>{"input"})
    options_.source = Options::Source::kInput;
  else if (match == vector<string>{"candidate"})
    options_.source = Options::Source::kCandidate;
  else if (!match.empty()) {
    LOG(ERROR) << "invalid rewriter match_source for " << name_space_;
    resource_.reset();
    return;
  }
  vector<string> disabled;
  ReadStringList(config, name_space_ + "/disabled_types", &disabled);
  options_.disabled_types.insert(disabled.begin(), disabled.end());
  if (auto settings = config->GetMap(name_space_ + "/exclude_settings")) {
    for (const auto& item : *settings) {
      vector<string> values;
      ReadStringList(config, name_space_ + "/exclude_settings/" + item.first,
                     &values);
      for (auto& value : values) {
        if (!value.empty() && value.front() == '$')
          value.erase(0, 1);
        options_.excluded_settings.emplace_back(item.first, std::move(value));
      }
    }
  }
  config->GetBool(name_space_ + "/fallback_to_main",
                  &options_.fallback_to_main);
  config->GetBool(name_space_ + "/enable_sentence", &options_.enable_sentence);
  config->GetBool(name_space_ + "/fallback_on_empty",
                  &options_.fallback_on_empty);
  config->GetBool(name_space_ + "/ascii_lowercase_fallback",
                  &options_.ascii_lowercase_fallback);

  string comment_source;
  config->GetString(name_space_ + "/comment_source", &comment_source);
  if (comment_source == "text") {
    options_.comment_source = CommentSource::kText;
  } else if (comment_source == "inherit") {
    options_.comment_source = CommentSource::kInherit;
  }
  config->GetString(name_space_ + "/comment_template",
                    &options_.comment_template);
  config->GetString(name_space_ + "/candidate_type", &options_.candidate_type);
  if (options_.candidate_type == "preserve") {
    options_.candidate_type.clear();
  }

  vector<string> excluded;
  ReadStringList(config, name_space_ + "/excluded_types", &excluded);
  options_.excluded_types.insert(excluded.begin(), excluded.end());

  vector<string> promoted;
  ReadStringList(config, name_space_ + "/promote_on_types", &promoted);
  options_.promote_on_types.insert(promoted.begin(), promoted.end());

  int value = 0;
  if (config->GetInt(name_space_ + "/insert_position", &value) && value > 0) {
    options_.insert_position = static_cast<size_t>(value);
  }
  if (config->GetInt(name_space_ + "/insert_count", &value) && value > 0) {
    options_.insert_count = static_cast<size_t>(value);
  }
}

bool Rewriter::AppliesToSegment(Segment* segment) {
  has_segment_range_ = false;
  if (!segment || !TagsMatch(segment)) {
    return false;
  }
  segment_start_ = segment->start;
  segment_end_ = segment->end;
  has_segment_range_ = true;
  return true;
}

bool Rewriter::Active() const {
  if (!engine_ || !engine_->context())
    return false;
  for (const auto& [group, value] : options_.excluded_settings)
    if (engine_->context()->setting_selected(group, value))
      return false;
  if (options_.always_on) {
    return true;
  }
  for (const auto& option_name : options_.option_names) {
    if (engine_->context()->get_option(option_name)) {
      return true;
    }
  }
  return false;
}

std::shared_ptr<const Rewriter::RuntimeState> Rewriter::EnsureState() {
  return resource_ ? resource_->Acquire() : nullptr;
}

void Rewriter::ClearSentenceCache() {
  for (auto& lane : sentence_lanes_) {
    lane.Reset();
  }
}

Rewriter::SentenceLane* Rewriter::PrepareSentenceLane(
    const RuntimeState& state,
    size_t candidate_rank,
    size_t segment_start,
    bool has_segment_range) const {
  if (!options_.enable_sentence || candidate_rank >= kSentenceCacheLanes) {
    return nullptr;
  }

  auto& lane = sentence_lanes_[candidate_rank];
  const uint64_t generation = state.generation();
  if (!lane.valid || lane.store_generation != generation ||
      lane.has_segment_range != has_segment_range ||
      (has_segment_range && lane.segment_start != segment_start) ||
      lane.stages.size() != state.stage_count()) {
    lane.Reset();
    lane.valid = true;
    lane.has_segment_range = has_segment_range;
    lane.segment_start = segment_start;
    lane.store_generation = generation;
    lane.stages.resize(state.stage_count());
  }
  return &lane;
}

bool Rewriter::Rewrite(const RuntimeState& state,
                       std::string_view text,
                       vector<string>* values,
                       size_t candidate_rank,
                       size_t segment_start,
                       bool has_segment_range) const {
  if (!options_.enable_sentence) {
    const bool matched = state.Lookup(text, values);
    if (matched || !options_.ascii_lowercase_fallback ||
        text.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") ==
            std::string_view::npos) {
      return matched;
    }
    string lowercase(text);
    for (char& ch : lowercase) {
      if (ch >= 'A' && ch <= 'Z') {
        ch += 'a' - 'A';
      }
    }
    return state.Lookup(lowercase, values);
  }
  if (!values)
    return false;
  values->clear();
  auto* lane = PrepareSentenceLane(state, candidate_rank, segment_start,
                                   has_segment_range);
  string output;
  const bool matched =
      state.ConvertSentence(text, &output, lane ? &lane->stages : nullptr);
  if (lane && lane->RetainedBytes() > kMaxSentenceCacheBytes)
    lane->Reset();
  if (matched)
    values->push_back(std::move(output));
  return matched;
}

bool Rewriter::RewriteWithPreedit(const RuntimeState& state,
                                  std::string_view text,
                                  vector<RewriteResult>* values) const {
  return state.LookupWithPreedit(text, values);
}

const string& Rewriter::CandidateType(const an<Candidate>& candidate) const {
  return options_.candidate_type.empty() ? candidate->type()
                                         : options_.candidate_type;
}

string Rewriter::ApplyCommentTemplate(const string& value) const {
  if (options_.comment_template.empty()) {
    return value;
  }
  string result = options_.comment_template;
  const size_t pos = result.find("%s");
  if (pos == string::npos) {
    return value;
  }
  result.replace(pos, 2, value);
  return result;
}

string Rewriter::DerivedComment(const an<Candidate>& candidate) const {
  string comment;
  switch (options_.comment_source) {
    case CommentSource::kText:
      comment = candidate->text();
      break;
    case CommentSource::kInherit:
      comment = candidate->comment();
      break;
    case CommentSource::kNone:
    default:
      return string();
  }
  return comment.empty() ? string() : ApplyCommentTemplate(comment);
}

bool Rewriter::Transform(const RuntimeState& state,
                         const an<Candidate>& candidate,
                         CandidateQueue* result,
                         size_t candidate_rank,
                         size_t segment_start,
                         bool has_segment_range) const {
  // Apply() already gates the translation on the current option state. Avoid
  // querying Context::get_option() again for every candidate in the hot path.
  if (!candidate || !result) {
    return false;
  }
  if (options_.excluded_types.find(candidate->type()) !=
      options_.excluded_types.end()) {
    return false;
  }

  vector<string> values;
  if (!Rewrite(state, candidate->text(), &values, candidate_rank, segment_start,
               has_segment_range)) {
    return false;
  }

  if (options_.mode == Mode::kComment) {
    const string comment = ApplyCommentTemplate(strings::join(values, " "));
    result->push_back(New<ShadowCandidate>(candidate, candidate->type(),
                                           candidate->text(), comment, false));
    return true;
  }

  const string comment = DerivedComment(candidate);
  const bool derive_mode =
      options_.mode == Mode::kDerive || options_.mode == Mode::kLookup;
  if (derive_mode) {
    result->push_back(candidate);
  }

  const string& type = CandidateType(candidate);
  for (const auto& value : values) {
    // The compiler deduplicates values for each key. The only duplicate that
    // matters here is a derive result equal to the original candidate.
    if (value.empty() || (derive_mode && value == candidate->text())) {
      continue;
    }
    if (options_.mode == Mode::kLookup) {
      auto item = LookupItem({value, {}}, type, candidate->start(),
                             candidate->end(), options_.disabled_types);
      if (item && item->text() != candidate->text())
        result->push_back(std::move(item));
    } else {
      result->push_back(
          New<ShadowCandidate>(candidate, type, value, comment, false));
    }
  }

  if (options_.mode == Mode::kReplace && result->empty()) {
    result->push_back(candidate);
  }
  return true;
}

an<Translation> Rewriter::Apply(an<Translation> translation,
                                CandidateList* candidates) {
  (void)candidates;
  const bool has_segment_range = has_segment_range_;
  const size_t segment_start = segment_start_;
  const size_t segment_end = segment_end_;
  has_segment_range_ = false;

  if (!translation) {
    return translation;
  }
  if (!Active()) {
    if (options_.enable_sentence) {
      ClearSentenceCache();
    }
    return translation;
  }
  auto state = EnsureState();
  if (!state) {
    if (options_.enable_sentence) {
      ClearSentenceCache();
    }
    return translation;
  }
  auto* context = engine_ ? engine_->context() : nullptr;
  // Older frontends keep their menu-only paths. Pure messages must never
  // become selectable, even when there is no panel consumer.
  if (!context->panel().enabled() &&
      (options_.output == Output::kTips ||
       (options_.mode == Mode::kLookup && options_.output == Output::kAuxMenu &&
        !options_.fallback_to_main)))
    return translation;
  if (context->panel().enabled() && options_.output != Output::kMenu) {
    if (!has_segment_range || context->composition().empty() ||
        context->composition().back().start != segment_start ||
        context->composition().back().end != segment_end ||
        segment_end > context->input().size())
      return translation;
    auto& panel = context->panel();
    // Pin the resource, not the filter or the engine. This producer never
    // reads its own output or advances the main translation.
    auto publish = [state, options = options_, source = name_space_,
                    generation = panel.generation(), segment_start,
                    segment_end](Panel& target, const string& key,
                                 const an<Candidate>& cand) {
      vector<RewriteResult> values;
      if (!key.empty() &&
          (!cand || !options.excluded_types.count(cand->type()))) {
        if (options.enable_sentence) {
          string converted;
          if (state->ConvertSentence(key, &converted))
            values.push_back({std::move(converted), {}});
        } else if (!state->LookupWithPreedit(key, &values) &&
                   options.ascii_lowercase_fallback) {
          string lower = key;
          for (auto& ch : lower)
            if (ch >= 'A' && ch <= 'Z')
              ch += 'a' - 'A';
          if (lower != key)
            state->LookupWithPreedit(lower, &values);
        }
      }
      if (options.output == Output::kTips) {
        target.SetTip(source, values.empty() ? string() : values.front().value,
                      "info", 0, generation);
        return !values.empty();
      }
      CandidateList items;
      for (const auto& value : values) {
        auto item = LookupItem(
            value,
            options.candidate_type.empty() ? source : options.candidate_type,
            segment_start, cand ? cand->end() : segment_end,
            options.disabled_types);
        if (item && (!cand || item->text() != key))
          items.push_back(std::move(item));
      }
      const bool found = !items.empty();
      target.Publish(source, std::move(items), options.fallback_to_main,
                     generation);
      return found;
    };
    const auto match = options_.source;
    if (match != Options::Source::kCandidate) {
      const auto key =
          context->input().substr(segment_start, segment_end - segment_start);
      if (publish(panel, key, nullptr) || match == Options::Source::kInput)
        return translation;
    }
    panel.OnHighlight([publish = std::move(publish)](
                          Panel& target, const an<Candidate>& cand) {
      publish(target, cand ? cand->text() : string(), cand);
    });
    return translation;
  }
  if (options_.mode == Mode::kLookup &&
      options_.source != Options::Source::kCandidate) {
    if (!context || !has_segment_range) {
      return translation;
    }
    return New<RewriterLookupTranslation>(translation, this, std::move(state),
                                          context, segment_start, segment_end,
                                          engine_->schema()->page_size());
  }
  return New<RewriterTranslation>(translation, this, std::move(state),
                                  segment_start, has_segment_range);
}
}  // namespace rime
