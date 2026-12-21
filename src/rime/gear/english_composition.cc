//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <array>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/english_composition.h>
#include <rime/gear/fixed_word_lookup.h>
#include <rime/gear/user_rank.h>
#include <rime/translation.h>

namespace rime {
namespace {

bool IsUpper(char letter) {
  return letter >= 'A' && letter <= 'Z';
}

bool IsLower(char letter) {
  return letter >= 'a' && letter <= 'z';
}

char Lowercase(char letter) {
  return IsUpper(letter) ? letter + ('a' - 'A') : letter;
}

constexpr unsigned kChinese = 1;
constexpr unsigned kEnglish = 2;
// A fixed word already establishes a mixed path, even without a separate
// English token. Its own origin still controls formatting and learning.
constexpr unsigned kMixed = kChinese | kEnglish;
using WordOrigin = ComposedWord::Source;

struct CompositionPath {
  // Every edge advances. Earlier beams are stable once they are expanded.
  const CompositionPath* previous = nullptr;
  an<DictEntry> entry;
  std::optional<EnglishWord> continuation;
  size_t end = 0;
  size_t split = 0;
  double score = 0.;
  size_t english_words = 0;
  bool explicit_english = false;
  bool marked_english = false;
  bool ends_in_marked_word = false;
  double english_backoff = 0.;
  WordOrigin source = WordOrigin::kChinese;
  size_t longest_binding = 0;

  bool ends_in_english() const { return source == WordOrigin::kEnglish; }

