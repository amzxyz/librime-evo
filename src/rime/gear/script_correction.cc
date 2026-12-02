//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <array>
#include <tuple>
#include <utf8.h>
#include <rime/dict/corrector.h>
#include <rime/dict/dictionary.h>
#include <rime/gear/auxiliary_matcher.h>
#include <rime/gear/script_translation.h>
#include <rime/gear/script_translator.h>

namespace rime {
namespace {

constexpr size_t kMaxEditsPerOperation = 3;
constexpr double kTransposeCost = 1.5;
constexpr double kNeighborCost = 2.0;
constexpr double kPromotionMargin = 1.0;

struct KeyEdit {
  size_t begin;
  size_t end;
  char replacement;  // Zero denotes an adjacent transposition.
  size_t complete_span = 0;
  bool repairs_gap = false;
  std::optional<double> word_weight = std::nullopt;
  std::optional<double> component_weight = std::nullopt;

  size_t operation() const { return replacement ? 1 : 0; }

  void Apply(string& input) const {
    if (replacement)
      input[begin] = replacement;
    else
      std::swap(input[begin], input[end - 1]);
  }

  double cost() const { return replacement ? kNeighborCost : kTransposeCost; }
};

bool IsLowerLetter(char key) {
  return key >= 'a' && key <= 'z';
}

bool IsCompleteSpelling(Prism& prism, SyllableId spelling) {
  for (auto reading = prism.QuerySpelling(spelling); !reading.exhausted();
       reading.Next()) {
    const auto props = reading.properties();
    if (props.type < kAbbreviation && !props.is_correction)
      return true;
  }
  return false;
}

using KeyEditGroups = std::array<vector<KeyEdit>, 2>;

// Anchor each edit at an existing raw-input boundary. A transposition can
// cover two complete spellings when the swapped keys straddle that boundary.
KeyEditGroups FindKeyEdits(const string& input,
                           const SyllableGraph& original,
                           const string& delimiters,
                           Prism& prism) {
  const auto max_length = prism.max_key_length();
  string trial = input;
  vector<Prism::Match> matches;
  vector<Prism::Match> continuations;
  KeyEditGroups edits_by_operation;
  auto try_edit = [&](KeyEdit edit) {
    edit.Apply(trial);
    const size_t earliest =
        edit.begin > max_length ? edit.begin - max_length : 0;
    for (auto vertex = original.vertices.lower_bound(earliest);
         vertex != original.vertices.end() && vertex->first <= edit.begin;
         ++vertex) {
      const auto start = trial.find_first_not_of(delimiters, vertex->first);
      if (start > edit.begin)
        continue;
      matches.clear();
      prism.CommonPrefixSearch(std::string_view(trial).substr(start), &matches);
      for (const auto& match : matches) {
        const auto middle = start + match.length;
        if (match.length < 2 || middle <= edit.begin ||
            !IsCompleteSpelling(prism, match.value))
          continue;
        if (middle >= edit.end) {
          edit.complete_span = std::max(edit.complete_span, match.length);
        } else if (!edit.replacement) {
          const auto next_start = trial.find_first_not_of(delimiters, middle);
          if (next_start > edit.end - 1)
            continue;
          continuations.clear();
          prism.CommonPrefixSearch(std::string_view(trial).substr(next_start),
                                   &continuations);
          for (const auto& next : continuations) {
            if (next.length >= 2 && IsCompleteSpelling(prism, next.value))
              edit.complete_span =
                  std::max(edit.complete_span, match.length + next.length);
          }
        }
      }
    }
    trial[edit.begin] = input[edit.begin];
    if (!edit.replacement)
      trial[edit.end - 1] = input[edit.end - 1];
    if (edit.complete_span) {
      edit.repairs_gap = edit.end >= original.interpreted_length &&
                         original.interpreted_length < input.size();
      edits_by_operation[edit.operation()].push_back(edit);
    }
  };
  const auto limit =
      std::min(input.size(), original.interpreted_length + max_length);
  for (size_t i = 0; i < limit; ++i) {
    if (!IsLowerLetter(input[i]) || delimiters.find(input[i]) != string::npos)
      continue;
    const auto next = input.find_first_not_of(delimiters, i + 1);
    if (next < input.size() && input[i] != input[next] &&
        IsLowerLetter(input[next])) {
      try_edit({i, next + 1, 0});
    }
    for (const auto key : corrector::KeyboardNeighbors(input[i])) {
      if (IsLowerLetter(key) && delimiters.find(key) == string::npos)
        try_edit({i, i + 1, key});
    }
  }
  return edits_by_operation;
}

using CorrectionAuxiliary = function<AuxMatchProvider(const KeyEdit&, size_t)>;

// An indexed word covering the edited key can survive the limit even near the
// start of the input. Reparse the window to retain its other legal readings.
void RankNeighborEdits(const string& input,
                       const Phrase& phrase,
                       bool has_model,
                       ScriptTranslator& translator,
                       Dictionary& dict,
                       const DictTextFilter& charset,
                       const CorrectionAuxiliary& auxiliary,
                       vector<KeyEdit>& neighbors) {
  Syllabifier parser(translator.delimiters(), false,
                     translator.strict_spelling(), translator.canonicalizer());
  parser.SetFuzzyMask(dict.fuzzy_mask());
  const size_t max_length =
      Code::kIndexCodeMaxLength * (dict.prism()->max_key_length() + 1);
  auto rank_words = [&](size_t begin, size_t end, bool prefixes) {
    // Bound this preliminary lookup even for arbitrary-length direct AUX.
    if (end - begin > max_length)
      return;
    string trial = input.substr(begin, end - begin);
    auto edit = std::lower_bound(
        neighbors.begin(), neighbors.end(), begin,
        [](const KeyEdit& e, size_t pos) { return e.begin < pos; });
    for (; edit != neighbors.end() && edit->begin < end; ++edit) {
      const size_t pos = edit->begin - begin;
      trial[pos] = edit->replacement;
      parser.SetAuxiliaryLookup(auxiliary(*edit, end));
      SyllableGraph graph;
      parser.BuildSyllableGraph(trial, *dict.prism(), &graph,
                                dict.spelling_view());
      trial[pos] = input[edit->begin];
      if (graph.interpreted_length <= pos || graph.edges.size() < 2)
        continue;
      auto words = dict.Lookup(graph, 0, &translator.blacklist(), false, 0.0,
                               prefixes ? 0 : trial.size());
      if (!words)
        continue;
      for (auto it = words->upper_bound(pos); it != words->end(); ++it) {
        auto& entries = it->second;
        if (charset)
          entries.AddTextFilter(charset);
        auto word = entries.Peek();
        if (!word || word->code.size() < 2 || word->abbreviated_auxiliary)
          continue;
        auto& weight =
            begin == 0 && static_cast<size_t>(it->first) == input.size()
                ? edit->word_weight
                : edit->component_weight;
        if (!weight || word->weight > *weight)
          weight = word->weight;
      }
    }
  };
  const bool short_phrase = phrase.code().size() <= Code::kIndexCodeMaxLength;
  if (short_phrase)
    rank_words(0, input.size(), has_model);
  const auto* sentence = dynamic_cast<const Sentence*>(&phrase);
  if (!has_model || !sentence)
    return;
  size_t pos = 0;
  for (size_t i = 0; i < sentence->size(); ++i) {
    const auto length = sentence->word_lengths()[i];
    const auto syllables = sentence->components()[i].code.size();
    if ((!short_phrase || pos) && syllables >= 2 &&
        syllables <= Code::kIndexCodeMaxLength)
      rank_words(pos, pos + length, false);
    pos += length;
  }
}

vector<KeyEdit> SelectKeyEdits(KeyEditGroups& edits_by_operation) {
  auto order = [](const KeyEdit& edit) {
    return std::make_tuple(edit.repairs_gap, edit.word_weight,
                           edit.component_weight, edit.complete_span,
                           edit.begin, edit.replacement);
  };
  vector<KeyEdit> edits;
  for (auto& group : edits_by_operation) {
    const auto top = std::min(kMaxEditsPerOperation, group.size());
    std::partial_sort(group.begin(), group.begin() + top, group.end(),
                      [&](const KeyEdit& a, const KeyEdit& b) {
                        return order(a) > order(b);
                      });
    edits.insert(edits.end(), group.begin(), group.begin() + top);
  }
  return edits;
}

an<Phrase> GetFullPhrase(const an<Candidate>& candidate, size_t end) {
  auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(candidate));
  return phrase && phrase->end() == end && phrase->is_exact_match() &&
                 !phrase->entry().remaining_code_length
             ? phrase
             : nullptr;
}

bool IsWord(const Phrase& phrase) {
  return phrase.type() == "phrase" || phrase.type() == "user_phrase";
}

bool IsTwoCharacters(const an<Sentence>& sentence) {
  return sentence && sentence->size() == 2 &&
         std::all_of(sentence->components().begin(),
                     sentence->components().end(), [](const auto& word) {
                       return word.code.size() == 1 &&
                              utf8::distance(word.text.begin(),
                                             word.text.end()) == 1;
                     });
}

}  // namespace

