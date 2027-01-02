//
// Copyright RIME Developers
// Distributed under the BSD License
//
// Script translator
//
// 2011-07-10 GONG Chen <chen.sst@gmail.com>
//
#include <rime/gear/script_translator.h>
#include <algorithm>
#include <cmath>
#include <optional>
#include <tuple>
#include <boost/algorithm/string/join.hpp>
#include <utf8.h>
#include <rime/composition.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/schema.h>
#include <rime/dict/corrector.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/schema_resource_validation.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/english_composition.h>
#include <rime/gear/english_translator.h>
#include <rime/gear/fixed_word_lookup.h>
#include <rime/gear/reverse_lookup_translator.h>
#include <rime/gear/script_translation.h>
#include <rime/gear/user_rank.h>

namespace rime {
namespace {

bool IsSingleCharacter(const DictEntry& word) {
  return word.code.size() == 1 &&
         utf8::distance(word.text.begin(), word.text.end()) == 1;
}

bool IsLongEnglishCode(std::string_view code) {
  return std::count_if(code.begin(), code.end(), IsEnglishLetter) >=
         kLongEnglishWordLength;
}

bool HasAdjacentShortEnglishWords(const ComposedSentence& sentence,
                                  std::string_view input) {
  if (sentence.type() != "english_sentence" || sentence.explicit_english())
    return false;
  const auto is_short = [&](const ComposedWord& word) {
    const auto raw =
        input.substr(word.start - sentence.start(), word.end - word.start);
    return raw.size() == 2 &&
           std::all_of(raw.begin(), raw.end(), IsEnglishLetter);
  };
  const auto& words = sentence.words();
  return std::adjacent_find(words.begin(), words.end(),
                            [&](const auto& a, const auto& b) {
                              return is_short(a) && is_short(b);
                            }) != words.end();
}

struct EnglishRun {
  size_t begin;
  size_t end;
  bool complete;
  bool has_long_word = false;
  bool fixed = false;

  // A short code or weak AUX elsewhere in the sentence says nothing about
  // this run. Compare only the Chinese components it would replace.
  bool BeatsChinese(const Sentence& sentence,
                    bool higher_score,
                    const ScriptTranslation& spelling) const {
    if (!complete)
      return false;
    if (has_long_word && higher_score)
      return true;
    size_t word_end = sentence.start();
    bool fixed_starts_with_single = false;
    for (size_t i = 0; i < sentence.size() && word_end < end; ++i) {
      const size_t word_begin = word_end;
      word_end += sentence.word_lengths()[i];
      if (word_end <= begin)
        continue;
      const auto& word = sentence.components()[i];
      if (fixed && word_end < end) {
        if (higher_score)
          return true;
        if (word_begin == begin)
          fixed_starts_with_single = IsSingleCharacter(word);
      }
      if (higher_score && IsSingleCharacter(word))
        return true;
      if (word.code.size() < 2 || word.abbreviated_auxiliary ||
          word.quality_len >= word_end - word_begin)
        continue;
      // At a language boundary an abbreviated syllable may belong to a
      // longer word, e.g. linux|xi tong vs li nu|x xi|ton g. Check whether
      // the Chinese path needs the abbreviation inside this run.
      if (begin <= word_begin && word_end <= end)
        return true;
      const auto vertices = spelling.SpellingVertices(sentence);
      if (vertices.size() != sentence.code().size() + 1)
        continue;
      const auto& edges = spelling.syllable_graph().edges;
      for (size_t j = 1; j < vertices.size(); ++j) {
        if (vertices[j - 1] < std::max(begin, word_begin) ||
            vertices[j] > std::min(end, word_end))
          continue;
        // These vertices and syllable IDs were recovered from this graph.
        const auto& edge = edges.at(vertices[j - 1] - sentence.start())
                               .at(vertices[j] - sentence.start())
                               .at(sentence.code()[j - 1]);
        if (!edge.auxiliary_chars && !edge.is_correction &&
            (edge.type == kWeakSpelling || edge.type == kAbbreviation))
          return true;
      }
    }
    // An exact fixed term can replace an aligned reading that starts with a
    // standalone character. Crossing a stronger word boundary needs evidence.
    return fixed_starts_with_single && word_end == end;
  }

