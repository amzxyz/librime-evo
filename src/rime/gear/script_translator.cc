//
// Copyright RIME Developers
// Distributed under the BSD License
//
// Script translator
//
// 2011-07-10 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <iterator>
#include <optional>
#include <stack>
#include <cmath>
#include <string_view>
#include <tuple>
#include <boost/algorithm/string/join.hpp>
#include <boost/range/adaptor/reversed.hpp>
#include <rime/common.h>
#include <rime/composition.h>
#include <rime/candidate.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/language.h>
#include <rime/schema.h>
#include <rime/translation.h>
#include <rime/algo/syllabifier.h>
#include <utf8.h>
#include <rime/dict/corrector.h>
#include <rime/dict/auxiliary_db.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/poet.h>
#include <rime/gear/auxiliary_matcher.h>
#include <rime/gear/script_translator.h>
#include <rime/gear/translator_commons.h>
#include <rime/gear/user_rank.h>

namespace rime {

// static const char* quote_left = "\xef\xbc\x88";
// static const char* quote_right = "\xef\xbc\x89";

namespace {

struct SyllabifyTask {
  const Code& code;
  const SyllableGraph& graph;
  size_t target_pos;
  function<void(SyllabifyTask* task,
                size_t depth,
                size_t current_pos,
                size_t next_pos)>
      push;
  function<void(SyllabifyTask* task, size_t depth)> pop;
  vector<string> characters{};
  bool require_complete_tail = false;
};

static vector<string> SplitCharacters(const string& text) {
  vector<string> result;
  for (auto p = text.begin(); p != text.end();) {
    const auto begin = p;
    utf8::next(p, text.end());
    result.emplace_back(begin, p);
  }
  return result;
}

static bool syllabify_dfs(SyllabifyTask* task,
                          size_t depth,
                          size_t current_pos) {
  if (depth == task->code.size()) {
    return current_pos == task->target_pos;
  }
  SyllableId syllable_id = task->code.at(depth);
  auto index = task->graph.indices.find(current_pos);
  if (index == task->graph.indices.end())
    return false;
  auto spellings = index->second.find(syllable_id);
  if (spellings == index->second.end())
    return false;
  // The spelling index lists longer interpretations first.
  for (const auto* props : spellings->second) {
    if (props->end_pos > task->target_pos)
      continue;
    // Earlier syllables may be abbreviated. Only the newly completed
    // syllable decides whether ordinary input should outrank word AUX.
    if (task->require_complete_tail &&
        (props->is_correction ||
         (depth + 1 == task->code.size() && props->type >= kAbbreviation)))
      continue;
    if (props->auxiliary_chars && !task->characters.empty() &&
        (depth >= task->characters.size() ||
         !props->auxiliary_chars->count(task->characters[depth])))
      continue;
    task->push(task, depth, current_pos, props->end_pos);
    if (syllabify_dfs(task, depth + 1, props->end_pos))
      return true;
    task->pop(task, depth);
  }
  return false;
}

struct DirectWordAuxiliary {
  string code;
  std::shared_ptr<AuxiliaryMatcher> matcher;

  bool Matches(const DictEntry& entry) const {
    return entry.IsExactMatch() && entry.remaining_code_length == 0 &&
           matcher->MatchWord(entry.text, code);
  }
};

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

}  // anonymous namespace

class ScriptSyllabifier : public PhraseSyllabifier {
 public:
  ScriptSyllabifier(ScriptTranslator* translator,
                    Corrector* corrector,
                    const string& input,
                    size_t start,
                    std::shared_ptr<AuxiliaryMatcher> auxiliary,
                    const DictTextFilter& charset,
                    size_t word_auxiliary_length)
      : translator_(translator),
        input_(input),
        start_(start),
        word_auxiliary_length_(word_auxiliary_length),
        syllabifier_(translator->delimiters(),
                     !word_auxiliary_length && translator->enable_completion(),
                     translator->strict_spelling(),
                     translator->canonicalizer()) {
    syllabifier_.SetFuzzyMask(translator->fuzzy_mask());
    if (corrector) {
      syllabifier_.EnableCorrection(corrector);
    }
    if (auxiliary) {
      syllabifier_.SetAuxiliaryLookup(
          [this, auxiliary, charset](std::string_view input,
                                     const vector<Prism::Match>& prefixes,
                                     vector<AuxGraphMatch>* out) {
            auxiliary->Lookup(input, prefixes, out,
                              charset ? DictTextFilter([&](const string& text) {
                                if (charset(text))
                                  return true;
                                charset_rejected_auxiliary_ = true;
                                return false;
                              })
                                      : DictTextFilter{});
          });
    }
  }

  virtual Spans Syllabify(const Phrase* phrase);
  string SyllableReading(SyllableId id) override;
  size_t BuildSyllableGraph(Prism& prism, const prism::SpellingView* view);
  string GetPreeditString(const Phrase& cand) const;
  string GetOriginalSpelling(const Phrase& cand) const;
  bool IsCorrection(const Code& code, size_t code_length) const;
  bool CanHaveCompleteTail() const;
  bool HasCompleteTail(const Phrase& phrase) const;
  bool HasTwoSingleLetterSyllables(const DictEntry& entry,
                                   size_t spelling_end) const;

  bool CanSpellWord(const DictEntry& word, size_t begin, size_t end) const {
    return !SyllableVertices(word.code, begin, end, word.text).empty();
  }

  const string& input() const { return input_; }
  const SyllableGraph& syllable_graph() const { return syllable_graph_; }
  bool charset_rejected_auxiliary() const {
    return charset_rejected_auxiliary_;
  }

 protected:
  vector<size_t> SyllableVertices(const Code& code,
                                  size_t begin,
                                  size_t end,
                                  const string& text) const;
  ScriptTranslator* translator_;
  string input_;
  size_t start_;
  size_t word_auxiliary_length_;
  Syllabifier syllabifier_;
  SyllableGraph syllable_graph_;
  bool charset_rejected_auxiliary_ = false;
};

class SentenceWindow {
 public:
  static constexpr size_t kTailSyllables = 5;
  explicit SentenceWindow(Dictionary& dictionary, size_t start)
      : cache(dictionary), start(start) {}

  void Remember(const string& input, const Sentence& sentence) {
    if (sentence.code().size() < kTailSyllables) {
      previous.reset();
      return;
    }
    previous_input = input;
    previous = New<Sentence>(sentence);
    previous->set_syllabifier(nullptr);
  }

  Dictionary::LookupCache cache;
  size_t start;
  string previous_input;
  an<Sentence> previous;
};

constexpr size_t kMinPrunedRunLength = 5;

struct AmbiguousInitialRun {
  size_t start;
  size_t end;

