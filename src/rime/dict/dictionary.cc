//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-05 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <filesystem>
#include <optional>
#include <rime/algo/syllabifier.h>
#include <rime/common.h>
#include <rime/context.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/prism_config.h>
#include <rime/engine.h>
#include <rime/resource.h>
#include <rime/schema.h>
#include <rime/service.h>
#include <rime/ticket.h>
#include <utf8.h>
#include <utility>
#include <tuple>

namespace rime {

namespace dictionary {

struct Chunk {
  Table* table = nullptr;
  Code code;
  const table::Entry* entries = nullptr;
  size_t size = 0;
  size_t cursor = 0;
  string remaining_code;  // for predictive queries
  size_t matching_code_size = 0;
  double credibility = 0.0;
  double quality_len = 0.0;
  bool abbreviated_auxiliary = false;
  std::shared_ptr<const AuxiliaryPath> auxiliary_path;
  size_t order = 0;

  Chunk() = default;
  Chunk(Table* t,
        const Code& c,
        const table::Entry* e,
        size_t m,
        double cr = 0.0,
        double q = 0.0,
        bool abbreviated = false)
      : table(t),
        code(c),
        entries(e),
        size(1),
        cursor(0),
        matching_code_size(m),
        credibility(cr),
        quality_len(q),
        abbreviated_auxiliary(abbreviated) {}
  Chunk(Table* t, const TableAccessor& a, double cr = 0.0, double q = 0.0)
      : Chunk(t, a, string(), cr, q) {}
  Chunk(Table* t,
        const TableAccessor& a,
        const string& r,
        double cr = 0.0,
        double q = 0.0)
      : table(t),
        code(a.index_code()),
        entries(a.entry()),
        size(a.remaining()),
        cursor(0),
        remaining_code(r),
        matching_code_size(a.index_code().size()),
        credibility(cr),
        quality_len(q),
        abbreviated_auxiliary(a.abbreviated_auxiliary()),
        auxiliary_path(a.auxiliary_path()) {}

  void SkipNonMatchingAuxiliary() {
    if (!auxiliary_path)
      return;
    while (cursor < size &&
           !auxiliary_path->Matches(table->GetEntryText(entries[cursor])))
      ++cursor;
  }

  bool is_exact_match() const { return matching_code_size == code.size(); }

