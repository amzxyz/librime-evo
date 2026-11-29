//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <iterator>
#include <rime/algo/syllabifier.h>
#include <rime/dict/dictionary.h>

namespace rime {
namespace {

struct MatchRank {
  size_t remaining = 0;
  double weight = 0.0;

  bool operator<(const MatchRank& other) const {
    if (remaining != other.remaining)
      return remaining < other.remaining;
    return weight > other.weight;
  }
};

class SequenceMatches {
 public:
  explicit SequenceMatches(size_t limit) : limit_(limit) {}

  bool MayMatch(size_t remaining) {
    if (completed_ < limit_ || remaining <= ranked_.rbegin()->first.remaining)
      return true;
    pruned_ = true;
    return false;
  }

  bool NeedsRefill() const { return pruned_ && promoted_; }

  void Add(Table& table, const table::Entry& entry, MatchRank rank) {
    if (rank.remaining && completed_ >= limit_ &&
        !(rank < ranked_.rbegin()->first)) {
      pruned_ = true;
      return;
    }
    auto text = table.GetEntryText(entry);
    auto found = by_text_.find(text);
    if (found != by_text_.end()) {
      if (!(rank < found->second->first))
        return;
      if (found->second->first.remaining) {
        --completed_;
        promoted_ |= !rank.remaining;
      }
      ranked_.erase(found->second);
      found->second = ranked_.emplace(rank, std::move(text));
    } else {
      auto inserted = ranked_.emplace(rank, std::move(text));
      by_text_.emplace(inserted->second, inserted);
    }
    if (rank.remaining && ++completed_ > limit_) {
      pruned_ = true;
      auto last = std::prev(ranked_.end());
      by_text_.erase(last->second);
      ranked_.erase(last);
      --completed_;
    }
  }

  vector<an<DictEntry>> TakeEntries() {
    vector<an<DictEntry>> entries;
    entries.reserve(ranked_.size());
    for (auto& [rank, text] : ranked_) {
      auto entry = New<DictEntry>();
      entry->text = std::move(text);
      entry->weight = rank.weight;
      entry->remaining_code_length = rank.remaining;
      entries.push_back(std::move(entry));
    }
    return entries;
  }

 private:
  size_t limit_;
  size_t completed_ = 0;
  bool pruned_ = false;
  bool promoted_ = false;
  std::multimap<MatchRank, string> ranked_;
  hash_map<string, decltype(ranked_)::iterator> by_text_;
};

const table::HeadIndexNode* Find(const table::HeadIndex& index, SyllableId id) {
  return id >= 0 && static_cast<size_t>(id) < index.size ? &index.at[id]
                                                         : nullptr;
}

const table::TrunkIndexNode* Find(const table::TrunkIndex& index,
                                  SyllableId id) {
  const auto* node =
      std::lower_bound(index.begin(), index.end(), id,
                       [](const table::TrunkIndexNode& node, SyllableId id) {
                         return node.key < id;
                       });
  return node != index.end() && node->key == id ? node : nullptr;
}

class SequenceSearch {
 public:
  SequenceSearch(Table& table,
                 const SyllableIdMap& code_map,
                 const SyllableGraph& graph,
                 bool completion,
                 SequenceMatches& matches)
      : table_(table),
        code_map_(code_map),
        end_(graph.interpreted_length),
        completion_(completion),
        matches_(matches),
        edges_(end_, nullptr) {
    for (const auto& [pos, spelling] : graph.indices) {
      if (pos < end_)
        edges_[pos] = &spelling;
    }
  }

  void Run() {
    if (const auto* index = table_.metadata()->index.get())
      Visit<1>(*index, 0, 0, 0.0);
    // Different segmentations can reach the same tail page at the same
    // input position. A previously visited path with equal or higher score
    // and the same missing count dominates the later path.
    hash_map<const table::TailIndex*, map<std::pair<size_t, size_t>, double>>
        visited;
    for (const auto& page : tails_) {
      if (page.pos == end_ &&
          (!completion_ || !matches_.MayMatch(page.missing + 1)))
        continue;
      auto& paths = visited[page.index];
      auto [it, inserted] =
          paths.emplace(std::make_pair(page.pos, page.missing), page.score);
      if (!inserted) {
        if (it->second >= page.score)
          continue;
        it->second = page.score;
      }
      if (page.pos == end_) {
        for (const auto& entry : *page.index) {
          const size_t missing = page.missing + entry.extra_code.size;
          if (matches_.MayMatch(missing)) {
            matches_.Add(table_, entry.entry,
                         {missing, page.score + entry.entry.weight});
          }
        }
      } else {
        for (const auto& entry : *page.index) {
          MatchTail(entry, entry.extra_code.begin(), page.pos, page.score);
        }
      }
    }
  }

