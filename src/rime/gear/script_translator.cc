//
// Copyright RIME Developers
// Distributed under the BSD License
//
// Script translator
//
// 2011-07-10 GONG Chen <chen.sst@gmail.com>
//
#include <rime/gear/script_translator.h>
#include <tuple>
#include <boost/algorithm/string/join.hpp>
#include <rime/composition.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/schema.h>
#include <rime/dict/corrector.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/script_translation.h>

namespace rime {
namespace {

// Give ordinary matches priority over fallback candidates at equal coverage.
class PrimaryMatchTranslation : public CacheTranslation {
 public:
  using CacheTranslation::CacheTranslation;

  int Compare(an<Translation> other, const CandidateList&) override {
    if (!other || other->exhausted())
      return -1;
    auto primary = Peek();
    auto fallback = other->Peek();
    if (!primary || !fallback)
      return 1;
    if (primary->type() != "completion" &&
        primary->start() == fallback->start() &&
        primary->end() == fallback->end())
      return -1;
    return primary->compare(*fallback);
  }
};

}  // namespace

ScriptTranslator::ScriptTranslator(const Ticket& ticket)
    : Translator(ticket), Memory(ticket), TranslatorOptions(ticket) {
  if (!engine_)
    return;
  if (Config* config = engine_->schema()->config()) {
    config->GetInt(name_space_ + "/spelling_hints", &spelling_hints_);
    config->GetInt(name_space_ + "/max_word_length", &max_word_length_);
    config->GetBool(name_space_ + "/always_show_comments",
                    &always_show_comments_);
    config->GetBool(name_space_ + "/enable_correction", &enable_correction_);
    if (!config->GetBool(name_space_ + "/enable_word_completion",
                         &enable_word_completion_)) {
      enable_word_completion_ = enable_completion_;
    }
    config->GetInt(name_space_ + "/max_homophones", &max_homophones_);
    poet_ = std::make_unique<Poet>(language(), config);
    if (an<ConfigList> rules = config->GetList(name_space_ + "/canonicalize")) {
      the<Projection> canonicalizer = std::make_unique<Projection>();
      if (canonicalizer->Load(rules)) {
        canonicalizer_ = std::move(canonicalizer);
      }
    }
    config->GetRawString(name_space_ + "/aux", &auxiliary_type_);
    ParseSettingReference(auxiliary_type_, &auxiliary_setting_);
    if (auxiliary_setting_.empty() &&
        !ResolveResourceReference(config, "auxiliary", &auxiliary_type_))
      auxiliary_type_.clear();
    if (!auxiliary_setting_.empty()) {
      const auto* context = ticket.engine ? ticket.engine->context() : nullptr;
      SettingGroupConfig fallback;
      const auto* types = SettingGroupConfig::Find(
          config, auxiliary_setting_,
          context ? &context->setting_groups() : nullptr, &fallback);
      if (!types || types->mode != SettingGroupConfig::kSingle ||
          types->resource_type != "auxiliary") {
        auxiliary_type_.clear();
        auxiliary_setting_.clear();
      }
    }
    string mode;
    if (config->GetString(name_space_ + "/direct_aux_mode", &mode)) {
      if (mode == "char")
        direct_aux_mode_ = DirectAuxMode::kChar;
      else if (mode == "word")
        direct_aux_mode_ = DirectAuxMode::kWord;
      else if (mode != "off")
        LOG(ERROR) << "invalid direct_aux_mode: " << mode;
    }
  }
  if (enable_correction_) {
    if (auto* corrector = Corrector::Require("corrector")) {
      corrector_.reset(corrector->Create(ticket));
    }
  }
  if (auto* context = engine_ ? engine_->context() : nullptr) {
    window_input_connection_ = context->update_notifier().connect(
        [this](Context* ctx) {
          if (ctx->input().empty())
            sentence_window_.reset();
        },
        boost::signals2::at_front);
    window_option_connection_ = context->option_update_notifier().connect(
        [this](Context*, const string&) { sentence_window_.reset(); },
        boost::signals2::at_front);
    window_delete_connection_ = context->delete_notifier().connect(
        [this](Context*) { sentence_window_.reset(); },
        boost::signals2::at_front);
  }
}

ScriptTranslator::~ScriptTranslator() = default;

an<Translation> ScriptTranslator::MergeFallback(an<Translation> ordinary,
                                                an<Translation> fallback) {
  static const CandidateList no_previous_candidates;
  auto merged = New<MergedTranslation>(no_previous_candidates);
  *merged += New<PrimaryMatchTranslation>(std::move(ordinary));
  *merged += std::move(fallback);
  return New<DistinctTranslation>(merged);
}

an<Translation> ScriptTranslator::Query(const string& input,
                                        const Segment& segment) {
  const auto& suffix = segment.auxiliary_suffix;
  if (!segment.HasAnyTagIn(tags_) || (suffix && !SupportsAuxiliarySuffix()) ||
      !dict_ || !SelectPrism() || !dict_->loaded())
    return nullptr;

  DLOG(INFO) << "input = '" << input << "', [" << segment.start << ", "
             << segment.end << ")";

  if (auto* writer = UserDbWriter())
    writer->FinishSession();

  auto* context = engine_->context();
  string auxiliary_suffix;
  if (suffix) {
    const auto& segmented_input = context->composition().input();
    if (suffix->trigger_start != segment.end ||
        suffix->trigger_start >= suffix->code_start ||
        suffix->code_start > suffix->end ||
        suffix->end > segmented_input.size())
      return nullptr;
    auxiliary_suffix = segmented_input.substr(suffix->code_start,
                                              suffix->end - suffix->code_start);
    if (!auxiliary_suffix.empty() && !LoadAuxiliaryMatcher())
      return nullptr;
  }
  const auto direct_aux_mode = direct_aux_mode_;
  const bool use_direct_char_aux =
      direct_aux_mode == DirectAuxMode::kChar && LoadAuxiliaryMatcher();

  bool user_dict_available =
      user_dict_ && user_dict_->loaded() && !IsUserDictDisabledFor(input);

  const auto charset = MakeCharsetFilter(context, &segment);
  const bool use_key_correction =
      enable_correction_ &&
      (!corrector_ || dynamic_cast<NearSearchCorrector*>(corrector_.get()));
  auto* legacy_corrector = use_key_correction ? nullptr : corrector_.get();
  size_t end_of_input = suffix ? segment.end : context->input().length();
  const bool use_window = max_sentences_ && !suffix && !legacy_corrector &&
                          direct_aux_mode == DirectAuxMode::kOff &&
                          segment.end == end_of_input &&
                          context->caret_pos() == end_of_input;
  if (!use_window) {
    sentence_window_.reset();
  } else if (!sentence_window_ || sentence_window_->start != segment.start) {
    sentence_window_ = std::make_unique<SentenceWindow>(*dict_, segment.start);
  }
  // the translator should survive translations it creates
  auto result = New<ScriptTranslation>(
      this, legacy_corrector, poet_.get(), input, segment.start, end_of_input,
      max_sentences_, sentence_cutoff_threshold_, use_direct_char_aux,
      std::move(auxiliary_suffix), charset);
  const bool try_key_edits =
      use_key_correction && input.size() >= 2 && !suffix &&
      segment.start + input.size() == segment.end &&
      segment.end == end_of_input && context->caret_pos() == end_of_input;
  if (try_key_edits && use_direct_char_aux)
    result->CacheAuxiliaryMatches();
  an<Translation> ordinary;
  if (result->Evaluate(dict_.get(),
                       user_dict_available ? user_dict_.get() : nullptr,
                       sentence_window_.get())) {
    ordinary = New<DistinctTranslation>(result);
    if (contextual_suggestions_)
      ordinary =
          poet_->ContextualWeighted(ordinary, input, segment.start, this);
  }
  if (!suffix && result->charset_rejected_auxiliary()) {
    // Rejected single characters cannot prune the ordinary graph. Their AUX
    // paths may still match existing multi-character dictionary entries.
    auto words = New<ScriptTranslation>(this, legacy_corrector, nullptr, input,
                                        segment.start, end_of_input, 0, 0.0,
                                        true, string{}, charset, nullptr, true);
    if (words->Evaluate(dict_.get(),
                        user_dict_available ? user_dict_.get() : nullptr)) {
      ordinary = MergeFallback(std::move(ordinary), words);
    }
  }
  auto with_key_correction = [&]() -> an<Translation> {
    if (!try_key_edits)
      return ordinary;
    return ApplyKeyCorrection(
        input, segment.start, *result, std::move(ordinary),
        user_dict_available ? user_dict_.get() : nullptr, charset);
  };
  if (suffix || direct_aux_mode != DirectAuxMode::kWord)
    return with_key_correction();

  const size_t end = segment.start + input.size();
  // An exact abbreviation should not lose to a shorter spelling plus AUX.
  if (ordinary) {
    const auto phrase =
        As<Phrase>(Candidate::GetGenuineCandidate(ordinary->Peek()));
    if (phrase && phrase->start() == segment.start && phrase->end() == end &&
        phrase->is_exact_match() &&
        phrase->entry().remaining_code_length == 0 &&
        (phrase->type() == "phrase" ||
         IsUserPhraseCandidateType(phrase->type())) &&
        result->HasTwoSingleLetterSyllables(*phrase)) {
      return ordinary;
    }
  }
  if (!LoadAuxiliaryMatcher())
    return with_key_correction();

  auto words = QueryDirectWordAuxiliary(input, segment.start, charset);
  if (!words)
    return with_key_correction();
  if (ordinary) {
    const bool complete = result->CanHaveCompleteTail();
    auto has_complete_tail = [result](const Phrase& phrase) {
      return result->HasCompleteTail(phrase);
    };
    words = MergeDirectWordAuxiliary(ordinary, words, end, complete,
                                     std::move(has_complete_tail));
  }
  return New<DistinctTranslation>(words);
}

uint32_t ScriptTranslator::fuzzy_mask() const {
  return dict_ ? dict_->fuzzy_mask() : 0;
}

bool ScriptTranslator::SelectPrism() {
  if (!engine_ || !dict_)
    return false;
  bool changed = false;
  if (!TranslatorOptions::SelectPrism(dict_.get(), engine_->context(),
                                      user_dict_.get(), &changed)) {
    return false;
  }
  if (changed) {
    auxiliary_matcher_.reset();
    sentence_window_.reset();
  }

  return true;
}

bool ScriptTranslator::PrepareSetting(const string& group,
                                      const vector<string>& values) {
  sentence_window_.reset();
  return PreparePrismSetting(dict_.get(), group, values) &&
         (group != auxiliary_setting_ ||
          (values.size() == 1 && PrepareAuxiliary(values.front())));
}

bool ScriptTranslator::CollectSelectedPhrase(Context* ctx, DictEntry* entry) {
  bool previous_was_prefix = true;
  size_t end = 0;
  size_t segments = 0;
  for (const auto& seg : ctx->composition()) {
    if (seg.start == seg.end)
      continue;
    const bool prefix = seg.HasUserPrefixSelection();
    if (!previous_was_prefix || !seg.HasUserSelection() || seg.start != end)
      return false;
    if (segments == 0 && !prefix)
      return false;
    auto phrase =
        As<Phrase>(Candidate::GetGenuineCandidate(seg.GetSelectedCandidate()));
    if (!OwnsPhrase(phrase) || As<Sentence>(phrase) ||
        !phrase->is_exact_match() || phrase->code().empty())
      return false;
    entry->text += phrase->text();
    entry->code.insert(entry->code.end(), phrase->code().begin(),
                       phrase->code().end());
    ++segments;
    end = seg.end;
    previous_was_prefix = prefix;
  }
  return segments >= 2 && end == ctx->input().size() &&
         (max_word_length_ <= 0 ||
          entry->code.size() <= static_cast<size_t>(max_word_length_));
}

bool ScriptTranslator::WritePhrase(Memory* writer,
                                   const DictEntry& entry,
                                   bool learn) {
  if (writer == this && learn) {
    CommitEntry commit(this);
    static_cast<DictEntry&>(commit) = entry;
    commit.elements.push_back(&entry);
    return commit.Save();
  }
  auto write = [&](const DictEntry& canonical) {
    return (!learn || writer->StartSession()) &&
           writer->user_dict()->RecordPhrase(canonical, learn);
  };
  if (writer == this)
    return write(entry);
  // Shared databases store syllable strings. Each translator's numeric
  // syllable IDs belong to its own dictionary.
  DictEntry normalized;
  normalized.text = entry.text;
  return user_dict_->GetEntryCode(entry, &normalized.custom_code) &&
         write(normalized);
}

bool ScriptTranslator::LearnFromCommit(Context* ctx, Memory* writer) {
  if (!dict_ || !dict_->loaded() || ctx->get_option("dumb") ||
      IsUserDictDisabledFor(ctx->input()))
    return true;

  const bool learn = user_dict_->automatic_learning_enabled();
  DictEntry selected;
  if (ctx->composition().size() > 1 && CollectSelectedPhrase(ctx, &selected)) {
    if (dict_->Contains(selected.code, selected.text))
      return !learn || WritePhrase(writer, selected, true);
    // Candidate lookups use the committed UserDB view. Publish a new word
    // before the next composition, independently of pending frequency edits.
    return Memory::FinishSharedSession(writer->user_dict()) &&
           WritePhrase(writer, selected, learn) &&
           (!learn || writer->FinishSession());
  }
  if (!learn)
    return true;

  // An assembled sentence supplies existing words to tune. Its concatenated
  // text is only saved when the user has selected the parts explicitly.
  auto compare_entries = [](const DictEntry* left, const DictEntry* right) {
    return std::tie(left->code, left->text) <
           std::tie(right->code, right->text);
  };
  set<const DictEntry*, decltype(compare_entries)> learned(compare_entries);
  const DictEntry* first = nullptr;
  auto update = [&](const DictEntry& entry) {
    if (entry.code.empty() ||
        (max_word_length_ > 0 &&
         entry.code.size() > static_cast<size_t>(max_word_length_)))
      return true;
    // Ordinary one-candidate commits need no deduplication container entries.
    if (!first)
      first = &entry;
    else if ((first->code == entry.code && first->text == entry.text) ||
             !learned.insert(&entry).second)
      return true;
    return WritePhrase(writer, entry, true);
  };
  for (const auto& seg : ctx->composition()) {
    auto phrase =
        As<Phrase>(Candidate::GetGenuineCandidate(seg.GetSelectedCandidate()));
    if (!OwnsPhrase(phrase))
      continue;
    if (auto sentence = As<Sentence>(phrase)) {
      for (const auto& word : sentence->components()) {
        if (!update(word))
          return false;
      }
    } else if (!update(phrase->entry())) {
      return false;
    }
  }
  return true;
}

string ScriptTranslator::FormatPreedit(const string& preedit) {
  string result = preedit;
  preedit_formatter_.Apply(&result);
  return result;
}

string ScriptTranslator::Spell(const Code& code) {
  string result;
  vector<string> syllables;
  if (!dict_ || !dict_->Decode(code, &syllables) || syllables.empty())
    return result;
  result = boost::algorithm::join(syllables, string(1, delimiters_.at(0)));
  comment_formatter_.Apply(&result);
  return result;
}

string ScriptTranslator::GetPrecedingText(size_t start) const {
  return !contextual_suggestions_ ? string()
         : start > 0 ? engine_->context()->composition().GetTextBefore(start)
                     : engine_->context()->commit_history().latest_text();
}

bool ScriptTranslator::Memorize(const CommitEntry& commit_entry) {
  return user_dict_ && user_dict_->UpdateEntry(commit_entry, 1);
}

string ScriptTranslator::SyllableReading(SyllableId id) {
  Code code;
  code.push_back(id);
  vector<string> syllables;
  return dict_ && dict_->Decode(code, &syllables) && !syllables.empty()
             ? std::move(syllables.front())
             : string{};
}

}  // namespace rime