  bool is_predictive_match() const { return matching_code_size < code.size(); }
};

struct QueryResult {
  vector<Chunk> chunks;
  bool is_heap = false;
  // Only predictive LookupWords() needs initial rank.
  bool sort_on_peek = false;
  size_t next_order = 0;
};

static int compare_head_entries(const Chunk& a, const Chunk& b) {
  const bool a_exhausted = !a.entries || a.cursor >= a.size;
  const bool b_exhausted = !b.entries || b.cursor >= b.size;
  if (a_exhausted || b_exhausted)
    return int(a_exhausted) - int(b_exhausted);
  if (a.is_exact_match() != b.is_exact_match())
    return a.is_exact_match() ? -1 : 1;
  if (a.remaining_code.length() != b.remaining_code.length())
    return a.remaining_code.length() < b.remaining_code.length() ? -1 : 1;
  // A weak AUX interpretation is a fallback when ordinary matches cover the
  // same span. Its word frequency must not displace those matches in search.
  if (a.abbreviated_auxiliary != b.abbreviated_auxiliary)
    return a.abbreviated_auxiliary ? 1 : -1;
  const double a_weight = a.credibility + a.entries[a.cursor].weight;
  const double b_weight = b.credibility + b.entries[b.cursor].weight;
  if (a_weight > b_weight)
    return -1;
  if (a_weight < b_weight)
    return 1;
  return 0;
}

// Heap heads with equal scores retain their insertion order.
static bool chunk_visited_later(const Chunk& a, const Chunk& b) {
  const int comparison = compare_head_entries(a, b);
  return comparison != 0 ? comparison > 0 : a.order > b.order;
}

struct CodeMatch {
  bool success;
  size_t depth;
  size_t end_pos;
};

CodeMatch match_extra_code(const table::Code* extra_code,
                           const SyllableIdMap* code_map,
                           size_t depth,
                           const SyllableGraph& syll_graph,
                           size_t current_pos,
                           bool predict_word,
                           size_t* last_dependency = nullptr) {
  const CodeMatch kFailed{false, 0, 0};
  if (!extra_code || depth >= extra_code->size)
    return {true, depth, current_pos};
  if (last_dependency)
    *last_dependency = (std::max)(*last_dependency, current_pos);
  if (current_pos >= syll_graph.interpreted_length) {
    if (predict_word)
      return {true, depth, syll_graph.interpreted_length};
    else
      return kFailed;
  }
  auto index = syll_graph.indices.find(current_pos);
  if (index == syll_graph.indices.end())
    return kFailed;
  SyllableId current_syll_id = code_map
                                   ? code_map->Global(extra_code->at[depth])
                                   : extra_code->at[depth];
  auto spellings = index->second.find(current_syll_id);
  if (spellings == index->second.end())
    return kFailed;
  CodeMatch best_match = kFailed;
  for (const SpellingProperties* props : spellings->second) {
    CodeMatch match =
        match_extra_code(extra_code, code_map, depth + 1, syll_graph,
                         props->end_pos, predict_word, last_dependency);
    if (!match.success)
      continue;
    if (match.end_pos > best_match.end_pos)
      best_match = match;
  }
  return best_match;
}

struct AuxiliaryCodeMatch {
  size_t depth;
  size_t end_pos;
  double credibility;
  bool abbreviated;
};

// Tail indices store four-syllable and longer entries outside the table trie.
// Match each tail against its own text, preserving the chosen AUX path's score.
void collect_extra_code_matches(
    const table::Code* extra_code,
    const SyllableIdMap* code_map,
    size_t depth,
    const SyllableGraph& graph,
    size_t pos,
    bool predict_word,
    const vector<string>& characters,
    size_t prefix_depth,
    double credibility,
    bool abbreviated,
    map<std::tuple<size_t, size_t, bool>, AuxiliaryCodeMatch>* matches,
    map<std::tuple<size_t, size_t, bool>, double>* seen) {
  auto state = std::make_tuple(depth, pos, abbreviated);
  auto best = seen->find(state);
  if (best != seen->end() && best->second >= credibility)
    return;
  (*seen)[state] = credibility;
  if (depth >= extra_code->size ||
      (predict_word && pos >= graph.interpreted_length)) {
    (*matches)[state] = {depth, pos, credibility, abbreviated};
    return;
  }
  auto index = graph.indices.find(pos);
  if (index == graph.indices.end())
    return;
  auto found =
      index->second.find(code_map ? code_map->Global(extra_code->at[depth])
                                  : extra_code->at[depth]);
  if (found == index->second.end())
    return;
  for (const auto* props : found->second) {
    if (props->auxiliary_chars &&
        (prefix_depth + depth >= characters.size() ||
         !props->auxiliary_chars->count(characters[prefix_depth + depth])))
      continue;
    collect_extra_code_matches(
        extra_code, code_map, depth + 1, graph, props->end_pos, predict_word,
        characters, prefix_depth, credibility + props->credibility,
        abbreviated || (props->auxiliary_chars && props->type == kAbbreviation),
        matches, seen);
  }
}

}  // namespace dictionary

DictEntryIterator::DictEntryIterator()
    : query_result_(New<dictionary::QueryResult>()) {}

DictEntryIterator::DictEntryIterator(vector<an<DictEntry>> entries)
    : query_result_(New<dictionary::QueryResult>()),
      entry_count_(entries.size()),
      ordered_entries_(std::move(entries)),
      ordered_mode_(true) {}

// Chunks contain mutable cursors, so iterating a copy must own its query state.
DictEntryIterator::DictEntryIterator(const DictEntryIterator& other)
    : DictEntryFilterBinder(other),
      query_result_(other.query_result_
                        ? New<dictionary::QueryResult>(*other.query_result_)
                        : New<dictionary::QueryResult>()),
      chunk_index_(other.chunk_index_),
      entry_(other.entry_),
      entry_count_(other.entry_count_),
      ordered_entries_(other.ordered_entries_),
      ordered_index_(other.ordered_index_),
      ordered_mode_(other.ordered_mode_),
      has_abbreviated_auxiliary_(other.has_abbreviated_auxiliary_),
      word_filter_(other.word_filter_) {}

DictEntryIterator& DictEntryIterator::operator=(
    const DictEntryIterator& other) {
  if (this != &other) {
    DictEntryIterator copy(other);
    *this = std::move(copy);
  }
  return *this;
}

void DictEntryIterator::AddChunk(dictionary::Chunk&& chunk) {
  chunk.SkipNonMatchingAuxiliary();
  if (chunk.cursor >= chunk.size)
    return;
  has_abbreviated_auxiliary_ |= chunk.abbreviated_auxiliary;
  chunk.order = query_result_->next_order++;
  entry_count_ += chunk.size;
  query_result_->chunks.push_back(std::move(chunk));
  query_result_->is_heap = false;
}

void DictEntryIterator::EnableInitialSorting() {
  query_result_->sort_on_peek = true;
}

void DictEntryIterator::Sort() {
  if (ordered_mode_ || exhausted() || query_result_->is_heap)
    return;
  auto& chunks = query_result_->chunks;
  std::make_heap(chunks.begin() + chunk_index_, chunks.end(),
                 dictionary::chunk_visited_later);
  query_result_->is_heap = true;
}

std::map<Code, double> DictEntryIterator::TopWeightsByCode(
    bool separate_readings) const {
  std::map<Code, double> result;
  if (ordered_mode_) {
    for (size_t index = ordered_index_; index < ordered_entries_.size();
         ++index) {
      const auto& entry = ordered_entries_[index];
      if (!entry || !entry->IsExactMatch() || entry->remaining_code_length != 0)
        continue;
      if (word_filter_ && !word_filter_(entry->text, entry->code))
        continue;
      const Code key = separate_readings ? entry->code : Code{};
      auto it = result.find(key);
      if (it == result.end())
        result[key] = entry->weight;
      else
        it->second = (std::max)(it->second, entry->weight);
    }
    return result;
  }
  const auto& chunks = query_result_->chunks;
  for (size_t index = chunk_index_; index < chunks.size(); ++index) {
    const auto& c = chunks[index];
    if (!c.entries || c.cursor >= c.size || !c.is_exact_match() ||
        !c.remaining_code.empty())
      continue;
    const Code key = separate_readings ? c.code : Code{};
    size_t cursor = c.cursor;
    if (word_filter_) {
      while (cursor < c.size) {
        const auto text = c.table->GetEntryText(c.entries[cursor]);
        if ((!c.auxiliary_path || c.auxiliary_path->Matches(text)) &&
            word_filter_(text, c.code))
          break;
        ++cursor;
      }
      if (cursor == c.size)
        continue;
    }
    const double value =
        c.entries[cursor].weight + DictEntry::kUnitWeight + c.credibility;
    auto it = result.find(key);
    if (it == result.end())
      result[key] = value;
    else
      it->second = (std::max)(it->second, value);
  }
  return result;
}

DictEntryIterator DictEntryIterator::Fork() const {
  DictEntryIterator copy(*this);
  copy.entry_.reset();
  return copy;
}

namespace {

size_t Utf8Length(const string& text) {
  size_t length = 0;
  for (auto p = text.begin(); p != text.end();) {
    utf8::next(p, text.end());
    ++length;
  }
  return length;
}

}  // namespace

void DictEntryIterator::ApplyAuxiliaryOrdering() {
  if (!has_abbreviated_auxiliary_ || ordered_mode_)
    return;

  DictEntryIterator snapshot = Fork();
  vector<an<DictEntry>> entries;
  entries.reserve(entry_count_);
  while (!snapshot.exhausted()) {
    entries.push_back(snapshot.Peek());
    if (!snapshot.Next())
      break;
  }

  vector<an<DictEntry>> ordered;
  ordered.reserve(entries.size());
  for (size_t begin = 0; begin < entries.size();) {
    const bool exact = entries[begin]->IsExactMatch();
    const auto remaining = entries[begin]->remaining_code_length;
    size_t end = begin + 1;
    while (end < entries.size() && entries[end]->IsExactMatch() == exact &&
           entries[end]->remaining_code_length == remaining) {
      ++end;
    }

    vector<an<DictEntry>> ordinary;
    vector<an<DictEntry>> auxiliary;
    for (size_t i = begin; i < end; ++i) {
      if (entries[i]->abbreviated_auxiliary)
        auxiliary.push_back(entries[i]);
      else
        ordinary.push_back(entries[i]);
    }
    map<size_t, vector<size_t>> auxiliary_by_length;
    for (size_t i = 0; i < auxiliary.size(); ++i)
      auxiliary_by_length[Utf8Length(auxiliary[i]->text)].push_back(i);
    for (const auto& entry : ordinary) {
      if (!auxiliary_by_length.empty()) {
        auto found = auxiliary_by_length.find(Utf8Length(entry->text));
        if (found != auxiliary_by_length.end()) {
          for (size_t index : found->second)
            ordered.push_back(std::move(auxiliary[index]));
          auxiliary_by_length.erase(found);
        }
      }
      ordered.push_back(entry);
    }
    for (auto& entry : auxiliary) {
      if (entry)
        ordered.push_back(std::move(entry));
    }
    begin = end;
  }

  ordered_entries_ = std::move(ordered);
  ordered_index_ = 0;
  ordered_mode_ = true;
  entry_count_ = ordered_entries_.size();
  entry_.reset();
}

void DictEntryIterator::AddFilter(DictEntryFilter filter) {
  DictEntryFilterBinder::AddFilter(filter);
  SkipRejectedEntries();
}

void DictEntryIterator::AddTextFilter(DictTextFilter filter) {
  if (filter)
    AddWordFilter(
        [filter = std::move(filter)](const string& text, const Code&) {
          return filter(text);
        });
}

void DictEntryIterator::AddWordFilter(DictWordFilter filter) {
  if (!filter)
    return;
  if (word_filter_) {
    word_filter_ = [previous = std::move(word_filter_),
                    filter = std::move(filter)](const string& text,
                                                const Code& code) {
      return previous(text, code) && filter(text, code);
    };
  } else {
    word_filter_ = std::move(filter);
  }
  SkipRejectedEntries();
}

an<DictEntry> DictEntryIterator::Peek() {
  return ReadEntry(nullptr);
}

an<DictEntry> DictEntryIterator::ReadEntry(const DictWordFilter* word_filter) {
  if (exhausted())
    return nullptr;
  if (ordered_mode_ || entry_) {
    const auto& entry =
        ordered_mode_ ? ordered_entries_[ordered_index_] : entry_;
    return word_filter && entry && !(*word_filter)(entry->text, entry->code)
               ? nullptr
               : entry;
  }
  // Predictive lookups rank the first candidate as well.
  if (query_result_->sort_on_peek && !query_result_->is_heap)
    Sort();
  const auto& chunk = query_result_->chunks[chunk_index_];
  const auto& e = chunk.entries[chunk.cursor];
  auto text = chunk.table->GetEntryText(e);
  // Reject text before allocating an entry and copying its code.
  if (word_filter && !(*word_filter)(text, chunk.code))
    return nullptr;

  DLOG(INFO) << "creating temporary dict entry '" << text << "'.";
  entry_ = New<DictEntry>();
  entry_->code = chunk.code;
  entry_->text = std::move(text);
  entry_->weight = e.weight + DictEntry::kUnitWeight + chunk.credibility;
  entry_->quality_len = chunk.quality_len;
  entry_->abbreviated_auxiliary = chunk.abbreviated_auxiliary;
  if (!chunk.remaining_code.empty()) {
    entry_->comment = "~" + chunk.remaining_code;
    entry_->remaining_code_length = chunk.remaining_code.length();
  }
  if (chunk.is_predictive_match()) {
    entry_->matching_code_size = chunk.matching_code_size;
  }
  return entry_;
}

bool DictEntryIterator::SkipRejectedEntries() {
  if (!filter_ && !word_filter_)
    return !exhausted();
  const auto* word_filter = word_filter_ ? &word_filter_ : nullptr;
  while (!exhausted()) {
    auto entry = ReadEntry(word_filter);
    if (entry && (!filter_ || filter_(entry)))
      return true;
    entry_.reset();
    FindNextEntry();
  }
  return false;
}

bool DictEntryIterator::FindNextEntry() {
  if (ordered_mode_) {
    if (ordered_index_ >= ordered_entries_.size())
      return false;
    ++ordered_index_;
    return !exhausted();
  }
  if (exhausted()) {
    return false;
  }
  auto& chunks = query_result_->chunks;
  if (!query_result_->is_heap) {
    auto& chunk = chunks[chunk_index_];
    ++chunk.cursor;
    chunk.SkipNonMatchingAuxiliary();
    if (chunk.cursor >= chunk.size)
      ++chunk_index_;
    if (exhausted())
      return false;
    Sort();
    return true;
  }
  auto first = chunks.begin() + chunk_index_;
  std::pop_heap(first, chunks.end(), dictionary::chunk_visited_later);
  auto& chunk = chunks.back();
  ++chunk.cursor;
  chunk.SkipNonMatchingAuxiliary();
  if (chunk.cursor < chunk.size)
    std::push_heap(first, chunks.end(), dictionary::chunk_visited_later);
  else
    chunks.pop_back();
  return !exhausted();
}

bool DictEntryIterator::Next() {
  entry_.reset();
  return FindNextEntry() && SkipRejectedEntries();
}

// Note: does not apply filters
bool DictEntryIterator::Skip(size_t num_entries) {
  if (num_entries == 0)
    return true;
  entry_.reset();
  if (ordered_mode_) {
    if (num_entries > ordered_entries_.size() - ordered_index_) {
      ordered_index_ = ordered_entries_.size();
      return false;
    }
    ordered_index_ += num_entries;
    return true;
  }
  // Skip() counts entries in original chunk insertion order, even if Peek()
  // previously constructed a ranking heap. Restore the remaining chunks.
  if (query_result_->is_heap) {
    auto& chunks = query_result_->chunks;
    std::sort(chunks.begin() + chunk_index_, chunks.end(),
              [](const dictionary::Chunk& a, const dictionary::Chunk& b) {
                return a.order < b.order;
              });
  }
  query_result_->is_heap = false;
  while (num_entries > 0) {
    if (exhausted())
      return false;
    auto& chunk = query_result_->chunks[chunk_index_];
    if (chunk.auxiliary_path) {
      ++chunk.cursor;
      chunk.SkipNonMatchingAuxiliary();
      if (chunk.cursor >= chunk.size)
        ++chunk_index_;
      --num_entries;
      continue;
    }
    if (num_entries < chunk.size - chunk.cursor) {
      chunk.cursor += num_entries;
      return true;
    }
    num_entries -= (chunk.size - chunk.cursor);
    ++chunk_index_;
  }
  return true;
}

bool DictEntryIterator::exhausted() const {
  if (ordered_mode_)
    return ordered_index_ >= ordered_entries_.size();
  return chunk_index_ >= query_result_->chunks.size();
}

// Dictionary members

Dictionary::Dictionary(string name,
                       vector<string> packs,
                       vector<of<Table>> tables,
                       an<Prism> prism)
    : name_(name),
      packs_(std::move(packs)),
      tables_(std::move(tables)),
      prism_(std::move(prism)) {}

// Should not close shared table and prism objects.
Dictionary::~Dictionary() = default;

bool Dictionary::AddPrism(const string& name, const an<Prism>& prism) {
  if (name.empty() || !prism)
    return false;
  prisms_[name] = prism;
  return true;
}

bool Dictionary::PreparePrism(const string& name) {
  auto it = prisms_.find(name);
  if (it == prisms_.end() || !it->second || tables_.empty())
    return false;
  const auto& prism = it->second;
  if (prism_ == prism && loaded())
    return true;
  if (prepared_prism_ == prism)
    return true;
  TableBindings bindings{tables_, {}};
  if (!LoadBindings(prism.get(), &bindings))
    return false;
  prepared_prism_ = prism;
  prepared_bindings_ = std::move(bindings);
  return true;
}

bool Dictionary::SetPrism(const string& name) {
  auto it = prisms_.find(name);
  if (it == prisms_.end() || !it->second)
    return false;
  if (prism_ == it->second && loaded())
    return true;
  if (!PreparePrism(name))
    return false;
  prism_ = std::move(prepared_prism_);
  tables_ = std::move(prepared_bindings_.tables);
  code_maps_ = std::move(prepared_bindings_.code_maps);
  bindings_valid_ = true;
  return true;
}

namespace {

class EnglishCompletions {
 public:
  EnglishCompletions(const Prism& prism,
                     const hash_set<string>* blacklist,
                     size_t limit)
      : prism_(prism), blacklist_(blacklist), limit_(limit) {}

