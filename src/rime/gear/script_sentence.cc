//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/script_sentence.h>
#include <algorithm>
#include <iterator>
#include <tuple>
#include <rime/gear/english_composition.h>
#include <rime/gear/script_translation.h>
#include <rime/gear/script_translator.h>

namespace rime {

SentenceWindow::SentenceWindow(Dictionary& dictionary, size_t start)
    : cache(dictionary), start(start) {}

void SentenceWindow::Remember(const string& input, const Sentence& sentence) {
  if (sentence.code().size() < kTailSyllables) {
    previous.reset();
    stable_prefix_end = 0;
    return;
  }
  size_t common_prefix_end = 0;
  if (previous &&
      input.compare(0, previous_input.size(), previous_input) == 0) {
    const auto& old_words = previous->components();
    const auto& new_words = sentence.components();
    const auto& old_lengths = previous->word_lengths();
    const auto& new_lengths = sentence.word_lengths();
    for (size_t n = 0; n < std::min(old_words.size(), new_words.size()); ++n) {
      if (old_lengths[n] != new_lengths[n] ||
          old_words[n].text != new_words[n].text ||
          old_words[n].code != new_words[n].code) {
        break;
      }
      common_prefix_end += new_lengths[n];
    }
  }
  // Only an append can establish stability. Re-querying the same input can
  // invalidate a previously stable word but cannot make a new word stable.
  stable_prefix_end = input == previous_input
                          ? std::min(stable_prefix_end, common_prefix_end)
                          : common_prefix_end;
  previous_input = input;
  previous = New<Sentence>(sentence);
  previous->set_syllabifier(nullptr);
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
                       size_t limit) {
  if (words.size() >= limit)
    return;
  // The menu positions pinned words before lookup returns. A pin applies to
  // that menu; the sentence model needs the underlying lexical weights.
  if (users) {
    auto& entries = users->entries();
    if (!std::is_sorted(entries.begin(), entries.end(), PreferSentenceWord))
      std::stable_sort(entries.begin(), entries.end(), PreferSentenceWord);
  }
  auto entry = fixed ? fixed->Peek() : nullptr;
  auto user = users ? users->Peek() : nullptr;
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
      CollectHomophones(words[end], &fixed, users, budget(end));
    }
  }
  if (user_results) {
    for (auto& [end, users] : *user_results) {
      if (!words.count(end))
        CollectHomophones(words[end], nullptr, &users, budget(end));
    }
  }
}

}  // namespace

size_t ScriptTranslation::ReuseSentencePrefix(
    Dictionary& dict,
    SentenceWindow& window,
    const vector<AmbiguousInitialRun>& ambiguous_runs,
    WordGraph* graph) {
  if (!window.previous || !window.stable_prefix_end)
    return 0;

  const auto& spellings = syllabifier_->syllable_graph();
  const auto end = spellings.interpreted_length;
  const auto& input = syllabifier_->input();
  const size_t unchanged =
      std::mismatch(input.begin(), input.end(), window.previous_input.begin(),
                    window.previous_input.end())
          .first -
      input.begin();
  constexpr size_t kTail = SentenceWindow::kTailSyllables;
  const size_t unreachable = end + kTail + 1;
  vector<size_t> remaining(end + 1, unreachable);
  remaining[end] = 0;
  for (auto pos = spellings.edges.rbegin(); pos != spellings.edges.rend();
       ++pos) {
    if (pos->first >= end)
      continue;
    for (const auto& [target, readings] : pos->second) {
      if (target <= end && !readings.empty())
        remaining[pos->first] =
            std::min(remaining[pos->first], 1 + remaining[target]);
    }
  }

  size_t boundary = 0;
  const auto& words = window.previous->components();
  // The window starts at a whole word. Reuse words whose spellings are still
  // present; a changed spelling reopens its word, including any part before
  // the nominal syllable boundary.
  for (size_t n = 0; n < words.size(); ++n) {
    const auto& word = words[n];
    const size_t target = boundary + window.previous->word_lengths()[n];
    if (target > window.stable_prefix_end || target > unchanged ||
        target >= end || remaining[target] < kTail ||
        remaining[target] == unreachable ||
        !syllabifier_->CanSpellWord(word, boundary, target))
      break;
    const auto lookup_end = WordLookupEnd(spellings, boundary, ambiguous_runs);
    if (lookup_end && target > lookup_end)
      break;
    (*graph)[boundary][target].push_back(New<DictEntry>(word));
    boundary = target;
  }

  if (!boundary ||
      (end <= unchanged && input.size() >= window.previous_input.size()))
    return boundary;

  // Revisit only old starts whose cached matches may have changed. A
  // dictionary entry that has just completed across the cut reopens the
  // whole affected word, so it can compete with the old segmentation.
  const size_t changed_end =
      (std::max)(boundary, (std::min)(unchanged, end - 1));
  const auto* blacklist = &translator_->blacklist();
  for (auto from : window.cache.ChangedWordStarts(boundary)) {
    const auto limit = WordLookupEnd(spellings, from, ambiguous_runs);
    if (limit && limit <= changed_end)
      continue;
    auto exact = limit ? dict.Lookup(PrefixForLookup(spellings, from, limit),
                                     from, blacklist)
                       : window.cache.Lookup(from, blacklist);
    if (!exact)
      continue;
    auto bucket = exact->upper_bound(changed_end);
    for (; bucket != exact->end(); ++bucket) {
      if (charset_)
        bucket->second.AddTextFilter(charset_);
      auto word = bucket->second.Peek();
      if (word && word->IsExactMatch())
        break;
    }
    if (bucket == exact->end())
      continue;
    auto affected = std::prev(graph->upper_bound(from));
    boundary = affected->first;
    graph->erase(affected, graph->end());
    break;
  }
  return boundary;
}

