//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-10-30 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <array>
#include <cfloat>
#include <charconv>
#include <climits>
#include <limits>
#include <cmath>
#include <boost/algorithm/string.hpp>
#include <boost/scope_exit.hpp>
#include <rime/common.h>
#include <rime/language.h>
#include <rime/schema.h>
#include <rime/config/resource_config.h>
#include <rime/config/runtime_settings.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/service.h>
#include <rime/ticket.h>
#include <rime/algo/dynamics.h>
#include <rime/algo/syllabifier.h>
#include <rime/algo/strings.h>
#include <rime/dict/db.h>
#include <rime/dict/level_db.h>
#include <rime/dict/table.h>
#include <rime/dict/prism.h>
#include <rime/dict/user_dictionary.h>
#include <rime/dict/user_manual_order.h>
#include <rime/dict/vocabulary.h>

namespace rime {

struct DfsState {
  size_t depth_limit;
  size_t predict_word_from_depth;
  TickCount present_tick;
  bool use_automatic = true;
  Code code;
  double credibility = 0.0;
  double quality_len = 0.0;
  std::shared_ptr<const AuxiliaryPath> auxiliary_path;
  bool abbreviated_auxiliary = false;
  hash_map<int, DictEntryList> query_result;
  an<DbAccessor> accessor;
  string key;
  string value;

  size_t depth() const { return code.size(); }