  void AddPrefix(Table* table, TablePrefixMatch& match, double credibility) {
    auto& words = match.entries;
    const size_t min_code_size =
        words.index_code().size() + (words.extra_code() != nullptr);
    if (HasShorterSuffixes(min_code_size - match.matched_code_size))
      return;
    do {
      Add(table, words, match.matched_code_size,
          credibility + words.credibility(), words.quality_len());
    } while (words.Next());
  }

  void Add(Table* table,
           const TableAccessor& words,
           size_t matching_size,
           double credibility,
           double quality) {
    const auto* tail = words.extra_code();
    const auto min_suffix_size =
        words.index_code().size() + (tail ? tail->size : 0) - matching_size;
    // Every remaining code unit uses at least one byte. Most long words
    // lose on suffix length without decoding or allocating a full code.
    if (HasShorterSuffixes(min_suffix_size))
      return;
    const bool full = limit_ && entries_.size() == limit_;
    if (full) {
      const auto& worst = entries_.front();
      const auto weight = credibility + words.entry()->weight;
      if (min_suffix_size == worst.remaining_code.size() &&
          words.abbreviated_auxiliary() == worst.abbreviated_auxiliary &&
          weight <= worst.credibility + worst.entries[0].weight) {
        return;
      }
    }
    if (blacklist_ && !blacklist_->empty() &&
        blacklist_->contains(table->GetEntryText(*words.entry()))) {
      return;
    }
    dictionary::Chunk chunk{table,
                            words.code(),
                            words.entry(),
                            matching_size,
                            credibility,
                            quality,
                            words.abbreviated_auxiliary()};
    for (size_t i = matching_size; i < chunk.code.size(); ++i)
      chunk.remaining_code += prism_.GetSyllableById(chunk.code[i]);
    chunk.order = next_order_++;
    if (full) {
      if (!Better(chunk, entries_.front()))
        return;
      std::pop_heap(entries_.begin(), entries_.end(), Better);
      entries_.pop_back();
    }
    entries_.push_back(std::move(chunk));
    if (limit_)
      std::push_heap(entries_.begin(), entries_.end(), Better);
  }