  size_t length() const { return end - start; }
};

class ScriptTranslation : public Translation {
 public:
  ScriptTranslation(ScriptTranslator* translator,
                    Corrector* corrector,
                    Poet* poet,
                    const string& input,
                    size_t start,
                    size_t end_of_input,
                    int max_sentences,
                    double sentence_cutoff_threshold,
                    bool use_direct_char_aux,
                    string auxiliary_suffix,
                    DictTextFilter charset,
                    an<const DirectWordAuxiliary> word_auxiliary = nullptr,
                    bool auxiliary_words_only = false)
      : translator_(translator),
        poet_(poet),
        start_(start),
        end_of_input_(end_of_input),
        syllabifier_(New<ScriptSyllabifier>(
            translator,
            corrector,
            input,
            start,
            use_direct_char_aux ? translator->auxiliary_matcher() : nullptr,
            auxiliary_words_only ? DictTextFilter{} : charset,
            word_auxiliary ? word_auxiliary->code.size() : 0)),
        max_sentences_(max_sentences),
        sentence_cutoff_threshold_(sentence_cutoff_threshold),
        enable_correction_(corrector),
        auxiliary_suffix_(std::move(auxiliary_suffix)),
        word_auxiliary_(std::move(word_auxiliary)),
        auxiliary_words_only_(auxiliary_words_only),
        charset_(std::move(charset)) {
    set_exhausted(true);
  }
  bool Evaluate(Dictionary* dict,
                UserDictionary* user_dict,
                SentenceWindow* window = nullptr);
  bool charset_rejected_auxiliary() const {
    return syllabifier_->charset_rejected_auxiliary();
  }
  bool CanHaveCompleteTail() const {
    return syllabifier_->CanHaveCompleteTail();
  }
  bool HasCompleteTail(const Phrase& phrase) const {
    return syllabifier_->HasCompleteTail(phrase);
  }
  bool HasTwoSingleLetterSyllables(const Phrase& phrase) const {
    return syllabifier_->HasTwoSingleLetterSyllables(phrase.entry(),
                                                     phrase.end() - start_);
  }
  virtual bool Next();
  virtual an<Candidate> Peek();

 protected:
  bool CheckEmpty();
  size_t word_auxiliary_length() const {
    return word_auxiliary_ ? word_auxiliary_->code.size() : 0;
  }
  bool IsNormalSpelling() const;
  bool PrepareCandidate();
  template <class QueryResult>
  void EnrollEntries(map<int, DictEntryList>& entries_by_end_pos,
                     const an<QueryResult>& query_result,
                     bool auxiliary_fallback = false);
  WordGraph PrepareForMakingSentence(
      Dictionary* dict,
      UserDictionary* user_dict,
      const vector<AmbiguousInitialRun>& ambiguous_runs,
      Dictionary::LookupCache* first_lookup,
      SentenceWindow* window);
  size_t ReuseSentencePrefix(Dictionary& dict,
                             SentenceWindow& window,
                             const vector<AmbiguousInitialRun>& ambiguous_runs,
                             WordGraph* graph);
  an<Sentence> MakeSentence(const WordGraph& graph);
  deque<an<Sentence>> MakeSentences(const WordGraph& graph);

  ScriptTranslator* translator_;
  Poet* poet_;
  size_t start_;
  size_t end_of_input_;
  an<ScriptSyllabifier> syllabifier_;

  an<DictEntryCollector> phrase_;
  an<UserDictEntryCollector> user_phrase_;
  deque<an<Sentence>> sentences_;

  an<Phrase> candidate_ = nullptr;
  size_t candidate_index_ = 0;
  enum CandidateSource {
    kUninitialized,
    kUserPhrase,
    kSysPhrase,
    kSentence,
  };
  CandidateSource candidate_source_ = kUninitialized;

  DictEntryCollector::reverse_iterator phrase_iter_;
  UserDictEntryCollector::reverse_iterator user_phrase_iter_;

  const size_t max_corrections_ = 4;
  size_t correction_count_ = 0;
  int max_sentences_ = 1;
  double sentence_cutoff_threshold_ = 0.1;

