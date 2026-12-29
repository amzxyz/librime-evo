//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_SCRIPT_TRANSLATION_H_
#define RIME_SCRIPT_TRANSLATION_H_

#include <rime/translation.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/poet.h>
#include <rime/gear/script_auxiliary.h>
#include <rime/gear/script_sentence.h>
#include <rime/gear/script_syllabifier.h>

namespace rime {

class ComposedSentence;
class EnglishWordLookup;
class FixedWordLookup;
class ScriptTranslator;

// A repaired word keeps its usual type for presentation and learning, but
// moving it would write the corrected spelling rather than the one on screen.
class CorrectedPhrase final : public Phrase {
 public:
  using Phrase::Phrase;
  explicit CorrectedPhrase(const Phrase& word) : Phrase(word) {}
};

class CorrectedSentence final : public Sentence {
 public:
  using Sentence::Sentence;
  explicit CorrectedSentence(const Sentence& sentence) : Sentence(sentence) {}
};

inline bool IsCorrectionCandidate(const an<Candidate>& candidate) {
  const auto genuine = Candidate::GetGenuineCandidate(candidate);
  return Is<CorrectedPhrase>(genuine) || Is<CorrectedSentence>(genuine);
}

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
                    an<const AuxiliarySuffixLookup> auxiliary_suffix,
                    DictTextFilter charset,
                    an<const DirectWordAuxiliary> word_auxiliary = nullptr,
                    bool auxiliary_words_only = false);
  bool Evaluate(Dictionary* dict,
                UserDictionary* user_dict,
                SentenceWindow* window = nullptr);
  an<Phrase> RecoverFullInput(Dictionary* dict, UserDictionary* user_dict);
  size_t LastManualPosition(size_t length) const;
  an<Translation> RecoverTailCompletion(Dictionary& dict,
                                        UserDictionary* user_dict);
  vector<an<ComposedSentence>> ComposeMixedSentences(Dictionary& dictionary,
                                                     UserDictionary* user_dict,
                                                     EnglishWordLookup* english,
                                                     FixedWordLookup& fixed);
  bool charset_rejected_auxiliary() const {
    return syllabifier_->charset_rejected_auxiliary();
  }
  bool CanHaveCompleteTail() const {
    return syllabifier_->CanHaveCompleteTail();
  }
  bool HasCompleteTail(const Phrase& phrase) const {
    return syllabifier_->HasCompleteTail(phrase);
  }
  bool HasUncorrectedFullSpelling(const Phrase& phrase,
                                  bool allow_auxiliary = false) const {
    return syllabifier_->HasUncorrectedFullSpelling(phrase, allow_auxiliary);
  }
  bool HasTwoSingleLetterSyllables(const Phrase& phrase) const {
    return syllabifier_->HasTwoSingleLetterSyllables(phrase.entry(),
                                                     phrase.end() - start_);
  }
  const SyllableGraph& syllable_graph() const {
    return syllabifier_->syllable_graph();
  }
  vector<size_t> SpellingVertices(const Phrase& phrase,
                                  size_t begin = string::npos,
                                  size_t end = 0) const {
    return syllabifier_->SpellingVertices(phrase, begin, end);
  }
  void CacheAuxiliaryMatches() { syllabifier_->CacheAuxiliaryMatches(); }
  auto TakeAuxiliaryMatches() { return syllabifier_->TakeAuxiliaryMatches(); }
  an<Phrase> EvaluateCorrectionWord(Dictionary* dict,
                                    UserDictionary* user_dict,
                                    AuxMatchProvider auxiliary,
                                    bool full_word_only);
  bool Next() override;
  an<Candidate> Peek() override;

 protected:
  enum class LookupPurpose { kOrdinary, kFullWord, kNeighborRecovery };
  bool Evaluate(Dictionary* dict,
                UserDictionary* user_dict,
                SentenceWindow* window,
                LookupPurpose purpose);
  bool CheckEmpty();
  size_t word_auxiliary_length() const {
    return word_auxiliary_ ? word_auxiliary_->code.size() : 0;
  }
  bool PrepareCandidate();
  void PrepareDisplay(Phrase* candidate);
  static void RankUserPhrases(Dictionary& dictionary,
                              const an<DictEntryCollector>& system,
                              const an<UserDictEntryCollector>& users,
                              bool use_automatic,
                              bool isolate_code = false);
  deque<an<Sentence>> MakeSentences(
      Dictionary* dict,
      UserDictionary* user_dict,
      const vector<AmbiguousInitialRun>& ambiguous_runs,
      Dictionary::LookupCache* first_lookup,
      SentenceWindow* window,
      bool supplement_dictionary,
      const WordQuery& query);
  bool HasCompleteDictionaryTail(size_t end) const;
  deque<an<Sentence>> CompleteFromDictionaryPrefix(Dictionary& dict,
                                                   UserDictionary* user_dict);
  deque<an<Sentence>> RankSentences(WordGraph&& graph,
                                    bool supplement_dictionary,
                                    an<SentenceHistory>* history,
                                    const WordQuery& query = {});

  ScriptTranslator* translator_;
  Poet* poet_;
  size_t start_;
  size_t end_of_input_;
  an<ScriptSyllabifier> syllabifier_;

  an<DictEntryCollector> phrase_;
  an<UserDictEntryCollector> user_phrase_;
  deque<an<Sentence>> sentences_;
  size_t supplements_remaining_ = 0;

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
  an<const AuxiliarySuffixLookup> auxiliary_suffix_;
  an<const DirectWordAuxiliary> word_auxiliary_;
  bool auxiliary_words_only_;
  DictTextFilter charset_;
};

}  // namespace rime

#endif  // RIME_SCRIPT_TRANSLATION_H_