  void AddTo(DictEntryIterator& result) {
    if (limit_) {
      std::sort(entries_.begin(), entries_.end(),
                [](const auto& a, const auto& b) { return a.order < b.order; });
    }
    for (auto& entry : entries_)
      result.AddChunk(std::move(entry));
  }

 private:
  bool HasShorterSuffixes(size_t size) const {
    return limit_ && entries_.size() == limit_ &&
           size > entries_.front().remaining_code.size();
  }

  static bool Better(const dictionary::Chunk& a, const dictionary::Chunk& b) {
    return dictionary::chunk_visited_later(b, a);
  }

  const Prism& prism_;
  const hash_set<string>* blacklist_;
  const size_t limit_;
  size_t next_order_ = 0;
  vector<dictionary::Chunk> entries_;
};

}  // namespace

static void collect_table_entries(
    Table* table,
    const TableQueryResult& result,
    DictEntryCollector* collector,
    const SyllableGraph& syllable_graph,
    bool predict_word,
    double initial_credibility,
    size_t* last_dependency = nullptr,
    size_t required_end = 0,
    EnglishCompletions* english_completions = nullptr) {
  // copy result
  for (const auto& v : result) {
    size_t end_pos = v.first;
    for (const auto& accessor : v.second) {
      double cr = initial_credibility + accessor.credibility();
      if (accessor.extra_code()) {
        auto a = accessor;
        do {
          if (!syllable_graph.has_auxiliary) {
            dictionary::CodeMatch match = dictionary::match_extra_code(
                a.extra_code(), a.code_map(), 0, syllable_graph, end_pos,
                predict_word, last_dependency);
            if (!match.success ||
                (required_end && match.end_pos != required_end))
              continue;
            size_t matching_code_size = a.index_code().size() + match.depth;
            if (english_completions && match.depth < a.extra_code()->size) {
              english_completions->Add(table, a, matching_code_size, cr, 0.0);
            } else {
              (*collector)[match.end_pos].AddChunk({table, a.code(), a.entry(),
                                                    matching_code_size, cr, 0.,
                                                    a.abbreviated_auxiliary()});
            }
            continue;
          }
          const Code code = a.code();
          const string text = table->GetEntryText(*a.entry());
          if (a.auxiliary_path() && !a.auxiliary_path()->Matches(text))
            continue;
          vector<string> characters;
          auto p = text.begin();
          while (p != text.end()) {
            auto begin = p;
            utf8::next(p, text.end());
            characters.emplace_back(begin, p);
          }
          map<std::tuple<size_t, size_t, bool>, dictionary::AuxiliaryCodeMatch>
              matches;
          map<std::tuple<size_t, size_t, bool>, double> seen;
          dictionary::collect_extra_code_matches(
              a.extra_code(), a.code_map(), 0, syllable_graph, end_pos,
              predict_word, characters, a.index_code().size(), cr,
              a.abbreviated_auxiliary(), &matches, &seen);
          for (const auto& item : matches) {
            const auto& match = item.second;
            if (required_end && match.end_pos != required_end)
              continue;
            const size_t matching = a.index_code().size() + match.depth;
            (*collector)[match.end_pos].AddChunk({table, code, a.entry(),
                                                  matching, match.credibility,
                                                  0.0, match.abbreviated});
          }
        } while (a.Next());
      } else {
        (*collector)[end_pos].AddChunk(
            {table, accessor, cr, accessor.quality_len()});
      }
    }
  }
}

static an<DictEntryCollector> finish_lookup(an<DictEntryCollector> collector,
                                            const hash_set<string>* blacklist) {
  for (auto it = collector->begin(); it != collector->end();) {
    it->second.Sort();
    if (blacklist && !blacklist->empty()) {
      it->second.AddFilter([blacklist](an<DictEntry> entry) {
        return entry && !blacklist->contains(entry->text);
      });
    }
    if (it->second.exhausted())
      it = collector->erase(it);
    else
      ++it;
  }
  return collector->empty() ? nullptr : collector;
}

bool Dictionary::Contains(const Code& code, const string& text) {
  if (!loaded() || code.empty())
    return false;
  for (size_t i = 0; i < tables_.size(); ++i) {
    auto& table = tables_[i];
    auto entries = table->QueryPhrases(code, &code_maps_[i]);
    if (entries.exhausted())
      continue;
    const auto text_id = table->FindTextId(text);
    if (text_id == kInvalidStringId)
      continue;
    for (; !entries.exhausted(); entries.Next()) {
      if (entries.entry()->text.str_id() == text_id &&
          (!entries.extra_code() || entries.code() == code))
        return true;
    }
  }
  return false;
}

an<DictEntryCollector> Dictionary::Lookup(const SyllableGraph& syllable_graph,
                                          size_t start_pos,
                                          const hash_set<string>* blacklist,
                                          bool predict_word,
                                          double initial_credibility) {
  return Lookup(syllable_graph, start_pos, blacklist, predict_word,
                initial_credibility, 0);
}

static an<DictEntryCollector> lookup_tables(
    const vector<of<Table>>& tables,
    const vector<SyllableIdMap>& code_maps,
    const SyllableGraph& syllable_graph,
    size_t start_pos,
    const hash_set<string>* blacklist,
    bool predict_word,
    double initial_credibility,
    size_t required_end,
    const Prism* english_completion,
    size_t completion_limit = 0) {
  auto collector = New<DictEntryCollector>();
  std::optional<EnglishCompletions> ranked_completions;
  if (english_completion)
    ranked_completions.emplace(*english_completion, blacklist,
                               completion_limit);
  for (size_t i = 0; i < tables.size(); ++i) {
    const auto& table = tables[i];
    if (!table->IsOpen())
      continue;
    TableQueryResult result;
    vector<TablePrefixMatch> completions;
    if (table->Query(syllable_graph, start_pos, &result, &code_maps[i],
                     Table::TailMode::kMatchInput, nullptr, required_end,
                     english_completion ? &completions : nullptr)) {
      collect_table_entries(
          table.get(), result, collector.get(), syllable_graph, predict_word,
          initial_credibility, nullptr, required_end,
          ranked_completions ? &*ranked_completions : nullptr);
    }
    for (auto& match : completions)
      ranked_completions->AddPrefix(table.get(), match, initial_credibility);
  }
  if (ranked_completions)
    ranked_completions->AddTo((*collector)[syllable_graph.interpreted_length]);
  return finish_lookup(std::move(collector), blacklist);
}

an<DictEntryCollector> Dictionary::Lookup(const SyllableGraph& syllable_graph,
                                          size_t start_pos,
                                          const hash_set<string>* blacklist,
                                          bool predict_word,
                                          double initial_credibility,
                                          size_t required_end) {
  if (!loaded())
    return nullptr;
  const auto* english_completion =
      predict_word && uses_english_codes() &&
              (!required_end ||
               required_end == syllable_graph.interpreted_length)
          ? prism_.get()
          : nullptr;
  return lookup_tables(tables_, code_maps_, syllable_graph, start_pos,
                       blacklist, predict_word, initial_credibility,
                       required_end, english_completion);
}

struct Dictionary::LookupCache::State {
  using Spelling = std::tuple<SyllableId, size_t, SpellingType, double>;
  struct Matches {
    an<DictEntryCollector> entries;
    size_t dependency = 0;
    bool dirty = true;
  };
  struct Start {
    vector<TableQueryResult> tables;
    size_t table_dependency = 0;
    bool tables_dirty = true;
    bool exact_changed = false;
    Matches exact;
    Matches predictive;
  };