 private:
  struct TailPage {
    const table::TailIndex* index;
    size_t pos;
    size_t missing;
    double score;
  };

  template <size_t Depth, class Index>
  void Visit(const Index& index, size_t pos, size_t missing, double score) {
    if (pos == end_) {
      if (completion_ && matches_.MayMatch(missing + 1)) {
        for (const auto& node : index)
          VisitNode<Depth>(node, pos, missing + 1, score);
      }
      return;
    }
    const auto* edges = edges_[pos];
    if (!edges)
      return;
    for (const auto& [id, spellings] : *edges) {
      if (const auto* node = Find(index, code_map_.Local(id))) {
        for (const auto* spelling : spellings) {
          VisitNode<Depth>(*node, spelling->end_pos,
                           missing + (spelling->type == kCompletion),
                           score + spelling->credibility);
        }
      }
    }
  }

  template <size_t Depth, class Node>
  void VisitNode(const Node& node, size_t pos, size_t missing, double score) {
    if (pos == end_ && matches_.MayMatch(missing) && node.entries.size) {
      for (const auto& entry : node.entries)
        matches_.Add(table_, entry, {missing, score + entry.weight});
    }
    if (!node.next_level)
      return;
    if constexpr (Depth == Code::kIndexCodeMaxLength) {
      // Resolve the short entries first so broad prefixes can skip tail pages.
      if (pos != end_ || (completion_ && matches_.MayMatch(missing + 1)))
        tails_.push_back({&node.next_level->tail(), pos, missing, score});
    } else {
      Visit<Depth + 1>(node.next_level->trunk(), pos, missing, score);
    }
  }

  void MatchTail(const table::LongEntry& entry,
                 const SyllableId* code,
                 size_t pos,
                 double score) {
    const auto* end = entry.extra_code.end();
    if (pos == end_) {
      const size_t missing = end - code;
      if ((completion_ || !missing) && matches_.MayMatch(missing))
        matches_.Add(table_, entry.entry,
                     {missing, score + entry.entry.weight});
      return;
    }
    if (code == end)
      return;
    const auto* edges = edges_[pos];
    if (!edges)
      return;
    const auto spelling = edges->find(code_map_.Global(*code));
    if (spelling == edges->end())
      return;
    for (const auto* edge : spelling->second) {
      if (edge->type != kCompletion) {
        MatchTail(entry, code + 1, edge->end_pos, score + edge->credibility);
      } else {
        const size_t missing = end - code;
        if (completion_ && matches_.MayMatch(missing)) {
          matches_.Add(
              table_, entry.entry,
              {missing, score + edge->credibility + entry.entry.weight});
        }
      }
    }
  }

  Table& table_;
  const SyllableIdMap& code_map_;
  size_t end_;
  bool completion_;
  SequenceMatches& matches_;
  vector<const SpellingIndex*> edges_;
  vector<TailPage> tails_;
};

}  // namespace

vector<an<DictEntry>> Dictionary::LookupReverseSequences(
    const SyllableGraph& graph,
    bool completion,
    size_t limit) {
  if (!graph.interpreted_length || !limit || !loaded())
    return {};
  SequenceMatches matches(limit);
  auto search = [&] {
    for (size_t i = 0; i < tables_.size(); ++i) {
      if (tables_[i]->IsOpen())
        SequenceSearch(*tables_[i], code_maps_[i], graph, completion, matches)
            .Run();
    }
  };
  search();
  // An exact match can promote an earlier completion after other completions
  // have already been pruned. Refill only in that case, with all exact matches
  // already known, so the final completion budget is independent of traversal.
  if (matches.NeedsRefill())
    search();
  return matches.TakeEntries();
}

}  // namespace rime
