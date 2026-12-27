//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_SCRIPT_SENTENCE_H_
#define RIME_SCRIPT_SENTENCE_H_

#include <rime/dict/dictionary.h>
#include <rime/gear/poet.h>

namespace rime {

class ScriptSyllabifier;

class SentenceWindow {
 public:
  explicit SentenceWindow(Dictionary& dictionary, size_t start);
  void Refresh(const string& input, const SyllableGraph& graph);

  Dictionary::LookupCache cache;
  size_t start;
  // Keep the two spelling views independent when a shared key alternates
  // between an initial and part of a complete syllable.
  an<SentenceHistory> history;
  an<SentenceHistory> shared_initials;
  WordGraph fixed_rows;
  an<ScriptSyllabifier> suffix_spelling;

 private:
  string previous_input_;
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