bool ScriptTranslation::EvaluateCorrection(Dictionary* dict,
                                           UserDictionary* user_dict,
                                           bool full_words_only,
                                           AuxMatchProvider auxiliary) {
  syllabifier_->SetAuxiliaryLookup(std::move(auxiliary));
  const bool found = Evaluate(dict, user_dict, nullptr, full_words_only);
  syllabifier_->SetAuxiliaryLookup({});
  return found;
}

an<Phrase> ScriptTranslation::GetCorrectionWord() {
  const size_t length = end_of_input_ - start_;
  if ((!phrase_ || !phrase_->count(length)) &&
      (!user_phrase_ || !user_phrase_->count(length)))
    return nullptr;
  return PrepareCandidate() ? GetFullPhrase(candidate_, end_of_input_)
                            : nullptr;
}

void ScriptTranslation::FormatCorrection(const string& input,
                                         const an<Phrase>& phrase) {
  syllabifier_->SetRawPreedit(input);
  if (phrase == candidate_) {
    Peek();
  } else {
    phrase->set_syllabifier(syllabifier_);
    phrase->set_preedit(syllabifier_->GetPreeditString(*phrase));
  }
}

an<Sentence> ScriptTranslation::MakeCorrectionSentence(
    Dictionary& dict,
    UserDictionary* user_dict) {
  const auto& syllables = syllabifier_->syllable_graph();
  const auto end = syllables.interpreted_length;
  if (start_ + end != end_of_input_ || syllables.edges.size() < 2)
    return nullptr;
  auto ambiguous = FindAmbiguousInitialRuns(syllables);
  if (!WordLookupEnd(syllables, 0, ambiguous))
    ambiguous.clear();
  const auto graph =
      PrepareForMakingSentence(&dict, user_dict, ambiguous, nullptr, nullptr);
  auto sentence =
      poet_->MakeSentence(graph, end, translator_->GetPrecedingText(start_));
  if (sentence)
    sentence->Offset(start_);
  return sentence;
}