  bool IsExactMatch(const string& prefix) const {
    return key.size() > prefix.size() && key[prefix.size()] == '\t' &&
           IsPrefixMatch(prefix);
  }
  bool IsPrefixMatch(const string& prefix) const {
    return boost::starts_with(key, prefix);
  }
  void RecruitEntry(size_t pos,
                    hash_map<string, SyllableId>* syllabary = nullptr);
  bool NextEntry() {
    if (!accessor->GetNextRecord(&key, &value)) {
      key.clear();
      value.clear();
      return false;  // reached the end
    }
    return true;
  }
  bool ForwardScan(const string& prefix) {
    if (!accessor->Jump(prefix)) {
      return false;
    }
    return NextEntry();
  }
  bool Backdate(const string& prefix) {
    DLOG(INFO) << "backdate; prefix: " << prefix;
    if (!accessor->Reset()) {
      LOG(WARNING) << "backdating failed for '" << prefix << "'.";
      return false;
    }
    return NextEntry();
  }
};

void DfsState::RecruitEntry(size_t pos,
                            hash_map<string, SyllableId>* syllabary) {
  string full_code;
  auto e = UserDictionary::CreateDictEntry(
      key, value, present_tick, credibility, quality_len,
      syllabary ? &full_code : nullptr, use_automatic);
  if (e) {
    if (auxiliary_path && !auxiliary_path->Matches(e->text))
      return;
    e->abbreviated_auxiliary = abbreviated_auxiliary;
    if (syllabary) {
      vector<string> syllables =
          strings::split(full_code, " ", strings::SplitBehavior::SkipToken);
      Code numeric_code;
      for (auto& syllable : syllables) {
        auto found = syllabary->find(syllable);
        if (found == syllabary->end()) {
          LOG(ERROR) << "failed to recruit dict entry '" << e->text
                     << "', unrecognized syllable: " << syllable;
          return;
        }
        numeric_code.push_back(found->second);
      }
      e->code = numeric_code;
      e->matching_code_size = code.size();
    } else {
      e->code = code;
    }
    DLOG(INFO) << "add entry at pos " << pos;
    query_result[pos].push_back(e);
  }
}

// UserDictEntryIterator members

void UserDictEntryIterator::Add(an<DictEntry>&& entry) {
  cache_.push_back(std::move(entry));
}

void UserDictEntryIterator::SetEntries(DictEntryList&& entries) {
  cache_ = std::move(entries);
}

void UserDictEntryIterator::SortAll() {
  // 只调整本次用户候选，不改全局排序规则。
  index_ = 0;  // called before iteration; previous skip was AUX filtering
  std::stable_sort(cache_.begin(), cache_.end(),
                   [](const an<DictEntry>& a, const an<DictEntry>& b) {
                     return a->weight > b->weight;
                   });
  // Reorder tied pins in their own slots. Ordinary entries retain their
  // stable positions even when they separate pins with the same weight.
  vector<an<DictEntry>> pins;
  for (size_t begin = 0; begin < cache_.size();) {
    size_t end = begin + 1;
    while (end < cache_.size() && cache_[end]->weight == cache_[begin]->weight)
      ++end;
    pins.clear();
    for (size_t i = begin; i < end; ++i) {
      if (cache_[i]->manual_position > 0)
        pins.push_back(cache_[i]);
    }
    if (pins.size() > 1) {
      std::stable_sort(pins.begin(), pins.end(),
                       [](const an<DictEntry>& a, const an<DictEntry>& b) {
                         if (a->manual_position != b->manual_position)
                           return a->manual_position < b->manual_position;
                         if (a->manual_version != b->manual_version)
                           return a->manual_version > b->manual_version;
                         return a->text < b->text;
                       });
      size_t next = 0;
      for (size_t i = begin; i < end; ++i) {
        if (cache_[i]->manual_position > 0)
          cache_[i] = std::move(pins[next++]);
      }
    }
    begin = end;
  }
  while (!exhausted() && !Allows(Peek()))
    ++index_;
}

void UserDictEntryIterator::SortRange(size_t start, size_t count) {
  cache_.SortRange(start, count);
}

void UserDictEntryIterator::AddWordFilter(const DictWordFilter& filter) {
  if (!filter)
    return;
  // User results are already materialized. Remove rejected records before
  // ranking, which can reorder the cache and reset its cursor.
  if (index_) {
    cache_.erase(cache_.begin(), cache_.begin() + index_);
    index_ = 0;
  }
  cache_.erase(std::remove_if(cache_.begin(), cache_.end(),
                              [&](const auto& entry) {
                                return !entry || !Allows(entry) ||
                                       !filter(entry->text, entry->code);
                              }),
               cache_.end());
}

void UserDictEntryIterator::AddFilter(DictEntryFilter filter) {
  DictEntryFilterBinder::AddFilter(filter);
  // the introduced filter could invalidate the current or even all the
  // remaining entries
  while (!exhausted() && !filter_(Peek())) {
    FindNextEntry();
  }
}

an<DictEntry> UserDictEntryIterator::Peek() {
  if (exhausted()) {
    return nullptr;
  }
  return cache_[index_];
}

bool UserDictEntryIterator::FindNextEntry() {
  if (exhausted()) {
    return false;
  }
  ++index_;
  return !exhausted();
}

bool UserDictEntryIterator::Next() {
  if (!FindNextEntry()) {
    return false;
  }
  while (filter_ && !filter_(Peek())) {
    if (!FindNextEntry()) {
      return false;
    }
  }
  return true;
}

// UserDictionary members

UserDictionary::UserDictionary(
    const string& name,
    an<Db> db,
    std::shared_ptr<std::atomic<TickCount>> shared_tick)
    : name_(name),
      db_(db),
      shared_tick_(shared_tick ? std::move(shared_tick)
                               : std::make_shared<std::atomic<TickCount>>(0)) {}

UserDictionary::~UserDictionary() {
  // A handle may only abort the transaction it started; it must never commit
  // a transaction merely because another handle shares the same Db.
  if (transaction_id_)
    AbortPendingTransaction();
}

void UserDictionary::Attach(const an<Table>& table, const an<Prism>& prism) {
  if (table_ != table || prism_ != prism) {
    syllabary_.clear();
    rev_syllabary_.clear();
  }
  table_ = table;
  prism_ = prism;
}

bool UserDictionary::Load() {
  load_attempted_ = true;
  load_valid_ = false;
  if (!db_ || db_->disabled())
    return false;
  if (!db_->loaded() && !db_->Open()) {
    // try to recover managed db in available work thread
    Deployer& deployer(Service::instance().deployer());
    auto* task = DeploymentTask::Require("userdb_recovery_task");
    if (task && Is<Recoverable>(db_) && !deployer.IsWorking()) {
      deployer.ScheduleTask(an<DeploymentTask>(task->Create(db_)));
      deployer.StartWork();
    }
    return false;
  }
  // 已有数据库必须通过格式校验，不能擅自改写标记。
  string db_type;
  string format;
  const bool ready =
      db_->MetaFetch("/db_type", &db_type) && db_type == "userdb" &&
      db_->MetaFetch("/userdb_format", &format) && format == kUserDbFormat;
  if (!ready)
    return false;
  const auto* transaction = dynamic_cast<const Transactional*>(db_.get());
  if (!transaction || !transaction->in_transaction()) {
    if (!RefreshTick())
      return false;
    shared_tick_->store(tick_, std::memory_order_relaxed);
  }
#if RIME_USER_DICT_CACHE_ENABLED
  if (auto* level_db = dynamic_cast<LevelDb*>(db_.get()))
    level_db->EnableQueryCache();
#endif
  load_valid_ = true;
  return true;
}

bool UserDictionary::Reload() {
  if (!Load())
    return false;
#if RIME_USER_DICT_CACHE_ENABLED
  if (auto* level_db = dynamic_cast<LevelDb*>(db_.get()))
    return level_db->RebuildQueryCache();
#endif
  return true;
}

bool UserDictionary::loaded() const {
  return db_ && !db_->disabled() && db_->loaded() &&
         (!load_attempted_ || load_valid_);
}

bool UserDictionary::readonly() const {
  return db_ && (db_->disabled() || db_->readonly());
}

bool UserDictionary::HasPendingTransaction() const {
  if (!transaction_id_ || !loaded())
    return false;
  const auto* db = dynamic_cast<const Transactional*>(db_.get());
  return db && db->in_transaction() && db->transaction_id() == *transaction_id_;
}

// this is a one-pass scan for the user db which supports sequential access
// in alphabetical order (of syllables).
// each call to DfsLookup() searches for matching phrases at a given
// start position: current_pos.
// there may be multiple edges that start at current_pos, and ends at different
// positions after current_pos. on each edge, there can be multiple syllables
// the spelling on the edge maps to.
// in order to enable forward scanning and to avoid backdating, our strategy is:
// sort all those syllables from edges that starts at current_pos, so that
// the syllables are in the same alphabetical order as the user db's.
// this having been done by transposing the syllable graph into
// SyllableGraph::index.
// however, in the case of 'shsh' which could be the abbreviation of either
// 'sh(a) sh(i)' or 'sh(a) s(hi) h(ou)',
// we now have to give up the latter path in order to avoid backdating.

// update: 2013-06-25
// to fix the following issue, we have to reintroduce backdating in db scan:
// given aaa=A, b=B, ab=C, derive/^(aa)a$/$1/,
// the input 'aaab' can be either aaa'b=AB or aa'ab=AC.
// note that backdating works only for normal or weak spellings, but not for
// abbreviations such as 'shsh' in the previous example.

void UserDictionary::DfsLookup(const SyllableGraph& syll_graph,
                               size_t current_pos,
                               const string& current_prefix,
                               DfsState* state) {
  auto index = syll_graph.indices.find(current_pos);
  if (index == syll_graph.indices.end()) {
    return;
  }
  DLOG(INFO) << "dfs lookup starts from " << current_pos;
  string prefix;
  for (const auto& spelling : index->second) {
    DLOG(INFO) << "prefix: '" << current_prefix << "'"
               << ", syll_id: " << spelling.first
               << ", num_spellings: " << spelling.second.size();
    state->code.push_back(spelling.first);
    BOOST_SCOPE_EXIT((&state)) {
      state->code.pop_back();
    }
    BOOST_SCOPE_EXIT_END
    if (!TranslateCodeToString(state->code, &prefix))
      continue;
    for (size_t i = 0; i < spelling.second.size(); ++i) {
      const auto* props = spelling.second[i];
      if (i > 0 && props->type >= kAbbreviation && !props->auxiliary_chars)
        continue;
      const double previous_credibility = state->credibility;
      const double previous_quality_len = state->quality_len;
      auto previous_path = state->auxiliary_path;
      const bool previous_abbreviated = state->abbreviated_auxiliary;
      if (props->auxiliary_chars) {
        state->auxiliary_path = std::make_shared<AuxiliaryPath>(AuxiliaryPath{
            previous_path, state->depth() - 1, props->auxiliary_chars});
        state->abbreviated_auxiliary |= props->type == kAbbreviation;
      }
      const size_t end_pos = props->end_pos;
      state->credibility += props->credibility;
      if (props->type == kNormalSpelling)
        state->quality_len += end_pos - current_pos;
      // Recursive calls share the DB cursor, but scores belong to this path.
      BOOST_SCOPE_EXIT_ALL(&) {
        state->credibility = previous_credibility;
        state->quality_len = previous_quality_len;
        state->auxiliary_path = std::move(previous_path);
        state->abbreviated_auxiliary = previous_abbreviated;
      };
      DLOG(INFO) << "edge: [" << current_pos << ", " << end_pos << ")";
      if (prefix != state->key) {  // 'a b c |d ' > 'a b c \tabracadabra'
        DLOG(INFO) << "forward scanning for '" << prefix << "'.";
        if (!state->ForwardScan(prefix))  // reached the end of db
          continue;
      }
      while (state->IsExactMatch(prefix)) {  // 'b |e ' vs. 'b e \tBe'
        DLOG(INFO) << "match found for '" << prefix << "'.";
        state->RecruitEntry(end_pos);
        if (!state->NextEntry())  // reached the end of db
          break;
      }
      auto next_index = syll_graph.indices.find(end_pos);
      if (next_index == syll_graph.indices.end()) {
        // reached the end of input, predict word if requested
        if (state->predict_word_from_depth != 0 &&
            state->depth() >= state->predict_word_from_depth) {
          while (state->IsPrefixMatch(prefix)) {
            DLOG(INFO) << "prefix match found for '" << prefix << "'.";
            if (syllabary_.empty()) {
              Syllabary syllabary;
              if (!prism_->GetSyllabary(&syllabary)) {
                LOG(ERROR) << "failed to get syllabary for user dict: "
                           << name();
                break;
              }
              SyllableId syllable_id = 0;
              for (const auto& s : syllabary) {
                syllabary_[s] = syllable_id++;
              }
            }
            state->RecruitEntry(end_pos, &syllabary_);
            if (!state->NextEntry())  // reached the end of db
              break;
          }
        }
      } else {
        // the caller can limit the number of syllables to look up
        if ((!state->depth_limit || state->depth() < state->depth_limit) &&
            state->IsPrefixMatch(prefix)) {  // 'b |e ' vs. 'b e f \tBefore'
          DfsLookup(syll_graph, end_pos, prefix, state);
        }
      }
    }
    if (!state->IsPrefixMatch(current_prefix))  // 'b |' vs. 'g o \tGo'
      return;
    // 'b |e ' vs. 'b y \tBy'
  }
}

static an<UserDictEntryCollector> collect(
    hash_map<int, DictEntryList>* source) {
  auto result = New<UserDictEntryCollector>();
  for (auto& x : *source) {
    (*result)[x.first].SetEntries(std::move(x.second));
  }
  return result;
}

an<UserDictEntryCollector> UserDictionary::Lookup(
    const SyllableGraph& syll_graph,
    size_t start_pos,
    size_t depth_limit,
    size_t predict_word_from_depth,
    double initial_credibility) {
  if (!table_ || !prism_ || !loaded() ||
      start_pos >= syll_graph.interpreted_length)
    return nullptr;
  DfsState state;
  state.use_automatic = automatic_learning_enabled();
  state.depth_limit = depth_limit;
  state.predict_word_from_depth = predict_word_from_depth;
  const TickCount current_tick = tick();
  state.present_tick = current_tick == std::numeric_limits<TickCount>::max()
                           ? current_tick
                           : current_tick + 1;
  state.credibility = initial_credibility;
  state.accessor = db_->Query("");
  if (!state.accessor || !state.accessor->Jump(" "))  // skip metadata
    return nullptr;
  string prefix;
  DfsLookup(syll_graph, start_pos, prefix, &state);
  if (state.query_result.empty())
    return nullptr;
  // sort each group of homophones by weight
  for (auto& v : state.query_result) {
    auto& entries = v.second;
    entries.Sort();
    if (state.predict_word_from_depth) {
      if (!entries.empty() && entries.front()->IsPredictiveMatch()) {
        DLOG(INFO) << "front entry is predictive match: "
                   << entries.front()->text;
        auto found =
            std::find_if(entries.begin(), entries.end(),
                         [](const auto& e) { return e->IsExactMatch(); });
        if (found != entries.end()) {
          DLOG(INFO) << "rotating exact match entry to front: "
                     << (*found)->text;
          std::rotate(entries.begin(), found, found + 1);
        }
      }
    }
  }
  return collect(&state.query_result);
}

namespace {

vector<string> CompactWordSpellings(const Table* table,
                                    Prism* prism,
                                    std::string_view input) {
  if (!table || !table->uses_english_codes() || !prism || input.empty())
    return {};
  std::array<string, 26> spellings;
  vector<string> result;
  result.reserve(input.size());
  bool has_aliases = false;
  for (char key : input) {
    if (key < 'a' || key > 'z') {
      result.emplace_back(1, key);
      continue;
    }
    auto& choices = spellings[key - 'a'];
    if (choices.empty()) {
      choices += key;
      int value;
      if (prism->GetValue(std::string_view(&key, 1), &value)) {
        for (auto spelling = prism->QuerySpelling(value); !spelling.exhausted();
             spelling.Next()) {
          const auto& props = spelling.properties();
          if (props.type != kNormalSpelling || props.is_correction)
            continue;
          const auto unit = prism->GetSyllableById(spelling.syllable_id());
          if (unit.size() == 1 && unit.front() >= 'a' && unit.front() <= 'z')
            choices += unit.front();
        }
      }
      std::sort(choices.begin(), choices.end());
      choices.erase(std::unique(choices.begin(), choices.end()), choices.end());
    }
    has_aliases |= choices.size() > 1;
    result.push_back(choices);
  }
  if (!has_aliases)
    return {};
  return result;
}

// Traverse only the mapped prefixes present in the committed UserDB. This
// keeps shared-key spellings out of storage and avoids enumerating their full
// Cartesian product. The literal typed spelling remains a valid user code.
class CompactWordSearch {
 public:
  CompactWordSearch(Db& db,
                    TickCount tick,
                    bool automatic,
                    const vector<string>& spellings,
                    bool all_prefixes,
                    bool predictive,
                    std::string_view after = {},
                    size_t limit = 0)
      : cursor_(db.Query("")),
        tick_(tick == std::numeric_limits<TickCount>::max() ? tick : tick + 1),
        automatic_(automatic),
        spellings_(spellings),
        all_prefixes_(all_prefixes),
        predictive_(predictive),
        after_(after),
        limit_(limit) {
    if (cursor_ && !cursor_->exhausted())
      Visit(0);
  }

