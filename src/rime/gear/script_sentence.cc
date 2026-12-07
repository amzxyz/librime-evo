//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/script_sentence.h>
#include <algorithm>
#include <iterator>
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

constexpr size_t kMinPrunedRunLength = 5;

static bool HasCompleteSpellingAfter(const EdgeMap::mapped_type& ends,
                                     size_t pos) {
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

template <class QueryResult>
void ScriptTranslation::EnrollEntries(
    map<int, DictEntryList>& entries_by_end_pos,
    const an<QueryResult>& query_result,
    bool auxiliary_fallback) {
  if (query_result) {
    for (auto& y : *query_result) {
      DictEntryList& homophones = entries_by_end_pos[y.first];
      if (auxiliary_fallback && !homophones.empty() &&
          !homophones.front()->abbreviated_auxiliary)
        continue;
      while (homophones.size() <
                 static_cast<size_t>(translator_->max_homophones()) &&
             !y.second.exhausted()) {
        if (!auxiliary_fallback && y.second.Peek()->abbreviated_auxiliary)
          break;
        homophones.push_back(y.second.Peek());
        if (!y.second.Next())
          break;
      }
    }
  }
}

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
  const int kMaxSyllablesForUserPhraseQuery = 5;
  const auto& syllable_graph = syllabifier_->syllable_graph();
  WordGraph graph;
  // A previous first choice is not a confirmed prefix. In multi-sentence
  // mode reuse the dictionary lookup cache, not the winning word sequence:
  // a different history may still win or become a valid alternative.
  const size_t boundary =
      window && max_sentences_ == 1
          ? ReuseSentencePrefix(*dict, *window, ambiguous_runs, &graph)
          : 0;
  set<size_t> reachable{boundary};
  const auto* blacklist = &translator_->blacklist();
  for (auto pos = syllable_graph.edges.lower_bound(boundary);
       pos != syllable_graph.edges.end(); ++pos) {
    const auto start = pos->first;
    if (!reachable.count(start))
      continue;
    const auto lookup_end =
        WordLookupEnd(syllable_graph, start, ambiguous_runs);
    const auto prefix = lookup_end
                            ? PrefixForLookup(syllable_graph, start, lookup_end)
                            : SyllableGraph{};
    const auto& lookup_graph = lookup_end ? prefix : syllable_graph;
    auto& same_start_pos = graph[start];
    auto user_results = user_dict
                            ? user_dict->Lookup(lookup_graph, start,
                                                kMaxSyllablesForUserPhraseQuery)
                            : nullptr;
    auto system_results =
        start == 0 && first_lookup ? first_lookup->Lookup(blacklist)
        : window && !lookup_end ? window->cache.Lookup(start, blacklist)
                                : dict->Lookup(lookup_graph, start, blacklist);
    if (system_results && charset_) {
      for (auto& [end, entries] : *system_results)
        entries.AddTextFilter(charset_);
    }
    // 句子组合仍按读音隔离，避免手排跨读音影响 Poet 的路径评分。
    if (user_dict)
      RankUserPhrases(*dict, system_results, user_results,
                      user_dict->automatic_learning_enabled(), true);
    if (syllable_graph.has_auxiliary && user_results) {
      for (auto& [end, entries] : *user_results) {
        auto& words = entries.entries();
        std::stable_partition(words.begin(), words.end(), [](const auto& word) {
          return !word->abbreviated_auxiliary;
        });
      }
    }
    EnrollEntries(same_start_pos, user_results);
    EnrollEntries(same_start_pos, system_results);
    // Apply the fallback across both sources so weak user entries cannot crowd
    // ordinary fixed entries out of the shared homophone budget.
    if (syllable_graph.has_auxiliary) {
      EnrollEntries(same_start_pos, user_results, true);
      EnrollEntries(same_start_pos, system_results, true);
    }
    // Match Poet's state creation, including empty buckets after filtering.
    for (const auto& [end, entries] : same_start_pos) {
      if (start != 0 ||
          static_cast<size_t>(end) != syllable_graph.interpreted_length)
        reachable.insert(end);
    }
  }
  return graph;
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
