//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-01 GONG Chen <chen.sst@gmail.com>
//

#ifndef RIME_TABLE_H_
#define RIME_TABLE_H_

#include <array>
#include <cstring>
#include <functional>
#include <rime/common.h>
#include <rime/dict/compact_entries.h>
#include <rime/dict/mapped_file.h>
#include <rime/dict/vocabulary.h>
#include <rime/dict/string_table.h>

#define RIME_TABLE_UNION(U, V, A, a, B, b)                           \
  struct U {                                                         \
    V value;                                                         \
    const A& a() const { return *reinterpret_cast<const A*>(this); } \
    const B& b() const { return *reinterpret_cast<const B*>(this); } \
    A& a() { return *reinterpret_cast<A*>(this); }                   \
    B& b() { return *reinterpret_cast<B*>(this); }                   \
  }

namespace rime {

namespace table {

// union StringType {
//   String str;
//   StringId str_id;
// };
RIME_TABLE_UNION(StringType, int32_t, String, str, StringId, str_id);

using Syllabary = Array<StringType>;

using Code = List<SyllableId>;

using Weight = float;

struct Entry {
  StringType text;
  Weight weight;
};

struct LongEntry {
  Code extra_code;
  Entry entry;
};

struct PhraseIndex;

struct HeadIndexNode {
  List<Entry> entries;
  OffsetPtr<PhraseIndex> next_level;
};

using HeadIndex = Array<HeadIndexNode>;

struct TrunkIndexNode {
  SyllableId key;
  List<Entry> entries;
  OffsetPtr<PhraseIndex> next_level;
};

using TrunkIndex = Array<TrunkIndexNode>;

using TailIndex = Array<LongEntry>;

// union PhraseIndex {
//   TrunkIndex trunk;
//   TailIndex tail;
// };
RIME_TABLE_UNION(PhraseIndex, Array<char>, TrunkIndex, trunk, TailIndex, tail);

using Index = HeadIndex;

struct Metadata {
  static const int kFormatMaxLength = 32;
  char format[kFormatMaxLength];
  uint32_t dict_file_checksum;
  uint32_t num_syllables;
  uint32_t num_entries;
  OffsetPtr<Syllabary> syllabary;
  OffsetPtr<Index> index;
  // v2
  uint32_t code_type;
  int32_t reserved_2;
  OffsetPtr<char> string_table;
  uint32_t string_table_size;
};

}  // namespace table

struct AuxiliaryPath;

struct SyllableIdMap {
  vector<SyllableId> to_local;
  vector<SyllableId> to_global;
  SyllableId Local(SyllableId id) const {
    return to_local.empty()
               ? id
               : (id >= 0 && static_cast<size_t>(id) < to_local.size()
                      ? to_local[id]
                      : -1);
  }
  SyllableId Global(SyllableId id) const {
    return to_global.empty()
               ? id
               : (id >= 0 && static_cast<size_t>(id) < to_global.size()
                      ? to_global[id]
                      : -1);
  }
};

class TableAccessor {
 public:
  TableAccessor() = default;
  TableAccessor(const Code& index_code,
                const List<table::Entry>* entries,
                double credibility = 0.0,
                double quality_len = 0.0,
                bool abbreviated_auxiliary = false);
  TableAccessor(const Code& index_code,
                const Array<table::Entry>* entries,
                double credibility = 0.0,
                double quality_len = 0.0,
                bool abbreviated_auxiliary = false);
  TableAccessor(const Code& index_code,
                const table::TailIndex* code_map,
                double credibility = 0.0,
                double quality_len = 0.0,
                bool abbreviated_auxiliary = false);

  RIME_DLL bool Next();

