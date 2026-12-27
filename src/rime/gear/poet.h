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

// A search vertex consists of an input offset and progress in an ordered
// lookup. With no query, vertices are the input offsets as usual.
struct WordQuery {
  size_t length = 0;
  // Return the first matched character index in this word, or string::npos.
  function<size_t(size_t, size_t, const string&, const Code&)> find;
  bool prefix_closed = false;
  // Optional fixed progress at each input boundary, for a query that
  // supplies exactly one condition per syllable. npos marks unreachable keys.
  vector<size_t> alignment = {};

  DictWordFilter Slice(size_t begin, size_t end) const {
    if (begin == end)
      return {};
    return [match = find, begin, end](const string& text, const Code& code) {
      return match(begin, end, text, code) != string::npos;
    };
  }
  size_t Vertex(size_t position, size_t state = 0) const {
    return position * (length + 1) + state;
  }
  size_t Position(size_t vertex) const {
    return length ? vertex / (length + 1) : vertex;
  }
};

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
  deque<an<Sentence>> MakeFilteredSentences(const WordGraph& graph,
                                            size_t total_length,
                                            const string& preceding_text,
                                            size_t count,
                                            double cutoff_threshold,
                                            const WordQuery& query);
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
                                      bool supplement_only,
                                      const WordQuery& query = {});

  const Language* language_;
  the<Grammar> grammar_;
  the<Grammar> contextual_grammar_;
  Compare compare_;
  int collocation_span_ = 4;
};

}  // namespace rime

#endif  // RIME_POET_H_
