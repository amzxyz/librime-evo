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
struct SentenceHistory;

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
  // The history owns the graph for as long as a path can refer to its words.
  an<Sentence> ContinueSentence(WordGraph&& graph,
                                size_t total_length,
                                const string& preceding_text,
                                an<SentenceHistory>& history);
  deque<an<Sentence>> MakeSentences(const WordGraph& graph,
                                    size_t total_length,
                                    const string& preceding_text,
                                    size_t count,
                                    double cutoff_threshold,
                                    bool allow_model = true);
  bool HasGrammar() const { return grammar_ != nullptr; }
  bool HasExactCollocationModel() const;
  bool HasExactSentence(const string& text) const;
  double ScoreWord(const string& context,
                   const string& word,
                   double weight,
                   bool is_rear) const;
  double CorrectionGain(const string& left,
                        const string& raw_word,
                        const string& corrected_word,
                        const string& right) const;
  bool PreferAttestedInput(const string& left,
                           const string& raw_word,
                           const string& corrected_word,
                           const string& right) const;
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
  an<Sentence> MakeSentenceWithStrategy(
      const WordGraph& graph,
      size_t total_length,
      const string& preceding_text,
      map<int, typename Strategy::State>* previous = nullptr,
      int first_end = 0);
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