  explicit State(Dictionary& dict) : dictionary(dict) {}
  Dictionary& dictionary;
  const SyllableGraph* graph = nullptr;
  size_t interpreted_length = 0;
  size_t default_start = 0;
  map<size_t, vector<Spelling>> spellings;
  map<size_t, Start> starts;
};

Dictionary::LookupCache::LookupCache(Dictionary& dictionary)
    : state_(std::make_unique<State>(dictionary)) {}

Dictionary::LookupCache::LookupCache(Dictionary& dictionary,
                                     const SyllableGraph& graph,
                                     size_t start_pos)
    : LookupCache(dictionary) {
  state_->graph = &graph;
  state_->default_start = start_pos;
}

Dictionary::LookupCache::~LookupCache() = default;

an<DictEntryCollector> Dictionary::LookupCache::Lookup(
    const hash_set<string>* blacklist,
    bool predict_word) {
  return Lookup(state_->default_start, blacklist, predict_word);
}

void Dictionary::LookupCache::Refresh(const SyllableGraph& graph) {
  auto& state = *state_;
  vector<State::Spelling> spellings;
  set<size_t> changed;
  for (const auto& [pos, index] : graph.indices) {
    spellings.clear();
    for (const auto& [id, edges] : index) {
      for (const auto* edge : edges)
        spellings.emplace_back(id, edge->end_pos, edge->type,
                               edge->credibility);
    }
    auto [it, inserted] = state.spellings.try_emplace(pos);
    if (inserted || it->second != spellings) {
      changed.insert(pos);
      it->second.swap(spellings);
    }
  }
  for (auto it = state.spellings.begin(); it != state.spellings.end();) {
    if (graph.indices.count(it->first)) {
      ++it;
    } else {
      changed.insert(it->first);
      it = state.spellings.erase(it);
    }
  }
  // The table walk and the long-entry matcher can both stop at the old end.
  if (state.interpreted_length != graph.interpreted_length)
    changed.insert(
        std::min(state.interpreted_length, graph.interpreted_length));
  state.starts.erase(state.starts.lower_bound(graph.input_length),
                     state.starts.end());
  for (auto& [pos, start] : state.starts) {
    auto change = changed.lower_bound(pos);
    if (change != changed.end()) {
      start.tables_dirty |= *change <= start.table_dependency;
      start.exact.dirty |= *change <= start.exact.dependency;
      start.predictive.dirty |= *change <= start.predictive.dependency;
    }
    start.exact_changed = start.exact.dirty || start.tables_dirty;
  }
  state.graph = &graph;
  state.interpreted_length = graph.interpreted_length;
}

an<DictEntryCollector> Dictionary::LookupCache::Lookup(
    size_t pos,
    const hash_set<string>* blacklist,
    bool predict_word) {
  auto& state = *state_;
  if (!state.graph || !state.dictionary.loaded())
    return nullptr;
  auto& start = state.starts[pos];
  auto& matches = predict_word ? start.predictive : start.exact;
  if (start.tables_dirty) {
    const auto& dictionary = state.dictionary;
    start.table_dependency = pos;
    start.tables.resize(dictionary.tables_.size());
    for (size_t i = 0; i < start.tables.size(); ++i) {
      auto* table = dictionary.tables_[i].get();
      start.tables[i].clear();
      if (table->IsOpen()) {
        table->Query(*state.graph, pos, &start.tables[i],
                     &dictionary.code_maps_[i], Table::TailMode::kMatchInput,
                     &start.table_dependency);
      }
    }
    start.exact.dirty = start.predictive.dirty = true;
    start.tables_dirty = false;
  }
  if (matches.dirty) {
    matches.dependency = start.table_dependency;
    auto results = New<DictEntryCollector>();
    for (size_t i = 0; i < start.tables.size(); ++i) {
      collect_table_entries(state.dictionary.tables_[i].get(), start.tables[i],
                            results.get(), *state.graph, predict_word, 0,
                            &matches.dependency);
    }
    // Candidate rendering and user ranking may modify a materialized entry.
    // Keep unconsumed table chunks in the cache and filter each live cursor.
    matches.entries = finish_lookup(std::move(results), nullptr);
    matches.dirty = false;
  }
  if (!matches.entries)
    return nullptr;
  return finish_lookup(New<DictEntryCollector>(*matches.entries), blacklist);
}

vector<size_t> Dictionary::LookupCache::ChangedWordStarts(size_t before) const {
  vector<size_t> positions;
  const auto& indices = state_->graph->indices;
  for (auto edge = indices.begin();
       edge != indices.end() && edge->first < before; ++edge) {
    const auto pos = edge->first;
    auto start = state_->starts.find(pos);
    if (start == state_->starts.end() || start->second.exact_changed)
      positions.push_back(pos);
  }
  return positions;
}

void Dictionary::SetFuzzyTypes(const vector<string>& groups) {
  const auto generation = prism_ ? prism_->spelling_generation() : 0;
  if (fuzzy_prism_ == prism_.get() && fuzzy_prism_generation_ == generation &&
      fuzzy_types_ == groups)
    return;
  const auto mask = prism_ ? prism_->FuzzyMask(groups) : 0;
  auto view = prism_ ? prism_->PrepareSpellingView(mask) : nullptr;
  fuzzy_types_ = groups;
  fuzzy_prism_ = prism_.get();
  fuzzy_prism_generation_ = generation;
  fuzzy_mask_ = mask;
  spelling_view_ = std::move(view);
}

void Dictionary::PrepareCodeChoiceLayers(const function<bool()>& cancelled) {
  code_choice_layers_ = prism_ ? prism_->PrepareCodeChoiceLayers(
                                     fuzzy_mask_, spelling_view(), cancelled)
                               : nullptr;
}

vector<string> Dictionary::CodeChoiceSyllables(const string& code) {
  vector<string> syllables;
  int id = -1;
  if (prism_ && prism_->GetValue(code, &id)) {
    for (const auto syllable :
         prism_->ExactSpellingSyllables(id, fuzzy_mask_, spelling_view()))
      syllables.push_back(prism_->GetSyllableById(syllable));
    std::sort(syllables.begin(), syllables.end());
  }
  return syllables;
}

const prism::CodeChoiceLayer* Dictionary::QueryCodeChoiceLayer(
    std::string_view code,
    prism::CodeChoiceLayer* unprepared_layer) {
  if (code_choice_layers_) {
    return prism_->QueryPreparedCodeChoiceLayer(code, fuzzy_mask_,
                                                code_choice_layers_.get());
  }
  // Preserve the existing details API for callers that request an occasional
  // read without preparing the active workspace.
  int id = -1;
  if (!prism_->GetValue(code, &id))
    return nullptr;
  *unprepared_layer =
      prism_->BuildCodeChoiceLayer(id, fuzzy_mask_, spelling_view());
  return unprepared_layer;
}

bool Dictionary::uses_english_codes() const {
  return !tables_.empty() && tables_.front()->uses_english_codes();
}

void Dictionary::BuildEnglishCodeGraph(const string& input,
                                       const string& delimiters,
                                       SyllableGraph* graph,
                                       bool allow_inner_starts) {
  Syllabifier syllabifier(delimiters, false, true);
  WordBoundaryProvider starts;
  if (allow_inner_starts) {
    // Allow the first English word to begin after any Chinese or opaque span.
    starts = [](size_t pos, vector<size_t>* ends) { ends->push_back(pos + 1); };
  }
  syllabifier.BuildSyllableGraph(input, *prism_, graph, spelling_view(), false,
                                 kNormalSpelling, starts);
}

size_t Dictionary::LookupWords(DictEntryIterator* result,
                               const string& str_code,
                               bool predictive,
                               size_t expand_search_limit,
                               const hash_set<string>* blacklist) {
  return LookupWords(result, std::string_view(str_code), predictive,
                     expand_search_limit, blacklist);
}

size_t Dictionary::LookupWords(DictEntryIterator* result,
                               std::string_view str_code,
                               bool predictive,
                               size_t expand_search_limit,
                               const hash_set<string>* blacklist) {
  DLOG(INFO) << "lookup: " << str_code;
  if (!loaded())
    return 0;
  if (uses_english_codes()) {
    string input(str_code);
    for (auto& key : input) {
      if (key >= 'A' && key <= 'Z')
        key += 'a' - 'A';
    }
    SyllableGraph graph;
    BuildEnglishCodeGraph(input, "", &graph);
    if (graph.interpreted_length != str_code.size())
      return 0;
    auto found =
        lookup_tables(tables_, code_maps_, graph, 0, blacklist, predictive, 0.0,
                      str_code.size(), predictive ? prism_.get() : nullptr,
                      expand_search_limit);
    if (!found)
      return 0;
    auto match = found->find(str_code.size());
    if (match == found->end())
      return 0;
    if (!predictive || expand_search_limit == 0) {
      *result = std::move(match->second);
      return result->entry_count();
    }
    vector<an<DictEntry>> entries;
    for (auto& words = match->second;
         entries.size() < expand_search_limit && !words.exhausted();
         words.Next()) {
      entries.push_back(words.Peek());
    }
    const auto count = entries.size();
    *result = DictEntryIterator(std::move(entries));
    return count;
  }
  const auto* view = spelling_view();
  vector<Prism::Match> keys;
  if (predictive) {
    prism_->ExpandSearch(str_code, &keys, expand_search_limit, fuzzy_mask_,
                         kNormalSpelling, view);
  } else {
    Prism::Match match{0, 0};
    if (prism_->GetValue(str_code, &match.value)) {
      keys.push_back(match);
    }
  }
  DLOG(INFO) << "found " << keys.size() << " matching keys thru the prism.";
  for (const auto& match : keys)
    AppendSpelling(result, match, str_code.size());
  // Lazy completion skips the previous batch in Prism order. An exact key
  // can also map to multiple spellings or tables; rank it before filtering.
  if (predictive)
    result->EnableInitialSorting();
  else
    result->Sort();
  if (blacklist && !blacklist->empty()) {
    result->AddFilter([blacklist](an<DictEntry> entry) {
      return entry && !blacklist->contains(entry->text);
    });
  }
  return keys.size();
}

DictEntryCollector Dictionary::LookupWordPrefixes(
    std::string_view input) const {
  DictEntryCollector result;
  if (!loaded())
    return result;
  vector<Prism::Match> matches;
  prism_->CommonPrefixSearch(input, &matches);
  for (const auto& match : matches) {
    DictEntryIterator entries;
    AppendSpelling(&entries, match, match.length);
    entries.Sort();
    if (!entries.exhausted())
      result.emplace(match.length, std::move(entries));
  }
  return result;
}

void Dictionary::AppendSpelling(DictEntryIterator* result,
                                const Prism::Match& match,
                                size_t code_length) const {
  auto accessor =
      prism_->QuerySpelling(match.value, fuzzy_mask_, spelling_view());
  while (!accessor.exhausted()) {
    SyllableId syllable_id = accessor.syllable_id();
    SpellingType type = accessor.type();
    accessor.Next();
    if (type > kNormalSpelling)
      continue;
    string remaining_code;
    if (match.length > code_length) {
      string syllable = prism_->GetSyllableById(syllable_id);
      if (syllable.length() > code_length)
        remaining_code = syllable.substr(code_length);
    }
    for (size_t i = 0; i < tables_.size(); ++i) {
      const auto& table = tables_[i];
      if (!table->IsOpen())
        continue;
      TableAccessor a = table->QueryWords(syllable_id, &code_maps_[i]);
      if (!a.exhausted()) {
        DLOG(INFO) << "remaining code: " << remaining_code;
        result->AddChunk({table.get(), a, remaining_code});
      }
    }
  }
}

void Dictionary::LookupCharacters(SyllableId id, set<string>* result) {
  if (!result || !loaded())
    return;
  for (size_t i = 0; i < tables_.size(); ++i) {
    auto words = tables_[i]->QueryWords(id, &code_maps_[i]);
    while (!words.exhausted()) {
      const string text = tables_[i]->GetEntryText(*words.entry());
      if (!text.empty() && utf8::distance(text.begin(), text.end()) == 1)
        result->insert(text);
      words.Next();
    }
  }
}

bool Dictionary::Decode(const Code& code, vector<string>* result) {
  if (!result || tables_.empty())
    return false;
  result->clear();
  for (SyllableId c : code) {
    string s = prism_->GetSyllableById(c);
    if (s.empty())
      return false;
    result->push_back(s);
  }
  return true;
}

bool Dictionary::Exists() const {
  return std::filesystem::exists(prism_->file_path()) && !tables_.empty() &&
         std::filesystem::exists(tables_[0]->file_path());
}

bool Dictionary::Remove() {
  if (loaded())
    return false;
  prism_->Remove();
  for (const auto& table : tables_) {
    table->Remove();
  }
  return true;
}

bool Dictionary::Load() {
  bindings_valid_ = false;
  TableBindings bindings{tables_, {}};
  if (!LoadBindings(prism_.get(), &bindings))
    return false;
  tables_ = std::move(bindings.tables);
  code_maps_ = std::move(bindings.code_maps);
  bindings_valid_ = true;
  return true;
}

bool Dictionary::LoadBindings(Prism* prism, TableBindings* bindings) {
  LOG(INFO) << "loading dictionary '" << name_ << "'.";
  auto& tables = bindings->tables;
  auto& code_maps = bindings->code_maps;
  if (tables.empty()) {
    LOG(ERROR) << "Cannot load dictionary '" << name_
               << "'; it contains no tables.";
    return false;
  }
  auto& primary_table = tables[0];
  if (!primary_table || (!primary_table->IsOpen() && !primary_table->Load())) {
    LOG(ERROR) << "Error loading table for dictionary '" << name_ << "'.";
    return false;
  }
  if (!prism || (!prism->IsOpen() && !prism->Load())) {
    LOG(ERROR) << "Error loading prism for dictionary '" << name_ << "'.";
    return false;
  }
  if (prism->has_packs()) {
    if (tables.size() < 2) {
      auto* component =
          dynamic_cast<DictionaryComponent*>(Dictionary::Require("dictionary"));
      if (component) {
        tables.push_back(component->GetTable(name_ + ".packs"));
      } else {
        the<ResourceResolver> resolver(
            Service::instance().CreateDeployedResourceResolver(
                {"table", "", ".table.bin"}));
        tables.push_back(New<Table>(resolver->ResolvePath(name_ + ".packs")));
      }
    }
    if (!tables[1]->IsOpen() && !tables[1]->Load()) {
      LOG(ERROR) << "missing compiled supplement for dictionary '" << name_
                 << "'";
      return false;
    }
  } else {
    // Without supplements, table and prism already share the same ids.
    tables.resize(1);
    code_maps.resize(1);
    return true;
  }
  Syllabary canonical;
  if (!prism->GetSyllabary(&canonical))
    return false;
  hash_map<string, SyllableId> ids;
  SyllableId next = 0;
  for (const auto& code : canonical)
    ids[code] = next++;
  code_maps.resize(tables.size());
  Syllabary actual;
  for (size_t i = 0; i < tables.size(); ++i) {
    Syllabary local;
    if (!tables[i]->GetSyllabary(&local))
      return false;
    actual.insert(local.begin(), local.end());
    if (canonical == local)
      continue;
    auto& mapping = code_maps[i];
    mapping.to_local.resize(canonical.size(), -1);
    mapping.to_global.reserve(local.size());
    SyllableId local_id = 0;
    for (const auto& code : local) {
      auto found = ids.find(code);
      if (found == ids.end()) {
        LOG(ERROR) << "prism is stale for dictionary '" << name_ << "'";
        return false;
      }
      mapping.to_global.push_back(found->second);
      mapping.to_local[found->second] = local_id++;
    }
  }
  if (canonical != actual) {
    LOG(ERROR) << "table and prism code sets differ for dictionary '" << name_
               << "'";
    return false;
  }
  return true;
}

bool Dictionary::loaded() const {
  return bindings_valid_ && !tables_.empty() && tables_[0]->IsOpen() &&
         (tables_.size() == 1 || tables_[1]->IsOpen()) && prism_ &&
         prism_->IsOpen();
}

// DictionaryComponent members

static const ResourceType kPrismResourceType = {"prism", "", ".prism.bin"};

static const ResourceType kTableResourceType = {"table", "", ".table.bin"};

DictionaryComponent::DictionaryComponent()
    : prism_resource_resolver_(
          Service::instance().CreateDeployedResourceResolver(
              kPrismResourceType)),
      table_resource_resolver_(
          Service::instance().CreateDeployedResourceResolver(
              kTableResourceType)) {}

DictionaryComponent::~DictionaryComponent() = default;

Dictionary* DictionaryComponent::Create(const Ticket& ticket) {
  if (!ticket.schema)
    return nullptr;
  Config* config = ticket.schema->config();
  PrismConfig prism_config;
  const auto* context = ticket.engine ? ticket.engine->context() : nullptr;
  if (!prism_config.Load(config, ticket.name_space,
                         context ? &context->setting_groups() : nullptr))
    return nullptr;
  string dict_name;
  if (!config->GetString(ticket.name_space + "/dictionary", &dict_name)) {
    LOG(ERROR) << "dictionary not specified for " << ticket.name_space
               << " in schema '" << ticket.schema->schema_id() << "'.";
    return nullptr;
  }
  if (!ResolveResourceReference(config, "dictionary", &dict_name))
    return nullptr;
  if (dict_name.empty()) {
    return nullptr;  // not requiring static dictionary
  }
  string prism_name = prism_config.name;
  if (!prism_config.selections.empty()) {
    prism_name = prism_config.selections.front().name;
    if (!prism_config.setting.empty()) {
      const auto& group = prism_config.setting;
      string initial = prism_config.default_selection;
      if (context) {
        const auto& values = context->setting_values(group);
        if (!values.empty())
          initial = values.front();
      } else {
        SettingGroupConfig::Groups groups;
        if (!SettingGroupConfig::LoadGroups(config, &groups) ||
            !groups.count(group))
          return nullptr;
        auto* component = Config::Require("user_config");
        the<Config> user(component ? component->Create("user") : nullptr);
        initial =
            SettingGroupConfig::Resolve(groups, group, [&](const string& id) {
              return groups.at(id)
                  .RestoreValues(user.get(), ticket.schema->schema_id(), id)
                  .front();
            });
      }
      for (const auto& selection : prism_config.selections) {
        if (selection.option == initial)
          prism_name = selection.name;
      }
    }
  }
  const bool default_prism = prism_name.empty();
  if (default_prism) {
    prism_name = dict_name;
    if (auto definition = FindBuildResource(config, "dictionary", dict_name)) {
      auto groups = As<ConfigMap>(definition->Get("prism"));
      if (groups && !groups->empty()) {
        string name;
        if (!ParseResourceSymbol(groups->begin()->first, &name))
          return nullptr;
        prism_name = dict_name + "." + name;
      }
    }
  }
  if (!config->IsNull(ticket.name_space + "/packs")) {
    LOG(ERROR) << ticket.name_space << "/packs belongs under build/$"
               << dict_name;
    return nullptr;
  }
  vector<string> packs;
  const string primary_prism_name = prism_name;
  if (!default_prism)
    prism_name = ResolvePrismName(config, dict_name, prism_name);
  auto* dictionary =
      Create(std::move(dict_name), std::move(prism_name), std::move(packs));
  if (!dictionary)
    return nullptr;
  dictionary->AddPrism(primary_prism_name, dictionary->prism());
  for (const auto& selection : prism_config.selections) {
    if (selection.name == primary_prism_name) {
      continue;
    }
    auto prism =
        GetPrism(ResolvePrismName(config, dictionary->name(), selection.name));
    dictionary->AddPrism(selection.name, prism);
  }
  return dictionary;
}

string DictionaryComponent::ResolvePrismName(Config* config,
                                             const string& dict_name,
                                             const string& prism_name) {
  string qualified_name = dict_name + "." + prism_name;
  if (auto definition = FindBuildResource(config, "dictionary", dict_name)) {
    auto groups = As<ConfigMap>(definition->Get("prism"));
    if (groups && groups->HasKey("$" + prism_name))
      return qualified_name;
  }
  if (std::filesystem::exists(
          prism_resource_resolver_->ResolvePath(qualified_name))) {
    return qualified_name;
  }
  return prism_name;
}

an<Table> DictionaryComponent::GetTable(const string& resource_name) {
  auto table = table_map_[resource_name].lock();
  if (!table) {
    auto file_path = table_resource_resolver_->ResolvePath(resource_name);
    table_map_[resource_name] = table = New<Table>(file_path);
  }
  return table;
}

vector<of<Table>> DictionaryComponent::LoadTables(const Ticket& ticket) {
  if (!ticket.schema)
    return {};
  auto* config = ticket.schema->config();
  string name;
  if (!config->GetString(ticket.name_space + "/dictionary", &name) ||
      !ResolveResourceReference(config, "dictionary", &name) || name.empty()) {
    return {};
  }
  auto primary = GetTable(name);
  if (!primary->IsOpen() && !primary->Load())
    return {};
  vector<of<Table>> tables{std::move(primary)};
  if (auto definition = FindBuildResource(config, "dictionary", name)) {
    auto packs = As<ConfigList>(definition->Get("packs"));
    if (!packs || packs->empty())
      return tables;
  }
  auto supplement = GetTable(name + ".packs");
  if (supplement->IsOpen() || (supplement->Exists() && supplement->Load()))
    tables.push_back(std::move(supplement));
  return tables;
}

an<Prism> DictionaryComponent::GetPrism(const string& resource_name) {
  auto prism = prism_map_[resource_name].lock();
  if (!prism) {
    auto file_path = prism_resource_resolver_->ResolvePath(resource_name);
    prism_map_[resource_name] = prism = New<Prism>(file_path);
  }
  return prism;
}

Dictionary* DictionaryComponent::Create(string dict_name,
                                        string prism_name,
                                        vector<string> packs) {
  // obtain prism and primary table objects
  auto primary_table = GetTable(dict_name);
  auto prism = GetPrism(prism_name);
  vector<of<Table>> tables = {std::move(primary_table)};
  if (!packs.empty()) {
    tables.push_back(GetTable(dict_name + ".packs"));
  }
  auto* dictionary = new Dictionary(std::move(dict_name), std::move(packs),
                                    std::move(tables), std::move(prism));
  dictionary->AddPrism(prism_name, dictionary->prism());
  return dictionary;
}

}  // namespace rime
