//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <tuple>
#include <utf8.h>
#include <rime/dict/corrector.h>
#include <rime/dict/dictionary.h>
#include <rime/gear/auxiliary_matcher.h>
#include <rime/gear/script_translation.h>
#include <rime/gear/script_translator.h>

namespace rime {
namespace {

struct KeyEdit {
  size_t position;
  char replacement;
};

struct OriginalWord {
  const DictEntry* entry;
  size_t first;
  size_t end;
};

struct Window {
  size_t first;
  size_t end;
  size_t begin_pos;
  size_t end_pos;
};

struct OriginalContext {
  size_t first_word;
  size_t end_word;
  std::optional<DictEntry> left_piece;
  std::optional<DictEntry> right_piece;
  string text;
  double weight = 0.0;
};

class CorrectionSyllabifier : public PhraseSyllabifier {
 public:
  CorrectionSyllabifier(ScriptTranslator* translator, vector<size_t> vertices)
      : translator_(translator) {
    spans_.set_vertices(std::move(vertices));
  }

  Spans Syllabify(const Phrase*) override { return spans_; }
  string SyllableReading(SyllableId id) override {
    return translator_->SyllableReading(id);
  }

 private:
  ScriptTranslator* translator_;
  Spans spans_;
};

an<Phrase> ExactPhrase(const an<Candidate>& candidate) {
  auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(candidate));
  return phrase && !phrase->code().empty() && phrase->is_exact_match() &&
                 !phrase->entry().remaining_code_length
             ? phrase
             : nullptr;
}

bool IsSingleCharacter(const DictEntry& word) {
  return word.code.size() == 1 &&
         utf8::distance(word.text.begin(), word.text.end()) == 1;
}

vector<OriginalWord> OriginalWords(const an<Phrase>& phrase) {
  vector<OriginalWord> words;
  if (auto sentence = As<Sentence>(phrase)) {
    size_t first = 0;
    for (const auto& entry : sentence->components()) {
      const size_t end = first + entry.code.size();
      words.push_back({&entry, first, end});
      first = end;
    }
  } else if (phrase) {
    words.push_back({&phrase->entry(), 0, phrase->code().size()});
  }
  return words;
}

bool IsOpenSyllable(const string& input,
                    size_t parsed,
                    const string& delimiters,
                    Dictionary& dict) {
  const size_t begin = input.find_first_not_of(delimiters, parsed);
  if (begin == string::npos)
    return true;
  const auto tail = std::string_view(input).substr(begin);
  if (tail.size() >= dict.prism()->max_key_length())
    return false;
  vector<Prism::Match> completions;
  dict.prism()->ExpandSearch(tail, &completions, 1, dict.fuzzy_mask(),
                             kWeakSpelling, dict.spelling_view());
  return !completions.empty();
}

// Only try neighbors that produce a complete spelling around the edited key.
vector<KeyEdit> FindNeighborEdits(const string& input,
                                  const vector<bool>& editable,
                                  const SyllableGraph& original,
                                  const string& delimiters,
                                  Dictionary& dictionary,
                                  const Syllabifier& syllabifier) {
  auto& prism = *dictionary.prism();
  const size_t max_length = prism.max_key_length();
  string trial = input;
  vector<Prism::Match> matches;
  vector<KeyEdit> edits;
  for (size_t pos = 0; pos < input.size(); ++pos) {
    if (!editable[pos] || input[pos] < 'a' || input[pos] > 'z' ||
        delimiters.find(input[pos]) != string::npos)
      continue;
    const size_t earliest = pos >= max_length ? pos - max_length + 1 : 0;
    for (const auto key : corrector::KeyboardNeighbors(input[pos])) {
      if (key < 'a' || key > 'z' || delimiters.find(key) != string::npos)
        continue;
      trial[pos] = key;
      bool complete = false;
      for (auto vertex = original.vertices.lower_bound(earliest);
           vertex != original.vertices.end() && vertex->first <= pos &&
           !complete;
           ++vertex) {
        const auto begin = trial.find_first_not_of(delimiters, vertex->first);
        if (begin > pos)
          continue;
        matches.clear();
        syllabifier.MatchSpellingPrefixes(std::string_view(trial).substr(begin),
                                          prism, &matches);
        for (const auto& match : matches) {
          if (begin + match.length <= pos)
            continue;
          for (auto spelling =
                   prism.QuerySpelling(match.value, dictionary.fuzzy_mask(),
                                       dictionary.spelling_view());
               !spelling.exhausted(); spelling.Next()) {
            const auto props = spelling.properties();
            if (props.type < kAbbreviation && !props.is_correction &&
                !props.fuzzy_mask) {
              complete = true;
              break;
            }
          }
          if (complete)
            break;
        }
      }
      trial[pos] = input[pos];
      if (complete)
        edits.push_back({pos, key});
    }
  }
  return edits;
}

string SliceText(const OriginalWord& word, size_t first, size_t end) {
  const auto& text = word.entry->text;
  if (first == word.first && end == word.end)
    return text;
  if (static_cast<size_t>(utf8::distance(text.begin(), text.end())) !=
      word.end - word.first)
    return {};
  auto begin = text.begin();
  utf8::advance(begin, first - word.first, text.end());
  auto finish = begin;
  utf8::advance(finish, end - first, text.end());
  return string(begin, finish);
}

bool LexiconContains(Dictionary& dictionary,
                     UserDictionary* user_dictionary,
                     const DictEntry& entry) {
  return dictionary.Contains(entry.code, entry.text) ||
         (user_dictionary && user_dictionary->Contains(entry));
}

// When a replacement ends inside a word, retain its original text and reading
// only if that remaining part is also a dictionary word.
std::optional<DictEntry> RetainWord(Dictionary& dictionary,
                                    UserDictionary* user_dictionary,
                                    const OriginalWord& word,
                                    size_t first,
                                    size_t end) {
  DictEntry entry;
  entry.text = SliceText(word, first, end);
  if (entry.text.empty())
    return std::nullopt;
  entry.code = Code(word.entry->code.begin() + first - word.first,
                    word.entry->code.begin() + end - word.first);
  if (!LexiconContains(dictionary, user_dictionary, entry))
    return std::nullopt;
  return entry;
}

std::optional<OriginalContext> ContextForWindow(
    const vector<OriginalWord>& words,
    const vector<size_t>& word_indices,
    const Window& window,
    Dictionary& dictionary,
    UserDictionary* user_dictionary) {
  const size_t first = window.first < word_indices.size()
                           ? word_indices[window.first]
                           : words.size();
  const size_t end =
      window.end > window.first ? word_indices[window.end - 1] + 1 : first;
  OriginalContext context{first, end, {}, {}, {}, 0.0};
  for (size_t i = first; i < end; ++i) {
    const auto& word = words[i];
    const auto begin = std::max(word.first, window.first);
    const auto finish = std::min(word.end, window.end);
    auto text = SliceText(word, begin, finish);
    if (text.empty())
      return std::nullopt;
    context.text += text;
    context.weight += word.entry->weight;
    if (word.first < begin) {
      context.left_piece =
          RetainWord(dictionary, user_dictionary, word, word.first, begin);
      if (!context.left_piece)
        return std::nullopt;
    }
    if (finish < word.end) {
      context.right_piece =
          RetainWord(dictionary, user_dictionary, word, finish, word.end);
      if (!context.right_piece)
        return std::nullopt;
    }
  }
  return context;
}

enum class ChangeScope { kEditedSyllable, kEditedWord, kOtherWords };

ChangeScope GetChangeScope(const vector<OriginalWord>& words,
                           const OriginalContext& context,
                           const Window& window,
                           const DictEntry& entry,
                           const vector<size_t>& raw_vertices,
                           const vector<size_t>& spelling,
                           size_t edited_syllable,
                           bool check_edited_word) {
  const OriginalWord replacement{&entry, 0, entry.code.size()};
  const size_t start = spelling.front() - window.begin_pos;
  auto matches = [&](const OriginalWord& word, size_t first, size_t end) {
    if (first == end)
      return true;
    const size_t begin_pos = start + raw_vertices[first];
    const size_t end_pos = start + raw_vertices[end];
    const auto begin =
        std::lower_bound(spelling.begin(), spelling.end(), begin_pos);
    const auto finish = std::lower_bound(begin, spelling.end(), end_pos);
    if (begin == spelling.end() || *begin != begin_pos ||
        finish == spelling.end() || *finish != end_pos)
      return false;
    const size_t a = begin - spelling.begin();
    const size_t b = finish - spelling.begin();
    if (!std::equal(word.entry->code.begin() + first - word.first,
                    word.entry->code.begin() + end - word.first,
                    entry.code.begin() + a, entry.code.begin() + b))
      return false;
    const auto text = SliceText(word, first, end);
    return !text.empty() && text == SliceText(replacement, a, b);
  };
  auto scope = ChangeScope::kEditedSyllable;
  for (size_t i = context.first_word; i < context.end_word; ++i) {
    const auto& word = words[i];
    const size_t first = std::max(word.first, window.first);
    const size_t end = std::min(word.end, window.end);
    if (first <= edited_syllable && edited_syllable < end) {
      if (!check_edited_word || !matches(word, first, edited_syllable) ||
          !matches(word, edited_syllable + 1, end))
        scope = ChangeScope::kEditedWord;
    } else if (!matches(word, first, end)) {
      return ChangeScope::kOtherWords;
    }
  }
  return scope;
}

}  // namespace