  UserDictEntryCollector entries;
  size_t exact_words = 0;
  string last_completion;

 private:
  bool Visit(size_t pos) {
    for (char letter : spellings_[pos]) {
      prefix_ += letter;
      if (cursor_->Jump(prefix_) && cursor_->GetNextRecord(&key_, &value_) &&
          HasPrefix()) {
        const size_t end = pos + 1;
        const bool full = end == spellings_.size();
        if ((all_prefixes_ || full) && Collect(end, full))
          return true;
        if (!full && Visit(end))
          return true;
      }
      prefix_.pop_back();
    }
    return false;
  }

  bool HasPrefix() const {
    return key_.compare(0, prefix_.size(), prefix_) == 0;
  }

  bool Collect(size_t end, bool full) {
    do {
      const bool exact = key_.compare(end, 2, " \t") == 0;
      if (!exact && (!full || !predictive_))
        break;
      if (exact ? !predictive_ || after_.empty() : key_ > after_) {
        string code;
        auto entry = UserDictionary::CreateDictEntry(key_, value_, tick_, 1.0,
                                                     end, &code, automatic_);
        if (entry) {
          entry->custom_code = code;
          if (exact) {
            if (full)
              ++exact_words;
          } else {
            boost::trim_right(code);
            if (code.size() <= end)
              continue;
            entry->remaining_code_length = code.size() - end;
            entry->comment = "~" + code.substr(end);
            last_completion = key_;
            ++completions_;
          }
          entries[end].Add(std::move(entry));
          if (limit_ && completions_ == limit_)
            return true;
        }
      }
    } while (cursor_->GetNextRecord(&key_, &value_) && HasPrefix());
    return false;
  }