  bool enable_correction_;
  string auxiliary_suffix_;
  an<const DirectWordAuxiliary> word_auxiliary_;
  bool auxiliary_words_only_;
  DictTextFilter charset_;
};

// ScriptTranslator implementation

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
    poet_.reset(new Poet(language(), config));
    if (an<ConfigList> rules = config->GetList(name_space_ + "/canonicalize")) {
      the<Projection> canonicalizer(new Projection());
      if (canonicalizer->Load(rules)) {
        canonicalizer_ = std::move(canonicalizer);
      }
    }
    config->GetString(name_space_ + "/aux", &auxiliary_type_);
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
      if (ParseSettingReference(mode, &direct_aux_setting_)) {
        // Resolve from the session before translating.
      } else if (mode == "char")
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

void ScriptTranslator::GetCodeChoices(const string& input,
                                      const Segment& segment,
                                      vector<CodeChoice>* result) {
  vector<CodeChoiceDetail> details;
  GetCodeChoiceDetails(input, segment, &details);
  for (auto& item : details)
    result->push_back(std::move(item));
}

bool ScriptTranslator::AppliesToCodeChoice(const Segment& segment) {
  return segment.HasAnyTagIn(tags_) && dict_ && SelectPrism() &&
         dict_->loaded();
}

vector<string> ScriptTranslator::CodeChoiceSyllables(const string& code) {
  if (canonicalizer_) {
    string normalized = code;
    canonicalizer_->Apply(&normalized);
    return dict_->CodeChoiceSyllables(normalized);
  }
  return dict_->CodeChoiceSyllables(code);
}

void ScriptTranslator::GetCodeChoiceDetails(const string& input,
                                            const Segment& segment,
                                            vector<CodeChoiceDetail>* result) {
  if (input.empty() || !AppliesToCodeChoice(segment) || canonicalizer_)
    return;
  auto& prism = *dict_->prism();
  if (!prism.HasCodeChoices())
    return;
  // Only complete edges on a viable native syllable path are selectable.
  Syllabifier syllabifier(delimiters_, enable_completion_, strict_spelling_);
  SyllableGraph graph;
  syllabifier.SetFuzzyMask(dict_->fuzzy_mask());
  syllabifier.BuildSyllableGraph(input, prism, &graph, dict_->spelling_view());
  const char delimiter =
      delimiters_.find('\'') != string::npos ? '\'' : delimiters_.front();
  for (const auto& start : graph.edges) {
    const size_t initial_count = result->size();
    bool has_refinements = false;
    size_t begin = start.first;
    while (begin < input.size() &&
           delimiters_.find(input[begin]) != string::npos)
      ++begin;
    for (auto edge = start.second.rbegin(); edge != start.second.rend();
         ++edge) {
      if (std::none_of(edge->second.begin(), edge->second.end(),
                       [](const auto& spelling) {
                         return spelling.second.type < kCompletion &&
                                !spelling.second.is_correction;
                       }))
        continue;
      size_t end = edge->first;
      while (end > begin && delimiters_.find(input[end - 1]) != string::npos)
        --end;
      if (end <= begin)
        continue;
      const bool delimited =
          end != edge->first ||
          (end < input.size() && delimiters_.find(input[end]) != string::npos);
      const auto code = std::string_view(input).substr(begin, end - begin);
      auto make_choice = [&](std::string_view label) {
        string replacement;
        if (begin && delimiters_.find(input[begin - 1]) == string::npos)
          replacement += delimiter;
        replacement += label;
        if (end == input.size() || delimiters_.find(input[end]) == string::npos)
          replacement += delimiter;
        return CodeChoice{segment.start + begin, segment.start + end,
                          string(label), std::move(replacement)};
      };
      prism::CodeChoiceLayer unprepared;
      const auto* layer = dict_->QueryCodeChoiceLayer(code, &unprepared);
      if (layer) {
        const bool additional_prefix = has_refinements;
        for (const auto& item : *layer) {
          result->push_back({make_choice(item.code), item.display.Resolve(code),
                             item.nested, additional_prefix,
                             item.confirmation});
          has_refinements |= !item.confirmation;
        }
      }
      if (delimited)
        break;
    }
    if (result->size() != initial_count)
      return;
  }
}

void ScriptTranslator::PrepareCodeChoiceLayers() {
  if (!canonicalizer_ && SelectPrism() && dict_->loaded())
    dict_->PrepareCodeChoiceLayers();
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
  const auto direct_aux_mode = GetDirectAuxMode();
  const bool use_direct_char_aux =
      direct_aux_mode == DirectAuxMode::kChar && LoadAuxiliaryMatcher();

  bool user_dict_available =
      user_dict_ && user_dict_->loaded() && !IsUserDictDisabledFor(input);

  const auto charset = MakeCharsetFilter(context, &segment);
  size_t end_of_input = suffix ? segment.end : context->input().length();
  const bool use_window = max_sentences_ && !suffix && !corrector_ &&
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
      this, corrector_.get(), poet_.get(), input, segment.start, end_of_input,
      max_sentences_, sentence_cutoff_threshold_, use_direct_char_aux,
      std::move(auxiliary_suffix), charset);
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
    auto words = New<ScriptTranslation>(this, corrector_.get(), nullptr, input,
                                        segment.start, end_of_input, 0, 0.0,
                                        true, string{}, charset, nullptr, true);
    if (words->Evaluate(dict_.get(),
                        user_dict_available ? user_dict_.get() : nullptr)) {
      static const CandidateList no_previous_candidates;
      auto merged = New<MergedTranslation>(no_previous_candidates);
      if (ordinary)
        *merged += ordinary;
      *merged += words;
      ordinary = New<DistinctTranslation>(merged);
    }
  }
  if (suffix || direct_aux_mode != DirectAuxMode::kWord)
    return ordinary;

  const size_t end = segment.start + input.size();
  // An exact abbreviation should not lose to a shorter spelling plus AUX.
  if (ordinary) {
    const auto phrase =
        As<Phrase>(Candidate::GetGenuineCandidate(ordinary->Peek()));
    if (phrase && phrase->start() == segment.start && phrase->end() == end &&
        phrase->is_exact_match() &&
        phrase->entry().remaining_code_length == 0 &&
        (phrase->type() == "phrase" || phrase->type() == "user_phrase") &&
        result->HasTwoSingleLetterSyllables(*phrase)) {
      return ordinary;
    }
  }
  if (!LoadAuxiliaryMatcher())
    return ordinary;

  auto words = QueryDirectWordAuxiliary(input, segment.start, charset);
  if (!words)
    return ordinary;
  if (ordinary) {
    const bool complete = result->CanHaveCompleteTail();
    auto has_complete_tail = [result](const Phrase& phrase) {
      return result->HasCompleteTail(phrase);
    };
    words = New<DirectWordAuxiliaryTranslation>(ordinary, words, end, complete,
                                                std::move(has_complete_tail));
  }
  return New<DistinctTranslation>(words);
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