an<Phrase> ScriptTranslation::EvaluateCorrectionWord(Dictionary* dict,
                                                     UserDictionary* user_dict,
                                                     AuxMatchProvider auxiliary,
                                                     bool full_word_only) {
  syllabifier_->SetAuxiliaryLookup(std::move(auxiliary));
  const bool found = Evaluate(
      dict, user_dict, nullptr,
      full_word_only ? LookupPurpose::kFullWord : LookupPurpose::kOrdinary);
  syllabifier_->SetAuxiliaryLookup({});
  if (!found || !PrepareCandidate())
    return nullptr;
  auto phrase = ExactPhrase(candidate_);
  return phrase && (!full_word_only || phrase->end() == end_of_input_)
             ? phrase
             : nullptr;
}

an<Phrase> ScriptTranslation::RecoverFullInput(Dictionary* dict,
                                               UserDictionary* user_dict) {
  if (!Evaluate(dict, user_dict, nullptr, LookupPurpose::kNeighborRecovery))
    return nullptr;
  auto phrase = ExactPhrase(Peek());
  if (!phrase || phrase->end() != end_of_input_)
    return nullptr;

  const auto& code = phrase->code();
  const auto vertices = SpellingVertices(*phrase);
  if (vertices.size() != code.size() + 1)
    return nullptr;
  const auto& edges = syllable_graph().edges;
  size_t literal = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    const auto& props =
        edges.at(vertices[i] - start_).at(vertices[i + 1] - start_).at(code[i]);
    literal += !props.is_correction;
  }
  // A complete fallback still needs more typed syllables than repairs.
  if (literal <= code.size() - literal)
    return nullptr;
  if (literal < code.size()) {
    if (auto sentence = As<Sentence>(phrase))
      return New<CorrectedSentence>(*sentence);
    return New<CorrectedPhrase>(*phrase);
  }
  return phrase;
}

