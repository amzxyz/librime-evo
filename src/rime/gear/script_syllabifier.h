//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_SCRIPT_SYLLABIFIER_H_
#define RIME_SCRIPT_SYLLABIFIER_H_

#include <rime/algo/syllabifier.h>
#include <rime/gear/translator_commons.h>

namespace rime {

class AuxiliaryMatcher;
class Corrector;
class ScriptTranslator;

class ScriptSyllabifier : public PhraseSyllabifier {
 public:
  ScriptSyllabifier(ScriptTranslator* translator,
                    Corrector* corrector,
                    const string& input,
                    size_t start,
                    std::shared_ptr<AuxiliaryMatcher> auxiliary,
                    const DictTextFilter& charset,
                    size_t word_auxiliary_length);

  Spans Syllabify(const Phrase* phrase) override;
  bool AllowsAuxYield() const override;
  bool EndsWithCharAux(const Phrase& phrase) const override;
  string SyllableReading(SyllableId id) override;
  size_t BuildSyllableGraph(Prism& prism, const prism::SpellingView* view);
  void EnableNeighborRecovery() { syllabifier_.EnableNeighborRecovery(); }
  string GetPreeditString(const Phrase& cand) const;
  string GetPreeditString(const SyllableGraph& graph,
                          const Code& code,
                          size_t begin,
                          size_t end,
                          const string& text,
                          size_t auxiliary_length = 0) const;
  string GetOriginalSpelling(const Phrase& cand) const;
  bool IsCorrection(const Code& code, size_t code_length) const;
  bool CanHaveCompleteTail() const;
  bool HasCompleteTail(const Phrase& phrase) const;
  bool HasCompleteTail(const DictEntry& entry, size_t begin, size_t end) const;
  bool HasUncorrectedFullSpelling(const Phrase& phrase,
                                  bool allow_auxiliary) const;
  bool WeakAuxiliaryShadowsOrdinaryPrefix(const DictEntry& entry,
                                          size_t end) const;
  bool HasTwoSingleLetterSyllables(const DictEntry& entry,
                                   size_t spelling_end) const;
  vector<size_t> SpellingVertices(const Phrase& phrase,
                                  size_t correction_begin = string::npos,
                                  size_t correction_end = 0) const;
  using AuxiliaryMatches = map<size_t, vector<AuxGraphMatch>>;
  void CacheAuxiliaryMatches() {
    auxiliary_matches_ = std::make_unique<AuxiliaryMatches>();
  }
  auto TakeAuxiliaryMatches() { return std::move(auxiliary_matches_); }
  void SetAuxiliaryLookup(AuxMatchProvider lookup) {
    syllabifier_.SetAuxiliaryLookup(std::move(lookup));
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
                                  const string& text,
                                  size_t correction_begin = string::npos,
                                  size_t correction_end = 0) const;
  ScriptTranslator* translator_;
  string input_;
  size_t start_;
  size_t word_auxiliary_length_;
  Syllabifier syllabifier_;
  SyllableGraph syllable_graph_;
  std::unique_ptr<AuxiliaryMatches> auxiliary_matches_;
  bool charset_rejected_auxiliary_ = false;
};

}  // namespace rime

#endif  // RIME_SCRIPT_SYLLABIFIER_H_