  an<DbAccessor> cursor_;
  TickCount tick_;
  bool automatic_;
  const vector<string>& spellings_;
  bool all_prefixes_;
  bool predictive_;
  std::string_view after_;
  size_t limit_;
  size_t completions_ = 0;
  string prefix_;
  string key_;
  string value_;
};

}  // namespace

size_t UserDictionary::LookupWords(UserDictEntryIterator* result,
                                   const string& input,
                                   bool predictive,
                                   size_t limit,
                                   string* resume_key) {
  constexpr char kEnd[] = "\xff";
  if (!result || !loaded()) {
    if (resume_key)
      *resume_key = kEnd;
    return 0;
  }
  if (resume_key && *resume_key == kEnd)
    return 0;
  if (const auto spellings =
          CompactWordSpellings(table_.get(), prism_.get(), input);
      !spellings.empty()) {
    CompactWordSearch search(
        *db_, tick(), automatic_learning_enabled(), spellings, false,
        predictive,
        resume_key ? std::string_view(*resume_key) : std::string_view{}, limit);
    auto& entries = search.entries[input.size()].entries();
    const auto start = result->cache_size();
    if (search.exact_words && search.exact_words < entries.size()) {
      std::stable_partition(
          entries.begin(), entries.end(),
          [](const auto& entry) { return !entry->remaining_code_length; });
    }
    for (auto& entry : entries)
      result->Add(std::move(entry));
    if (search.exact_words)
      result->SortRange(start, search.exact_words);
    if (resume_key) {
      // A following predictive page can start at the first completion.
      *resume_key = !predictive                       ? " "
                    : !search.last_completion.empty() ? search.last_completion
                                                      : kEnd;
    }
    return entries.size();
  }
  const TickCount current_tick = tick();
  TickCount present_tick = current_tick == std::numeric_limits<TickCount>::max()
                               ? current_tick
                               : current_tick + 1;
  size_t len = input.length();
  size_t start = result->cache_size();
  size_t count = 0;
  size_t exact_match_count = 0;
  string key;
  string value;
  string full_code;
  auto accessor = db_->Query(input);
  if (!accessor || accessor->exhausted()) {
    if (resume_key)
      *resume_key = kEnd;
    return 0;
  }
  if (resume_key && !resume_key->empty()) {
    if (!accessor->Jump(*resume_key) ||
        !accessor->GetNextRecord(&key, &value)) {
      *resume_key = kEnd;
      return 0;
    }
    DLOG(INFO) << "resume lookup after: " << key;
  }
  string last_key(key);
  while (accessor->GetNextRecord(&key, &value)) {
    DLOG(INFO) << "key : " << key << ", value: " << value;
    bool is_exact_match = (len < key.length() && key[len] == ' ');
    if (!is_exact_match && !predictive) {
      key = last_key;
      break;
    }
    last_key = key;
    auto e = CreateDictEntry(key, value, present_tick, 1.0, len, &full_code,
                             automatic_learning_enabled());
    if (!e)
      continue;
    e->custom_code = full_code;
    boost::trim_right(full_code);  // remove trailing space a user dict key has
    if (full_code.length() > len) {
      e->comment = "~" + full_code.substr(len);
      e->remaining_code_length = full_code.length() - len;
    }
    result->Add(std::move(e));
    ++count;
    if (is_exact_match)
      ++exact_match_count;
    else if (limit && count >= limit)
      break;
  }
  if (exact_match_count > 0) {
    result->SortRange(start, exact_match_count);
  }
  if (resume_key) {
    *resume_key = key;
    DLOG(INFO) << "resume key reset to: " << *resume_key;
  }
  return count;
}

bool UserDictionary::Contains(const DictEntry& entry) {
  string code;
  if (!loaded() || !GetEntryCode(entry, &code))
    return false;
  const string expected = code + '\t' + entry.text;
  auto accessor = db_->Query(expected);
  string key;
  string value;
  // Use the same committed view and visibility rules as candidate lookup.
  return accessor && accessor->GetNextRecord(&key, &value) && key == expected &&
         CreateDictEntry(key, value, tick(), 0.0, 0.0, nullptr,
                         automatic_learning_enabled());
}

UserDictEntryCollector UserDictionary::LookupWordPrefixes(
    std::string_view input) {
  UserDictEntryCollector result;
  if (!loaded() || input.empty())
    return result;
  if (const auto spellings =
          CompactWordSpellings(table_.get(), prism_.get(), input);
      !spellings.empty()) {
    CompactWordSearch search(*db_, tick(), automatic_learning_enabled(),
                             spellings, true, false);
    for (auto& [length, entries] : search.entries)
      entries.SortAll();
    return std::move(search.entries);
  }
  auto cursor = db_->Query(string(input.substr(0, 1)));
  if (!cursor || cursor->exhausted())
    return result;
  const auto current_tick = tick();
  const auto present_tick =
      current_tick == std::numeric_limits<TickCount>::max() ? current_tick
                                                            : current_tick + 1;
  string prefix;
  string key;
  string value;
  string full_code;
  for (size_t length = 1; length <= input.size();) {
    // The space and tab terminate the code. Skip the unrelated spellings
    // in the same first-letter range instead of enumerating completions.
    prefix.assign(input.substr(0, length));
    prefix += " \t";
    if (!cursor->Jump(prefix) || !cursor->GetNextRecord(&key, &value))
      break;
    while (key.compare(0, prefix.size(), prefix) == 0) {
      if (auto entry =
              CreateDictEntry(key, value, present_tick, 1.0, length, &full_code,
                              automatic_learning_enabled())) {
        entry->custom_code = full_code;
        result[length].Add(std::move(entry));
      }
      if (!cursor->GetNextRecord(&key, &value)) {
        key.clear();
        break;
      }
    }
    if (key.empty())
      break;
    const auto next_code = std::string_view(key).substr(0, key.find(" \t"));
    const auto [wanted, found] = std::mismatch(
        input.begin(), input.end(), next_code.begin(), next_code.end());
    const size_t common = wanted - input.begin();
    if (found == next_code.end()) {
      length = std::max(length + 1, common);
    } else if (wanted == input.end() || *wanted < *found) {
      break;  // Every remaining prefix sorts before this entry.
    } else {
      length = std::max(length + 1, common + 1);
    }
  }
  for (auto& [length, entries] : result)
    entries.SortAll();
  return result;
}

bool UserDictionary::UpdateEntry(const DictEntry& entry, int commits) {
  return UpdateEntry(entry, commits, "");
}

bool UserDictionary::UpdateEntry(const DictEntry& entry,
                                 int commits,
                                 const string& new_entry_prefix) {
  if (!loaded() || readonly() || !write_owner_)
    return false;
  // 自动学习和自动删除只修改自动权重字段。
  if (user_dict_mode_ != "auto")
    return commits >= 0;
  if (auto db = As<Transactional>(db_); db && !HasPendingTransaction()) {
    if (db->in_transaction())
      return false;
    if (commits > 0) {
      // Standalone learning uses the same batch as session learning.
      if (!NewTransaction())
        return false;
      if (!WriteEntry(entry, commits, new_entry_prefix)) {
        AbortPendingTransaction();
        return false;
      }
      return CommitPendingTransaction();
    }
  }
  return WriteEntry(entry, commits, new_entry_prefix);
}

bool UserDictionary::RecordPhrase(const DictEntry& entry, bool learn) {
  if (!loaded() || readonly() || !write_owner_)
    return false;
  if (learn)
    return HasPendingTransaction() && WriteEntry(entry, 1, "");
  const auto* transaction = dynamic_cast<const Transactional*>(db_.get());
  return (!transaction || !transaction->in_transaction()) &&
         WriteEntry(entry, 1, "", false);
}

bool UserDictionary::WriteEntry(const DictEntry& entry,
                                int commits,
                                const string& new_entry_prefix,
                                bool learn) {
  string code_str;
  if (!GetEntryCode(entry, &code_str))
    return false;
  string key(code_str + '\t' + entry.text);
  string raw;
  UserDbState state;
  bool exists = db_->Fetch(key, &raw);
  if (exists && !state.Unpack(raw)) {
    return false;
  }
  if (!exists && !new_entry_prefix.empty())
    key.insert(0, new_entry_prefix);
  if (!learn) {
    if (state.commits > 0)
      return true;
    if (state.commits <= -INT_MAX)
      return false;
    // A re-created word must supersede its previous deletion mark on sync.
    state.commits = 1 - state.commits;
    return db_->Update(key, state.Pack());
  }
  // Only an explicit selection advances the learning clock.
  const bool advances_tick = commits > 0;
  const bool pending = HasPendingTransaction();
  if (advances_tick && !pending && !RefreshTick())
    return false;
  const TickCount previous_tick = pending || advances_tick ? tick_ : tick();
  if (advances_tick && previous_tick == std::numeric_limits<TickCount>::max())
    return false;
  const TickCount present_tick = previous_tick + (advances_tick ? 1 : 0);
  state.last_tick = (std::min)(state.last_tick, present_tick);
  const bool updated = commits < 0 ? state.MarkDeleted(present_tick)
                                   : state.Learn(commits, present_tick);
  if (!updated)
    return false;

  const string value = state.Pack();
  if (!advances_tick)
    return db_->Update(key, value);
  if (!db_->MetaUpdate("/tick", std::to_string(present_tick)))
    return false;
  if (!db_->Update(key, value)) {
    // Keep the previous clock when this write is rejected inside a batch.
    if (!db_->MetaUpdate("/tick", std::to_string(previous_tick))) {
      LOG(ERROR) << "failed to restore UserDB learning clock: " << name_;
      if (pending)
        AbortPendingTransaction();
    }
    return false;
  }
  tick_ = present_tick;
  if (!pending)
    shared_tick_->store(tick_, std::memory_order_relaxed);
  return true;
}

bool UserDictionary::GetEntryCode(const DictEntry& entry, string* code) {
  if (!code || !loaded())
    return false;
  *code = entry.custom_code;
  if (code->empty()) {
    if (!TranslateCodeToString(entry.code, code))
      return false;
    if (table_ && table_->uses_english_codes())
      code->erase(std::remove(code->begin(), code->end(), ' '), code->end());
  }
  if (code->empty())
    return false;
  if (code->back() != ' ')
    code->push_back(' ');
  return true;
}

bool UserDictionary::GetUserState(const DictEntry& entry, UserDbState* state) {
  if (!state || !loaded())
    return false;
  string code;
  if (!GetEntryCode(entry, &code))
    return false;
  string raw;
  const bool found = db_->Fetch(code + '\t' + entry.text, &raw);
  const bool parsed = found && state->Unpack(raw);
  return parsed;
}

bool UserDictionary::SetManualPosition(const DictEntry& entry, int position) {
  if (!loaded() || readonly() || !write_owner_ || position < 0)
    return false;
  string code;
  if (!GetEntryCode(entry, &code))
    return false;
  return user_manual_order::SetManual(db_.get(), code, entry.text, position);
}

bool UserDictionary::ResetAutoLearning(const DictEntry& entry) {
  if (!loaded() || readonly() || !write_owner_)
    return false;
  string code;
  if (!GetEntryCode(entry, &code))
    return false;
  return user_manual_order::ResetAuto(db_.get(), code, entry.text);
}

bool UserDictionary::ResetManualPosition(const DictEntry& entry) {
  if (!loaded() || readonly() || !write_owner_)
    return false;
  string code;
  if (!GetEntryCode(entry, &code))
    return false;
  return user_manual_order::ResetManual(db_.get(), code, entry.text);
}

bool UserDictionary::MoveManualOneStep(const DictEntry& selected,
                                       const DictEntry& neighbor,
                                       int source_position,
                                       int direction,
                                       bool neighbor_visible) {
  if (!loaded() || readonly() || !write_owner_)
    return false;
  string code;
  if (!GetEntryCode(selected, &code))
    return false;
  // 邻词仅供固定位置冲突时使用，不能因为它不属于当前 UserDB 而阻止移动。
  string adjacent_code;
  if (!neighbor.text.empty())
    GetEntryCode(neighbor, &adjacent_code);
  return user_manual_order::MoveAdjacent(
      db_.get(), code, selected.text, adjacent_code, neighbor.text,
      source_position, direction, neighbor_visible);
}

bool UserDictionary::RefreshTick() {
  string raw_tick;
  if (!db_->MetaFetch("/tick", &raw_tick))
    return false;
  TickCount persisted;
  const char* end = raw_tick.data() + raw_tick.size();
  const auto parsed = std::from_chars(raw_tick.data(), end, persisted);
  if (parsed.ec != std::errc() || parsed.ptr != end)
    return false;
  tick_ = (std::max)(persisted, tick());
  return true;
}

bool UserDictionary::UpdateTickCount(TickCount increment) {
  if (!loaded() || readonly() || !write_owner_)
    return false;
  const bool pending = HasPendingTransaction();
  if (!pending) {
    if (auto db = As<Transactional>(db_); db && db->in_transaction())
      return false;
    if (!RefreshTick())
      return false;
  }
  if (increment > std::numeric_limits<TickCount>::max() - tick_)
    return false;
  const TickCount next = tick_ + increment;
  if (!db_->MetaUpdate("/tick", std::to_string(next)))
    return false;
  tick_ = next;
  if (!pending)
    shared_tick_->store(tick_, std::memory_order_relaxed);
  return true;
}

bool UserDictionary::NewTransaction() {
  if (!loaded() || readonly() || !write_owner_)
    return false;
  auto db = As<Transactional>(db_);
  if (!db)
    return false;
  if (HasPendingTransaction())
    return true;
  transaction_id_.reset();
  if (db->in_transaction() || !RefreshTick() || !db->BeginTransaction())
    return false;
  transaction_id_ = db->transaction_id();
  transaction_time_ = time(nullptr);
  return true;
}

bool UserDictionary::RevertRecentTransaction() {
  if (!HasPendingTransaction() ||
      time(nullptr) - transaction_time_ > 3 /*seconds*/)
    return false;
  return AbortPendingTransaction();
}

bool UserDictionary::CommitPendingTransaction() {
  if (!HasPendingTransaction() || readonly() || !write_owner_)
    return false;
  auto db = As<Transactional>(db_);
  if (!db->CommitTransaction()) {
    AbortPendingTransaction();
    return false;
  }
  transaction_id_.reset();
  shared_tick_->store(tick_, std::memory_order_relaxed);
  return true;
}

bool UserDictionary::AbortPendingTransaction() {
  if (!loaded() || !transaction_id_)
    return false;
  auto db = As<Transactional>(db_);
  if (!db)
    return false;
  if (HasPendingTransaction() && !db->AbortTransaction())
    return false;
  transaction_id_.reset();
  tick_ = tick();
  return !db->in_transaction();
}

bool UserDictionary::TranslateCodeToString(const Code& code, string* result) {
  if (!prism_ || !result)
    return false;
  result->clear();
  for (const SyllableId& syllable_id : code) {
    auto [found, inserted] = rev_syllabary_.try_emplace(syllable_id);
    if (inserted) {
      found->second = prism_->GetSyllableById(syllable_id);
    }
    const string& spelling = found->second;
    if (spelling.empty()) {
      LOG(ERROR) << "Error translating syllable_id '" << syllable_id << "'.";
      result->clear();
      return false;
    }
    *result += spelling;
    *result += ' ';
  }
  return true;
}

an<DictEntry> UserDictionary::CreateDictEntry(const string& key,
                                              const string& value,
                                              TickCount present_tick,
                                              double credibility,
                                              double quality_len,
                                              string* full_code) {
  return CreateDictEntry(key, value, present_tick, credibility, quality_len,
                         full_code, true);
}

an<DictEntry> UserDictionary::CreateDictEntry(const string& key,
                                              const string& value,
                                              TickCount present_tick,
                                              double credibility,
                                              double quality_len,
                                              string* full_code,
                                              bool use_automatic) {
  an<DictEntry> e;
  size_t separator_pos = key.find('\t');
  if (separator_pos == string::npos)
    return e;
  UserDbState v;
  if (!v.Unpack(value))
    return e;
  const bool pinned = v.has_manual_position();
  // 自动删除词仅在有效手排时显示；清除手排后重新隐藏。
  if (!pinned && !(use_automatic ? v.has_learning() : v.commits > 0))
    return e;
  e = New<DictEntry>();
  e->text = key.substr(separator_pos + 1);
  e->commit_count = use_automatic && v.commits > 0 ? v.commits : 0;
  e->manual_position = pinned ? v.position : 0;
  e->manual_version = v.manual_stamp;
  // A manually created word has no measured frequency. Explicit pins are
  // positioned by the ranker when the competing entries are known.
  e->weight = (use_automatic ? v.Score(present_tick) : DictEntry::kUnitWeight) +
              credibility;
  e->quality_len = quality_len;
  if (full_code) {
    *full_code = key.substr(0, separator_pos);
  }
  DLOG(INFO) << "text = '" << e->text << "', code_len = " << e->code.size()
             << ", weight = " << e->weight
             << ", quality_len = " << e->quality_len
             << ", commit_count = " << e->commit_count
             << ", present_tick = " << present_tick;
  return e;
}

// UserDictionaryComponent members

UserDictionaryComponent::UserDictionaryComponent() = default;

UserDictionary* UserDictionaryComponent::Create(const string& dict_name,
                                                const string& db_class) {
  auto db = db_pool_[dict_name].lock();
  if (!db) {
    auto* component = Db::Require(db_class);
    if (!component) {
      LOG(ERROR) << "undefined db class '" << db_class << "'.";
      return nullptr;
    }
    db.reset(component->Create(dict_name));
    db_pool_[dict_name] = db;
  }
  auto shared_tick = tick_pool_[dict_name].lock();
  if (!shared_tick) {
    shared_tick = std::make_shared<std::atomic<TickCount>>(0);
    tick_pool_[dict_name] = shared_tick;
  }
  return new UserDictionary(dict_name, db, std::move(shared_tick));
}

bool UserDictionaryComponent::ResolveConfig(Config* config,
                                            const string& name_space,
                                            UserDictionaryConfig* result,
                                            const Context* context,
                                            bool include_inactive) {
  if (!config || !result)
    return false;
  UserDictionaryConfig resolved;
  const string mode_path = name_space + "/user_dict_mode";
  config->GetRawString(mode_path, &resolved.mode);
  string group;
  if (ParseSettingReference(resolved.mode, &group)) {
    SettingGroupConfig fallback;
    const auto* setting = SettingGroupConfig::Find(
        config, group, context ? &context->setting_groups() : nullptr,
        &fallback);
    if (!setting || setting->mode != SettingGroupConfig::kSingle ||
        !setting->resource_type.empty())
      return false;
    for (const auto& choice : setting->PossibleValues())
      if (choice.value != "auto" && choice.value != "manual" &&
          choice.value != "off")
        return false;
    if (config->has_runtime_settings()) {
      if (!config->GetString(mode_path, &resolved.mode))
        return false;
    } else {
      if (context) {
        const auto& selected = context->setting_values(group);
        if (selected.size() != 1)
          return false;
        resolved.mode = selected.front();
      } else {
        resolved.mode = setting->output_default;
      }
    }
    // Synchronization collects schema-declared databases, including ones
    // which can be enabled through a runtime variable.
    if (include_inactive && !setting->fixed && resolved.mode == "off") {
      for (const auto& choice : setting->PossibleValues()) {
        if (choice.value != "off") {
          resolved.mode = choice.value;
          break;
        }
      }
    }
  }
  if (resolved.mode == "off")
    return false;
  if (resolved.mode != "auto" && resolved.mode != "manual") {
    LOG(ERROR) << "invalid user_dict_mode for UserDB translator namespace="
               << name_space << " mode=" << resolved.mode;
    return false;
  }
  if (!config->GetString(name_space + "/user_dict", &resolved.name)) {
    string dictionary;
    if (!config->GetString(name_space + "/dictionary", &dictionary)) {
      LOG(ERROR) << name_space << "/dictionary not specified in schema.";
      return false;
    }
    if (!ResolveResourceReference(config, "dictionary", &dictionary))
      return false;
    resolved.name = Language::get_language_component(dictionary);
  }
  config->GetString(name_space + "/db_class", &resolved.db_class);
  *result = std::move(resolved);
  return true;
}

UserDictionary* UserDictionaryComponent::Create(const Ticket& ticket) {
  UserDictionaryConfig config;
  if (!ticket.schema ||
      !ResolveConfig(ticket.schema->config(), ticket.name_space, &config,
                     ticket.engine ? ticket.engine->context() : nullptr))
    return nullptr;
  auto* user_dict = Create(config.name, config.db_class);
  if (user_dict)
    user_dict->SetUserDictMode(config.mode);
  return user_dict;
}

}  // namespace rime