  bool CoversLoosePair(const Sentence& sentence) const {
    size_t word_end = sentence.start();
    bool previous = false;
    for (size_t i = 0; i < sentence.size() && word_end < end; ++i) {
      word_end += sentence.word_lengths()[i];
      if (word_end <= begin)
        continue;
      const bool single = IsSingleCharacter(sentence.components()[i]);
      if (single && previous)
        return true;
      previous = single;
    }
    return false;
  }
};

struct EnglishEvidence {
  size_t start;
  size_t end;
  // Direct dictionary words have no sentence score.
  std::optional<double> sentence_weight;
  vector<EnglishRun> runs;

  bool ConflictsWith(const Candidate& candidate,
                     const ScriptTranslation& spelling,
                     const Poet& poet) const {
    const auto* sentence = dynamic_cast<const Sentence*>(&candidate);
    if (!sentence || sentence->start() != start || sentence->end() > end)
      return false;
    bool conflict;
    if (sentence->end() != end) {
      // A partial guess can end in the middle of an exact English run.
      conflict =
          std::any_of(runs.begin(), runs.end(), [&](const EnglishRun& run) {
            return run.complete && run.begin < sentence->end() &&
                   sentence->end() < run.end && run.CoversLoosePair(*sentence);
          });
    } else if (!sentence_weight) {
      conflict = !spelling.HasUncorrectedFullSpelling(*sentence, true) ||
                 runs.front().CoversLoosePair(*sentence);
    } else {
      // Compare paths over the same input. A single convincing English run
      // cannot justify unrelated fragments in the rest of the sentence.
      const bool higher_score = *sentence_weight > sentence->weight();
      conflict =
          std::all_of(runs.begin(), runs.end(), [&](const EnglishRun& run) {
            return run.BeatsChinese(*sentence, higher_score, spelling);
          });
    }
    return conflict && !poet.HasExactSentence(sentence->text());
  }
};

EnglishEvidence CompositionEvidence(const ComposedSentence& sentence,
                                    std::string_view input) {
  EnglishEvidence evidence{
      sentence.start(), sentence.end(), sentence.weight(), {}};
  const auto& words = sentence.words();
  for (size_t i = 0; i < words.size();) {
    if (words[i].source == ComposedWord::Source::kFixed) {
      evidence.runs.push_back(
          {words[i].start, words[i].end, true, false, true});
      ++i;
      continue;
    }
    if (words[i].source == ComposedWord::Source::kChinese) {
      ++i;
      continue;
    }
    const size_t first = i;
    bool complete = true;
    bool has_long_word = false;
    do {
      const auto raw = input.substr(words[i].start - sentence.start(),
                                    words[i].end - words[i].start);
      has_long_word |= IsLongEnglishCode(raw);
      complete &= words[i].entry->remaining_code_length == 0;
      ++i;
    } while (i < words.size() &&
             words[i].source == ComposedWord::Source::kEnglish);
    const auto begin = words[first].start;
    const auto end = words[i - 1].end;
    evidence.runs.push_back({begin, end, complete, has_long_word});
  }
  return evidence;
}

// Remove conflicting guesses without taking dictionary words out of the menu.
class ChineseSentenceFilter : public CacheTranslation {
 public:
  ChineseSentenceFilter(an<Translation> translation,
                        an<ScriptTranslation> spelling,
                        EnglishEvidence english,
                        const Poet& poet)
      : CacheTranslation(std::move(translation)),
        spelling_(std::move(spelling)),
        english_(std::move(english)),
        poet_(poet) {
    SkipConflicts();
  }

  bool Next() override {
    CacheTranslation::Next();
    SkipConflicts();
    return !exhausted();
  }

 private:
  void SkipConflicts() {
    while (auto candidate = Candidate::GetGenuineCandidate(Peek())) {
      if (!english_.ConflictsWith(*candidate, *spelling_, poet_))
        return;
      CacheTranslation::Next();
    }
  }