an<Translation> ScriptTranslator::ApplyKeyCorrection(
    const string& input,
    size_t start,
    ScriptTranslation& original,
    an<Translation> ordinary,
    UserDictionary* user_dict,
    const DictTextFilter& charset) {
  const auto parsed = original.syllable_graph().interpreted_length;
  if (parsed < input.size() &&
      IsOpenSyllable(input, parsed, delimiters(), *dict_))
    return ordinary;
  auto local = ApplyLocalKeyCorrection(input, start, original,
                                       std::move(ordinary), user_dict, charset);
  if (!max_sentences_ || parsed == input.size())
    return local;
  const auto end = start + input.size();
  auto first = local ? ExactPhrase(local->Peek()) : nullptr;
  if (first && first->end() == end)
    return local;
  if (std::none_of(input.begin(), input.end(),
                   [](char key) { return key >= 'a' && key <= 'z'; }))
    return local;

  // When a one-key repair cannot reach the end, decode the complete input
  // against one graph of literal and neighboring spellings.
  auto recovery = New<ScriptTranslation>(
      this, nullptr, poet_.get(), input, start, end, max_sentences_,
      sentence_cutoff_threshold_, direct_aux_mode_ == DirectAuxMode::kChar,
      nullptr, charset);
  if (auto candidate = recovery->RecoverFullInput(dict_.get(), user_dict))
    return New<DistinctTranslation>(New<UniqueTranslation>(candidate) + local);
  return local;
}

