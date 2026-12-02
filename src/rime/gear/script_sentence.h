//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_SCRIPT_SENTENCE_H_
#define RIME_SCRIPT_SENTENCE_H_

#include <rime/dict/dictionary.h>

namespace rime {

class Sentence;

class SentenceWindow {
 public:
  static constexpr size_t kTailSyllables = 5;
  explicit SentenceWindow(Dictionary& dictionary, size_t start);
  void Remember(const string& input, const Sentence& sentence);

  Dictionary::LookupCache cache;
  size_t start;
  string previous_input;
  an<Sentence> previous;
  size_t stable_prefix_end = 0;
};

struct AmbiguousInitialRun {
  size_t start;
  size_t end;

  size_t length() const { return end - start; }
};

vector<AmbiguousInitialRun> FindAmbiguousInitialRuns(
    const SyllableGraph& graph);
size_t WordLookupEnd(const SyllableGraph& graph,
                     size_t start,
                     const vector<AmbiguousInitialRun>& runs);
SyllableGraph PrefixForLookup(const SyllableGraph& graph,
                              size_t start,
                              size_t end);

}  // namespace rime

#endif  // RIME_SCRIPT_SENTENCE_H_