  an<ScriptTranslation> spelling_;
  EnglishEvidence english_;
  const Poet& poet_;
};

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

bool IsDirectCharacterAuxiliary(const Phrase& phrase,
                                const ScriptTranslation& spelling) {
  return phrase.is_exact_match() && phrase.code().size() == 1 &&
         (phrase.entry().abbreviated_auxiliary ||
          (spelling.HasUncorrectedFullSpelling(phrase, true) &&
           !spelling.HasUncorrectedFullSpelling(phrase)));
}

class ChineseMatches : public CacheTranslation {
 public:
  ChineseMatches(an<Translation> translation,
                 double initial_quality,
                 double first_word_margin,
                 bool long_english_word,
                 an<ScriptTranslation> short_auxiliary)
      : CacheTranslation(std::move(translation)),
        initial_quality_(initial_quality),
        first_word_margin_(first_word_margin),
        long_english_word_(long_english_word),
        short_auxiliary_(std::move(short_auxiliary)) {}

  bool Next() override {
    first_word_margin_ = 0.;
    return CacheTranslation::Next();
  }

  int Compare(an<Translation> other, const CandidateList& candidates) override {
    const auto han = Peek();
    const auto english = other ? other->Peek() : nullptr;
    if (!han || !english || han->start() != english->start() ||
        han->end() != english->end())
      return Translation::Compare(other, candidates);
    if (english->type() == "english_completion" && han->type() != "completion")
      return -1;
    if (short_auxiliary_ && english->type() == "english") {
      const auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(han));
      if (phrase && IsDirectCharacterAuxiliary(*phrase, *short_auxiliary_))
        return -1;
    }
    if (han->type() == "completion" && english->type() == "english" &&
        As<Phrase>(Candidate::GetGenuineCandidate(english)))
      return 1;
    if (first_word_margin_ > 0. && english->type() == "english" &&
        han->quality() + first_word_margin_ >= english->quality())
      return -1;
    if (auto sentence = As<Sentence>(Candidate::GetGenuineCandidate(han));
        sentence && sentence->size() > 0) {
      // Compare a complete long word with the probability of the whole
      // competing path. Averaging by word count rewards fragmented readings.
      const double weight = long_english_word_ && english->type() == "english"
                                ? sentence->weight()
                                : sentence->weight() / sentence->size();
      const double score = initial_quality_ + 1. + std::exp(weight);
      return score < english->quality() ? 1 : -1;
    }
    return han->compare(*english);
  }

