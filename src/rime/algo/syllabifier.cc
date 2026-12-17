//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-12 Zou Xu <zouivex@gmail.com>
// 2012-02-11 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <queue>
#include <string_view>
#include <tuple>
#include <utf8.h>
#include <boost/range/adaptor/reversed.hpp>
#include <rime/algo/syllabifier.h>
#include <rime/dict/corrector.h>
#include <rime/dict/prism.h>
#include "syllabifier.h"

namespace rime {
using namespace corrector;

using Vertex = pair<size_t, SpellingType>;
using VertexQueue = std::priority_queue<Vertex, vector<Vertex>, std::greater<>>;

namespace {

using Readings = vector<SpellingAccessor::Reading>;

// A shared key can expand to hundreds of readings. Sort references before
// constructing the much larger EdgeProperties in the flat map.
void OrderReadings(Readings& readings) {
  std::sort(readings.begin(), readings.end(), [](const auto& a, const auto& b) {
    return std::tie(a.id, a.ordinal) < std::tie(b.id, b.ordinal);
  });
}

void PrepareEdge(const SpellingAccessor& source,
                 Readings& readings,
                 SpellingMap& edge) {
  readings.clear();
  source.AppendReadings(&readings);
  OrderReadings(readings);
  if (edge.empty())
    edge.reserve(readings.size());
}

}  // namespace

// 權重階梯：
// 1. 全拼：用戶完整輸入了所有編碼。Penalty = 0
// 2. 簡拼：用戶輸入了縮寫，明確希望匹配某個字。Penalty ≈ -2.3
// 3. 補全 (Completion)：用戶還沒打完，算法瞎猜的。Penalty ≈ -3.0
const double kCompletionPenalty = -2.995732273553991;      // log(0.05)
const double kCorrectionCredibility = -4.605170185988091;  // log(0.01)

void Syllabifier::MatchSpellingPrefixes(std::string_view input,
                                        Prism& prism,
                                        vector<Prism::Match>* matches) const {
  if (!canonicalizer_) {
    prism.CommonPrefixSearch(input, matches);
    return;
  }
  const size_t limit = (std::min)(input.length(), prism.max_key_length());
  string syllable;
  syllable.reserve(limit);
  // A projection can reorder keys. Each prefix must be checked separately.
  for (size_t len = 1; len <= limit; ++len) {
    syllable.assign(input.substr(0, len));
    canonicalizer_->Apply(&syllable);
    int value = -1;
    if (prism.GetValue(syllable, &value))
      matches->emplace_back(Prism::Match{value, len});
  }
}

void Syllabifier::MatchNeighborSpellings(std::string_view input,
                                         Prism& prism,
                                         vector<Prism::Match>* matches) const {
  const auto window = input.substr(0, prism.max_key_length());
  string trial(window.substr(0, window.find_first_of(delimiters_)));
  vector<Prism::Match> prefixes;
  const auto literal_count = matches->size();
  for (size_t i = 0; i < trial.size(); ++i) {
    const char key = input[i];
    if (key < 'a' || key > 'z')
      continue;
    for (char neighbor : KeyboardNeighbors(key)) {
      if (neighbor < 'a' || neighbor > 'z' ||
          delimiters_.find(neighbor) != string::npos)
        continue;
      trial[i] = neighbor;
      prefixes.clear();
      MatchSpellingPrefixes(trial, prism, &prefixes);
      for (const auto& match : prefixes) {
        if (match.length > i)
          matches->push_back(match);
      }
    }
    trial[i] = key;
  }
  auto identity = [](const Prism::Match& match) {
    return std::tie(match.length, match.value);
  };
  const auto first_neighbor = matches->begin() + literal_count;
  std::sort(first_neighbor, matches->end(), [&](const auto& a, const auto& b) {
    return identity(a) < identity(b);
  });
  matches->erase(std::unique(first_neighbor, matches->end(),
                             [&](const auto& a, const auto& b) {
                               return identity(a) == identity(b);
                             }),
                 matches->end());
}

int Syllabifier::BuildSyllableGraph(const string& input,
                                    Prism& prism,
                                    SyllableGraph* graph) {
  return BuildSyllableGraph(input, prism, graph, nullptr);
}

int Syllabifier::BuildSyllableGraph(const string& input,
                                    Prism& prism,
                                    SyllableGraph* graph,
                                    const prism::SpellingView* view) {
  return BuildSyllableGraph(input, prism, graph, view, false);
}

int Syllabifier::BuildSyllableGraph(const string& input,
                                    Prism& prism,
                                    SyllableGraph* graph,
                                    const prism::SpellingView* view,
                                    bool keep_sequence_paths,
                                    SpellingType minimum_path_type) {
  return BuildSyllableGraph(input, prism, graph, view, keep_sequence_paths,
                            minimum_path_type, {});
}

int Syllabifier::BuildSyllableGraph(
    const string& input,
    Prism& prism,
    SyllableGraph* graph,
    const prism::SpellingView* view,
    bool keep_sequence_paths,
    SpellingType minimum_path_type,
    const WordBoundaryProvider& word_boundaries) {
  if (!graph)
    return 0;
  // Discard any old index before its edge storage can move.
  if (graph->input_length)
    *graph = {};
  if (input.empty())
    return 0;

  Readings readings;
  size_t farthest = 0;
  struct Abbreviation {
    size_t start;
    size_t end;
    SyllableId spelling;
  };
  vector<Abbreviation> abbreviations;
  map<size_t, vector<size_t>> external_edges;
  VertexQueue queue;
  queue.push(Vertex{0, kNormalSpelling});  // start

  while (!queue.empty()) {
    Vertex vertex(queue.top());
    queue.pop();
    size_t current_pos = vertex.first;

    // The queue visits the preferred spelling type first.
    if (!graph->vertices.insert(vertex).second)
      continue;

    farthest = std::max(current_pos, farthest);

    if (word_boundaries && current_pos < input.size()) {
      vector<size_t> ends;
      word_boundaries(current_pos, &ends);
      ends.erase(std::remove_if(ends.begin(), ends.end(),
                                [&](size_t end) {
                                  return end <= current_pos ||
                                         end > input.size();
                                }),
                 ends.end());
      if (!ends.empty()) {
        for (size_t end : ends)
          queue.push(Vertex{end, vertex.second});
        external_edges.emplace(current_pos, std::move(ends));
      }
    }

    // consume leading delimiters
    size_t begin_pos = current_pos;
    while (begin_pos < input.length() &&
           delimiters_.find(input[begin_pos]) != string::npos)
      ++begin_pos;
    DLOG(INFO) << "current_pos: " << current_pos
               << ", begin_pos: " << begin_pos;

    // see where we can go by advancing a syllable
    vector<Prism::Match> matches;
    set<SyllableId> exact_match_syllables;
    std::string_view current_input(input.data() + begin_pos,
                                   input.length() - begin_pos);
    MatchSpellingPrefixes(current_input, prism, &matches);
    const size_t literal_count = matches.size();
    vector<AuxGraphMatch> aux_matches;
    if (auxiliary_lookup_) {
      // AUX suffixes follow literal prefixes. Canonicalized and corrected
      // spellings can take part in ordinary syllabification.
      if (canonicalizer_) {
        vector<Prism::Match> raw_matches;
        prism.CommonPrefixSearch(current_input, &raw_matches);
        auxiliary_lookup_(current_input, raw_matches, &aux_matches);
      } else {
        auxiliary_lookup_(current_input, matches, &aux_matches);
      }
    }
    if (corrector_) {
      for (auto& m : matches) {
        exact_match_syllables.insert(m.value);
      }
      Corrections corrections;
      corrector_->ToleranceSearch(prism, string{current_input}, &corrections,
                                  5);
      for (const auto& m : corrections) {
        for (auto accessor = prism.QuerySpelling(m.first, fuzzy_mask_, view);
             !accessor.exhausted(); accessor.Next()) {
          auto props = accessor.properties();
          if (props.type == kNormalSpelling && !props.is_correction) {
            matches.push_back({m.first, m.second.length});
            break;
          }
        }
      }
    } else if (recover_neighbors_) {
      MatchNeighborSpellings(current_input, prism, &matches);
    }

    size_t leading_gap = begin_pos - current_pos;
    if (!matches.empty()) {
      auto& end_vertices(graph->edges[current_pos]);
      for (size_t i = 0; i < matches.size(); ++i) {
        const auto& m = matches[i];
        const bool neighbor = recover_neighbors_ && i >= literal_count;
        if (m.length == 0)
          continue;
        size_t end_pos = current_pos + leading_gap + m.length;
        // consume trailing delimiters
        while (end_pos < input.length() &&
               delimiters_.find(input[end_pos]) != string::npos)
          ++end_pos;
        DLOG(INFO) << "end_pos: " << end_pos;
        bool matches_input = (current_pos == 0 && end_pos == input.length());
        // Retain the vertex for reachability. Expand a pure abbreviation's
        // readings only if the final path quality admits abbreviations.
        // Delimiter-coalesced and AUX edges can merge with another spelling.
        if (view && !keep_sequence_paths && !corrector_ &&
            !recover_neighbors_ && aux_matches.empty() &&
            end_pos == begin_pos + m.length &&
            delimiters_.find(input[end_pos - 1]) == string::npos &&
            prism.HasOnlyAbbreviations(m.value, fuzzy_mask_, view)) {
          if (!(strict_spelling_ && matches_input)) {
            abbreviations.push_back({current_pos, end_pos, m.value});
            queue.push({end_pos, std::max(vertex.second, kAbbreviation)});
          }
          continue;
        }
        auto accessor = prism.QuerySpelling(m.value, fuzzy_mask_, view);
        if (accessor.exhausted())
          continue;
        SpellingMap& spellings(end_vertices[end_pos]);
        SpellingType end_vertex_type = kInvalidSpelling;
        PrepareEdge(accessor, readings, spellings);
        for (const auto& reading : readings) {
          const auto syllable_id = reading.id;
          EdgeProperties props(reading.properties());
          if ((strict_spelling_ && matches_input &&
               props.type != kNormalSpelling) ||
              (recover_neighbors_ &&
               (props.type >= kAbbreviation || props.is_correction ||
                (neighbor &&
                 (props.type != kNormalSpelling || props.fuzzy_mask))))) {
            // disqualify weak spelling or abbreviation as single word
          } else {
            props.end_pos = end_pos;
            // add a syllable with properties to the edge's
            // spelling-to-syllable map
            if (neighbor ||
                (corrector_ && exact_match_syllables.find(m.value) ==
                                   exact_match_syllables.end())) {
              props.is_correction = true;
              props.credibility = kCorrectionCredibility;
            }
            // let end_vertex_type be the best (smaller) type of spelling
            // that ends at the vertex
            if (end_vertex_type > props.type &&
                (!props.is_correction || neighbor)) {
              end_vertex_type = props.type;
            }
            const auto type = props.type;
            auto it = spellings.emplace_hint(spellings.end(), syllable_id,
                                             std::move(props));
            it->second.type = (std::min)(it->second.type, type);
          }
        }
        if (spellings.empty()) {
          DLOG(INFO) << "not spelled.";
          end_vertices.erase(end_pos);
          continue;
        }
        // find the best common type in a path up to the end vertex
        // eg. pinyin "shurfa" has vertex type kNormalSpelling at position 3,
        // kAbbreviation at position 4 and kAbbreviation at position 6
        end_vertex_type = std::max(end_vertex_type, vertex.second);
        queue.push(Vertex{end_pos, end_vertex_type});
        DLOG(INFO) << "added to syllable graph, edge: [" << current_pos << ", "
                   << end_pos << ")";
      }
    }
    if (!aux_matches.empty()) {
      for (const auto& match : aux_matches) {
        if (!match.length || match.length > current_input.size() ||
            match.syllable_id < 0 || !match.allowed_chars ||
            match.allowed_chars->empty())
          continue;
        size_t end_pos = begin_pos + match.length;
        while (end_pos < input.size() &&
               delimiters_.find(input[end_pos]) != string::npos)
          ++end_pos;
        EdgeProperties props;
        props.end_pos = end_pos;
        props.type = match.type;
        props.credibility = match.credibility;
        props.auxiliary_chars = match.allowed_chars;
        auto& spellings = graph->edges[current_pos][end_pos];
        auto inserted = spellings.emplace(match.syllable_id, props);
        if (!inserted.second)
          inserted.first->second.alternatives.push_back(std::move(props));
        // AUX abbreviation penalizes this edge without invalidating other
        // interpretations of the same input in the ordinary graph.
        queue.push(Vertex{end_pos, vertex.second});
      }
    }
  }

  if (keep_sequence_paths && enable_completion_) {
    // A complete stroke path can share its input with a partial component.
    // The sequence dictionary, rather than the graph, resolves that ambiguity.
    for (const auto& vertex : graph->vertices) {
      const size_t remaining = input.length() - vertex.first;
      if (remaining > 0 && remaining < prism.max_key_length() &&
          AddCompletions(input, vertex.first, prism, view, graph))
        farthest = input.length();
    }
    if (farthest == input.length())
      graph->vertices.emplace(farthest, kCompletion);
  }

  DLOG(INFO) << "remove stale vertices and edges";
  const SpellingType last_type =
      (std::max)(graph->vertices[farthest], minimum_path_type);
  if (last_type >= kAbbreviation) {
    for (const auto& edge : abbreviations) {
      auto& spellings = graph->edges[edge.start][edge.end];
      PrepareEdge(prism.QuerySpelling(edge.spelling, fuzzy_mask_, view),
                  readings, spellings);
      for (const auto& reading : readings) {
        auto props = reading.properties();
        props.end_pos = edge.end;
        spellings.emplace_hint(spellings.end(), reading.id, std::move(props));
      }
    }
  }
  // All edges point forward. In reverse order a destination still present in
  // vertices has already survived pruning, including external word boundaries.
  for (size_t i = farthest; i-- > 0;) {
    auto vertex = graph->vertices.find(i);
    if (vertex == graph->vertices.end())
      continue;
    auto& ends = graph->edges[i];
    for (auto j = ends.begin(); j != ends.end();) {
      if (!graph->vertices.count(j->first)) {
        // not connected
        j = ends.erase(j);
        continue;
      }
      // remove disqualified syllables (eg. matching abbreviated spellings)
      // when there is a path of more favored type
      SpellingType edge_type = kInvalidSpelling;
      // Compact once. Erasing individual readings shifts the entire suffix
      // repeatedly for shared keys with many disqualified abbreviations.
      auto kept = j->second.begin();
      for (auto k = kept; k != j->second.end(); ++k) {
        auto& props = k->second;
        if (!props.is_correction && !keep_sequence_paths &&
            props.type > last_type && !props.auxiliary_chars) {
          if (props.alternatives.empty())
            continue;
          auto alternatives = std::move(props.alternatives);
          props = std::move(alternatives.back());
          alternatives.pop_back();
          props.alternatives = std::move(alternatives);
        }
        if (!props.is_correction && !props.auxiliary_chars)
          edge_type = (std::min)(edge_type, props.type);
        if (kept != k)
          *kept = std::move(*k);
        ++kept;
      }
      j->second.erase(kept, j->second.end());
      if (j->second.empty()) {
        j = ends.erase(j);
      } else {
        if (edge_type < kAbbreviation)
          CheckOverlappedSpellings(graph, i, j->first);
        ++j;
      }
    }
    bool has_external_path = false;
    if (word_boundaries) {
      const auto external = external_edges.find(i);
      has_external_path =
          external != external_edges.end() &&
          std::any_of(external->second.begin(), external->second.end(),
                      [&](size_t end) { return graph->vertices.count(end); });
    }
    if (!has_external_path &&
        ((!keep_sequence_paths && vertex->second > last_type) ||
         ends.empty())) {
      DLOG(INFO) << "remove stale vertex at " << i;
      graph->vertices.erase(vertex);
      graph->edges.erase(i);
    }
  }

  if (!keep_sequence_paths && !recover_neighbors_ && enable_completion_ &&
      farthest < input.length() &&
      AddCompletions(input, farthest, prism, view, graph))
    farthest = input.length();

  graph->input_length = input.length();
  graph->interpreted_length = farthest;
  DLOG(INFO) << "input length: " << graph->input_length;
  DLOG(INFO) << "syllabified length: " << graph->interpreted_length;

  Transpose(graph);

  return farthest;
}

bool Syllabifier::AddCompletions(const string& input,
                                 size_t start,
                                 Prism& prism,
                                 const prism::SpellingView* view,
                                 SyllableGraph* graph) const {
  const size_t kExpandSearchLimit = 512;
  const size_t remaining = input.length() - start;
  vector<Prism::Match> keys;
  prism.ExpandSearch(std::string_view(input).substr(start), &keys,
                     kExpandSearchLimit, fuzzy_mask_, kWeakSpelling, view);
  if (keys.empty())
    return false;
  auto& ends = graph->edges[start];
  auto& spellings = ends[input.length()];
  Readings readings;
  readings.reserve(keys.size());
  for (const auto& match : keys) {
    if (match.length >= remaining)
      prism.QuerySpelling(match.value, fuzzy_mask_, view)
          .AppendReadings(&readings, kWeakSpelling);
  }
  // Multiple completions can resolve to the same syllable. Keep the first
  // eligible one in the original ExpandSearch order, as emplace did.
  OrderReadings(readings);
  readings.erase(
      std::unique(readings.begin(), readings.end(),
                  [](const auto& a, const auto& b) { return a.id == b.id; }),
      readings.end());
  if (spellings.empty())
    spellings.reserve(readings.size());
  for (const auto& reading : readings) {
    auto props = reading.properties();
    props.type = kCompletion;
    props.credibility += kCompletionPenalty;
    props.end_pos = input.length();
    spellings.emplace_hint(spellings.end(), reading.id, std::move(props));
  }
  if (spellings.empty()) {
    ends.erase(input.length());
    return false;
  }
  return true;
}

void Syllabifier::CheckOverlappedSpellings(SyllableGraph* graph,
                                           size_t start,
                                           size_t end) {
  if (!graph)
    return;
  auto from = graph->edges.find(start);
  if (from == graph->edges.end())
    return;
  // if "Z" = "YX", mark the vertex between Y and X an ambiguous syllable joint
  for (const auto& y : from->second) {
    const size_t joint = y.first;
    if (joint >= end)
      break;
    auto next = graph->edges.find(joint);
    if (next == graph->edges.end())
      continue;
    auto x = next->second.find(end);
    if (x == next->second.end())
      continue;
    for (auto& spelling : x->second)
      spelling.second.ambiguous_source_positions.insert(start);
    graph->vertices[joint] = kAmbiguousSpelling;
    DLOG(INFO) << "ambiguous syllable joint at position " << joint << ".";
  }
}

void Syllabifier::Transpose(SyllableGraph* graph) {
  graph->indices.reserve(graph->edges.size());
  for (const auto& start : graph->edges) {
    auto& index(graph->indices[start.first]);
    size_t count = 0;
    for (const auto& end : start.second)
      count += end.second.size();
    index.reserve(count);
    for (const auto& end : boost::adaptors::reverse(start.second)) {
      for (const auto& spelling : end.second) {
        auto& readings = index[spelling.first];
        readings.push_back(&spelling.second);
        graph->has_auxiliary |= bool(spelling.second.auxiliary_chars);
        for (const auto& alternative : spelling.second.alternatives) {
          readings.push_back(&alternative);
          graph->has_auxiliary |= bool(alternative.auxiliary_chars);
        }
      }
    }
  }
}

void Syllabifier::EnableCorrection(Corrector* corrector) {
  corrector_ = corrector;
}

bool AuxiliaryPath::Matches(const string& text) const {
  vector<string> characters;
  auto p = text.begin();
  while (p != text.end()) {
    auto begin = p;
    utf8::next(p, text.end());
    characters.emplace_back(begin, p);
  }
  for (const auto* node = this; node; node = node->previous.get()) {
    if (node->character_index >= characters.size() ||
        !node->allowed_chars->count(characters[node->character_index]))
      return false;
  }
  return true;
}

}  // namespace rime