  RIME_DLL bool exhausted() const;
  RIME_DLL size_t remaining() const;
  RIME_DLL const table::Entry* entry() const;
  RIME_DLL const table::Code* extra_code() const;
  const Code& index_code() const { return index_code_; }
  Code code() const;
  void set_code_map(const SyllableIdMap* map) { code_map_ = map; }
  const SyllableIdMap* code_map() const { return code_map_; }
  double credibility() const { return credibility_; }
  double quality_len() const { return quality_len_; }
  bool abbreviated_auxiliary() const { return abbreviated_auxiliary_; }
  const std::shared_ptr<const AuxiliaryPath>& auxiliary_path() const {
    return auxiliary_path_;
  }
  void set_auxiliary_path(std::shared_ptr<const AuxiliaryPath> path) {
    auxiliary_path_ = std::move(path);
  }

 private:
  friend class TableQuery;

  Code index_code_;
  const SyllableIdMap* code_map_ = nullptr;
  const table::Entry* entries_ = nullptr;
  const table::LongEntry* long_entries_ = nullptr;
  size_t size_ = 0;
  size_t cursor_ = 0;
  double credibility_ = 0.0;
  double quality_len_ = 0.0;
  bool abbreviated_auxiliary_ = false;
  std::shared_ptr<const AuxiliaryPath> auxiliary_path_;
};

using TableQueryResult = map<int, vector<TableAccessor>>;

struct TablePrefixMatch {
  TableAccessor entries;
  size_t matched_code_size;
};

struct SyllableGraph;

class TableQuery {
 public:
  TableQuery(table::Index* index, const SyllableIdMap* code_map = nullptr)
      : code_map_(code_map), lv1_index_(index) {
    Reset();
  }

  TableAccessor Access(SyllableId syllable_id,
                       double credibility = 0.0,
                       double quality_len = 0.0,
                       bool abbreviated_auxiliary = false) const;

  // down to next level
  bool Advance(SyllableId syllable_id,
               double credibility = 0.0,
               double quality_len = 0.0,
               size_t last_pos = 0,
               bool abbreviated_auxiliary = false);

  // up one level
  bool Backdate();

  // back to root
  void Reset();

  size_t level() const { return level_; }

  double credibility_sum() const {
    return level_ ? credibility_[level_ - 1] : 0;
  }
  double quality_len_sum() const {
    return level_ ? quality_len_[level_ - 1] : 0;
  }
  bool abbreviated_auxiliary() const {
    return level_ && abbreviated_auxiliary_[level_ - 1];
  }
  size_t last_pos() const { return level_ ? last_pos_[level_ - 1] : 0; }

 private:
  friend class Table;

  bool Walk(SyllableId syllable_id);
  void Push(SyllableId syllable_id,
            double credibility,
            double quality_len,
            size_t last_pos,
            bool abbreviated_auxiliary);
  template <class Entries>
  TableAccessor MakeAccessor(SyllableId next,
                             const Entries* entries,
                             double credibility,
                             double quality_len,
                             bool abbreviated_auxiliary) const;

  size_t level_ = 0;
  std::array<SyllableId, Code::kIndexCodeMaxLength> index_code_{};
  std::array<double, Code::kIndexCodeMaxLength> credibility_{};
  std::array<double, Code::kIndexCodeMaxLength> quality_len_{};
  std::array<size_t, Code::kIndexCodeMaxLength> last_pos_{};
  std::array<bool, Code::kIndexCodeMaxLength> abbreviated_auxiliary_{};

  const SyllableIdMap* code_map_ = nullptr;
  table::HeadIndex* lv1_index_ = nullptr;
  table::TrunkIndex* lv2_index_ = nullptr;
  table::TrunkIndex* lv3_index_ = nullptr;
  table::TailIndex* lv4_index_ = nullptr;
};

class Table : public MappedFile {
 public:
  RIME_DLL Table(const path& file_path);
  RIME_DLL ~Table() override;

  RIME_DLL bool Load();
  RIME_DLL bool Save();
  RIME_DLL bool Build(const Syllabary& syllabary,
                      Vocabulary& vocabulary,
                      size_t num_entries,
                      uint32_t dict_file_checksum = 0,
                      bool release_vocabulary = false,
                      const std::function<bool()>& on_vocabulary_indexed = {});
  RIME_DLL bool Build(const Syllabary& syllabary,
                      const CompactDictEntryList& entries,
                      size_t num_entries,
                      uint32_t dict_file_checksum = 0);