 private:
  double initial_quality_;
  double first_word_margin_;
  bool long_english_word_;
  an<ScriptTranslation> short_auxiliary_;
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
    LoadSources(config);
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
    LoadAuxiliarySuffixSources(config);
    config->GetBool(name_space_ + "/enable_aux_yield", &enable_aux_yield_);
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
  enable_aux_yield_ &= direct_aux_mode_ == DirectAuxMode::kChar;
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

bool ScriptTranslator::SharesManualOrderWith(const Memory* source) const {
  return english_translator_ && english_translator_.get() == source;
}

void ScriptTranslator::LoadSources(Config* config) {
  vector<WordSourceConfig> sources;
  if (!LoadWordSources(config, name_space_, &sources) || sources.empty())
    return;
  auto* factory =
      dynamic_cast<DictionaryComponent*>(Dictionary::Require("dictionary"));
  if (!factory)
    return;
  for (const auto& source : sources) {
    const auto& ns = source.name_space;
    Ticket ticket(engine_, ns);
    // Keep the shared table pinned while the source binds its own Prism.
    const auto tables = factory->LoadTables(ticket);
    if (tables.empty())
      continue;
    if (!source.legacy_english && !tables.front()->uses_english_codes()) {
      the<Dictionary> dictionary(factory->Create(ticket));
      if (dictionary && dictionary->Load())
        fixed_sources_.push_back(
            std::make_unique<FixedWordSource>(ticket, std::move(dictionary)));
      continue;
    }
    if (english_translator_) {
      LOG(ERROR) << name_space_ << " already has an English source; ignoring "
                 << ns;
      continue;
    }
    english_translator_ = std::make_unique<EnglishTranslator>(ticket);
    double quality = initial_quality_ + 1.;  // quality of a full spelling
    config->GetDouble(ns + "/initial_quality", &quality);
    english_translator_->set_initial_quality(quality);
    config->GetDouble(ns + "/first_chinese_word_margin",
                      &first_chinese_word_margin_);
    config->GetBool(ns + "/compose_mixed", &compose_mixed_english_);
    config->GetBool(ns + "/allow_ambiguous", &allow_ambiguous_mixed_english_);
  }
}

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
  const bool at_input_end =
      segment.end == end_of_input && context->caret_pos() == end_of_input;
  const bool use_window =
      max_sentences_ && !legacy_corrector &&
      direct_aux_mode == DirectAuxMode::kOff &&
      (suffix ? suffix->end == context->caret_pos() : at_input_end);
  if (!use_window) {
    sentence_window_.reset();
  } else if (!sentence_window_ || sentence_window_->start != segment.start) {
    sentence_window_ = std::make_unique<SentenceWindow>(*dict_, segment.start);
  }
  // the translator should survive translations it creates
  auto translation = [&](an<const AuxiliarySuffixLookup> lookup = nullptr) {
    return New<ScriptTranslation>(
        this, legacy_corrector, poet_.get(), input, segment.start, end_of_input,
        max_sentences_, sentence_cutoff_threshold_, use_direct_char_aux,
        std::move(lookup), charset);
  };
  if (!auxiliary_suffix.empty()) {
    auto lookups = LookupAuxiliarySuffix(auxiliary_suffix);
    auto* window = sentence_window_.get();
    std::optional<SentenceWindow> shared_window;
    if (!window && lookups.size() > 1)
      window = &shared_window.emplace(*dict_, segment.start);
    vector<an<Translation>> matches;
    for (const auto& lookup : lookups) {
      auto branch = translation(lookup);
      an<Translation> words;
      if (branch->Evaluate(dict_.get(),
                           user_dict_available ? user_dict_.get() : nullptr,
                           window)) {
        words = branch;
        if (contextual_suggestions_)
          words = poet_->ContextualWeighted(words, input, segment.start, this);
      }
      if (words && !words->exhausted())
        matches.push_back(std::move(words));
    }
    return MergeAuxiliarySuffixTranslations(matches);
  }
  auto result = translation();
  const bool try_key_edits =
      use_key_correction && input.size() >= 2 && !suffix &&
      segment.start + input.size() == segment.end && at_input_end;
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
  if (suffix)
    return ordinary;
  if (result->charset_rejected_auxiliary()) {
    // Rejected single characters cannot prune the ordinary graph. Their AUX
    // paths may still match existing multi-character dictionary entries.
    auto words = New<ScriptTranslation>(this, legacy_corrector, nullptr, input,
                                        segment.start, end_of_input, 0, 0.0,
                                        true, nullptr, charset, nullptr, true);
    if (words->Evaluate(dict_.get(),
                        user_dict_available ? user_dict_.get() : nullptr)) {
      ordinary = MergeFallback(std::move(ordinary), words);
    }
  }
  if (use_direct_char_aux && ordinary) {
    if (auto completion = result->RecoverTailCompletion(
            *dict_, user_dict_available ? user_dict_.get() : nullptr))
      ordinary = New<DistinctTranslation>(completion + ordinary);
  }
  auto merge_sources = [&](an<Translation> candidates,
                           EnglishTranslator* english,
                           FixedWordLookup& fixed) -> an<Translation> {
    size_t english_last = 0;
    auto words =
        english ? english->QueryWords(input, segment, &english_last) : nullptr;
    const auto english_head = words ? words->Peek() : nullptr;
    if (english_head && english_head->type() == "english_literal") {
      return words;
    }
    const auto whole_english =
        english_head && english_head->type() == "english"
            ? As<Phrase>(Candidate::GetGenuineCandidate(english_head))
            : nullptr;
    const auto head = candidates ? candidates->Peek() : nullptr;
    const auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(head));
    const bool full_coverage = phrase && phrase->start() == segment.start &&
                               phrase->end() == segment.end;
    const bool chinese_word = full_coverage && phrase->is_exact_match() &&
                              (phrase->type() == "phrase" ||
                               IsUserPhraseCandidateType(phrase->type()));