WordGraph ScriptTranslation::PrepareForMakingSentence(
    Dictionary* dict,
    UserDictionary* user_dict,
    const vector<AmbiguousInitialRun>& ambiguous_runs,
    Dictionary::LookupCache* first_lookup,
    SentenceWindow* window) {
  const auto& syllable_graph = syllabifier_->syllable_graph();
  const auto* blacklist = &translator_->blacklist();
  const size_t end = syllable_graph.interpreted_length;
  const size_t limit = translator_->max_homophones();
  WordGraph graph;
  auto collect = [&](const SyllableGraph& spellings,
                     Dictionary::LookupCache* first, SentenceWindow* reuse,
                     size_t initials) {
    // Only the original graph can reuse a cached segmentation. Multiple
    // sentences may share lookups, but must compete with distinct histories.
    const size_t boundary =
        reuse && max_sentences_ == 1
            ? ReuseSentencePrefix(*dict, *reuse, ambiguous_runs, &graph)
            : 0;
    set<size_t> reachable{boundary};
    const bool shared_tail = initials > 1 && spellings.indices.count(end - 1) &&
                             poet_->HasExactCollocationModel();
    for (auto pos = spellings.indices.lower_bound(boundary);
         pos != spellings.indices.end(); ++pos) {
      const auto start = pos->first;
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
      auto fixed = start == 0 && first ? first->Lookup(blacklist)
                   : reuse && !lookup_end
                       ? reuse->cache.Lookup(start, blacklist)
                       : dict->Lookup(lookup_graph, start, blacklist);
      // Only enlarge the last multi-key continuation. Different initials on
      // a shared key would otherwise compete for one homophone allowance.
      const bool expand = shared_tail && start && start + 1 < end;
      CollectSentenceWords(words, fixed, users, charset_, limit, end,
                           expand ? initials : 1);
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
  // cheaper view before reopening the sentence window on the full graph.
  if (ambiguous_runs.empty() && auxiliary_suffix_.empty()) {
    const auto initials = SharedInitialCount(
        syllable_graph, syllabifier_->input(), *dict->prism());
    if (initials > 1) {
      const auto preferred = PreferFewerInitials(syllable_graph);
      if (!preferred.indices.empty()) {
        if (collect(preferred, nullptr, nullptr, initials))
          return graph;
        // A legal spelling can lack a word or fail the character filter.
        graph.clear();
      }
    }
  }
  collect(syllable_graph, first_lookup, window, 1);
  return graph;
}

an<ComposedSentence> ScriptTranslation::ComposeMixedSentence(
    Dictionary& dictionary,
    UserDictionary* user_dict,
    EnglishWordLookup& english) {
  const auto& input = syllabifier_->input();
  const auto& delimiters = translator_->delimiters();
  const size_t limit = std::max(1, translator_->max_homophones());
  Syllabifier literal(delimiters, false, true, translator_->canonicalizer());
  SyllableGraph syllables;
  bool has_english = false;
  vector<size_t> english_run(input.size() + 1);
  literal.BuildSyllableGraph(
      input, *dictionary.prism(), &syllables, dictionary.spelling_view(), false,
      kNormalSpelling, [&](size_t pos, vector<size_t>* ends) {
        const auto previous = english_run[pos];
        for (const auto& span : english.At(pos)) {
          if (span.requires_previous_word && !previous)
            continue;
          const auto end = span.end();
          english_run[end] =
              std::max(english_run[end], previous + span.word_count());
          ends->push_back(end);
        }
        if (english.CompleteAt(pos, previous))
          ends->push_back(input.size());
        std::sort(ends->begin(), ends->end());
        ends->erase(std::unique(ends->begin(), ends->end()), ends->end());
        has_english |= !ends->empty();
      });
  if (!has_english || syllables.interpreted_length != input.size())
    return nullptr;

  // English can bridge a gap in the syllable graph. Only literal Chinese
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
    CollectSentenceWords(words[start], system, users, charset_, limit);
  }
  auto sentence =
      ComposeEnglishSentence(input, start_, english, &words, poet_, limit);
  if (sentence && sentence->type() == "mixed_sentence") {
    string preedit;
    for (const auto& word : sentence->words()) {
      if (!preedit.empty() && delimiters.find(preedit.back()) == string::npos)
        preedit += delimiters.front();
      const auto begin = word.start - start_;
      const auto end = word.end - start_;
      const auto raw = std::string_view(input).substr(begin, end - begin);
      auto spelling = word.english ? FormatEnglishPreedit(raw, word.entry->text)
                                   : syllabifier_->GetPreeditString(
                                         syllables, word.entry->code, begin,
                                         end, word.entry->text);
      if (spelling.empty())
        preedit.append(input, begin, end - begin);
      else
        preedit += spelling;
    }
    sentence->set_preedit(preedit);
  }
  return sentence;
}

deque<an<Sentence>> ScriptTranslation::MakeSentences(
    const WordGraph& graph,
    bool supplement_dictionary) {
  const auto end = syllabifier_->syllable_graph().interpreted_length;
  const auto preceding_text = translator_->GetPrecedingText(start_);
  const bool full_input = start_ + end == end_of_input_;
  auto sentences =
      supplement_dictionary
          ? poet_->MakeModelSupplements(graph, end, preceding_text)
          : poet_->MakeSentences(graph, end, preceding_text, max_sentences_,
                                 sentence_cutoff_threshold_,
                                 full_input && auxiliary_suffix_.empty());
  for (auto& sentence : sentences) {
    sentence->Offset(start_);
    sentence->set_syllabifier(syllabifier_);
  }
  return sentences;
}

}  // namespace rime
