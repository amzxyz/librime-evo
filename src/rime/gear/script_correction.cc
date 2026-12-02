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

// Anchor each edit at an existing raw-input boundary. A transposition can
// cover two complete spellings when the swapped keys straddle that boundary.
vector<KeyEdit> FindKeyEdits(const string& input,
                             const SyllableGraph& original,
                             const string& delimiters,
                             Prism& prism) {
  const auto max_length = prism.max_key_length();
  string trial = input;
  vector<Prism::Match> matches;
  vector<Prism::Match> continuations;
  std::array<vector<KeyEdit>, 2> edits_by_operation;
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
  auto order = [](const KeyEdit& edit) {
    return std::make_tuple(edit.repairs_gap, edit.complete_span, edit.begin,
                           edit.replacement);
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
    const ScriptTranslation& original,
    an<Translation> ordinary,
    UserDictionary* user_dict,
    const DictTextFilter& charset) {
  auto edits = FindKeyEdits(input, original.syllable_graph(), delimiters(),
                            *dict_->prism());
  if (edits.empty())
    return ordinary;

  const size_t end = start + input.size();
  auto first = ordinary ? ordinary->Peek() : nullptr;
  const auto original_phrase = GetFullPhrase(first, end);
  const auto original_sentence = As<Sentence>(original_phrase);
  const bool weak_original = IsTwoCharacters(original_sentence);
  if (original_phrase) {
    std::stable_partition(edits.begin(), edits.end(), [&](const KeyEdit& edit) {
      return !original.HasCompleteCorrection(*original_phrase, edit.begin,
                                             edit.end);
    });
  }
  const bool has_model = max_sentences_ && poet_->HasExactCollocationModel();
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
    if (!translation->Evaluate(dict_.get(), user_dict, nullptr,
                               !can_make_sentence))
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