an<Translation> ScriptTranslator::ApplyKeyCorrection(
    const string& input,
    size_t start,
    ScriptTranslation& original,
    an<Translation> ordinary,
    UserDictionary* user_dict,
    const DictTextFilter& charset) {
  auto groups = FindKeyEdits(input, original.syllable_graph(), delimiters(),
                             *dict_->prism());
  if (groups[0].empty() && groups[1].empty())
    return ordinary;
  const size_t end = start + input.size();
  auto first = ordinary ? ordinary->Peek() : nullptr;
  const auto original_phrase = GetFullPhrase(first, end);
  const bool has_model = max_sentences_ && poet_->HasExactCollocationModel();
  // Only unchanged key ranges can supply direct character AUX to a phonetic
  // correction. Their raw matches are shared by all edits in this query.
  auto auxiliary_matches = original.TakeAuxiliaryMatches();
  auto auxiliary = [&](const KeyEdit& edit, size_t limit) -> AuxMatchProvider {
    if (!auxiliary_matches)
      return {};
    return [&, begin = edit.begin, end = edit.end, limit](
               std::string_view tail, const vector<Prism::Match>&,
               vector<AuxGraphMatch>* out) {
      const size_t pos = limit - tail.size();
      if (begin <= pos && pos < end)
        return;
      auto [it, inserted] = auxiliary_matches->try_emplace(pos);
      if (inserted) {
        const auto raw = std::string_view(input).substr(pos);
        vector<Prism::Match> prefixes;
        dict_->prism()->CommonPrefixSearch(raw, &prefixes);
        auxiliary_matcher()->Lookup(raw, prefixes, &it->second, charset);
      }
      for (const auto& match : it->second)
        if (match.length <= tail.size() &&
            (pos >= end || pos + match.length <= begin))
          out->push_back(match);
    };
  };
  auto& neighbors = groups[1];
  if (neighbors.size() > kMaxEditsPerOperation && original_phrase)
    RankNeighborEdits(input, *original_phrase, has_model, *this, *dict_,
                      charset, auxiliary, neighbors);
  auto edits = SelectKeyEdits(groups);
  const auto original_sentence = As<Sentence>(original_phrase);
  const bool weak_original = IsTwoCharacters(original_sentence);
  if (original_phrase) {
    std::stable_partition(edits.begin(), edits.end(), [&](const KeyEdit& edit) {
      return !original.HasCompleteCorrection(*original_phrase, edit.begin,
                                             edit.end);
    });
  }
  const auto preceding = GetPrecedingText(start);
  std::optional<Poet::PhraseScore> original_score;
  an<Phrase> best;
  an<ScriptTranslation> best_translation;
  bool best_first = false;
  double best_score = 0.0;
  std::array<bool, 2> sentence_searched{};
  for (const auto& edit : edits) {
    string alternative = input;
    edit.Apply(alternative);
    auto translation =
        New<ScriptTranslation>(this, nullptr, poet_.get(), alternative, start,
                               end, 0, 0.0, false, string{}, charset);
    const bool can_make_sentence =
        has_model && !sentence_searched[edit.operation()];
    if (!translation->EvaluateCorrection(dict_.get(), user_dict,
                                         !can_make_sentence,
                                         auxiliary(edit, input.size())))
      continue;
    auto candidate = translation->GetCorrectionWord();
    if (!candidate && can_make_sentence &&
        translation->syllable_graph().interpreted_length == input.size()) {
      sentence_searched[edit.operation()] = true;
      candidate = translation->MakeCorrectionSentence(*dict_, user_dict);
    }
    if (!candidate || (first && candidate->text() == first->text()) ||
        !translation->HasCompleteCorrection(*candidate, edit.begin, edit.end) ||
        original.HasCompleteCorrection(*candidate, edit.begin, edit.end))
      continue;

    double score;
    bool promote;
    if (IsWord(*candidate)) {
      score = candidate->weight() - edit.cost();
      promote = !original_phrase;
      if (weak_original && candidate->code().size() >= 2) {
        const auto split = original_sentence->word_lengths().front();
        const bool crosses_split =
            !edit.replacement && edit.begin < split && split < edit.end;
        promote = crosses_split || !original.HasCompleteCorrection(
                                       *original_phrase, edit.begin, edit.end);
        if (!promote && has_model) {
          promote = poet_->SupportsCorrectedWord(
              *candidate, *original_sentence, edit.cost() + kPromotionMargin);
        }
      }
    } else if (has_model) {
      const auto model_score = poet_->ScorePhrase(
          *candidate, preceding,
          std::make_pair(start + edit.begin, start + edit.end));
      if (!model_score)
        continue;
      if (original_phrase && !original_score)
        original_score = poet_->ScorePhrase(*original_phrase, preceding);
      score = model_score->weight - edit.cost();
      promote = !original_score ||
                (model_score->context > original_score->context &&
                 score > original_score->weight + kPromotionMargin);
    } else {
      continue;
    }
    if (!best || std::tie(promote, score) > std::tie(best_first, best_score)) {
      best = std::move(candidate);
      best_translation = std::move(translation);
      best_first = promote;
      best_score = score;
    }
  }
  if (!best)
    return ordinary;
  best_translation->FormatCorrection(input, best);
  auto insertion = New<FifoTranslation>();
  if (!best_first && first) {
    insertion->Append(first);
    ordinary->Next();
  }
  insertion->Append(best);
  return New<DistinctTranslation>(insertion + ordinary);
}

}  // namespace rime