  // Takes ownership so entry storage can be released before trie construction.
  RIME_DLL bool Build(const Syllabary& syllabary,
                      CompactVocabulary&& entries,
                      size_t num_entries,
                      uint32_t dict_file_checksum = 0);

  bool GetSyllabary(Syllabary* syllabary);
  RIME_DLL string GetSyllableById(int syllable_id);
  RIME_DLL TableAccessor QueryWords(int syllable_id,
                                    const SyllableIdMap* code_map = nullptr);
  RIME_DLL TableAccessor QueryPhrases(const Code& code,
                                      const SyllableIdMap* code_map = nullptr);
  RIME_DLL bool Query(const SyllableGraph& syll_graph,
                      size_t start_pos,
                      TableQueryResult* result,
                      const SyllableIdMap* code_map = nullptr);
  bool Query(const SyllableGraph& syll_graph,
             size_t start_pos,
             TableQueryResult* result,
             const SyllableIdMap* code_map,
             size_t* last_dependency);
  bool Query(const SyllableGraph& syll_graph,
             size_t start_pos,
             TableQueryResult* result,
             const SyllableIdMap* code_map,
             size_t* last_dependency,
             size_t required_end,
             vector<TablePrefixMatch>* completions = nullptr);
  // Raw queries expose the entire tail bucket. Dictionary lookups can
  // discard a bucket when no entry can continue on the input graph.
  enum class TailMode { kAll, kMatchInput };
  bool Query(const SyllableGraph& syll_graph,
             size_t start_pos,
             TableQueryResult* result,
             const SyllableIdMap* code_map,
             TailMode tail_mode,
             size_t* last_dependency,
             size_t required_end = 0,
             vector<TablePrefixMatch>* completions = nullptr);
  RIME_DLL string GetEntryText(const table::Entry& entry);
  // Entry text IDs are local to this table.
  StringId FindTextId(std::string_view text) const {
    return string_table_ ? string_table_->LookupView(text) : kInvalidStringId;
  }

  uint32_t dict_file_checksum() const;
  bool uses_english_codes() const;
  void set_uses_english_codes(bool value);
  table::Metadata* metadata() const { return metadata_; }
  bool IsStringTableAligned() const {
    return !metadata_ || StringTable::IsAligned(metadata_->string_table.get());
  }

 private:
  void AddPrefixCompletions(const TableQuery& query,
                            size_t matched_prefix,
                            vector<TablePrefixMatch>* result) const;
  // Common file/metadata/syllabary setup shared by the Build() overloads.
  bool BeginBuild(const Syllabary& syllabary,
                  size_t num_entries,
                  uint32_t dict_file_checksum);
  bool FinishBuild();
  table::Index* BuildIndex(const CompactVocabulary& entries,
                           size_t num_syllables);
  table::HeadIndex* BuildHeadIndex(const CompactVocabulary& entries,
                                   size_t num_syllables);
  table::TrunkIndex* BuildTrunkIndex(const CompactVocabulary& entries,
                                     size_t begin,
                                     size_t end,
                                     size_t depth);
  table::TailIndex* BuildTailIndex(const CompactVocabulary& entries,
                                   size_t begin,
                                   size_t end);
  bool BuildEntryList(const CompactVocabulary& src,
                      size_t begin,
                      size_t end,
                      List<table::Entry>* dest);
  bool BuildEntry(const CompactVocabulary& src,
                  const CompactEntry& entry,
                  table::Entry* dest);

  string GetString(const table::StringType& x);
  bool AddString(const string& src, table::StringType* dest, double weight);
  bool AddString(std::string_view src, table::StringType* dest, double weight);
  bool OnBuildStart();
  bool OnBuildFinish();
  bool OnLoad();

 protected:
  table::Metadata* metadata_ = nullptr;
  table::Syllabary* syllabary_ = nullptr;
  table::Index* index_ = nullptr;

  the<StringTable> string_table_;
  the<StringTableBuilder> string_table_builder_;
};

}  // namespace rime

#endif  // RIME_TABLE_H_
