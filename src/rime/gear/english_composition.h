//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_ENGLISH_COMPOSITION_H_
#define RIME_ENGLISH_COMPOSITION_H_

#include <optional>
#include <string_view>
#include <rime/algo/syllabifier.h>
#include <rime/candidate.h>
#include <rime/gear/poet.h>

namespace rime {

class Dictionary;
class FixedWordLookup;
class Language;
class Translation;
class UserDictionary;

inline constexpr size_t kShortEnglishPrefixLength = 3;
inline constexpr int kLongEnglishWordLength = 5;

bool IsEnglishLetter(char key);
bool CanCompleteEnglishWord(std::string_view code);
bool CanCompleteEnglishEntry(Dictionary& dictionary, const DictEntry& entry);
string LowercaseEnglish(std::string_view text);
void PreserveTypedEnglishCase(string& term, std::string_view raw);
string FormatEnglishPreedit(std::string_view raw, std::string_view term);

struct EnglishWord {
  an<DictEntry> entry;
  size_t end;
  size_t length;
  bool uppercase;
  bool marked = false;
};

struct EnglishSpan {
  EnglishWord first;
  std::optional<EnglishWord> second;
  bool requires_previous_word = false;

  const EnglishWord& last() const { return second ? *second : first; }
  size_t end() const { return last().end; }
  bool marked() const { return first.marked || last().marked; }
  size_t word_count() const { return second ? 2 : 1; }
  bool uppercase() const {
    return first.uppercase || (second && second->uppercase);
  }
};

// A query-local reader shared by pure English and mixed composition.
// Each spelling position makes one English Prism prefix search.
class EnglishWordLookup {
 public:
  EnglishWordLookup(Dictionary& dictionary,
                    std::string_view input,
                    const string& delimiters,
                    size_t max_homophones,
                    bool mixed,
                    const hash_set<string>& blacklist,
                    UserDictionary* user_dict = nullptr,
                    bool complete_last_word = false,
                    Dictionary* script_dictionary = nullptr);
  const vector<EnglishSpan>& At(size_t start);
  bool ConflictsWithBinding(size_t begin, size_t end) const;
  an<DictEntry> CompleteAt(size_t start, size_t previous_words);

 private:
  const vector<EnglishWord>& WordsAt(size_t start);
  size_t SkipDelimiters(size_t pos) const;

  Dictionary& dictionary_;
  std::string_view input_;
  const string& delimiters_;
  size_t max_homophones_;
  bool mixed_;
  const hash_set<string>& blacklist_;
  UserDictionary* user_dict_;
  string lowercase_;
  vector<bool> reserved_spelling_bytes_;
  std::optional<SyllableGraph> letter_graph_;
  vector<std::optional<vector<EnglishWord>>> words_;
  vector<std::optional<vector<EnglishSpan>>> spans_;
  vector<std::optional<an<DictEntry>>> completions_;
};

struct ComposedWord {
  enum class Source { kChinese, kEnglish, kFixed };
  an<DictEntry> entry;
  size_t start;
  size_t end;
  Source source;
};

// Text offsets remain available for learning and next-word context without
// mixing English dictionary syllable IDs into a Chinese Phrase.
class ComposedSentence : public SimpleCandidate {
 public:
  ComposedSentence(std::string_view input,
                   size_t start,
                   vector<ComposedWord> words,
                   double weight,
                   bool explicit_english,
                   bool mixed);
  const vector<ComposedWord>& words() const { return words_; }
  double weight() const { return weight_; }
  bool explicit_english() const { return explicit_english_; }
  const Language* english_language() const { return english_language_; }
  const Language* chinese_language() const { return chinese_language_; }
  void set_languages(const Language* english,
                     const Language* chinese = nullptr) {
    english_language_ = english;
    chinese_language_ = chinese;
  }

 private:
  vector<ComposedWord> words_;
  double weight_;
  bool explicit_english_;
  const Language* english_language_ = nullptr;
  const Language* chinese_language_ = nullptr;
};

// Whole dictionary entries are offered directly by the corresponding source.
an<ComposedSentence> ComposeWordSequence(
    std::string_view input,
    size_t start,
    EnglishWordLookup* english,
    const WordGraph* chinese,
    const Poet* poet,
    size_t beam_width,
    FixedWordLookup* fixed = nullptr,
    vector<an<ComposedSentence>>* marked_alternatives = nullptr);

an<Translation> InsertEnglishCandidate(an<Translation> ordinary,
                                       const an<Candidate>& candidate,
                                       bool promote);

}  // namespace rime

#endif  // RIME_ENGLISH_COMPOSITION_H_