bool ScriptTranslator::PrepareSetting(const string& group,
                                      const vector<string>& values) {
  sentence_window_.reset();
  return PreparePrismSetting(dict_.get(), group, values) &&
         (group != auxiliary_setting_ ||
          (values.size() == 1 && PrepareAuxiliary(values.front())));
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
    return writer->FinishSession() && WritePhrase(writer, selected, learn) &&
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

// ScriptSyllabifier implementation

Spans ScriptSyllabifier::Syllabify(const Phrase* phrase) {
  Spans result;
  auto vertices = SyllableVertices(
      phrase->code(), phrase->start() - start_,
      phrase->end() - start_ - word_auxiliary_length_, phrase->text());
  if (!vertices.empty()) {
    if (word_auxiliary_length_) {
      // The suffix advances the phrase's end without adding a syllable.
      vertices.back() = phrase->end();
    }
    result.set_vertices(std::move(vertices));
  }
  return result;
}

string ScriptSyllabifier::SyllableReading(SyllableId id) {
  return translator_->SyllableReading(id);
}

string ScriptTranslator::SyllableReading(SyllableId id) {
  Code code;
  code.push_back(id);
  vector<string> syllables;
  return dict_ && dict_->Decode(code, &syllables) && !syllables.empty()
             ? std::move(syllables.front())
             : string{};
}

vector<size_t> ScriptSyllabifier::SyllableVertices(const Code& code,
                                                   size_t begin,
                                                   size_t end,
                                                   const string& text) const {
  vector<size_t> vertices;
  vertices.reserve(code.size() + 1);
  vertices.push_back(start_);
  SyllabifyTask task{code, syllable_graph_, end,
                     [&](SyllabifyTask*, size_t, size_t, size_t next_pos) {
                       vertices.push_back(start_ + next_pos);
                     },
                     [&](SyllabifyTask*, size_t) { vertices.pop_back(); }};
  if (syllable_graph_.has_auxiliary)
    task.characters = SplitCharacters(text);
  if (!syllabify_dfs(&task, 0, begin))
    vertices.clear();
  return vertices;
}

bool ScriptSyllabifier::HasTwoSingleLetterSyllables(const DictEntry& entry,
                                                    size_t spelling_end) const {
  if (entry.code.size() < 2)
    return false;
  const auto vertices =
      SyllableVertices(entry.code, 0, spelling_end, entry.text);
  const auto& delimiters = translator_->delimiters();
  size_t count = 0;
  for (size_t i = 1; i < vertices.size(); ++i) {
    const auto spelling = std::string_view(input_).substr(
        vertices[i - 1] - start_, vertices[i] - vertices[i - 1]);
    const auto first = spelling.find_first_not_of(delimiters);
    if (first == std::string_view::npos ||
        spelling.find_first_not_of(delimiters, first + 1) !=
            std::string_view::npos) {
      continue;
    }
    const auto letter = spelling[first];
    if ((('a' <= letter && letter <= 'z') ||
         ('A' <= letter && letter <= 'Z')) &&
        ++count == 2) {
      return true;
    }
  }
  return false;
}

size_t ScriptSyllabifier::BuildSyllableGraph(Prism& prism,
                                             const prism::SpellingView* view) {
  if (!word_auxiliary_length_)
    return syllabifier_.BuildSyllableGraph(input_, prism, &syllable_graph_,
                                           view);
  return syllabifier_.BuildSyllableGraph(
      input_.substr(0, input_.size() - word_auxiliary_length_), prism,
      &syllable_graph_, view);
}

bool ScriptSyllabifier::CanHaveCompleteTail() const {
  if (syllable_graph_.interpreted_length != input_.size())
    return false;
  for (const auto& vertex : syllable_graph_.indices) {
    for (const auto& spelling : vertex.second) {
      for (const auto* props : spelling.second) {
        if (props->end_pos == input_.size() && props->type < kAbbreviation &&
            !props->is_correction)
          return true;
      }
    }
  }
  return false;
}

bool ScriptSyllabifier::HasCompleteTail(const Phrase& phrase) const {
  auto push = [](SyllabifyTask*, size_t, size_t, size_t) {};
  auto pop = [](SyllabifyTask*, size_t) {};
  const size_t target = phrase.end() - start_;
  SyllabifyTask task{phrase.code(), syllable_graph_, target, push, pop};
  task.require_complete_tail = true;
  if (syllable_graph_.has_auxiliary)
    task.characters = SplitCharacters(phrase.text());
  return syllabify_dfs(&task, 0, phrase.start() - start_);
}

bool ScriptSyllabifier::IsCorrection(const Code& code,
                                     size_t code_length) const {
  vector<bool> path_attributes;
  path_attributes.reserve(8);

  SyllabifyTask task{
      code, syllable_graph_, code_length,
      // push
      [&](SyllabifyTask* task, size_t depth, size_t current_pos,
          size_t next_pos) {
        auto id = task->code[depth];

        auto start_iter = syllable_graph_.edges.find(current_pos);
        if (start_iter != syllable_graph_.edges.end()) {
          auto end_iter = start_iter->second.find(next_pos);
          if (end_iter != start_iter->second.end()) {
            auto prop_iter = end_iter->second.find(id);
            if (prop_iter != end_iter->second.end()) {
              path_attributes.push_back(prop_iter->second.is_correction);
              return;
            }
          }
        }
        // edge not found
        path_attributes.push_back(false);
      },
      // pop
      [&](SyllabifyTask*, size_t) { path_attributes.pop_back(); }};

  if (syllabify_dfs(&task, 0, 0)) {
    for (bool is_correction : path_attributes) {
      if (is_correction)
        return true;
    }
  }
  return false;
}

string ScriptSyllabifier::GetPreeditString(const Phrase& cand) const {
  const auto& delimiters = translator_->delimiters();
  std::stack<size_t> lengths;
  string output;
  SyllabifyTask task{
      cand.matching_code(), syllable_graph_,
      cand.end() - start_ - word_auxiliary_length_,
      [&](SyllabifyTask*, size_t depth, size_t current_pos, size_t next_pos) {
        size_t len = output.length();
        if (depth > 0 && len > 0 &&
            delimiters.find(output[len - 1]) == string::npos) {
          output += delimiters.at(0);
        }
        output += input_.substr(current_pos, next_pos - current_pos);
        lengths.push(len);
      },
      [&](SyllabifyTask*, size_t) {
        output.resize(lengths.top());
        lengths.pop();
      }};
  if (syllable_graph_.has_auxiliary)
    task.characters = SplitCharacters(cand.text());
  if (syllabify_dfs(&task, 0, cand.start() - start_)) {
    if (word_auxiliary_length_) {
      if (!output.empty() && delimiters.find(output.back()) == string::npos)
        output += delimiters.at(0);
      output.append(input_, task.target_pos, word_auxiliary_length_);
    }
    return translator_->FormatPreedit(output);
  } else {
    return string();
  }
}

string ScriptSyllabifier::GetOriginalSpelling(const Phrase& cand) const {
  if (translator_ &&
      static_cast<int>(cand.code().size()) <= translator_->spelling_hints()) {
    return translator_->Spell(cand.code());
  }
  return string();
}

template <class Ptr, class Iter>
static bool has_exact_match_phrase(Ptr ptr, Iter iter, size_t consumed) {
  // AUX 过滤后候选可能为空，不能直接取 rbegin()。
  if (!ptr || iter == ptr->rend())
    return false;
  if (iter->first != consumed || iter->second.exhausted())
    return false;
  const auto entry = iter->second.Peek();
  return entry && entry->IsExactMatch();
}

template <class Collector>
static void FilterAuxiliarySuffixEntries(
    const an<Collector>& collector,
    const std::shared_ptr<AuxiliaryMatcher>& matcher,
    const string& suffix) {
  if (!collector || !matcher || suffix.empty())
    return;
  for (auto it = collector->begin(); it != collector->end();) {
    it->second.AddFilter([matcher, suffix](an<DictEntry> entry) {
      const bool keep = entry && matcher->Match(entry->text, suffix);
      return keep;
    });
    if (it->second.exhausted())
      it = collector->erase(it);
    else
      ++it;
  }
}

template <class Collector>
static void FilterDirectWordAuxiliaryEntries(
    const an<Collector>& collector,
    size_t spelling_end,
    const an<const DirectWordAuxiliary>& auxiliary,
    const an<ScriptSyllabifier>& syllabifier) {
  if (!collector)
    return;
  auto exact = collector->find(spelling_end);
  collector->erase(collector->begin(), exact);
  if (exact != collector->end()) {
    collector->erase(std::next(exact), collector->end());
    exact->second.AddFilter([auxiliary, syllabifier,
                             spelling_end](an<DictEntry> entry) {
      return entry && auxiliary->Matches(*entry) &&
             !syllabifier->HasTwoSingleLetterSyllables(*entry, spelling_end);
    });
  }
}

template <class Collector>
static void RemoveExhaustedBuckets(const an<Collector>& collector) {
  if (!collector)
    return;
  for (auto it = collector->begin(); it != collector->end();) {
    if (it->second.exhausted())
      it = collector->erase(it);
    else
      ++it;
  }
}

static bool HasCompleteSpellingAfter(const EdgeMap::mapped_type& ends,
                                     size_t pos) {
  return std::any_of(ends.upper_bound(pos), ends.end(), [](const auto& end) {
    return std::any_of(end.second.begin(), end.second.end(),
                       [](const auto& spelling) {
                         return spelling.second.type < kCompletion;
                       });
  });
}

static vector<AmbiguousInitialRun> FindAmbiguousInitialRuns(
    const SyllableGraph& graph) {
  constexpr size_t kMinAmbiguousReadings = 32;
  if (graph.input_length < kMinPrunedRunLength || graph.has_auxiliary)
    return {};

  vector<AmbiguousInitialRun> runs;
  size_t previous = 0;
  size_t run = 0;
  for (const auto& [start, ends] : graph.edges) {
    const auto single = ends.find(start + 1);
    if (single == ends.end() || single->second.size() < kMinAmbiguousReadings ||
        HasCompleteSpellingAfter(ends, start + 1)) {
      run = 0;
      continue;
    }
    run = run && previous + 1 == start ? run + 1 : 1;
    previous = start;
    if (run == kMinPrunedRunLength)
      runs.push_back({start + 1 - run, start + 1});
    else if (run > kMinPrunedRunLength)
      runs.back().end = start + 1;
  }
  return runs;
}

static size_t WordLookupEnd(const SyllableGraph& graph,
                            size_t start,
                            const vector<AmbiguousInitialRun>& runs) {
  auto next = std::upper_bound(
      runs.begin(), runs.end(), start,
      [](size_t pos, const AmbiguousInitialRun& run) { return pos < run.end; });
  // At the minimum run length, only disable predictive completions.
  while (next != runs.end() && next->length() == kMinPrunedRunLength)
    ++next;
  if (next == runs.end())
    return 0;
  const size_t window = next->length() == kMinPrunedRunLength + 1 ? 2 : 1;
  const size_t end = std::min(next->end, std::max(start, next->start) + window);
  if (end >= graph.interpreted_length)
    return 0;
  for (auto it = graph.edges.lower_bound(start);
       it != graph.edges.end() && it->first < end; ++it) {
    if (HasCompleteSpellingAfter(it->second, end))
      return 0;
  }
  return end;
}

static SyllableGraph PrefixForLookup(const SyllableGraph& graph,
                                     size_t start,
                                     size_t end) {
  SyllableGraph slice;
  slice.input_length = slice.interpreted_length = end;
  for (auto it = graph.indices.lower_bound(start);
       it != graph.indices.end() && it->first < end; ++it) {
    auto& index = slice.indices[it->first];
    for (const auto& [id, spellings] : it->second)
      for (const auto* spelling : spellings)
        if (spelling->end_pos <= end)
          index[id].push_back(spelling);
  }
  return slice;
}

static void RankUserPhrases(Dictionary& dictionary,
                            const an<DictEntryCollector>& system,
                            const an<UserDictEntryCollector>& users,
                            bool use_automatic,
                            bool isolate_code = false) {
  if (!users)
    return;
  for (auto& [end, entries] : *users) {
    if (!use_automatic) {
      // Keep a fixed word's original ranking when the user copy has no pin.
      auto& words = entries.entries();
      words.erase(std::remove_if(words.begin(), words.end(),
                                 [&](const an<DictEntry>& word) {
                                   return word->manual_position == 0 &&
                                          dictionary.Contains(word->code,
                                                              word->text);
                                 }),
                  words.end());
    }
    DictEntryIterator* fixed = nullptr;
    if (system) {
      if (auto found = system->find(end); found != system->end())
        fixed = &found->second;
    }
    user_rank::Apply(fixed, &entries, isolate_code);
  }
}

// ScriptTranslation implementation

bool ScriptTranslation::Evaluate(Dictionary* dict,
                                 UserDictionary* user_dict,
                                 SentenceWindow* window) {
  size_t consumed =
      syllabifier_->BuildSyllableGraph(*dict->prism(), dict->spelling_view());
  const auto& syllable_graph = syllabifier_->syllable_graph();
  if (word_auxiliary_ &&
      start_ + consumed + word_auxiliary_length() != end_of_input_) {
    return false;
  }
  auto ambiguous_runs =
      word_auxiliary_ || !auxiliary_suffix_.empty() || auxiliary_words_only_
          ? vector<AmbiguousInitialRun>{}
          : FindAmbiguousInitialRuns(syllable_graph);
  const bool allow_prediction = ambiguous_runs.empty();
  const auto lookup_end = WordLookupEnd(syllable_graph, 0, ambiguous_runs);
  if (!lookup_end)
    ambiguous_runs.clear();
  const auto prefix = lookup_end
                          ? PrefixForLookup(syllable_graph, 0, lookup_end)
                          : SyllableGraph{};
  const auto& lookup_graph = lookup_end ? prefix : syllable_graph;
  bool predict_word = !word_auxiliary_ && allow_prediction &&
                      translator_->enable_word_completion() &&
                      start_ + consumed == end_of_input_;

  const bool has_at_least_two_syllables = syllable_graph.edges.size() >= 2;
  if (window && syllable_graph.has_auxiliary)
    window = nullptr;
  if (window)
    window->cache.Refresh(syllable_graph);

  std::optional<Dictionary::LookupCache> first_lookup;
  auto* lookup = window && !lookup_end ? &window->cache : nullptr;
  if (!lookup && max_sentences_ && has_at_least_two_syllables &&
      !word_auxiliary_ && !auxiliary_words_only_) {
    lookup = &first_lookup.emplace(*dict, lookup_graph, 0);
  }
  const auto* blacklist = &translator_->blacklist();
  phrase_ = lookup ? lookup->Lookup(blacklist, predict_word)
                   : dict->Lookup(lookup_graph, 0, blacklist, predict_word);
  if (user_dict) {
    const size_t kUnlimitedDepth = 0;
    const size_t kNumSyllablesToPredictWord = 4;
    user_phrase_ =
        user_dict->Lookup(lookup_graph, 0, kUnlimitedDepth,
                          predict_word ? kNumSyllablesToPredictWord : 0);
  }
  if (phrase_ && charset_) {
    for (auto& [end, entries] : *phrase_)
      entries.AddTextFilter(charset_);
  }
  if (auxiliary_words_only_) {
    auto multi_character = [](an<DictEntry> entry) {
      return entry &&
             utf8::distance(entry->text.begin(), entry->text.end()) > 1;
    };
    if (phrase_) {
      for (auto& [end, entries] : *phrase_)
        entries.AddFilter(multi_character);
    }
    if (user_phrase_) {
      for (auto& [end, entries] : *user_phrase_)
        entries.AddFilter(multi_character);
    }
  }
  if (word_auxiliary_) {
    FilterDirectWordAuxiliaryEntries(phrase_, consumed, word_auxiliary_,
                                     syllabifier_);
    FilterDirectWordAuxiliaryEntries(user_phrase_, consumed, word_auxiliary_,
                                     syllabifier_);
  } else if (!auxiliary_suffix_.empty()) {
    FilterAuxiliarySuffixEntries(phrase_, translator_->auxiliary_matcher(),
                                 auxiliary_suffix_);
    FilterAuxiliarySuffixEntries(user_phrase_, translator_->auxiliary_matcher(),
                                 auxiliary_suffix_);
  }
  // Display priority must not affect the candidates admitted to sentence
  // search.
  if (phrase_) {
    for (auto& [end, entries] : *phrase_)
      entries.ApplyAuxiliaryOrdering();
  }
  // AUX 过滤后再计算手排位置。
  if (user_dict)
    RankUserPhrases(*dict, phrase_, user_phrase_,
                    user_dict->automatic_learning_enabled());
  // 手排过滤只会耗尽桶内迭代器，不会删除外层编码桶；这里统一清理。
  RemoveExhaustedBuckets(phrase_);
  RemoveExhaustedBuckets(user_phrase_);
  if ((!phrase_ || phrase_->empty()) &&
      (!user_phrase_ || user_phrase_->empty()))
    return false;

  if (phrase_)
    phrase_iter_ = phrase_->rbegin();
  if (user_phrase_)
    user_phrase_iter_ = user_phrase_->rbegin();

  if (word_auxiliary_ || auxiliary_words_only_)
    return !CheckEmpty();

  auto has_reliable_match = [&](const auto& collector, auto iter) {
    if (!has_exact_match_phrase(collector, iter, consumed))
      return false;
    auto& entries = iter->second;
    const auto head = entries.Peek();
    if (!head->abbreviated_auxiliary)
      return !syllabifier_->IsCorrection(head->code, consumed);
    // AUX display order can put a weak match before a reliable exact word.
    // Inspect the remaining exact matches without advancing the live cursor.
    auto scan = entries;
    while (scan.Next()) {
      const auto entry = scan.Peek();
      if (!entry->IsExactMatch())
        break;
      if (!entry->abbreviated_auxiliary &&
          !syllabifier_->IsCorrection(entry->code, consumed))
        return true;
    }
    return false;
  };

  bool has_reliable_phrase = has_reliable_match(phrase_, phrase_iter_);
  bool has_reliable_user_phrase =
      has_reliable_match(user_phrase_, user_phrase_iter_);

  DLOG(INFO) << "consumed: " << consumed
             << ", has_reliable_phrase: " << has_reliable_phrase
             << ", has_reliable_user_phrase: " << has_reliable_user_phrase
             << ", has_at_least_two_syllables: " << has_at_least_two_syllables;
  // Make sentences when there is no reliable exact-matching phrase candidate.
  if (max_sentences_ && has_at_least_two_syllables && !has_reliable_phrase &&
      !has_reliable_user_phrase) {
    const auto graph = PrepareForMakingSentence(dict, user_dict, ambiguous_runs,
                                                lookup, window);
    if (max_sentences_ > 1)
      sentences_ = MakeSentences(graph);
    else {
      auto sentence = MakeSentence(graph);
      if (sentence)
        sentences_ = {sentence};
      else
        sentences_.clear();
    }
  }
  if (!auxiliary_suffix_.empty() && translator_->auxiliary_matcher()) {
    for (auto it = sentences_.begin(); it != sentences_.end();) {
      if (!translator_->auxiliary_matcher()->Match((*it)->text(),
                                                   auxiliary_suffix_))
        it = sentences_.erase(it);
      else
        ++it;
    }
  }

  if (CheckEmpty())
    return false;
  if (window) {
    const auto& input = syllabifier_->input();
    if (!sentences_.empty()) {
      window->Remember(input, *sentences_.front());
    } else if ((has_reliable_phrase || has_reliable_user_phrase) &&
               PrepareCandidate() && candidate_->end() == end_of_input_ &&
               candidate_->is_exact_match() &&
               !candidate_->entry().remaining_code_length) {
      Sentence exact(translator_->language());
      exact.Extend(candidate_->entry(), candidate_->end() - start_,
                   candidate_->weight());
      window->Remember(input, exact);
    }
  }
  return true;
}

bool ScriptTranslation::Next() {
  do {
    if (exhausted())
      return false;
    if (candidate_source_ == kUninitialized) {
      PrepareCandidate();  // to determine candidate_source_
    }
    switch (candidate_source_) {
      case kUninitialized:
        break;
      case kSentence:
        if (!sentences_.empty())
          sentences_.pop_front();
        break;
      case kUserPhrase: {
        UserDictEntryIterator& uter(user_phrase_iter_->second);
        if (!uter.Next()) {
          ++user_phrase_iter_;
        }
      } break;
      case kSysPhrase: {
        DictEntryIterator& iter(phrase_iter_->second);
        if (!iter.Next()) {
          ++phrase_iter_;
        }
      } break;
    }
    candidate_.reset();
    candidate_source_ = kUninitialized;
    if (enable_correction_) {
      // populate next candidate and skip it if it's a correction beyond max
      // numbers.
      if (!PrepareCandidate()) {
        break;
      }
    }
  } while (enable_correction_ &&
           syllabifier_->IsCorrection(candidate_->code(),
                                      candidate_->end() - start_) &&
           // limit the number of correction candidates
           ++correction_count_ > max_corrections_);
  if (!CheckEmpty()) {
    ++candidate_index_;
    return true;
  }
  return false;
}

an<Candidate> ScriptTranslation::Peek() {
  if (candidate_source_ == kUninitialized && !PrepareCandidate()) {
    return nullptr;
  }
  if (candidate_->preedit().empty()) {
    candidate_->set_preedit(syllabifier_->GetPreeditString(*candidate_));
  }
  if (candidate_->comment().empty()) {
    auto spelling = syllabifier_->GetOriginalSpelling(*candidate_);
    if (!spelling.empty() && (translator_->always_show_comments() ||
                              spelling != candidate_->preedit())) {
      candidate_->set_comment(/*quote_left + */ spelling /* + quote_right*/);
    }
  }
  candidate_->set_syllabifier(syllabifier_);
  return candidate_;
}

template <typename T>
inline static bool prefer_user_phrase(T user_phrase_weight,
                                      T sys_phrase_weight,
                                      function<bool()> compare_on_tie) {
  return user_phrase_weight > sys_phrase_weight ||
         (user_phrase_weight == sys_phrase_weight && compare_on_tie());
}

bool ScriptTranslation::PrepareCandidate() {
iter_incremented:
  if (exhausted()) {
    candidate_source_ = kUninitialized;
    candidate_ = nullptr;
    return false;
  }
  if (!sentences_.empty()) {
    candidate_source_ = kSentence;
    candidate_ = sentences_[0];
    return true;
  }
  if (CheckEmpty()) {
    candidate_source_ = kUninitialized;
    candidate_ = nullptr;
    return false;
  }
  const size_t full_code_length = end_of_input_ - start_;
  size_t user_phrase_code_length = 0;
  if (user_phrase_ && user_phrase_iter_ != user_phrase_->rend()) {
    user_phrase_code_length = user_phrase_iter_->first;
  }
  size_t phrase_code_length = 0;
  if (phrase_ && phrase_iter_ != phrase_->rend()) {
    phrase_code_length = phrase_iter_->first;
  }
  if (user_phrase_code_length > 0 &&
      prefer_user_phrase(
          user_phrase_code_length, phrase_code_length,
          // 編碼長度相同時, 用戶詞優先
          [this, full_code_length, phrase_code_length]() {
            UserDictEntryIterator& uter = user_phrase_iter_->second;
            DictEntryIterator& iter = phrase_iter_->second;
            const auto user_entry = uter.Peek();
            const auto system_entry = iter.Peek();
            if (!user_entry)
              return false;
            if (!system_entry)
              return true;
            // 但若用戶詞爲糾錯結果, 則免去優先權, 回歸權重比較
            bool user_is_correction = syllabifier_->IsCorrection(
                user_entry->code, phrase_code_length);
            if (user_is_correction) {
              // 因對糾錯候選施加了較大懲罰, 通常結果爲 系統原文 > 用戶糾錯
              // 兩者皆糾錯時, 用戶詞的動態權重有助達成 用戶糾錯 > 系統糾錯
              return user_rank::PreferUser(*user_entry, *system_entry,
                                           candidate_index_ + 1);
            }
            // 長詞聯想之前須至少出一個嚴格匹配的候選
            // 故確定首選之際, 系統嚴格匹配 > 用戶長詞聯想
            const int kNumExactMatchOnTop = 1;
            if (candidate_index_ < kNumExactMatchOnTop &&
                !has_exact_match_phrase(user_phrase_, user_phrase_iter_,
                                        full_code_length) &&
                has_exact_match_phrase(phrase_, phrase_iter_, full_code_length))
              return false;
            return user_rank::PreferUser(*user_entry, *system_entry,
                                         candidate_index_ + 1);
          })) {
    UserDictEntryIterator& uter = user_phrase_iter_->second;
    const auto entry = uter.Peek();
    if (!entry) {
      ++user_phrase_iter_;
      goto iter_incremented;
    }
    DLOG(INFO) << "user phrase '" << entry->text
               << "', code length: " << user_phrase_code_length;
    candidate_source_ = kUserPhrase;
    candidate_ = New<Phrase>(
        translator_->language(),
        entry->IsPredictiveMatch() ? "completion" : "user_phrase", start_,
        start_ + user_phrase_code_length + word_auxiliary_length(), entry);
    candidate_->set_quality(std::exp(entry->weight) +
                            translator_->initial_quality() +
                            (entry->quality_len / full_code_length));
    return true;
  } else if (phrase_code_length > 0) {
    DictEntryIterator& iter = phrase_iter_->second;
    const auto entry = iter.Peek();
    if (!entry) {
      ++phrase_iter_;
      goto iter_incremented;
    }
    DLOG(INFO) << "phrase '" << entry->text
               << "', code length: " << phrase_code_length;
    candidate_source_ = kSysPhrase;
    candidate_ = New<Phrase>(
        translator_->language(),
        entry->IsPredictiveMatch() ? "completion" : "phrase", start_,
        start_ + phrase_code_length + word_auxiliary_length(), entry);
    candidate_->set_quality(std::exp(entry->weight) +
                            translator_->initial_quality() +
                            (entry->quality_len / full_code_length));
    return true;
  } else {
    candidate_source_ = kUninitialized;
    candidate_ = nullptr;
    return false;
  }
}

bool ScriptTranslation::CheckEmpty() {
  set_exhausted((!phrase_ || phrase_iter_ == phrase_->rend()) &&
                (!user_phrase_ || user_phrase_iter_ == user_phrase_->rend()));
  return exhausted();
}

template <class QueryResult>
void ScriptTranslation::EnrollEntries(
    map<int, DictEntryList>& entries_by_end_pos,
    const an<QueryResult>& query_result,
    bool auxiliary_fallback) {
  if (query_result) {
    for (auto& y : *query_result) {
      DictEntryList& homophones = entries_by_end_pos[y.first];
      if (auxiliary_fallback && !homophones.empty() &&
          !homophones.front()->abbreviated_auxiliary)
        continue;
      while (homophones.size() <
                 static_cast<size_t>(translator_->max_homophones()) &&
             !y.second.exhausted()) {
        if (!auxiliary_fallback && y.second.Peek()->abbreviated_auxiliary)
          break;
        homophones.push_back(y.second.Peek());
        if (!y.second.Next())
          break;
      }
    }
  }
}

size_t ScriptTranslation::ReuseSentencePrefix(
    Dictionary& dict,
    SentenceWindow& window,
    const vector<AmbiguousInitialRun>& ambiguous_runs,
    WordGraph* graph) {
  if (!window.previous)
    return 0;

  const auto& spellings = syllabifier_->syllable_graph();
  const auto end = spellings.interpreted_length;
  const auto& input = syllabifier_->input();
  const size_t unchanged =
      std::mismatch(input.begin(), input.end(), window.previous_input.begin(),
                    window.previous_input.end())
          .first -
      input.begin();
  constexpr size_t kTail = SentenceWindow::kTailSyllables;
  const size_t unreachable = end + kTail + 1;
  vector<size_t> remaining(end + 1, unreachable);
  remaining[end] = 0;
  for (auto pos = spellings.edges.rbegin(); pos != spellings.edges.rend();
       ++pos) {
    if (pos->first >= end)
      continue;
    for (const auto& [target, readings] : pos->second) {
      if (target <= end && !readings.empty())
        remaining[pos->first] =
            std::min(remaining[pos->first], 1 + remaining[target]);
    }
  }

  size_t boundary = 0;
  const auto& words = window.previous->components();
  // The window starts at a whole word. Reuse words whose spellings are still
  // present; a changed spelling reopens its word, including any part before
  // the nominal syllable boundary.
  for (size_t n = 0; n < words.size(); ++n) {
    const auto& word = words[n];
    const size_t target = boundary + window.previous->word_lengths()[n];
    if (target > unchanged || target >= end || remaining[target] < kTail ||
        remaining[target] == unreachable ||
        !syllabifier_->CanSpellWord(word, boundary, target))
      break;
    const auto lookup_end = WordLookupEnd(spellings, boundary, ambiguous_runs);
    if (lookup_end && target > lookup_end)
      break;
    (*graph)[boundary][target].push_back(New<DictEntry>(word));
    boundary = target;
  }

  if (!boundary ||
      (end <= unchanged && input.size() >= window.previous_input.size()))
    return boundary;

  // Revisit only old starts whose cached matches may have changed. A
  // dictionary entry that has just completed across the cut reopens the
  // whole affected word, so it can compete with the old segmentation.
  const size_t changed_end =
      (std::max)(boundary, (std::min)(unchanged, end - 1));
  const auto* blacklist = &translator_->blacklist();
  for (auto from : window.cache.ChangedWordStarts(boundary)) {
    const auto limit = WordLookupEnd(spellings, from, ambiguous_runs);
    if (limit && limit <= changed_end)
      continue;
    auto exact = limit ? dict.Lookup(PrefixForLookup(spellings, from, limit),
                                     from, blacklist)
                       : window.cache.Lookup(from, blacklist);
    if (!exact)
      continue;
    auto bucket = exact->upper_bound(changed_end);
    for (; bucket != exact->end(); ++bucket) {
      if (charset_)
        bucket->second.AddTextFilter(charset_);
      auto word = bucket->second.Peek();
      if (word && word->IsExactMatch())
        break;
    }
    if (bucket == exact->end())
      continue;
    auto affected = std::prev(graph->upper_bound(from));
    boundary = affected->first;
    graph->erase(affected, graph->end());
    break;
  }
  return boundary;
}

WordGraph ScriptTranslation::PrepareForMakingSentence(
    Dictionary* dict,
    UserDictionary* user_dict,
    const vector<AmbiguousInitialRun>& ambiguous_runs,
    Dictionary::LookupCache* first_lookup,
    SentenceWindow* window) {
  const int kMaxSyllablesForUserPhraseQuery = 5;
  const auto& syllable_graph = syllabifier_->syllable_graph();
  WordGraph graph;
  const size_t boundary =
      window ? ReuseSentencePrefix(*dict, *window, ambiguous_runs, &graph) : 0;
  set<size_t> reachable{boundary};
  const auto* blacklist = &translator_->blacklist();
  for (auto pos = syllable_graph.edges.lower_bound(boundary);
       pos != syllable_graph.edges.end(); ++pos) {
    const auto start = pos->first;
    if (!reachable.count(start))
      continue;
    const auto lookup_end =
        WordLookupEnd(syllable_graph, start, ambiguous_runs);
    const auto prefix = lookup_end
                            ? PrefixForLookup(syllable_graph, start, lookup_end)
                            : SyllableGraph{};
    const auto& lookup_graph = lookup_end ? prefix : syllable_graph;
    auto& same_start_pos = graph[start];
    auto user_results = user_dict
                            ? user_dict->Lookup(lookup_graph, start,
                                                kMaxSyllablesForUserPhraseQuery)
                            : nullptr;
    auto system_results =
        start == 0 && first_lookup ? first_lookup->Lookup(blacklist)
        : window && !lookup_end ? window->cache.Lookup(start, blacklist)
                                : dict->Lookup(lookup_graph, start, blacklist);
    if (system_results && charset_) {
      for (auto& [end, entries] : *system_results)
        entries.AddTextFilter(charset_);
    }
    // 句子组合仍按读音隔离，避免手排跨读音影响 Poet 的路径评分。
    if (user_dict)
      RankUserPhrases(*dict, system_results, user_results,
                      user_dict->automatic_learning_enabled(), true);
    if (syllable_graph.has_auxiliary && user_results) {
      for (auto& [end, entries] : *user_results) {
        auto& words = entries.entries();
        std::stable_partition(words.begin(), words.end(), [](const auto& word) {
          return !word->abbreviated_auxiliary;
        });
      }
    }
    EnrollEntries(same_start_pos, user_results);
    EnrollEntries(same_start_pos, system_results);
    // Apply the fallback across both sources so weak user entries cannot crowd
    // ordinary fixed entries out of the shared homophone budget.
    if (syllable_graph.has_auxiliary) {
      EnrollEntries(same_start_pos, user_results, true);
      EnrollEntries(same_start_pos, system_results, true);
    }
    // Match Poet's state creation, including empty buckets after filtering.
    for (const auto& [end, entries] : same_start_pos) {
      if (start != 0 ||
          static_cast<size_t>(end) != syllable_graph.interpreted_length)
        reachable.insert(end);
    }
  }
  return graph;
}

deque<an<Sentence>> ScriptTranslation::MakeSentences(const WordGraph& graph) {
  const auto& syllable_graph = syllabifier_->syllable_graph();
  auto sentences =
      poet_->MakeSentences(graph, syllable_graph.interpreted_length,
                           translator_->GetPrecedingText(start_),
                           max_sentences_, sentence_cutoff_threshold_);
  for (auto& sentence : sentences) {
    sentence->Offset(start_);
    sentence->set_syllabifier(syllabifier_);
  }
  return sentences;
}

an<Sentence> ScriptTranslation::MakeSentence(const WordGraph& graph) {
  const auto& syllable_graph = syllabifier_->syllable_graph();
  if (auto sentence =
          poet_->MakeSentence(graph, syllable_graph.interpreted_length,
                              translator_->GetPrecedingText(start_))) {
    sentence->Offset(start_);
    sentence->set_syllabifier(syllabifier_);
    return sentence;
  }
  return nullptr;
}

}  // namespace rime