  bool BetterThan(const CompositionPath& other) const {
    if (longest_binding != other.longest_binding)
      return longest_binding > other.longest_binding;
    return score > other.score;
  }
};

// The Chinese model charges one unknown-word cost per English run. A long
// dictionary match can remove that cost, never earn a bonus per letter.
double EnglishRunBackoff(const CompositionPath& line,
                         const EnglishSpan& span,
                         const vector<EnglishSpan>& alternatives,
                         double backoff) {
  const auto& last = span.last();
  if (last.entry->remaining_code_length)
    return backoff;
  if (last.length - last.marked >= kLongEnglishWordLength) {
    // A short prefix paired with a long word must not claim the same
    // advantage as an exact unsplit spelling (e.g. I + phone vs iPhone).
    if (span.second && std::any_of(alternatives.begin(), alternatives.end(),
                                   [&](const EnglishSpan& other) {
                                     return !other.second &&
                                            other.end() == last.end;
                                   }))
      return backoff;
    return 0.;
  }
  // Only independently valid words can carry the preceding match forward.
  if (line.english_words && !span.second && !span.requires_previous_word)
    return line.english_backoff;
  return backoff;
}

using Beams = std::array<vector<CompositionPath>, kChinese + kEnglish + 1>;

void Retain(vector<CompositionPath>& beam, CompositionPath line, size_t width) {
  // Prefer one intact spelling (e.g. QQ号码 over QQ号 + 码). Once it is
  // shared by two paths, additional short matches must not win by count.
  line.longest_binding =
      std::max(line.longest_binding, line.previous->longest_binding);
  const auto place =
      std::upper_bound(beam.begin(), beam.end(), line,
                       [](const CompositionPath& a, const CompositionPath& b) {
                         return a.BetterThan(b);
                       });
  if (static_cast<size_t>(place - beam.begin()) >= width)
    return;
  beam.insert(place, std::move(line));
  if (beam.size() > width)
    beam.pop_back();
}

string ChineseContext(const CompositionPath& line) {
  if (!line.entry || line.ends_in_english())
    return {};
  const auto* previous = line.previous;
  if (!previous || !previous->entry || previous->ends_in_english())
    return line.entry->text;
  return previous->entry->text + line.entry->text;
}

}  // namespace

bool IsEnglishLetter(char key) {
  return IsUpper(key) || IsLower(key);
}

bool CanCompleteEnglishWord(std::string_view code) {
  constexpr int kMinLetters = 4;
  return std::count_if(code.begin(), code.end(), IsEnglishLetter) >=
         kMinLetters;
}

bool CanCompleteEnglishEntry(Dictionary& dictionary, const DictEntry& entry) {
  const auto last_space = entry.text.find_last_of(' ');
  if (!entry.remaining_code_length || last_space == string::npos)
    return true;
  // A dictionary phrase can use a compact spelling or an abbreviation.
  // Carry a prefix into its last word only when its spelling proves that
  // boundary. An abbreviated phrase can still match exactly.
  string code;
  if (entry.custom_code.empty()) {
    vector<string> units;
    if (!dictionary.Decode(entry.code, &units))
      return false;
    for (const auto& unit : units)
      code += unit;
  } else {
    code = entry.custom_code;
    while (!code.empty() && code.back() == ' ')
      code.pop_back();
  }
  if (code.size() <= entry.remaining_code_length)
    return false;
  auto letters = [](std::string_view text) {
    string result;
    for (char key : text) {
      if (IsEnglishLetter(key))
        result += Lowercase(key);
    }
    return result;
  };
  if (letters(code) != letters(entry.text))
    return false;
  const auto previous =
      letters(std::string_view(entry.text).substr(0, last_space));
  const auto typed = letters(std::string_view(code).substr(
      0, code.size() - entry.remaining_code_length));
  return typed.size() >= previous.size() &&
         CanCompleteEnglishWord(
             std::string_view(typed).substr(previous.size()));
}

string LowercaseEnglish(std::string_view text) {
  string lower(text);
  std::transform(lower.begin(), lower.end(), lower.begin(), Lowercase);
  return lower;
}

void PreserveTypedEnglishCase(string& term, std::string_view raw) {
  if (std::none_of(raw.begin(), raw.end(), IsUpper))
    return;
  auto typed = raw.begin();
  auto written = term.begin();
  for (;;) {
    typed = std::find_if(typed, raw.end(), IsEnglishLetter);
    written = std::find_if(written, term.end(), IsEnglishLetter);
    if (typed == raw.end() || written == term.end() ||
        Lowercase(*typed) != Lowercase(*written))
      break;
    ++typed;
    ++written;
  }
  if (typed != raw.end() || written != term.end())
    return;
  typed = raw.begin();
  for (auto& key : term) {
    if (IsEnglishLetter(key)) {
      typed = std::find_if(typed, raw.end(), IsEnglishLetter);
      key = *typed++;
    }
  }
}

string FormatEnglishPreedit(std::string_view raw, std::string_view term) {
  if (term.find(' ') == std::string_view::npos)
    return string(raw);
  string preedit;
  size_t index = 0;
  for (char key : term) {
    if (key == ' ') {
      preedit += key;
      continue;
    }
    if (index == raw.size() || !IsEnglishLetter(key) ||
        Lowercase(key) != Lowercase(raw[index]))
      return string(raw);
    preedit += raw[index++];
  }
  if (index != raw.size())
    return string(raw);
  return preedit;
}

EnglishWordLookup::EnglishWordLookup(Dictionary& dictionary,
                                     std::string_view input,
                                     const string& delimiters,
                                     size_t max_homophones,
                                     bool mixed,
                                     const hash_set<string>& blacklist,
                                     UserDictionary* user_dict,
                                     bool complete_last_word,
                                     Dictionary* script_dictionary)
    : dictionary_(dictionary),
      input_(input),
      delimiters_(delimiters),
      max_homophones_(max_homophones),
      mixed_(mixed),
      blacklist_(blacklist),
      user_dict_(user_dict),
      lowercase_(LowercaseEnglish(input)),
      words_(input.size() + 1),
      spans_(input.size() + 1),
      completions_(complete_last_word ? input.size() + 1 : 0) {
  if (!script_dictionary || lowercase_ == input ||
      !script_dictionary->prism()->HasCodeChoices())
    return;
  // A closed spelling can use ASCII case to select a narrower reading of the
  // shared code. In mixed composition that case belongs to the spelling.
  const std::string_view lower(lowercase_);
  for (size_t begin = SkipDelimiters(0); begin < input.size();) {
    const size_t end = input.find_first_of(delimiters_, begin);
    if (end == std::string_view::npos)
      break;
    const auto raw = input.substr(begin, end - begin);
    const auto folded = lower.substr(begin, end - begin);
    if (raw != folded && raw.back() != '/') {
      prism::CodeChoiceLayer unprepared;
      const auto* choices =
          script_dictionary->QueryCodeChoiceLayer(folded, &unprepared);
      if (choices &&
          std::any_of(choices->begin(), choices->end(),
                      [raw](const auto& item) { return item.code == raw; })) {
        if (reserved_spelling_bytes_.empty())
          reserved_spelling_bytes_.resize(words_.size());
        std::fill_n(reserved_spelling_bytes_.begin() + begin, raw.size(), true);
      }
    }
    begin = SkipDelimiters(end);
  }
}

size_t EnglishWordLookup::SkipDelimiters(size_t pos) const {
  while (pos < input_.size() && delimiters_.find(input_[pos]) != string::npos)
    ++pos;
  return pos;
}

const vector<EnglishWord>& EnglishWordLookup::WordsAt(size_t start) {
  auto& cached = words_[start];
  if (cached)
    return *cached;
  auto& words = cached.emplace();
  const size_t begin = SkipDelimiters(start);
  if (!reserved_spelling_bytes_.empty() && reserved_spelling_bytes_[begin])
    return words;
  auto rest = std::string_view(lowercase_).substr(begin);
  const size_t letters =
      std::find_if_not(rest.begin(), rest.end(), IsLower) - rest.begin();
  if (!letters)
    return words;
  // A trailing slash may be part of a derived spelling. It advances the
  // boundary only when the English dictionary actually matches it.
  const bool slash = letters < rest.size() && rest[letters] == '/' &&
                     delimiters_.find('/') == string::npos;
  rest = rest.substr(0, letters + slash);
  auto learned = user_dict_ ? user_dict_->LookupWordPrefixes(rest)
                            : UserDictEntryCollector{};
  auto append = [&](size_t length, auto& entries, size_t limit) {
    const auto literal = input_.substr(begin, length);
    const bool uppercase = std::any_of(literal.begin(), literal.end(), IsUpper);
    const size_t end = SkipDelimiters(begin + length);
    for (size_t count = 0; count < limit && !entries.exhausted();
         entries.Next()) {
      auto entry = entries.Peek();
      if (!blacklist_.contains(entry->text)) {
        words.push_back(
            {std::move(entry), end, length, uppercase, literal.back() == '/'});
        ++count;
      }
    }
  };
  const bool letters_as_codes = dictionary_.uses_english_codes();
  auto append_users = [&](DictEntryCollector* matches) {
    for (auto& [length, entries] : learned) {
      if (!blacklist_.empty())
        entries.AddFilter([this](const an<DictEntry>& entry) {
          return !blacklist_.contains(entry->text);
        });
      DictEntryIterator* fixed = nullptr;
      if (matches) {
        // Letter graphs use absolute end positions, prefix lookup uses lengths.
        const size_t key =
            letters_as_codes ? SkipDelimiters(begin + length) : length;
        auto it = matches->find(key);
        if (it != matches->end())
          fixed = &it->second;
      }
      user_rank::PromoteSentenceHead(fixed, entries);
      append(length, entries, max_homophones_);
    }
  };
  auto append_system = [&](size_t length, DictEntryIterator& entries) {
    const auto user = learned.find(length);
    if (user != learned.end()) {
      entries.AddTextFilter([user](const string& text) {
        return std::none_of(
            user->second.entries().begin(), user->second.entries().end(),
            [&](const auto& entry) { return entry->text == text; });
      });
    }
    append(length, entries, max_homophones_);
  };
  if (letters_as_codes) {
    if (!letter_graph_) {
      dictionary_.BuildEnglishCodeGraph(lowercase_, delimiters_,
                                        &letter_graph_.emplace(), true);
    }
    const auto code_end = begin + rest.size();
    const auto limit = SkipDelimiters(code_end);
    auto matches = dictionary_.Lookup(*letter_graph_, begin, &blacklist_);
    append_users(matches.get());
    if (matches) {
      for (auto& [end, entries] : *matches) {
        if (end > limit)
          break;
        append_system((std::min)(end, code_end) - begin, entries);
      }
    }
  } else {
    auto matches = dictionary_.LookupWordPrefixes(rest);
    append_users(&matches);
    for (auto& [length, entries] : matches)
      append_system(length, entries);
  }
  return words;
}

const vector<EnglishSpan>& EnglishWordLookup::At(size_t start) {
  auto& cached = spans_[start];
  if (cached)
    return *cached;
  auto& spans = cached.emplace();
  const size_t begin = SkipDelimiters(start);
  const bool begins_at_delimiter =
      begin > 0 && delimiters_.find(input_[begin - 1]) != string::npos;
  for (const auto& word : WordsAt(start)) {
    if (!mixed_ || word.marked || word.uppercase || word.length > 2 ||
        begins_at_delimiter || begin + word.length != word.end) {
      spans.push_back({word, std::nullopt});
      continue;
    }
    if (word.length == 2)
      spans.push_back({word, std::nullopt, true});
    // An unmarked short name cannot establish a run. Ordinary lowercase
    // words such as "am" can still anchor a pair such as "I am".
    for (const auto& next : WordsAt(word.end)) {
      const auto& text = next.entry->text;
      const bool short_lowercase_word =
          next.length == 2 && text.size() == 2 &&
          std::all_of(text.begin(), text.end(), IsLower);
      if (next.marked || next.length > 2 || next.uppercase ||
          short_lowercase_word)
        spans.push_back({word, next});
    }
  }
  return spans;
}

bool EnglishWordLookup::ConflictsWithBinding(size_t begin, size_t end) const {
  // The boundary pass has already collected the reachable English words.
  // A fixed spelling must not claim an entire word (iphone -> a model
  // number) or cut through one (我的IP | ho | ne vs 我的 | iPhone).
  for (size_t i = begin; i < end; ++i) {
    if (!spans_[i])
      continue;
    for (const auto& span : *spans_[i]) {
      if (span.second || span.requires_previous_word)
        continue;
      if (span.end() > end || (i == begin && span.end() == end))
        return true;
    }
  }
  return false;
}

an<DictEntry> EnglishWordLookup::CompleteAt(size_t start,
                                            size_t previous_words) {
  // Only the last word of an established English run may use a completion.
  if (completions_.empty() || previous_words < 2)
    return nullptr;
  auto& cache = completions_[start];
  if (cache)
    return *cache;
  cache.emplace();
  const auto tail = std::string_view(lowercase_).substr(SkipDelimiters(start));
  if (!CanCompleteEnglishWord(tail) ||
      !std::all_of(tail.begin(), tail.end(), IsLower))
    return nullptr;
  const auto& exact = WordsAt(start);
  if (std::any_of(exact.begin(), exact.end(), [&](const EnglishWord& word) {
        return word.end == input_.size();
      })) {
    return nullptr;
  }
  auto consider = [&](auto& entries) {
    for (; !entries.exhausted(); entries.Next()) {
      auto entry = entries.Peek();
      if (entry->remaining_code_length == 1 &&
          !blacklist_.contains(entry->text) &&
          CanCompleteEnglishEntry(dictionary_, *entry) &&
          (!*cache || entry->weight > (*cache)->weight)) {
        *cache = std::move(entry);
      }
    }
  };
  if (user_dict_) {
    UserDictEntryIterator entries;
    user_dict_->LookupWords(&entries, string(tail), true);
    consider(entries);
  }
  DictEntryIterator entries;
  dictionary_.LookupWords(&entries, tail, true, max_homophones_, &blacklist_);
  consider(entries);
  return *cache;
}

ComposedSentence::ComposedSentence(std::string_view input,
                                   size_t start,
                                   vector<ComposedWord> words,
                                   double weight,
                                   bool explicit_english,
                                   bool mixed)
    : SimpleCandidate(mixed ? "mixed_sentence" : "english_sentence",
                      start,
                      start + input.size(),
                      ""),
      words_(std::move(words)),
      weight_(weight),
      explicit_english_(explicit_english) {
  bool ends_with_letter = false;
  for (const auto& word : words_) {
    const auto raw = input.substr(word.start - start, word.end - word.start);
    const bool english = word.source == WordOrigin::kEnglish;
    const auto& term = word.entry->text;
    const bool fixed = word.source == WordOrigin::kFixed && !term.empty();
    if (ends_with_letter &&
        (english || (fixed && IsEnglishLetter(term.front()))))
      text_ += ' ';
    if (english) {
      auto text = word.entry->text;
      PreserveTypedEnglishCase(text, raw);
      text_ += text;
    } else {
      text_ += word.entry->text;
    }
    if (!preedit_.empty() && preedit_.back() != ' ' && preedit_.back() != '\'')
      preedit_ += ' ';
    if (english)
      preedit_ += FormatEnglishPreedit(raw, word.entry->text);
    else
      preedit_.append(raw);
    ends_with_letter = english || (fixed && IsEnglishLetter(term.back()));
  }
}

an<ComposedSentence> ComposeWordSequence(
    std::string_view input,
    size_t start,
    EnglishWordLookup* english,
    const WordGraph* chinese,
    const Poet* poet,
    size_t beam_width,
    FixedWordLookup* fixed,
    vector<an<ComposedSentence>>* marked_alternatives) {
  if (input.empty())
    return nullptr;
  vector<Beams> states(input.size() + 1);
  states[0][0].emplace_back();
  const double english_backoff = poet ? poet->ScoreWord({}, {}, 0., false) : 0.;
  // Without a model this is the normal per-token segmentation penalty.
  const bool adjust_backoff =
      english_backoff < 0. && poet && poet->HasExactCollocationModel();
  for (size_t pos = 0; pos < input.size(); ++pos) {
    const auto& current = states[pos];
    if (std::all_of(current.begin(), current.end(),
                    [](const auto& beam) { return beam.empty(); }))
      continue;
    static const vector<EnglishSpan> no_spans;
    const auto& spans = english ? english->At(pos) : no_spans;
    static const vector<FixedWord> no_fixed_words;
    const auto& fixed_words = fixed ? fixed->At(pos) : no_fixed_words;
    // Resolve each fixed interval once, independently of beam width.
    struct Binding {
      const FixedWord& word;
      size_t length;
    };
    vector<Binding> bindings;
    for (const auto& word : fixed_words) {
      if (!pos && word.end == input.size())
        continue;
      const bool binds =
          !english || !english->ConflictsWithBinding(pos, word.end);
      bindings.push_back({word, binds ? word.end - pos : 0});
    }
    const WordGraph::mapped_type* chinese_words = nullptr;
    if (chinese) {
      const auto found = chinese->find(pos);
      if (found != chinese->end())
        chinese_words = &found->second;
    }
    for (unsigned languages = 0; languages <= kChinese + kEnglish;
         ++languages) {
      for (const auto& line : current[languages]) {
        auto extend_english = [&](const EnglishSpan& span) {
          const size_t end = span.end();
          if (pos == 0 && end == input.size() && !span.second)
            return;
          const double backoff =
              adjust_backoff
                  ? EnglishRunBackoff(line, span, spans, english_backoff)
                  : english_backoff;
          const double weight = line.score + (backoff - line.english_backoff) +
                                span.first.entry->weight +
                                (span.second ? span.second->entry->weight : 0.);
          const auto marked = span.marked();
          const auto ends_in_marked_word = span.last().marked;
          // A marked word confirms its own spelling. It doesn't anchor an
          // unmarked short word or a completion on the other side of '/'.
          Retain(
              states[end][languages | kEnglish],
              {&line, span.first.entry, span.second, end, span.first.end,
               weight,
               ends_in_marked_word ? 0 : line.english_words + span.word_count(),
               line.explicit_english || span.uppercase() || marked,
               line.marked_english || marked, ends_in_marked_word, backoff,
               WordOrigin::kEnglish},
              beam_width);
        };
        for (const auto& span : spans) {
          if (!span.requires_previous_word || line.english_words)
            extend_english(span);
        }
        if (english && line.english_words) {
          if (auto completion = english->CompleteAt(pos, line.english_words))
            extend_english({{std::move(completion), input.size(),
                             input.size() - pos, false},
                            std::nullopt});
        }
        if (!chinese_words && bindings.empty())
          continue;
        const string context = ChineseContext(line);
        for (const auto& [word, bound] : bindings) {
          const double score =
              line.score + poet->ScoreWord(context, word.entry->text,
                                           word.entry->weight,
                                           word.end == input.size());
          Retain(states[word.end][kMixed],
                 {&line, word.entry, std::nullopt, word.end, 0, score, 0,
                  line.explicit_english, line.marked_english, false, 0.,
                  WordOrigin::kFixed, bound},
                 beam_width);
        }
        if (!chinese_words)
          continue;
        for (const auto& [end, entries] : *chinese_words) {
          for (const auto& entry : entries) {
            const double weight =
                line.score +
                poet->ScoreWord(context, entry->text, entry->weight,
                                static_cast<size_t>(end) == input.size());
            Retain(states[end][languages | kChinese],
                   {&line, entry, std::nullopt, static_cast<size_t>(end), 0,
                    weight, 0, line.explicit_english, line.marked_english},
                   beam_width);
          }
        }
      }
    }
  }
  const auto& english_lines = states.back()[kEnglish];
  const auto& mixed_lines = states.back()[kMixed];
  const bool mixed = !mixed_lines.empty() &&
                     (english_lines.empty() ||
                      mixed_lines.front().BetterThan(english_lines.front()));
  const auto& complete = mixed ? mixed_lines : english_lines;
  if (complete.empty())
    return nullptr;
  auto make_candidate = [&](const CompositionPath& path) {
    vector<ComposedWord> words;
    for (auto line = &path; line->entry; line = line->previous) {
      if (line->continuation) {
        words.push_back({line->continuation->entry, start + line->split,
                         start + line->end, WordOrigin::kEnglish});
      }
      words.push_back({line->entry, start + line->previous->end,
                       start + (line->continuation ? line->split : line->end),
                       line->source});
    }
    std::reverse(words.begin(), words.end());
    return New<ComposedSentence>(input, start, std::move(words), path.score,
                                 path.explicit_english, mixed);
  };
  const auto& best = complete.front();
  auto first = make_candidate(best);
  if (mixed && best.marked_english && marked_alternatives) {
    // Retain the distinct homophones already found by the same search.
    hash_set<string> seen{first->text()};
    for (auto it = complete.begin() + 1; it != complete.end(); ++it) {
      if (!it->marked_english)
        continue;
      auto candidate = make_candidate(*it);
      if (seen.insert(candidate->text()).second)
        marked_alternatives->push_back(std::move(candidate));
    }
  }
  return first;
}

an<Translation> InsertEnglishCandidate(an<Translation> ordinary,
                                       const an<Candidate>& candidate,
                                       bool promote) {
  if (!candidate)
    return ordinary;
  auto addition = New<UniqueTranslation>(candidate);
  const auto first = ordinary ? ordinary->Peek() : nullptr;
  if (!first)
    return addition;
  if (first->text() == candidate->text() && first->end() == candidate->end())
    return ordinary;
  if (promote)
    return New<DistinctTranslation>(addition + ordinary);
  ordinary->Next();
  auto head = New<FifoTranslation>();
  head->Append(first);
  head->Append(candidate);
  return New<DistinctTranslation>(head + ordinary);
}

}  // namespace rime
