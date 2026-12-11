//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <tuple>
#include <utf8.h>
#include <rime/dict/corrector.h>
#include <rime/dict/dictionary.h>
#include <rime/gear/auxiliary_matcher.h>
#include <rime/gear/script_translation.h>
#include <rime/gear/script_translator.h>

namespace rime {
namespace {

constexpr size_t kMaxNeighborEdits = 3;
constexpr double kNeighborCost = 2.0;
constexpr double kPromotionMargin = 1.0;

struct KeyEdit {
  size_t begin;
  char replacement;
  size_t complete_span = 0;
  bool repairs_gap = false;
  std::optional<double> word_weight = std::nullopt;
  std::pair<size_t, double> component_rank = {};

  size_t end() const { return begin + 1; }
  void Apply(string& input) const { input[begin] = replacement; }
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

// Anchor each neighboring-key substitution at an existing raw-input boundary.
vector<KeyEdit> FindNeighborEdits(const string& input,
                                  const SyllableGraph& original,
                                  const string& delimiters,
                                  Prism& prism) {
  const auto max_length = prism.max_key_length();
  string trial = input;
  vector<Prism::Match> matches;
  vector<KeyEdit> edits;
  auto try_edit = [&](KeyEdit edit) {
    edit.Apply(trial);
    const size_t earliest =
        edit.begin > max_length ? edit.begin - max_length : 0;
    for (auto vertex = original.vertices.lower_bound(earliest);
         vertex != original.vertices.end() && vertex->first <= edit.begin;
         ++vertex) {
      const auto start = trial.find_first_not_of(delimiters, vertex->first);
      if (start > edit.begin || edit.begin - start >= max_length ||
          trial.size() - start < 2)
        continue;
      matches.clear();
      prism.CommonPrefixSearch(std::string_view(trial).substr(start), &matches);
      // Only the longest complete spelling contributes to the edit's rank.
      for (auto it = matches.rbegin(); it != matches.rend(); ++it) {
        if (it->length < 2 || it->length <= edit.complete_span ||
            start + it->length <= edit.begin ||
            !IsCompleteSpelling(prism, it->value))
          continue;
        edit.complete_span = it->length;
        break;
      }
      if (edit.complete_span == max_length)
        break;
    }
    trial[edit.begin] = input[edit.begin];
    if (edit.complete_span) {
      edit.repairs_gap = edit.end() >= original.interpreted_length &&
                         original.interpreted_length < input.size();
      edits.push_back(edit);
    }
  };
  const auto limit =
      std::min(input.size(), original.interpreted_length + max_length);
  for (size_t i = 0; i < limit; ++i) {
    if (!IsLowerLetter(input[i]) || delimiters.find(input[i]) != string::npos)
      continue;
    for (const auto key : corrector::KeyboardNeighbors(input[i])) {
      if (IsLowerLetter(key) && delimiters.find(key) == string::npos)
        try_edit({i, key});
    }
  }
  return edits;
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
  const auto* sentence =
      has_model ? dynamic_cast<const Sentence*>(&phrase) : nullptr;
  const bool short_phrase = phrase.code().size() <= Code::kIndexCodeMaxLength;
  if (!short_phrase && !sentence)
    return;
  struct Boundary {
    size_t position;
    double weight;
  };
  vector<Boundary> boundaries;
  if (sentence) {
    boundaries.reserve(sentence->size() + 1);
    boundaries.push_back({0, 0.0});
    for (size_t i = 0; i < sentence->size(); ++i) {
      const auto& previous = boundaries.back();
      boundaries.push_back(
          {previous.position + sentence->word_lengths()[i],
           previous.weight + sentence->components()[i].weight});
    }
  }

  Syllabifier parser(translator.delimiters(), false,
                     translator.strict_spelling(), translator.canonicalizer());
  parser.SetFuzzyMask(dict.fuzzy_mask());
  const size_t max_length =
      Code::kIndexCodeMaxLength * (dict.prism()->max_key_length() + 1);
  auto rank_words = [&](size_t first, size_t end, bool prefixes,
                        std::optional<std::pair<size_t, size_t>> edited = {}) {
    const auto [begin, prefix_weight] =
        sentence ? boundaries[first] : Boundary{0, 0.0};
    // Bound this preliminary lookup even for arbitrary-length direct AUX.
    if (end - begin > max_length)
      return;
    string trial = input.substr(begin, end - begin);
    const auto [edit_begin, edit_end] = edited.value_or(std::pair{begin, end});
    auto edit = std::lower_bound(
        neighbors.begin(), neighbors.end(), edit_begin,
        [](const KeyEdit& e, size_t pos) { return e.begin < pos; });
    for (; edit != neighbors.end() && edit->begin < edit_end; ++edit) {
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
        const size_t word_end = begin + it->first;
        const auto boundary =
            std::lower_bound(boundaries.begin(), boundaries.end(), word_end,
                             [](const Boundary& entry, size_t pos) {
                               return entry.position < pos;
                             });
        const bool aligned =
            boundary != boundaries.end() && boundary->position == word_end;
        if (edited && !aligned)
          continue;
        auto& entries = it->second;
        if (charset)
          entries.AddTextFilter(charset);
        auto word = entries.Peek();
        if (!word || word->code.size() < 2 || word->abbreviated_auxiliary)
          continue;
        if (begin == 0 && it->first == input.size()) {
          if (!edit->word_weight || word->weight > *edit->word_weight)
            edit->word_weight = word->weight;
        } else {
          // Aligned repairs keep the words outside this window. Compare
          // the weight gained over the words that the repair replaces.
          const double weight =
              aligned ? word->weight - (boundary->weight - prefix_weight)
                      : word->weight;
          edit->component_rank =
              std::max(edit->component_rank, {word->code.size(), weight});
        }
      }
    }
  };
  if (short_phrase)
    rank_words(0, input.size(), has_model);
  if (!sentence)
    return;
  const auto& words = sentence->components();
  for (size_t first = short_phrase ? 1 : 0; first < sentence->size(); ++first) {
    const size_t length = words[first].code.size();
    if (length >= 2 && length <= Code::kIndexCodeMaxLength)
      rank_words(first, boundaries[first + 1].position, false);

    size_t last = first;
    size_t syllables = 0;
    while (last < sentence->size()) {
      const size_t next = syllables + words[last].code.size();
      if (next > Code::kIndexCodeMaxLength)
        break;
      syllables = next;
      ++last;
    }
    // A neighboring-key edit can join a raw single syllable to an adjacent
    // word. Look across whole words only for edits in that single syllable.
    if (last <= first + 1)
      continue;
    for (size_t i = first; i < last; ++i) {
      if (words[i].code.size() == 1)
        rank_words(
            first, boundaries[last].position, true,
            std::pair{boundaries[i].position, boundaries[i + 1].position});
    }
  }
}

void SelectKeyEdits(vector<KeyEdit>& edits) {
  auto order = [](const KeyEdit& edit) {
    return std::make_tuple(edit.repairs_gap, edit.word_weight,
                           edit.component_rank, edit.complete_span, edit.begin,
                           edit.replacement);
  };
  const auto top = std::min(kMaxNeighborEdits, edits.size());
  std::partial_sort(
      edits.begin(), edits.begin() + top, edits.end(),
      [&](const KeyEdit& a, const KeyEdit& b) { return order(a) > order(b); });
  edits.resize(top);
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

const DictEntry* WordAt(const Phrase& phrase, size_t position) {
  const auto* sentence = dynamic_cast<const Sentence*>(&phrase);
  if (!sentence)
    return &phrase.entry();
  size_t end = 0;
  for (size_t i = 0; i < sentence->size(); ++i) {
    end += sentence->word_lengths()[i];
    if (position < end)
      return &sentence->components()[i];
  }
  return nullptr;
}

double DictionaryWeight(const Sentence& sentence) {
  double weight = 0.0;
  for (const auto& word : sentence.components())
    weight += word.weight;
  return weight;
}

}  // namespace

an<Phrase> ScriptTranslation::EvaluateCorrectionWord(
    Dictionary* dict,
    UserDictionary* user_dict,
    AuxMatchProvider auxiliary) {
  syllabifier_->SetAuxiliaryLookup(std::move(auxiliary));
  const bool found = Evaluate(dict, user_dict, nullptr, true);
  syllabifier_->SetAuxiliaryLookup({});
  if (!found)
    return nullptr;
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
  auto edits = FindNeighborEdits(input, original.syllable_graph(), delimiters(),
                                 *dict_->prism());
  if (edits.empty())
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
    return [&, begin = edit.begin, end = edit.end(), limit](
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
  if (edits.size() > kMaxNeighborEdits && original_phrase)
    RankNeighborEdits(input, *original_phrase, has_model, *this, *dict_,
                      charset, auxiliary, edits);
  SelectKeyEdits(edits);
  const auto original_sentence = As<Sentence>(original_phrase);
  const bool weak_original = IsTwoCharacters(original_sentence);
  const double minimum_gain = kNeighborCost + kPromotionMargin;
  auto rank_correction = [&](const Phrase& candidate, const KeyEdit& edit) {
    using Rank = Poet::CorrectionRank;
    const bool is_dictionary_word = IsWord(candidate);
    if (!original_phrase)
      return is_dictionary_word ? Rank::kPreferred : Rank::kUnsupported;

    const bool weak_pair =
        weak_original && is_dictionary_word && candidate.code().size() == 2;
    if (!has_model && !weak_pair)
      return Rank::kUnsupported;

    const auto* word = WordAt(*original_phrase, edit.begin);
    const bool is_multi_syllable = word && word->code.size() > 1;
    const bool complete = (weak_pair || is_multi_syllable) &&
                          original.HasCompleteCorrection(
                              *original_phrase, edit.begin, edit.end());
    if (weak_pair && !complete)
      return Rank::kPreferred;
    if (!has_model)
      return Rank::kUnsupported;
    if (!is_multi_syllable || !complete)
      return poet_->RankCorrection(candidate, *original_phrase, minimum_gain,
                                   weak_pair);

    // A complete dictionary word is evidence for the keys the user typed.
    // A correction must beat it in the same context of complete words.
    double required_gain = minimum_gain;
    if (const auto* replacement = WordAt(candidate, edit.begin))
      required_gain += std::max(0.0, word->weight - replacement->weight);
    if (poet_->PrefersCorrectionInContext(candidate, *original_phrase, *word,
                                          GetPrecedingText(start),
                                          required_gain))
      return Rank::kPreferred;
    if (is_dictionary_word)
      return Rank::kSupported;

    // Shorter model matches can still support a secondary sentence.
    return poet_->RankCorrection(candidate, *original_phrase, minimum_gain) ==
                   Rank::kUnsupported
               ? Rank::kUnsupported
               : Rank::kSupported;
  };
  auto is_correction = [&](const ScriptTranslation& translation,
                           const an<Phrase>& phrase, const KeyEdit& edit) {
    return phrase && (!first || phrase->text() != first->text()) &&
           translation.HasCompleteCorrection(*phrase, edit.begin, edit.end()) &&
           !original.HasCompleteCorrection(*phrase, edit.begin, edit.end());
  };
  an<Phrase> best;
  an<ScriptTranslation> best_translation;
  bool best_first = false;
  double best_score = 0.0;
  const KeyEdit* sentence_edit = nullptr;
  an<ScriptTranslation> sentence_translation;
  for (const auto& edit : edits) {
    string alternative = input;
    edit.Apply(alternative);
    auto translation =
        New<ScriptTranslation>(this, nullptr, poet_.get(), alternative, start,
                               end, 0, 0.0, false, string{}, charset);
    auto candidate = translation->EvaluateCorrectionWord(
        dict_.get(), user_dict, auxiliary(edit, input.size()));
    if (!candidate) {
      if (has_model && !best && !sentence_edit &&
          translation->syllable_graph().interpreted_length == input.size()) {
        sentence_edit = &edit;
        sentence_translation = std::move(translation);
      }
      continue;
    }
    if (!IsWord(*candidate) || !is_correction(*translation, candidate, edit))
      continue;

    const double score = candidate->weight() - kNeighborCost;
    const bool promote =
        rank_correction(*candidate, edit) == Poet::CorrectionRank::kPreferred;
    if (!best || std::tie(promote, score) > std::tie(best_first, best_score)) {
      best = std::move(candidate);
      best_translation = std::move(translation);
      best_first = promote;
      best_score = score;
    }
  }
  // A corrected dictionary entry already fills the correction slot. Only
  // run the sentence search for the strongest remaining spelling.
  if (!best && sentence_edit) {
    auto sentence =
        sentence_translation->MakeCorrectionSentence(*dict_, user_dict);
    if (is_correction(*sentence_translation, sentence, *sentence_edit)) {
      const auto rank = rank_correction(*sentence, *sentence_edit);
      const bool promote = rank == Poet::CorrectionRank::kPreferred;
      const bool improves_dictionary_path =
          rank == Poet::CorrectionRank::kSupported && original_sentence &&
          DictionaryWeight(*sentence) > DictionaryWeight(*original_sentence);
      const bool has_secondary_evidence =
          !promote &&
          (improves_dictionary_path ||
           poet_->SupportsCorrection(
               *sentence, GetPrecedingText(start),
               {start + sentence_edit->begin, start + sentence_edit->end()}));
      if (promote || (has_secondary_evidence &&
                      (!original_phrase || !poet_->HasWiderCorrectionContext(
                                               *original_phrase, *sentence)))) {
        best = std::move(sentence);
        best_translation = std::move(sentence_translation);
        best_first = promote;
      }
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
