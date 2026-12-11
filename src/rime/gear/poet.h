//
// Copyright RIME Developers
// Distributed under the BSD License
//
// simplistic sentence-making
//
// 2011-10-06 GONG Chen <chen.sst@gmail.com>
//

#ifndef RIME_POET_H_
#define RIME_POET_H_

#include <optional>
#include <rime/common.h>
#include <rime/translation.h>
#include <rime/gear/translator_commons.h>
#include <rime/gear/contextual_translation.h>

namespace rime {

using WordGraph = map<int, map<int, DictEntryList>>;

class Grammar;
class Language;
struct Line;

class Poet {
 public:
  // Line "less", used to compare composed line of the same input range.
  using Compare = function<bool(const Line&, const Line&)>;

  static bool CompareWeight(const Line& one, const Line& other);
  static bool LeftAssociateCompare(const Line& one, const Line& other);

  Poet(const Language* language,
       Config* config,
       Compare compare = CompareWeight);
  ~Poet();

  an<Sentence> MakeSentence(const WordGraph& graph,
                            size_t total_length,
                            const string& preceding_text);
  deque<an<Sentence>> MakeSentences(const WordGraph& graph,
                                    size_t total_length,
                                    const string& preceding_text,
                                    size_t count,
                                    double cutoff_threshold,
                                    bool allow_model = true);
  bool HasExactCollocationModel() const;
  bool SupportsCorrection(const Sentence& sentence,
                          const string& preceding_text,
                          std::pair<size_t, size_t> correction) const;
  bool HasWiderCorrectionContext(const Phrase& original,
                                 const Sentence& corrected) const;
  bool PrefersCorrectionInContext(const Phrase& corrected,
                                  const Phrase& original,
                                  const DictEntry& original_word,
                                  const string& preceding_text,
                                  double minimum_gain) const;
  enum class CorrectionRank { kUnsupported, kSupported, kPreferred };
  CorrectionRank RankCorrection(const Phrase& corrected,
                                const Phrase& original,
                                double minimum_gain,
                                bool original_is_weak_pair = false) const;
  deque<an<Sentence>> MakeModelSupplements(const WordGraph& graph,
                                           size_t total_length,
                                           const string& preceding_text);

  template <class TranslatorT>
  an<Translation> ContextualWeighted(an<Translation> translation,
                                     const string& input,
                                     size_t start,
                                     TranslatorT* translator) {
    if (!translator->contextual_suggestions() || !contextual_grammar_) {
      return translation;
    }
    auto preceding_text = translator->GetPrecedingText(start);
    if (preceding_text.empty()) {
      return translation;
    }
    return New<ContextualTranslation>(translation, input, preceding_text,
                                      contextual_grammar_.get());
  }

 private:
  template <class Strategy>
  an<Sentence> MakeSentenceWithStrategy(const WordGraph& graph,
                                        size_t total_length,
                                        const string& preceding_text);
  deque<an<Sentence>> SearchSentences(const WordGraph& graph,
                                      size_t total_length,
                                      const string& preceding_text,
                                      size_t max_sentences,
                                      double cutoff_threshold,
                                      bool allow_model,
                                      bool supplement_only);

  const Language* language_;
  the<Grammar> grammar_;
  the<Grammar> contextual_grammar_;
  Compare compare_;
  int collocation_span_ = 4;
};

}  // namespace rime

#endif  // RIME_POET_H_