    if (whole_english && candidates && !chinese_word && input.size() > 2) {
      EnglishEvidence evidence{
          english_head->start(),
          english_head->end(),
          std::nullopt,
          {{english_head->start(), english_head->end(), true, false}}};
      candidates = New<ChineseSentenceFilter>(std::move(candidates), result,
                                              std::move(evidence), *poet_);
    } else if (!whole_english && input.size() > 1 &&
               (!fixed.empty() || (english && compose_mixed_english_))) {
      const bool full_spelling =
          full_coverage && result->HasUncorrectedFullSpelling(*phrase);
      const auto han_sentence = As<Sentence>(phrase);
      const bool keep_chinese =
          full_spelling || (full_coverage && han_sentence);
      const bool uppercase =
          std::any_of(input.begin(), input.end(),
                      [](char key) { return key >= 'A' && key <= 'Z'; });
      // A complete English word can also overlap several Chinese words.
      // Skip the search if an attested reading cannot be displaced and
      // the user did not ask for an alternative.
      const bool try_mixed =
          !keep_chinese || allow_ambiguous_mixed_english_ || uppercase ||
          input.find('/') != string::npos ||
          (han_sentence && !poet_->HasExactSentence(han_sentence->text()));
      if (try_mixed) {
        std::optional<EnglishWordLookup> lookup;
        if (english && compose_mixed_english_ && english->dict() &&
            english->dict()->loaded()) {
          lookup.emplace(*english->dict(), input, delimiters_,
                         std::max(1, max_homophones_), true,
                         english->blacklist(), english->UserWords(input),
                         english->enable_completion(), dict_.get());
        }
        auto sentences = result->ComposeMixedSentences(
            *dict_, user_dict_available ? user_dict_.get() : nullptr,
            lookup ? &*lookup : nullptr, fixed);
        if (!sentences.empty()) {
          const auto& first = sentences.front();
          // A chain of unmarked short English words has weak boundaries.
          // Keep it available without displacing a Chinese reading.
          const bool weak_english =
              head && HasAdjacentShortEnglishWords(*first, input);
          // A capital can belong to an AUX code (niR) rather than mark a
          // language switch (ni + R). Only an exact reading that needs AUX
          // can preempt that inferred split. Keep the split as an alternative.
          const bool marked_auxiliary =
              uppercase && first->explicit_english() && use_direct_char_aux &&
              full_coverage && !full_spelling &&
              result->syllable_graph().has_auxiliary &&
              !IsCorrectionCandidate(head) &&
              result->HasUncorrectedFullSpelling(*phrase, true);
          auto filtered = candidates;
          if (filtered && !weak_english && !marked_auxiliary) {
            filtered = New<ChineseSentenceFilter>(
                candidates, result, CompositionEvidence(*first, input), *poet_);
          }
          const bool prefer_english = first->explicit_english() ||
                                      (filtered && filtered->Peek() != head);
          // The English option governs freely composed English words. A
          // dictionary-bound term can coexist with a stronger Chinese reading.
          const bool fixed_reading =
              !fixed.empty() &&
              std::none_of(first->words().begin(), first->words().end(),
                           [](const ComposedWord& word) {
                             return word.source ==
                                    ComposedWord::Source::kEnglish;
                           });
          if (!keep_chinese || prefer_english ||
              allow_ambiguous_mixed_english_ || fixed_reading) {
            const bool full_auxiliary =
                !prefer_english && !keep_chinese && full_coverage &&
                result->syllable_graph().has_auxiliary &&
                result->HasUncorrectedFullSpelling(*phrase, true);
            for (const auto& sentence : sentences) {
              sentence->set_languages(
                  english ? english->language() : nullptr,
                  sentence->type() == "mixed_sentence" ? language() : nullptr);
              sentence->set_quality(
                  head ? std::max(initial_quality_, head->quality())
                       : initial_quality_);
            }
            if (sentences.size() == 1 && !marked_auxiliary) {
              candidates = InsertEnglishCandidate(
                  std::move(filtered), first,
                  prefer_english ||
                      !(keep_chinese || full_auxiliary || weak_english));
            } else {
              auto marked = New<FifoTranslation>();
              if (marked_auxiliary) {
                marked->Append(head);
                filtered->Next();
              }
              for (const auto& sentence : sentences)
                marked->Append(sentence);
              candidates = New<DistinctTranslation>(marked + filtered);
            }
          }
        }
      }
    }
    if (!words)
      return candidates;
    if (!candidates || candidates->exhausted())
      return words;
    const bool short_input = input.size() == kShortEnglishPrefixLength;
    const auto short_auxiliary = short_input && use_direct_char_aux &&
                                         result->syllable_graph().has_auxiliary
                                     ? result
                                     : nullptr;
    const bool show_short_completion =
        short_input && english_head &&
        english_head->type() == "english_completion" && chinese_word &&
        candidates->Peek() == head &&
        !(short_auxiliary &&
          IsDirectCharacterAuxiliary(*phrase, *short_auxiliary)) &&
        !result->HasUncorrectedFullSpelling(*phrase, true);
    if (show_short_completion)
      words->Next();
    const bool long_english_word = whole_english && IsLongEnglishCode(input);
    double first_word_margin = 0.;
    if (first_chinese_word_margin_ > 0. && whole_english) {
      // Reserve the margin for the leading multi-syllable dictionary match
      // from ordinary decoding. Sentence composition and repairs rank as usual.
      const auto first = result->Peek();
      const auto phrase = As<Phrase>(first);
      if (phrase && phrase->code().size() > 1 &&
          (phrase->type() == "phrase" ||
           IsUserPhraseCandidateType(phrase->type())) &&
          first == candidates->Peek() &&
          (!long_english_word ||
           result->HasUncorrectedFullSpelling(*phrase, true))) {
        first_word_margin = first_chinese_word_margin_;
      }
    }
    static const CandidateList empty;
    user_rank::SharedOrder order;
    if (whole_english) {
      order.Extract(candidates, result->LastManualPosition(input.size()),
                    segment.end);
      order.Extract(words, english_last, segment.end);
    }
    auto merged = New<MergedTranslation>(empty);
    *merged += New<ChineseMatches>(std::move(candidates), initial_quality_,
                                   first_word_margin, long_english_word,
                                   short_auxiliary);
    *merged += std::move(words);
    // Keep the leading Chinese reading. Place one English completion beside
    // it when the Chinese spelling still relies on an abbreviation.
    if (show_short_completion)
      return InsertEnglishCandidate(std::move(merged), english_head, false);
    return New<DistinctTranslation>(order.Place(merged));
  };
  auto with_sources = [&](an<Translation> candidates) -> an<Translation> {
    if ((fixed_sources_.empty() && !english_translator_) ||
        context->get_option("ascii_mode"))
      return candidates;
    auto* english = english_translator_.get();
    if (english &&
        (!english->AppliesTo(segment) || english->IsShortCode(input)))
      english = nullptr;
    FixedWordLookup fixed(fixed_sources_, context, segment, input, delimiters_,
                          std::max(1, max_homophones_));
    if (!english && fixed.empty())
      return candidates;
    candidates = merge_sources(std::move(candidates), english, fixed);
    candidates = fixed.MergeWholeWords(std::move(candidates), segment.start);
    if (at_input_end)
      candidates = fixed.MergeCompletions(std::move(candidates), segment.start);
    return english ? english->ApplySpacing(std::move(candidates), input,
                                           segment.start)
                   : candidates;
  };
  auto with_key_correction = [&]() -> an<Translation> {
    if (try_key_edits) {
      ordinary = ApplyKeyCorrection(
          input, segment.start, *result, std::move(ordinary),
          user_dict_available ? user_dict_.get() : nullptr, charset);
    }
    return with_sources(std::move(ordinary));
  };
  if (direct_aux_mode != DirectAuxMode::kWord)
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
      return with_sources(std::move(ordinary));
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
  return with_sources(New<DistinctTranslation>(words));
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
  for (const auto& source : fixed_sources_) {
    if (!source->PrepareSetting(group, values))
      return false;
  }
  for (const auto& reverse : suffix_reverse_lookups_) {
    if (!reverse->PrepareSetting(group, values))
      return false;
  }
  return PreparePrismSetting(dict_.get(), group, values) &&
         (!english_translator_ ||
          english_translator_->PrepareSetting(group, values)) &&
         (group != auxiliary_setting_ ||
          (values.size() == 1 && PrepareAuxiliary(values.front())));
}

bool ScriptTranslator::PrepareForReload() {
  return FinishSession() &&
         (!english_translator_ || english_translator_->PrepareForReload());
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
    const auto candidate =
        Candidate::GetGenuineCandidate(seg.GetSelectedCandidate());
    if (auto mixed = As<ComposedSentence>(candidate);
        mixed && OwnsLanguage(mixed->chinese_language())) {
      for (const auto& word : mixed->words()) {
        if (word.source == ComposedWord::Source::kChinese &&
            !update(*word.entry))
          return false;
      }
      continue;
    }
    auto phrase = As<Phrase>(candidate);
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
