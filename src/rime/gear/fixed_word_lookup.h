// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_FIXED_WORD_LOOKUP_H_
#define RIME_FIXED_WORD_LOOKUP_H_

#include <optional>
#include <rime/dict/dictionary.h>
#include <rime/gear/translator_commons.h>

namespace rime {

// A table word keeps its own spelling and never borrows the host's syllable
// IDs or learning session.
class FixedWordSource : public TranslatorOptions {
 public:
  FixedWordSource(const Ticket& ticket, the<Dictionary> dictionary);
  bool AppliesTo(const Context* context, const Segment& segment);
  bool PrepareSetting(const string& group, const vector<string>& values);
  Dictionary& dictionary() const { return *dictionary_; }

 private:
  the<Dictionary> dictionary_;
  string option_;
};

struct FixedWord {
  an<DictEntry> entry;
  size_t end;
  double initial_quality;
};

// The syllabifier, sentence search and direct candidates share one lookup
// per reachable input position. A prefix must itself be a complete spelling.
class FixedWordLookup {
 public:
  FixedWordLookup(const vector<the<FixedWordSource>>& sources,
                  const Context* context,
                  const Segment& segment,
                  const string& input,
                  const string& delimiters,
                  size_t max_homophones);
  bool empty() const { return sources_.empty(); }
  const vector<FixedWord>& At(size_t start);
  an<Translation> MergeWholeWords(an<Translation> candidates, size_t start);
  an<Translation> MergeCompletions(an<Translation> candidates, size_t start);

 private:
  struct Source {
    FixedWordSource* source;
    DictTextFilter charset;
  };
  vector<Source> sources_;
  const string& input_;
  const string& delimiters_;
  size_t max_homophones_;
  vector<std::optional<vector<FixedWord>>> words_;
};

}  // namespace rime

#endif  // RIME_FIXED_WORD_LOOKUP_H_
