//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/script_sentence.h>
#include <algorithm>
#include <iterator>
#include <tuple>
#include <rime/gear/english_composition.h>
#include <rime/gear/fixed_word_lookup.h>
#include <rime/gear/script_translation.h>
#include <rime/gear/script_translator.h>
#include <rime/gear/user_rank.h>

namespace rime {

SentenceWindow::SentenceWindow(Dictionary& dictionary, size_t start)
    : cache(dictionary), start(start) {}

void SentenceWindow::Refresh(const string& input, const SyllableGraph& graph) {
  cache.Refresh(graph);
  if (input.size() <= previous_input_.size() ||
      input.compare(0, previous_input_.size(), previous_input_) != 0) {
    history.reset();
    shared_initials.reset();
    fixed_rows.clear();
  } else if (!fixed_rows.empty()) {
    for (auto pos : cache.ChangedWordStarts(graph.interpreted_length))
      fixed_rows.erase(pos);
  }
  previous_input_ = input;
}

namespace {

constexpr int kMaxSyllablesForUserPhraseQuery = 5;

constexpr size_t kMinPrunedRunLength = 5;

bool HasCompleteSpellingAfter(const EdgeMap::mapped_type& ends, size_t pos) {
  return std::any_of(ends.upper_bound(pos), ends.end(), [](const auto& end) {
    return std::any_of(end.second.begin(), end.second.end(),
                       [](const auto& spelling) {
                         return spelling.second.type < kCompletion;
                       });
  });
}

}  // namespace

vector<AmbiguousInitialRun> FindAmbiguousInitialRuns(
    const SyllableGraph& graph) {
  constexpr size_t kMinAmbiguousReadings = 32;
  if (graph.input_length < kMinPrunedRunLength || graph.has_auxiliary)
    return {};

  vector<AmbiguousInitialRun> runs;
  size_t previous = 0;
  size_t run = 0;
  for (const auto& [start, ends] : graph.edges) {
    const auto single = ends.find(start + 1);
    if (single == ends.end() || single->second.size() < kMinAmbiguousReadings ||
        HasCompleteSpellingAfter(ends, start + 1)) {
      run = 0;
      continue;
    }
    run = run && previous + 1 == start ? run + 1 : 1;
    previous = start;
    if (run == kMinPrunedRunLength)
      runs.push_back({start + 1 - run, start + 1});
    else if (run > kMinPrunedRunLength)
      runs.back().end = start + 1;
  }
  return runs;
}

size_t WordLookupEnd(const SyllableGraph& graph,
                     size_t start,
                     const vector<AmbiguousInitialRun>& runs) {
  auto next = std::upper_bound(
      runs.begin(), runs.end(), start,
      [](size_t pos, const AmbiguousInitialRun& run) { return pos < run.end; });
  // At the minimum run length, only disable predictive completions.
  while (next != runs.end() && next->length() == kMinPrunedRunLength)
    ++next;
  if (next == runs.end())
    return 0;
  const size_t window = next->length() == kMinPrunedRunLength + 1 ? 2 : 1;
  const size_t end = std::min(next->end, std::max(start, next->start) + window);
  if (end >= graph.interpreted_length)
    return 0;
  for (auto it = graph.edges.lower_bound(start);
       it != graph.edges.end() && it->first < end; ++it) {
    if (HasCompleteSpellingAfter(it->second, end))
      return 0;
  }
  return end;
}

SyllableGraph PrefixForLookup(const SyllableGraph& graph,
                              size_t start,
                              size_t end) {
  SyllableGraph slice;
  slice.input_length = slice.interpreted_length = end;
  for (auto it = graph.indices.lower_bound(start);
       it != graph.indices.end() && it->first < end; ++it) {
    auto& index = slice.indices[it->first];
    for (const auto& [id, spellings] : it->second)
      for (const auto* spelling : spellings)
        if (spelling->end_pos <= end)
          index[id].push_back(spelling);
  }
  return slice;
}

namespace {

// Count same-key initials in the Prism, not their longer refinements.
// An ordinary initial such as 'n' has no peers on the same key.
size_t SharedInitialCount(const SyllableGraph& graph,
                          const string& input,
                          const Prism& prism) {
  const size_t end = graph.interpreted_length;
  if (!end || end != input.size() || graph.has_auxiliary ||
      graph.vertices.empty() ||
      graph.vertices.rbegin()->second != kAbbreviation)
    return 0;
  const auto choices =
      prism.QueryCodeChoices(std::string_view(input).substr(end - 1));
  size_t count = 0;
  for (size_t i = 0; i < choices.size(); ++i)
    count += choices[i].size() == 1;
  return count;
}

// A single unfinished key can reopen fallback initials throughout the graph.
// Minimize one-key fallbacks across the whole path, preserving all ties and
// multi-key initials (e.g. "sh"). A greedy longest prefix can dead-end.
SyllableGraph PreferFewerInitials(const SyllableGraph& graph) {
  const size_t end = graph.interpreted_length;
  vector<size_t> cost(end + 1, end + 1);
  cost[end] = 0;
  auto step = [&](size_t start, const EdgeProperties* p) {
    return cost[p->end_pos] +
           (p->type == kAbbreviation && p->end_pos == start + 1);
  };
  for (auto it = graph.indices.rbegin(); it != graph.indices.rend(); ++it) {
    auto& best = cost[it->first];
    for (const auto& [id, options] : it->second) {
      for (const auto* p : options) {
        if (p->is_correction || p->type > kAbbreviation)
          return {};
        best = std::min(best, step(it->first, p));
      }
    }
  }
  if (!cost.front() || cost.front() >= end)
    return {};

  // Borrow readings from the original graph, just as PrefixForLookup does.
  SyllableGraph view;
  view.input_length = view.interpreted_length = end;
  vector<bool> reachable(end + 1);
  reachable[0] = true;
  for (const auto& [start, index] : graph.indices) {
    if (!reachable[start])
      continue;
    auto& kept = view.indices[start];
    for (const auto& [id, options] : index) {
      for (const auto* p : options) {
        if (step(start, p) == cost[start]) {
          kept[id].push_back(p);
          reachable[p->end_pos] = true;
        }
      }
    }
  }
  return view;
}

auto WordReading(const DictEntry& entry) {
  return std::tie(entry.text, entry.code);
}

bool PreferSentenceWord(const an<DictEntry>& a, const an<DictEntry>& b) {
  if (a->abbreviated_auxiliary != b->abbreviated_auxiliary)
    return !a->abbreviated_auxiliary;
  if (a->weight != b->weight)
    return a->weight > b->weight;
  return WordReading(*a) < WordReading(*b);
}

void CollectHomophones(DictEntryList& words,
                       DictEntryIterator* fixed,
                       UserDictEntryIterator* users,
                       size_t limit,
                       bool has_grammar) {
  if (words.size() >= limit)
    return;
  if (users) {
    user_rank::PromoteSentenceHead(fixed, *users);
    auto& entries = users->entries();
    if (!std::is_sorted(entries.begin(), entries.end(), PreferSentenceWord))
      std::stable_sort(entries.begin(), entries.end(), PreferSentenceWord);
  }
  auto entry = fixed ? fixed->Peek() : nullptr;
  auto user = users ? users->Peek() : nullptr;
  // A one-word shortlist would turn the lexical preference into a forced
  // decision. Keep one rival for the model to score against a promoted word.
  if (limit == 1 && has_grammar && user && user->manual_position == 1 &&
      !user->abbreviated_auxiliary && user->IsExactMatch() &&
      !user->remaining_code_length)
    ++limit;
  const bool merge = limit > 1 && entry && user;
  auto by_reading = [](const DictEntry* a, const DictEntry* b) {
    return WordReading(*a) < WordReading(*b);
  };
  set<const DictEntry*, decltype(by_reading)> seen(by_reading);
  auto advance = [](auto* source) -> an<DictEntry> {
    return source && source->Next() ? source->Peek() : nullptr;
  };
  while (entry || user) {
    const bool use_user = user && (!entry || PreferSentenceWord(user, entry));
    const auto& next = use_user ? user : entry;
    // Weak AUX matches are eligible only if neither source has a normal word.
    if (next->abbreviated_auxiliary && !words.empty() &&
        !words.front()->abbreviated_auxiliary)
      break;
    // A learned copy and its fixed word occupy one search slot.
    if (!merge || seen.insert(next.get()).second)
      words.push_back(next);
    if (words.size() == limit)
      break;
    if (use_user)
      user = advance(users);
    else
      entry = advance(fixed);
  }
}

void CollectSentenceWords(WordGraph::mapped_type& words,
                          const an<DictEntryCollector>& system_results,
                          const an<UserDictEntryCollector>& user_results,
                          const DictTextFilter& charset,
                          size_t limit,
                          bool has_grammar,
                          size_t tail = 0,
                          size_t initials = 1) {
  auto budget = [&](size_t end) {
    return end == tail ? limit * initials : limit;
  };
  if (system_results) {
    for (auto& [end, fixed] : *system_results) {
      if (charset)
        fixed.AddTextFilter(charset);
      UserDictEntryIterator* users = nullptr;
      if (user_results) {
        auto it = user_results->find(end);
        if (it != user_results->end())
          users = &it->second;
      }
      CollectHomophones(words[end], &fixed, users, budget(end), has_grammar);
    }
  }
  if (user_results) {
    for (auto& [end, users] : *user_results) {
      if (!words.count(end))
        CollectHomophones(words[end], nullptr, &users, budget(end),
                          has_grammar);
    }
  }
}

}  // namespace

deque<an<Sentence>> ScriptTranslation::MakeSentences(
    Dictionary* dict,
    UserDictionary* user_dict,
    const vector<AmbiguousInitialRun>& ambiguous_runs,
    Dictionary::LookupCache* first_lookup,
    SentenceWindow* window,
    bool supplement_dictionary) {
  const auto& syllable_graph = syllabifier_->syllable_graph();
  const auto* blacklist = &translator_->blacklist();
  const size_t end = syllable_graph.interpreted_length;
  const size_t limit = translator_->max_homophones();
  WordGraph graph;
  auto collect = [&](const SyllableGraph& spellings,
                     Dictionary::LookupCache* first, SentenceWindow* reuse,
                     size_t initials) {
    set<size_t> reachable{0};
    const bool shared_tail = initials > 1 && spellings.indices.count(end - 1) &&
                             poet_->HasExactCollocationModel();
    for (const auto& index : spellings.indices) {
      const auto start = index.first;
      if (!reachable.count(start))
        continue;
      const auto lookup_end = WordLookupEnd(spellings, start, ambiguous_runs);
      const auto prefix = lookup_end
                              ? PrefixForLookup(spellings, start, lookup_end)
                              : SyllableGraph{};
      const auto& lookup_graph = lookup_end ? prefix : spellings;
      auto& words = graph[start];
      auto users = user_dict
                       ? user_dict->Lookup(lookup_graph, start,
                                           kMaxSyllablesForUserPhraseQuery)
                       : nullptr;
      // Always consult user data. Do not retain filtered rows, partial
      // lookups, or the expanded tail from the restricted initial pass.
      const bool can_reuse = reuse && start && !lookup_end && !users &&
                             !charset_ && blacklist->empty() &&
                             max_sentences_ == 1;
      auto* rows = can_reuse ? &reuse->fixed_rows : nullptr;
      auto saved = rows ? rows->find(start) : WordGraph::iterator{};
      if (rows && saved != rows->end()) {
        words = saved->second;
      } else {
        auto fixed = start == 0 && first ? first->Lookup(blacklist)
                     : reuse && !lookup_end
                         ? reuse->cache.Lookup(start, blacklist)
                         : dict->Lookup(lookup_graph, start, blacklist);
        // Different initials on a shared key can share the same final bucket.
        const bool expand = shared_tail && start && start + 1 < end;
        CollectSentenceWords(words, fixed, users, charset_, limit,
                             poet_->HasGrammar(), end, expand ? initials : 1);
        if (rows)
          rows->emplace(start, words);
      }
      for (const auto& [target, entries] : words) {
        // On the restricted pass only actual words establish a path.
        if (initials > 1 && entries.empty())
          continue;
        if (start || static_cast<size_t>(target) != end)
          reachable.insert(target);
      }
    }
    return reachable.count(end) != 0;
  };

  // Whole-word lookup and manual selection retain all spellings. Try the
  // cheaper view first. The two views keep independent search histories.
  if (ambiguous_runs.empty() && auxiliary_suffix_.empty()) {
    const auto initials = SharedInitialCount(
        syllable_graph, syllabifier_->input(), *dict->prism());
    if (initials > 1) {
      const auto preferred = PreferFewerInitials(syllable_graph);
      if (!preferred.indices.empty()) {
        if (collect(preferred, nullptr, nullptr, initials))
          return RankSentences(std::move(graph), supplement_dictionary,
                               window ? &window->shared_initials : nullptr);
        // A legal spelling can lack a word or fail the character filter.
        graph.clear();
      }
    }
  }
  collect(syllable_graph, first_lookup, window, 1);
  return RankSentences(std::move(graph), supplement_dictionary,
                       window ? &window->history : nullptr);
}

vector<an<ComposedSentence>> ScriptTranslation::ComposeMixedSentences(
    Dictionary& dictionary,
    UserDictionary* user_dict,
    EnglishWordLookup* english,
    FixedWordLookup& fixed) {
  const auto& input = syllabifier_->input();
  const auto& delimiters = translator_->delimiters();
  const size_t limit = std::max(1, translator_->max_homophones());
  Syllabifier literal(delimiters, false, true, translator_->canonicalizer());
  SyllableGraph syllables;
  bool has_source = false;
  vector<size_t> english_run(english ? input.size() + 1 : 0);
  literal.BuildSyllableGraph(
      input, *dictionary.prism(), &syllables, dictionary.spelling_view(), false,
      kNormalSpelling, [&](size_t pos, vector<size_t>* ends) {
        for (const auto& word : fixed.At(pos)) {
          if (pos || word.end != input.size())
            ends->push_back(word.end);
        }
        if (english) {
          const auto previous = english_run[pos];
          for (const auto& span : english->At(pos)) {
            if (span.requires_previous_word && !previous)
              continue;
            const auto end = span.end();
            if (!span.last().marked) {
              english_run[end] =
                  std::max(english_run[end], previous + span.word_count());
            }
            ends->push_back(end);
          }
          if (english->CompleteAt(pos, previous))
            ends->push_back(input.size());
        }
        std::sort(ends->begin(), ends->end());
        ends->erase(std::unique(ends->begin(), ends->end()), ends->end());
        has_source |= !ends->empty();
      });
  if (!has_source || syllables.interpreted_length != input.size())
    return {};

  // Extra words can bridge a gap in the syllable graph. Only literal Chinese
  // spellings feed the Chinese dictionary on either side of that gap.
  for (auto& [start, index] : syllables.indices) {
    for (auto it = index.begin(); it != index.end();) {
      auto& spellings = it->second;
      spellings.erase(std::remove_if(spellings.begin(), spellings.end(),
                                     [](const EdgeProperties* props) {
                                       return props->type != kNormalSpelling ||
                                              props->is_correction ||
                                              props->fuzzy_mask ||
                                              props->auxiliary_chars;
                                     }),
                      spellings.end());
      it = spellings.empty() ? index.erase(it) : std::next(it);
    }
  }
  WordGraph words;
  const auto* blacklist = &translator_->blacklist();
  for (const auto& [start, index] : syllables.indices) {
    if (index.empty())
      continue;
    auto system = dictionary.Lookup(syllables, start, blacklist);
    auto users = user_dict ? user_dict->Lookup(syllables, start,
                                               kMaxSyllablesForUserPhraseQuery)
                           : nullptr;
    CollectSentenceWords(words[start], system, users, charset_, limit,
                         poet_->HasGrammar());
  }
  vector<an<ComposedSentence>> sentences;
  auto first = ComposeWordSequence(input, start_, english, &words, poet_, limit,
                                   &fixed, &sentences);
  if (!first)
    return {};
  sentences.insert(sentences.begin(), std::move(first));
  for (const auto& sentence : sentences) {
    if (sentence->type() != "mixed_sentence")
      break;
    string preedit;
    for (const auto& word : sentence->words()) {
      if (!preedit.empty() && delimiters.find(preedit.back()) == string::npos)
        preedit += delimiters.front();
      const auto begin = word.start - start_;
      const auto end = word.end - start_;
      const auto raw = std::string_view(input).substr(begin, end - begin);
      if (word.source == ComposedWord::Source::kFixed) {
        preedit.append(raw);
        continue;
      }
      auto spelling =
          word.source == ComposedWord::Source::kEnglish
              ? FormatEnglishPreedit(raw, word.entry->text)
              : syllabifier_->GetPreeditString(syllables, word.entry->code,
                                               begin, end, word.entry->text);
      if (spelling.empty())
        preedit.append(input, begin, end - begin);
      else
        preedit += spelling;
    }
    sentence->set_preedit(preedit);
  }
  return sentences;
}

deque<an<Sentence>> ScriptTranslation::CompleteFromDictionaryPrefix(
    Dictionary& dict,
    UserDictionary* user_dict) {
  const auto& syllables = syllabifier_->syllable_graph();
  const size_t end = syllables.interpreted_length;
  const size_t tail = end - 1;
  auto find_prefix = [&](const auto& phrases) -> an<DictEntry> {
    if (!phrases)
      return nullptr;
    const auto bucket = phrases->find(tail);
    if (bucket == phrases->end())
      return nullptr;
    auto entries = bucket->second;
    for (; !entries.exhausted(); entries.Next()) {
      auto entry = entries.Peek();
      if (!entry || !entry->IsExactMatch())
        break;
      if (entry->code.size() > 1 && (!charset_ || charset_(entry->text)) &&
          syllabifier_->HasUncorrectedFullSpelling(
              Phrase(translator_->language(), "phrase", start_, start_ + tail,
                     entry),
              false))
        return entry;
    }
    return nullptr;
  };
  auto prefix = find_prefix(phrase_);
  auto user_prefix = find_prefix(user_phrase_);
  if (user_prefix && (!prefix || PreferSentenceWord(user_prefix, prefix)))
    prefix = std::move(user_prefix);
  if (!prefix)
    return {};

  // A single unfinished key can extend an already complete dictionary word.
  // Score only legal continuations of that word and require model evidence
  // for the connection. Candidates covering a complete spelling rank as usual.
  WordGraph graph;
  graph[0][tail].push_back(std::move(prefix));
  const auto system =
      dict.Lookup(syllables, tail, &translator_->blacklist(), false, 0., end);
  const auto users =
      user_dict
          ? user_dict->Lookup(syllables, tail, kMaxSyllablesForUserPhraseQuery)
          : nullptr;
  CollectSentenceWords(graph[tail], system, users, charset_,
                       translator_->max_homophones(), poet_->HasGrammar());
  auto sentences = poet_->MakeModelSupplements(
      graph, end, translator_->GetPrecedingText(start_));
  if (sentences.size() > static_cast<size_t>(max_sentences_))
    sentences.resize(max_sentences_);
  for (auto& sentence : sentences) {
    sentence->Offset(start_);
    sentence->set_syllabifier(syllabifier_);
  }
  return sentences;
}

deque<an<Sentence>> ScriptTranslation::RankSentences(
    WordGraph&& graph,
    bool supplement_dictionary,
    an<SentenceHistory>* history) {
  const auto end = syllabifier_->syllable_graph().interpreted_length;
  const auto preceding_text = translator_->GetPrecedingText(start_);
  const bool full_input = start_ + end == end_of_input_;
  deque<an<Sentence>> sentences;
  if (supplement_dictionary) {
    sentences = poet_->MakeModelSupplements(graph, end, preceding_text);
  } else if (history && max_sentences_ == 1) {
    if (auto first = poet_->ContinueSentence(std::move(graph), end,
                                             preceding_text, *history))
      sentences.push_back(std::move(first));
  } else {
    sentences = poet_->MakeSentences(graph, end, preceding_text, max_sentences_,
                                     sentence_cutoff_threshold_,
                                     full_input && auxiliary_suffix_.empty());
  }
  for (auto& sentence : sentences) {
    sentence->Offset(start_);
    sentence->set_syllabifier(syllabifier_);
  }
  return sentences;
}

}  // namespace rime