an<Translation> ScriptTranslator::ApplyLocalKeyCorrection(
    const string& input,
    size_t start,
    ScriptTranslation& original,
    an<Translation> ordinary,
    UserDictionary* user_dict,
    const DictTextFilter& charset) {
  auto first = ordinary ? ordinary->Peek() : nullptr;
  auto raw = ExactPhrase(first);
  const size_t end = start + input.size();
  const auto& graph = original.syllable_graph();
  const bool has_gap = graph.interpreted_length < input.size();
  const bool full = raw && raw->end() == end;
  const auto source_sentence = As<Sentence>(raw);
  const bool raw_sentence = source_sentence != nullptr;
  if (full && raw_sentence &&
      std::none_of(source_sentence->components().begin(),
                   source_sentence->components().end(), IsSingleCharacter))
    return ordinary;
  if (full && raw->code().size() < 2)
    return ordinary;
  if (!full && !has_gap) {
    return ordinary;
  }
  const auto words = OriginalWords(raw);
  vector<size_t> vertices{start};
  if (raw)
    vertices = raw_sentence ? original.SpellingVertices(*raw)
                            : raw->spans().vertices();
  if (vertices.empty() || vertices.front() != start ||
      (raw && vertices.size() != raw->code().size() + 1))
    return ordinary;
  const size_t syllables = vertices.size() - 1;
  for (auto& vertex : vertices)
    vertex -= start;
  vector<bool> loose(syllables, false);
  vector<size_t> word_indices(syllables);
  for (size_t i = 0; i < words.size(); ++i) {
    const auto& word = words[i];
    loose[word.first] = IsSingleCharacter(*word.entry);
    std::fill(word_indices.begin() + word.first,
              word_indices.begin() + word.end, i);
  }

  vector<Window> windows;
  const auto key_span = dict_->prism()->max_key_length();
  if (!key_span)
    return ordinary;
  if (full && !raw_sentence) {
    windows.push_back({0, syllables, 0, input.size()});
  } else if (full) {
    auto add_window = [&](size_t begin, size_t finish) {
      windows.push_back({begin, finish, vertices[begin], vertices[finish]});
    };
    // A weak syllable can join an adjacent word of any length. A replacement
    // within both adjacent words is limited to the syllables touching it.
    for (size_t i = 0; i < syllables; ++i) {
      if (!loose[i])
        continue;
      if (i > 0) {
        const auto begin = words[word_indices[i - 1]].first;
        for (size_t first = begin; first < i; ++first)
          add_window(first, i + 1);
      }
      if (i + 1 < syllables) {
        const auto finish = words[word_indices[i + 1]].end;
        for (size_t last = i + 2; last <= finish; ++last)
          add_window(i, last);
      }
      if (i > 0 && i + 1 < syllables)
        add_window(i - 1, i + 2);
    }
    auto boundaries = [](const Window& window) {
      return std::tie(window.first, window.end);
    };
    std::sort(windows.begin(), windows.end(),
              [&](const auto& a, const auto& b) {
                return boundaries(a) < boundaries(b);
              });
    windows.erase(std::unique(windows.begin(), windows.end(),
                              [&](const auto& a, const auto& b) {
                                return boundaries(a) == boundaries(b);
                              }),
                  windows.end());
  } else {
    // Search around the broken spelling and allow one following syllable.
    // A known prefix word supplies a start boundary, independent of its size.
    const size_t limit =
        std::min(input.size(), graph.interpreted_length + 2 * (key_span + 1));
    auto add_window = [&](size_t from) {
      windows.push_back({from, syllables, vertices[from], limit});
    };
    if (!words.empty()) {
      if (words.size() > 1 && loose.back())
        add_window(words[words.size() - 2].first);
      add_window(words.back().first);
    }
    add_window(syllables);
  }
  if (windows.empty())
    return ordinary;

  // Complete words and runs of uncombined syllables form the source units.
  auto is_source_boundary = [&](size_t i) {
    return i == 0 || i == syllables ||
           (word_indices[i - 1] != word_indices[i] &&
            !(loose[i - 1] && loose[i]));
  };
  auto covers_source_units = [&](const Window& window) {
    return is_source_boundary(window.first) && is_source_boundary(window.end);
  };
  const bool score_corrections =
      max_sentences_ && poet_->HasExactCollocationModel();
  if (full && !score_corrections) {
    // A partial source span can only be offered with contextual evidence.
    windows.erase(std::remove_if(windows.begin(), windows.end(),
                                 [&](const Window& window) {
                                   return !covers_source_units(window);
                                 }),
                  windows.end());
    if (windows.empty())
      return ordinary;
  }

  auto touches_loose = [&](size_t i, const Window& window) {
    return loose[i] || (i > window.first && loose[i - 1]) ||
           (i + 1 < window.end && loose[i + 1]);
  };
  vector<bool> editable(input.size(), false);
  if (full) {
    for (const auto& window : windows) {
      const bool whole = window.first == 0 && window.end == syllables;
      for (size_t i = window.first; i < window.end; ++i) {
        if (whole || touches_loose(i, window))
          std::fill(editable.begin() + vertices[i],
                    editable.begin() + vertices[i + 1], true);
      }
    }
  } else {
    const size_t parsed = graph.interpreted_length;
    const size_t first = parsed >= key_span ? parsed - key_span + 1 : 0;
    const size_t finish = std::min(input.size(), parsed + key_span);
    std::fill(editable.begin() + first, editable.begin() + finish, true);
  }
  const Syllabifier syllabifier(delimiters(), false, strict_spelling(),
                                canonicalizer());
  const auto edits = FindNeighborEdits(input, editable, graph, delimiters(),
                                       *dict_, syllabifier);
  if (edits.empty())
    return ordinary;

  // Reuse raw AUX matches in the local lookup, excluding the replaced key.
  auto auxiliary_matches = original.TakeAuxiliaryMatches();
  auto auxiliary = [&](const KeyEdit& edit, size_t limit) -> AuxMatchProvider {
    if (!auxiliary_matches)
      return {};
    return [&, pos = edit.position, limit](std::string_view tail,
                                           const vector<Prism::Match>&,
                                           vector<AuxGraphMatch>* out) {
      const size_t begin = limit - tail.size();
      if (begin == pos)
        return;
      auto [it, inserted] = auxiliary_matches->try_emplace(begin);
      if (inserted) {
        const auto raw_tail = std::string_view(input).substr(begin);
        vector<Prism::Match> prefixes;
        dict_->prism()->CommonPrefixSearch(raw_tail, &prefixes);
        auxiliary_matcher()->Lookup(raw_tail, prefixes, &it->second, charset);
      }
      for (const auto& match : it->second) {
        if (match.length <= tail.size() &&
            (begin > pos || begin + match.length <= pos)) {
          out->push_back(match);
        }
      }
    };
  };

  struct Match {
    Window window;
    OriginalContext context;
    an<Phrase> word;
    vector<size_t> spelling;
    std::tuple<bool, bool, double, size_t, double> rank;
  };
  std::optional<Match> best;
  const auto preceding = score_corrections ? GetPrecedingText(start) : string();
  for (const auto& window : windows) {
    const bool whole = full && window.first == 0 && window.end == syllables;
    const bool complete_span = full && covers_source_units(window);
    std::optional<OriginalContext> context;
    string trial =
        input.substr(window.begin_pos, window.end_pos - window.begin_pos);
    auto edit_start = std::lower_bound(
        edits.begin(), edits.end(), window.begin_pos,
        [](const KeyEdit& edit, size_t pos) { return edit.position < pos; });
    for (auto it = edit_start;
         it != edits.end() && it->position < window.end_pos; ++it) {
      const auto& edit = *it;
      const size_t edited_syllable =
          std::upper_bound(vertices.begin(), vertices.end(), edit.position) -
          vertices.begin() - 1;
      bool near_loose = false;
      if (full && raw_sentence) {
        near_loose = touches_loose(edited_syllable, window);
        if (!near_loose && !whole)
          continue;
      }
      const size_t local = edit.position - window.begin_pos;
      trial[local] = edit.replacement;
      auto lookup = New<ScriptTranslation>(
          this, nullptr, nullptr, trial, start + window.begin_pos,
          start + window.end_pos, 0, 0.0, false, nullptr, charset);
      trial[local] = input[edit.position];
      auto word = lookup->EvaluateCorrectionWord(
          dict_.get(), user_dict, auxiliary(edit, window.end_pos), full);
      if (!word || word->entry().abbreviated_auxiliary ||
          word->code().empty() ||
          (full && word->code().size() != window.end - window.first) ||
          (!full && word->end() <= start + graph.interpreted_length))
        continue;
      auto spelling = lookup->SpellingVertices(*word, local, local + 1);
      if (spelling.empty() ||
          !original.SpellingVertices(*word, edit.position, edit.position + 1)
               .empty())
        continue;
      if (full && !std::equal(spelling.begin(), spelling.end(),
                              vertices.begin() + window.first,
                              [start](size_t absolute, size_t relative) {
                                return absolute == relative + start;
                              }))
        continue;

      if (!context) {
        context =
            ContextForWindow(words, word_indices, window, *dict_, user_dict);
        if (!context)
          break;
        if (full && raw_sentence) {
          DictEntry entry;
          entry.text = context->text;
          entry.code = Code(raw->code().begin() + window.first,
                            raw->code().begin() + window.end);
          // A sentence can split a word already available under the input.
          // Verify this only when a replacement for that span exists.
          if (LexiconContains(*dict_, user_dict, entry))
            break;
        }
      }
      if (full && word->text() == context->text)
        continue;
      const auto scope = GetChangeScope(
          words, *context, window, word->entry(), vertices, spelling,
          edited_syllable, complete_span && near_loose && score_corrections);
      const bool keeps_words = scope != ChangeScope::kOtherWords;
      if (!whole && !keeps_words)
        continue;

      double gain = 0.0;
      bool promote = !full;
      if (near_loose && score_corrections && keeps_words) {
        const auto& left = context->left_piece ? context->left_piece->text
                           : context->first_word
                               ? words[context->first_word - 1].entry->text
                               : preceding;
        const auto& right = context->right_piece ? context->right_piece->text
                            : context->end_word < words.size()
                                ? words[context->end_word].entry->text
                                : string{};
        gain = poet_->CorrectionGain(left, context->text, word->text(), right);
        if (complete_span && scope == ChangeScope::kEditedSyllable &&
            gain > 0.0)
          promote = !poet_->PreferAttestedInput(left, context->text,
                                                word->text(), right);
      }

      // A partial source span needs model support even as an alternative.
      if (full && !whole && (gain < 0.0 || (!complete_span && gain == 0.0)))
        continue;
      const bool splits_word = context->left_piece || context->right_piece;
      const double dictionary_gain =
          word->weight() - (splits_word ? 0.0 : context->weight);
      auto rank = std::make_tuple(promote, !splits_word, gain,
                                  word->code().size(), dictionary_gain);
      if (!best || rank > best->rank)
        best =
            Match{window, *context, std::move(word), std::move(spelling), rank};
    }
  }
  if (!best)
    return ordinary;

  auto& [window, context, word, spelling, rank] = *best;
  an<Phrase> candidate = word;
  vector<size_t> final_vertices(vertices.begin(),
                                vertices.begin() + window.first);
  for (auto& relative : final_vertices)
    relative += start;
  final_vertices.insert(final_vertices.end(), spelling.begin(), spelling.end());

  auto sentence = New<CorrectedSentence>(language());
  const double weight = word->weight();
  auto append = [&](const DictEntry& entry, size_t boundary) {
    sentence->Extend(entry, boundary, weight);
  };
  for (size_t i = 0; i < context.first_word; ++i)
    append(*words[i].entry, vertices[words[i].end]);
  if (context.left_piece)
    append(*context.left_piece, window.begin_pos);
  append(word->entry(), word->end() - start);
  if (context.right_piece)
    append(*context.right_piece, vertices[words[context.end_word - 1].end]);
  for (size_t i = context.end_word; i < words.size(); ++i)
    append(*words[i].entry, vertices[words[i].end]);

  if (full) {
    for (size_t i = window.end + 1; i < vertices.size(); ++i)
      final_vertices.push_back(start + vertices[i]);
  } else if (word->end() < end) {
    // The edited word can restore a broken spelling. Decode any remaining
    // input from the original keys, starting immediately after that word.
    auto suffix = New<ScriptTranslation>(
        this, nullptr, poet_.get(), input.substr(word->end() - start),
        word->end(), end, max_sentences_ ? 1 : 0, sentence_cutoff_threshold_,
        auxiliary_matches != nullptr, nullptr, charset);
    if (suffix->Evaluate(dict_.get(), user_dict)) {
      auto tail = ExactPhrase(suffix->Peek());
      if (tail && tail->end() == end) {
        const auto tail_vertices = suffix->SpellingVertices(*tail);
        if (!tail_vertices.empty()) {
          final_vertices.insert(final_vertices.end(), tail_vertices.begin() + 1,
                                tail_vertices.end());
          if (auto tail_sentence = As<Sentence>(tail)) {
            size_t boundary = word->end() - start;
            for (size_t i = 0; i < tail_sentence->size(); ++i) {
              boundary += tail_sentence->word_lengths()[i];
              append(tail_sentence->components()[i], boundary);
            }
          } else {
            append(tail->entry(), end - start);
          }
        }
      }
    }
  }
  if (sentence->size() > 1) {
    sentence->Offset(start);
    candidate = std::move(sentence);
  } else {
    candidate = New<CorrectedPhrase>(*candidate);
  }
  string preedit;
  for (size_t i = 1; i < final_vertices.size(); ++i) {
    if (!preedit.empty() && delimiters().find(preedit.back()) == string::npos)
      preedit += delimiters().at(0);
    preedit.append(input, final_vertices[i - 1] - start,
                   final_vertices[i] - final_vertices[i - 1]);
  }
  candidate->set_preedit(FormatPreedit(preedit));
  if (candidate->comment().empty() &&
      static_cast<int>(candidate->code().size()) <= spelling_hints()) {
    auto spelling = Spell(candidate->code());
    if (always_show_comments() || spelling != candidate->preedit())
      candidate->set_comment(spelling);
  }
  candidate->set_syllabifier(
      New<CorrectionSyllabifier>(this, std::move(final_vertices)));
  auto correction = New<UniqueTranslation>(candidate);
  if (!std::get<0>(rank))
    return MergeFallback(std::move(ordinary), correction);
  return New<DistinctTranslation>(correction + ordinary);
}

}  // namespace rime
