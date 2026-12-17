//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-02 GONG Chen <chen.sst@gmail.com>
//
#include <cfloat>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <memory>
#include <queue>
#include <utility>
#include <rime/common.h>
#include <rime/algo/syllabifier.h>
#include <rime/dict/table.h>

namespace rime {

const char kTableFormatLatest[] = "Rime::Table/4.0";
const int kTableFormatLowestCompatible = 4.0;

const char kTableFormatPrefix[] = "Rime::Table/";
const size_t kTableFormatPrefixLen = sizeof(kTableFormatPrefix) - 1;

TableAccessor::TableAccessor(const Code& index_code,
                             const List<table::Entry>* list,
                             double credibility,
                             double quality_len,
                             bool abbreviated_auxiliary)
    : index_code_(index_code),
      entries_(list->at.get()),
      size_(list->size),
      credibility_(credibility),
      quality_len_(quality_len),
      abbreviated_auxiliary_(abbreviated_auxiliary) {}

TableAccessor::TableAccessor(const Code& index_code,
                             const Array<table::Entry>* array,
                             double credibility,
                             double quality_len,
                             bool abbreviated_auxiliary)
    : index_code_(index_code),
      entries_(array->at),
      size_(array->size),
      credibility_(credibility),
      quality_len_(quality_len),
      abbreviated_auxiliary_(abbreviated_auxiliary) {}

TableAccessor::TableAccessor(const Code& index_code,
                             const table::TailIndex* code_map,
                             double credibility,
                             double quality_len,
                             bool abbreviated_auxiliary)
    : index_code_(index_code),
      long_entries_(code_map->at),
      size_(code_map->size),
      credibility_(credibility),
      quality_len_(quality_len),
      abbreviated_auxiliary_(abbreviated_auxiliary) {}

bool TableAccessor::exhausted() const {
  if (entries_ || long_entries_) {
    return !(size_ - cursor_);
  }
  return true;
}

size_t TableAccessor::remaining() const {
  if (entries_ || long_entries_) {
    return size_ - cursor_;
  }
  return 0;
}

const table::Entry* TableAccessor::entry() const {
  if (exhausted())
    return nullptr;
  if (entries_)
    return &entries_[cursor_];
  else
    return &long_entries_[cursor_].entry;
}

const table::Code* TableAccessor::extra_code() const {
  if (!long_entries_ || cursor_ >= size_)
    return nullptr;
  return &long_entries_[cursor_].extra_code;
}

Code TableAccessor::code() const {
  const auto* extra = extra_code();
  if (!extra) {
    return index_code();
  }
  Code code(index_code());
  for (int syllable : *extra) {
    code.push_back(code_map_ ? code_map_->Global(syllable) : syllable);
  }
  return code;
}

bool TableAccessor::Next() {
  if (exhausted())
    return false;
  ++cursor_;
  return !exhausted();
}

bool TableQuery::Advance(SyllableId syllable_id,
                         double credibility,
                         double quality_len,
                         size_t last_pos,
                         bool abbreviated_auxiliary) {
  if (!Walk(syllable_id)) {
    return false;
  }
  Push(syllable_id, credibility, quality_len, last_pos, abbreviated_auxiliary);
  return true;
}

void TableQuery::Push(SyllableId syllable_id,
                      double credibility,
                      double quality_len,
                      size_t last_pos,
                      bool abbreviated_auxiliary) {
  index_code_[level_] = syllable_id;
  credibility_[level_] = credibility_sum() + credibility;
  quality_len_[level_] = quality_len_sum() + quality_len;
  last_pos_[level_] = last_pos;
  abbreviated_auxiliary_[level_] =
      this->abbreviated_auxiliary() || abbreviated_auxiliary;
  ++level_;
}

bool TableQuery::Backdate() {
  if (level_ == 0)
    return false;
  --level_;
  return true;
}

void TableQuery::Reset() {
  level_ = 0;
}

template <class Entries>
TableAccessor TableQuery::MakeAccessor(SyllableId next,
                                       const Entries* entries,
                                       double credibility,
                                       double quality_len,
                                       bool abbreviated_auxiliary) const {
  TableAccessor result({}, entries, credibility_sum() + credibility,
                       quality_len_sum() + quality_len,
                       this->abbreviated_auxiliary() || abbreviated_auxiliary);
  result.set_code_map(code_map_);
  // Construct the owned code once, while the query still uses its inline stack.
  Code& code = result.index_code_;
  code.reserve(level_ + (next >= 0));
  code.insert(code.end(), index_code_.begin(), index_code_.begin() + level_);
  if (next >= 0)
    code.push_back(next);
  return result;
}

static table::TrunkIndexNode* find_node(table::TrunkIndexNode* first,
                                        table::TrunkIndexNode* last,
                                        SyllableId key) {
  if (key < 0)  // This table has no mapping for the incoming syllable.
    return last;
  auto* it = std::lower_bound(first, last, key, [](const auto& node, auto id) {
    return node.key < id;
  });
  return it != last && it->key == key ? it : last;
}

bool TableQuery::Walk(SyllableId syllable_id) {
  if (code_map_)
    syllable_id = code_map_->Local(syllable_id);
  if (level_ == 0) {
    if (!lv1_index_ || syllable_id < 0 ||
        syllable_id >= static_cast<SyllableId>(lv1_index_->size))
      return false;
    auto* node = &lv1_index_->at[syllable_id];
    if (!node->next_level)
      return false;
    lv2_index_ = &node->next_level->trunk();
  } else if (level_ == 1) {
    if (!lv2_index_)
      return false;
    auto* node = find_node(lv2_index_->begin(), lv2_index_->end(), syllable_id);
    if (node == lv2_index_->end())
      return false;
    if (!node->next_level)
      return false;
    lv3_index_ = &node->next_level->trunk();
  } else if (level_ == 2) {
    if (!lv3_index_)
      return false;
    auto* node = find_node(lv3_index_->begin(), lv3_index_->end(), syllable_id);
    if (node == lv3_index_->end())
      return false;
    if (!node->next_level)
      return false;
    lv4_index_ = &node->next_level->tail();
  } else {
    return false;
  }
  return true;
}

TableAccessor TableQuery::Access(SyllableId syllable_id,
                                 double credibility,
                                 double quality_len,
                                 bool abbreviated_auxiliary) const {
  const auto canonical_id = syllable_id;
  if (code_map_ && level_ < Code::kIndexCodeMaxLength)
    syllable_id = code_map_->Local(syllable_id);
  if (level_ == 0) {
    if (!lv1_index_ || syllable_id < 0 ||
        syllable_id >= static_cast<SyllableId>(lv1_index_->size))
      return TableAccessor();
    auto* node = &lv1_index_->at[syllable_id];
    return MakeAccessor(canonical_id, &node->entries, credibility, quality_len,
                        abbreviated_auxiliary);
  } else if (level_ == 1 || level_ == 2) {
    auto* index = (level_ == 1) ? lv2_index_ : lv3_index_;
    if (!index)
      return TableAccessor();
    auto* node = find_node(index->begin(), index->end(), syllable_id);
    if (node == index->end())
      return TableAccessor();
    return MakeAccessor(canonical_id, &node->entries, credibility, quality_len,
                        abbreviated_auxiliary);
  } else if (level_ == 3) {
    if (!lv4_index_)
      return TableAccessor();
    return MakeAccessor(-1, lv4_index_, credibility, quality_len,
                        abbreviated_auxiliary);
  }
  return TableAccessor();
}

// string Table::GetString_v1(const table::StringType& x) {
//  return x.str().c_str();
// }

// bool Table::AddString_v1(const string& src, table::StringType* dest,
//                          double /*weight*/) {
//   return CopyString(src, &dest->str());
// }

string Table::GetString(const table::StringType& x) {
  return string_table_->GetString(x.str_id());
}

bool Table::AddString(const string& src,
                      table::StringType* dest,
                      double weight) {
  string_table_builder_->Add(src, weight, &dest->str_id());
  return true;
}

bool Table::AddString(std::string_view src,
                      table::StringType* dest,
                      double weight) {
  string_table_builder_->AddView(src, weight, &dest->str_id());
  return true;
}

bool Table::OnBuildStart() {
  string_table_builder_ = std::make_unique<StringTableBuilder>();
  return true;
}

bool Table::OnBuildFinish() {
  string_table_builder_->Build();
  // saving string table image
  size_t image_size = string_table_builder_->BinarySize();
  char* image = AllocateAlignedBytes(image_size, StringTable::kImageAlignment);
  if (!image) {
    LOG(ERROR) << "Error creating string table image.";
    return false;
  }
  // Allocate() may remap the file when the string table exceeds the estimate.
  metadata_ = Find<table::Metadata>(0);
  syllabary_ = metadata_->syllabary.get();
  index_ = metadata_->index.get();
  string_table_builder_->Dump(image, image_size);
  metadata_->string_table = image;
  metadata_->string_table_size = image_size;
  string_table_builder_.reset();
  return true;
}

bool Table::OnLoad() {
  string_table_ = std::make_unique<StringTable>(metadata_->string_table.get(),
                                                metadata_->string_table_size);
  return true;
}

Table::Table(const path& file_path) : MappedFile(file_path) {}

Table::~Table() = default;

bool Table::Load() {
  LOG(INFO) << "loading table file: " << file_path();

  if (IsOpen())
    Close();

  if (!OpenReadOnly()) {
    LOG(ERROR) << "Error opening table file '" << file_path() << "'.";
    return false;
  }

  metadata_ = Find<table::Metadata>(0);
  if (!metadata_) {
    LOG(ERROR) << "metadata not found.";
    Close();
    return false;
  }
  if (strncmp(metadata_->format, kTableFormatPrefix, kTableFormatPrefixLen) !=
      0) {
    LOG(ERROR) << "invalid metadata.";
    Close();
    return false;
  }
  // Controlled metadata format field.
  const char* format_str = &metadata_->format[kTableFormatPrefixLen];
  char* format_end = nullptr;
  double format_version = std::strtod(format_str, &format_end);
  if (format_end == format_str) {
    LOG(ERROR) << "invalid table format version.";
    Close();
    return false;
  }
  if (format_version < kTableFormatLowestCompatible - DBL_EPSILON) {
    LOG(ERROR) << "table format version " << format_version
               << " is no longer supported. please upgrade to version "
               << kTableFormatLatest;
    metadata_ = nullptr;
    Close();
    return false;
  }

  syllabary_ = metadata_->syllabary.get();
  if (!syllabary_) {
    LOG(ERROR) << "syllabary not found.";
    Close();
    return false;
  }
  index_ = metadata_->index.get();
  if (!index_) {
    LOG(ERROR) << "table index not found.";
    Close();
    return false;
  }

  return OnLoad();
}

bool Table::Save() {
  LOG(INFO) << "saving table file: " << file_path();

  if (!index_) {
    LOG(ERROR) << "the table has not been constructed!";
    return false;
  }

  return ShrinkToFit();
}

uint32_t Table::dict_file_checksum() const {
  return metadata_ ? metadata_->dict_file_checksum : 0;
}

// The field was reserved in existing tables. Recognize only this marker.
constexpr uint32_t kEnglishCodeType = 0x454e474c;

bool Table::uses_english_codes() const {
  return metadata_ && metadata_->code_type == kEnglishCodeType;
}

void Table::set_uses_english_codes(bool value) {
  metadata_->code_type = value ? kEnglishCodeType : 0;
}

bool Table::BeginBuild(const Syllabary& syllabary,
                       size_t num_entries,
                       uint32_t dict_file_checksum) {
  const size_t kReservedSize = 4096;
  const size_t num_syllables = syllabary.size();
  const size_t estimated_file_size =
      kReservedSize + 32 * num_syllables + 64 * num_entries;
  LOG(INFO) << "building table.";
  LOG(INFO) << "num syllables: " << num_syllables;
  LOG(INFO) << "num entries: " << num_entries;
  LOG(INFO) << "estimated file size: " << estimated_file_size;
  if (!Create(estimated_file_size)) {
    LOG(ERROR) << "Error creating table file '" << file_path() << "'.";
    return false;
  }

  LOG(INFO) << "creating metadata.";
  metadata_ = Allocate<table::Metadata>();
  if (!metadata_) {
    LOG(ERROR) << "Error creating metadata in file '" << file_path() << "'.";
    return false;
  }
  metadata_->dict_file_checksum = dict_file_checksum;
  metadata_->num_syllables = num_syllables;
  metadata_->num_entries = num_entries;
  metadata_->code_type = 0;
  if (!OnBuildStart())
    return false;

  LOG(INFO) << "creating syllabary.";
  syllabary_ = CreateArray<table::StringType>(num_syllables);
  if (!syllabary_) {
    LOG(ERROR) << "Error creating syllabary.";
    return false;
  }
  size_t syllable_id = 0;
  for (const string& syllable : syllabary)
    AddString(syllable, &syllabary_->at[syllable_id++], 0.0);
  metadata_->syllabary = syllabary_;
  return true;
}

bool Table::FinishBuild() {
  if (!OnBuildFinish())
    return false;

  // at last, complete the metadata
  std::strncpy(metadata_->format, kTableFormatLatest,
               table::Metadata::kFormatMaxLength);
  return true;
}

bool Table::Build(const Syllabary& syllabary,
                  Vocabulary& vocabulary,
                  size_t num_entries,
                  uint32_t dict_file_checksum,
                  bool release_vocabulary,
                  const std::function<bool()>& on_vocabulary_indexed) {
  const size_t num_syllables = syllabary.size();
  if (!BeginBuild(syllabary, num_entries, dict_file_checksum))
    return false;

  CompactVocabulary compact;
  if (!ConvertVocabulary(vocabulary, &compact) ||
      !ValidateCompactVocabulary(compact, num_syllables))
    return false;
  index_ = BuildIndex(compact, num_syllables);
  if (!index_)
    return false;
  metadata_->index = index_;
  compact = {};

  // The index keeps only syllable ids, so callers may extract data that still
  // needs the vocabulary and then release it before building the string table.
  if (on_vocabulary_indexed && !on_vocabulary_indexed())
    return false;
  if (release_vocabulary)
    vocabulary.clear();

  return FinishBuild();
}

bool Table::Build(const Syllabary& syllabary,
                  const CompactDictEntryList& entries,
                  size_t num_entries,
                  uint32_t dict_file_checksum) {
  // Preserve callers of the paged single-syllable build API. The compiler
  // already passes CompactVocabulary and does not take this conversion path.
  if (entries.page_offsets.size() != syllabary.size() + 1 ||
      entries.page_offsets.front() != 0 ||
      entries.page_offsets.back() != entries.entries.size())
    return false;
  CompactVocabulary compact;
  compact.text.reserve(entries.text.size());
  compact.codes.reserve(entries.entries.size());
  compact.entries.reserve(entries.entries.size());
  for (size_t page = 0; page < syllabary.size(); ++page) {
    const size_t begin = entries.page_offsets[page];
    const size_t end = entries.page_offsets[page + 1];
    if (begin > end || end > entries.entries.size())
      return false;
    const auto id = static_cast<SyllableId>(page);
    for (size_t i = begin; i < end; ++i) {
      const auto& entry = entries.entries[i];
      if (entry.text_offset > entries.text.size() ||
          entry.text_length > entries.text.size() - entry.text_offset ||
          !AppendCompactEntry(entries.text_of(entry), &id, 1, entry.weight,
                              &compact))
        return false;
    }
  }
  return Build(syllabary, std::move(compact), num_entries, dict_file_checksum);
}

bool Table::Build(const Syllabary& syllabary,
                  CompactVocabulary&& entries,
                  size_t num_entries,
                  uint32_t dict_file_checksum) {
  if (!ValidateCompactVocabulary(entries, syllabary.size()) ||
      !BeginBuild(syllabary, num_entries, dict_file_checksum))
    return false;
  index_ = BuildIndex(entries, syllabary.size());
  if (!index_)
    return false;
  metadata_->index = index_;
  entries = {};
  return FinishBuild();
}

table::Index* Table::BuildIndex(const CompactVocabulary& entries,
                                size_t num_syllables) {
  return reinterpret_cast<table::Index*>(
      BuildHeadIndex(entries, num_syllables));
}

table::HeadIndex* Table::BuildHeadIndex(const CompactVocabulary& entries,
                                        size_t num_syllables) {
  auto* index = CreateArray<table::HeadIndexNode>(num_syllables);
  if (!index)
    return nullptr;

  size_t begin = 0;
  while (begin < entries.entries.size()) {
    const auto& first = entries.entries[begin];
    const SyllableId syllable_id = entries.codes[first.code_offset];

    size_t group_end = begin + 1;
    while (group_end < entries.entries.size() &&
           entries.codes[entries.entries[group_end].code_offset] ==
               syllable_id) {
      ++group_end;
    }

    size_t exact_end = begin;
    while (exact_end < group_end &&
           entries.entries[exact_end].code_length == 1) {
      ++exact_end;
    }

    auto& node = index->at[syllable_id];
    if (!BuildEntryList(entries, begin, exact_end, &node.entries))
      return nullptr;
    if (exact_end < group_end) {
      auto* next_level = BuildTrunkIndex(entries, exact_end, group_end, 1);
      if (!next_level)
        return nullptr;
      node.next_level = reinterpret_cast<table::PhraseIndex*>(next_level);
    }
    begin = group_end;
  }
  return index;
}

table::TrunkIndex* Table::BuildTrunkIndex(const CompactVocabulary& entries,
                                          size_t begin,
                                          size_t end,
                                          size_t depth) {
  if (begin >= end) {
    LOG(ERROR) << "empty range for compact table trunk.";
    return nullptr;
  }

  size_t num_groups = 0;
  for (size_t i = begin; i < end;) {
    const auto& entry = entries.entries[i];
    if (entry.code_length <= depth) {
      LOG(ERROR) << "code too short in compact vocabulary.";
      return nullptr;
    }
    const SyllableId key = entries.codes[entry.code_offset + depth];
    ++num_groups;
    ++i;
    while (i < end) {
      const auto& next = entries.entries[i];
      if (next.code_length <= depth ||
          entries.codes[next.code_offset + depth] != key) {
        break;
      }
      ++i;
    }
  }

  auto* index = CreateArray<table::TrunkIndexNode>(num_groups);
  if (!index)
    return nullptr;

  size_t count = 0;
  for (size_t group_begin = begin; group_begin < end;) {
    const auto& first = entries.entries[group_begin];
    const SyllableId key = entries.codes[first.code_offset + depth];

    size_t group_end = group_begin + 1;
    while (group_end < end) {
      const auto& entry = entries.entries[group_end];
      if (entry.code_length <= depth ||
          entries.codes[entry.code_offset + depth] != key) {
        break;
      }
      ++group_end;
    }

    size_t exact_end = group_begin;
    while (exact_end < group_end &&
           entries.entries[exact_end].code_length == depth + 1) {
      ++exact_end;
    }

    auto& node = index->at[count++];
    node.key = key;
    if (!BuildEntryList(entries, group_begin, exact_end, &node.entries))
      return nullptr;
    if (exact_end < group_end) {
      if (depth + 1 < Code::kIndexCodeMaxLength) {
        auto* next_level =
            BuildTrunkIndex(entries, exact_end, group_end, depth + 1);
        if (!next_level)
          return nullptr;
        node.next_level = reinterpret_cast<table::PhraseIndex*>(next_level);
      } else {
        auto* tail = BuildTailIndex(entries, exact_end, group_end);
        if (!tail)
          return nullptr;
        node.next_level = reinterpret_cast<table::PhraseIndex*>(tail);
      }
    }
    group_begin = group_end;
  }
  return index;
}

table::TailIndex* Table::BuildTailIndex(const CompactVocabulary& entries,
                                        size_t begin,
                                        size_t end) {
  if (begin >= end) {
    LOG(ERROR) << "empty range for compact table tail.";
    return nullptr;
  }

  auto* index = CreateArray<table::LongEntry>(end - begin);
  if (!index)
    return nullptr;

  for (size_t i = begin; i < end; ++i) {
    const auto& src = entries.entries[i];
    if (src.code_length <= Code::kIndexCodeMaxLength) {
      LOG(ERROR) << "code too short for table tail.";
      return nullptr;
    }
    auto& dest = index->at[i - begin];
    const size_t extra_code_length =
        src.code_length - Code::kIndexCodeMaxLength;
    dest.extra_code.size = extra_code_length;
    dest.extra_code.at = Allocate<SyllableId>(extra_code_length);
    if (!dest.extra_code.at) {
      LOG(ERROR) << "Error creating code sequence; file size: " << file_size();
      return nullptr;
    }
    std::copy(entries.code_of(src) + Code::kIndexCodeMaxLength,
              entries.code_of(src) + src.code_length, dest.extra_code.begin());
    if (!BuildEntry(entries, src, &dest.entry))
      return nullptr;
  }
  return index;
}

bool Table::BuildEntryList(const CompactVocabulary& src,
                           size_t begin,
                           size_t end,
                           List<table::Entry>* dest) {
  if (!dest || begin > end || end > src.entries.size())
    return false;
  dest->size = end - begin;
  // Allocate even for an empty range to keep the legacy table layout.
  dest->at = Allocate<table::Entry>(dest->size);
  if (!dest->at) {
    LOG(ERROR) << "Error creating table entries; file size: " << file_size();
    return false;
  }
  for (size_t i = begin; i < end; ++i) {
    if (!BuildEntry(src, src.entries[i], &dest->at[i - begin]))
      return false;
  }
  return true;
}

bool Table::BuildEntry(const CompactVocabulary& src,
                       const CompactEntry& entry,
                       table::Entry* dest) {
  if (!dest)
    return false;
  if (!AddString(src.text_of(entry), &dest->text, entry.weight)) {
    LOG(ERROR) << "Error creating table entry; file size: " << file_size();
    return false;
  }
  dest->weight = static_cast<table::Weight>(entry.weight);
  return true;
}

bool Table::GetSyllabary(Syllabary* result) {
  if (!result || !syllabary_)
    return false;
  for (size_t i = 0; i < syllabary_->size; ++i) {
    result->insert(GetSyllableById(static_cast<SyllableId>(i)));
  }
  return true;
}
string Table::GetSyllableById(SyllableId syllable_id) {
  if (!syllabary_ || syllable_id < 0 ||
      syllable_id >= static_cast<SyllableId>(syllabary_->size))
    return string();
  return GetString(syllabary_->at[syllable_id]);
}

TableAccessor Table::QueryWords(SyllableId syllable_id,
                                const SyllableIdMap* code_map) {
  TableQuery query(index_, code_map);
  return query.Access(syllable_id);
}

TableAccessor Table::QueryPhrases(const Code& code,
                                  const SyllableIdMap* code_map) {
  if (code.empty())
    return TableAccessor();
  TableQuery query(index_, code_map);
  for (size_t i = 0; i < Code::kIndexCodeMaxLength; ++i) {
    if (code.size() == i + 1)
      return query.Access(code[i]);
    if (!query.Advance(code[i]))
      return TableAccessor();
  }
  return query.Access(-1);
}

// log(0.05) ≈ -3.0
const double kPenaltyForAmbiguousSyllable = -2.995732274;

bool Table::Query(const SyllableGraph& syll_graph,
                  size_t start_pos,
                  TableQueryResult* result,
                  const SyllableIdMap* code_map) {
  return Query(syll_graph, start_pos, result, code_map, nullptr, 0);
}

bool Table::Query(const SyllableGraph& syll_graph,
                  size_t start_pos,
                  TableQueryResult* result,
                  const SyllableIdMap* code_map,
                  size_t* last_dependency) {
  return Query(syll_graph, start_pos, result, code_map, last_dependency, 0);
}

void Table::AddPrefixCompletions(const TableQuery& query,
                                 size_t matched_prefix,
                                 vector<TablePrefixMatch>* result) const {
  auto append = [&](TableAccessor accessor) {
    if (!accessor.exhausted())
      result->push_back({std::move(accessor), matched_prefix});
  };
  if (query.level() == Code::kIndexCodeMaxLength) {
    append(query.Access(-1));
    return;
  }
  const auto* index = query.level() == 1 ? query.lv2_index_ : query.lv3_index_;
  if (!index)
    return;
  for (const auto& node : *index) {
    const auto id =
        query.code_map_ ? query.code_map_->Global(node.key) : node.key;
    if (id < 0)
      continue;
    append(query.Access(id));
    auto next = query;
    if (next.Advance(id))
      AddPrefixCompletions(next, matched_prefix, result);
  }
}

namespace {

// Many paths through a shared key visit the same input position. Index its
// edges once, without copying the readings or retaining graph pointers between
// queries. Narrow rows still use the graph's sorted index.
class QuerySpellings {
 public:
  using Slots = vector<const SpellingPropertiesList*>;

  QuerySpellings(const SyllableGraph& graph, size_t start, size_t syllables)
      : indices_(graph.indices), start_(start), syllables_(syllables) {
    // Bound even a long input with a large syllabary. Positions outside
    // this window simply use the ordinary merge or binary search.
    constexpr size_t kBudget = 128 * 1024;
    const uint64_t bytes =
        sizeof(Row) + uint64_t(syllables) * sizeof(Slots::value_type);
    if (syllables)
      span_ =
          (std::min)(graph.interpreted_length - start, size_t(kBudget / bytes));
  }

  bool CanFollow(size_t pos, const table::TrunkIndex& children) {
    const auto* row = Get(pos);
    if (!row || (row->slots.empty() && children.size > 1))
      return true;
    return std::any_of(
        children.begin(), children.end(),
        [&](const auto& child) { return row->Contains(child.key); });
  }

  bool CanFollow(size_t pos, const table::TailIndex& tail) {
    if (!tail.size || !tail.at[0].extra_code.size)
      return true;
    const auto* row = Get(pos);
    const auto first = tail.at[0].extra_code.at[0];
    if (!row || row->Contains(first))
      return true;
    // Only reject a whole bucket if all its entries require the same
    // missing syllable. The dictionary still matches each distinct suffix.
    return std::any_of(tail.begin() + 1, tail.end(), [first](const auto& item) {
      return !item.extra_code.size || item.extra_code.at[0] != first;
    });
  }

  const Slots* ForScan(size_t pos, size_t spellings, size_t children) {
    // Scanning a very wide trunk costs more than searching for each key.
    if (spellings < kMinDense || children >= 4 * spellings)
      return nullptr;
    const auto* row = Get(pos);
    return row && !row->slots.empty() ? &row->slots : nullptr;
  }

 private:
  static constexpr size_t kMinDense = 24;
  struct Row {
    const SpellingIndex* index = nullptr;
    Slots slots;

    bool Contains(SyllableId id) const {
      if (slots.empty())
        return index->find(id) != index->end();
      return static_cast<size_t>(id) < slots.size() && slots[id];
    }
  };

  const Row* Get(size_t pos) {
    if (pos - start_ >= span_)
      return nullptr;
    if (rows_.empty())
      rows_.resize(span_);
    auto& row = rows_[pos - start_];
    if (!row.index) {
      const auto it = indices_.find(pos);
      if (it == indices_.end())
        return nullptr;
      row.index = &it->second;
      // Most positions reached by a single path never need a dense index.
      return &row;
    }
    if (row.slots.empty() && row.index->size() >= kMinDense) {
      row.slots.resize(syllables_);
      for (const auto& [id, edges] : *row.index) {
        if (static_cast<size_t>(id) < syllables_)
          row.slots[id] = &edges;
      }
    }
    return &row;
  }

  const SpellingIndices& indices_;
  const size_t start_;
  const size_t syllables_;
  size_t span_ = 0;
  vector<Row> rows_;
};

}  // namespace

bool Table::Query(const SyllableGraph& syll_graph,
                  size_t start_pos,
                  TableQueryResult* result,
                  const SyllableIdMap* code_map,
                  size_t* last_dependency,
                  size_t required_end,
                  vector<TablePrefixMatch>* completions) {
  return Query(syll_graph, start_pos, result, code_map, TailMode::kAll,
               last_dependency, required_end, completions);
}

bool Table::Query(const SyllableGraph& syll_graph,
                  size_t start_pos,
                  TableQueryResult* result,
                  const SyllableIdMap* code_map,
                  TailMode tail_mode,
                  size_t* last_dependency,
                  size_t required_end,
                  vector<TablePrefixMatch>* completions) {
  if (!result || !index_ || start_pos >= syll_graph.interpreted_length)
    return false;
  result->clear();
  if (completions)
    completions->clear();
  // A remapped table must be visited in global id order. Completions can
  // legitimately extend beyond the last input edge.
  const bool direct =
      !completions && (!code_map || (code_map->to_local.empty() &&
                                     code_map->to_global.empty()));
  QuerySpellings lookup(syll_graph, start_pos, direct ? index_->size : 0);
  struct QueryState {
    size_t position;
    TableQuery query;
    std::shared_ptr<const AuxiliaryPath> auxiliary_path;
  };
  std::queue<QueryState> q;
  TableQuery initial_state(index_, code_map);
  if (last_dependency)
    *last_dependency = (std::max)(*last_dependency, start_pos);
  q.push({start_pos, initial_state, nullptr});
  while (!q.empty()) {
    size_t current_pos = q.front().position;
    TableQuery query(std::move(q.front().query));
    auto auxiliary_path = std::move(q.front().auxiliary_path);
    q.pop();
    if (completions && current_pos == syll_graph.interpreted_length) {
      AddPrefixCompletions(query, query.level(), completions);
      continue;
    }
    auto index = syll_graph.indices.find(current_pos);
    if (index == syll_graph.indices.end()) {
      continue;
    }
    if (query.level() == Code::kIndexCodeMaxLength) {
      TableAccessor accessor(query.Access(-1));
      if (!accessor.exhausted()) {
        accessor.set_auxiliary_path(auxiliary_path);
        (*result)[current_pos].push_back(std::move(accessor));
      }
      continue;
    }
    auto visit = [&](SyllableId id, const SpellingPropertiesList& spellings,
                     const List<table::Entry>& entries,
                     table::PhraseIndex* next_index) {
      const bool has_entries = entries.size && entries.at;
      if (!has_entries && !next_index)
        return;
      for (const auto* props : spellings) {
        const auto end_pos = props->end_pos;
        auto path = auxiliary_path;
        if (props->auxiliary_chars) {
          path = std::make_shared<AuxiliaryPath>(
              AuxiliaryPath{path, query.level(), props->auxiliary_chars});
        }
        double penalty = 0.0;
        if (false) {
          const auto last_pos = query.last_pos();
          if (props->ambiguous_source_positions.count(last_pos)) {
            penalty = kPenaltyForAmbiguousSyllable;
            DLOG(INFO) << "conditional penalty applied: ambiguous path ["
                       << last_pos << ", " << end_pos << ")";
          }
        }
        const double credibility = props->credibility + penalty;
        const double quality_len =
            props->type == kNormalSpelling ? end_pos - current_pos : 0.0;
        const bool abbreviated_auxiliary =
            props->auxiliary_chars && props->type == kAbbreviation;
        if (has_entries && (!required_end || end_pos == required_end)) {
          auto accessor = query.MakeAccessor(
              id, &entries, credibility, quality_len, abbreviated_auxiliary);
          accessor.set_auxiliary_path(path);
          (*result)[end_pos].push_back(std::move(accessor));
        }
        if (!next_index)
          continue;
        // A missing continuation can become valid on the next keystroke.
        // Track the dependency even when it never enters the queue.
        if (last_dependency)
          *last_dependency = (std::max)(*last_dependency, end_pos);
        if (!completions && end_pos >= syll_graph.interpreted_length)
          continue;
        if (query.level() == 0) {
          query.lv2_index_ = &next_index->trunk();
        } else if (query.level() == 1) {
          if (direct && !lookup.CanFollow(end_pos, next_index->trunk()))
            continue;
          query.lv3_index_ = &next_index->trunk();
        } else {
          if (direct && tail_mode == TailMode::kMatchInput &&
              !lookup.CanFollow(end_pos, next_index->tail()))
            continue;
          query.lv4_index_ = &next_index->tail();
        }
        query.Push(id, credibility, quality_len, current_pos,
                   abbreviated_auxiliary);
        q.push({end_pos, query, std::move(path)});
        query.Backdate();
      }
    };
    // Keep the original syllable order while avoiding nonexisting children.
    const auto& spellings = index->second;
    if (query.level() == 0) {
      for (const auto& [id, options] : spellings) {
        const auto local = code_map ? code_map->Local(id) : id;
        if (local < 0 || static_cast<size_t>(local) >= index_->size)
          continue;
        const auto& node = index_->at[local];
        visit(id, options, node.entries, node.next_level.get());
      }
      continue;
    }
    auto* trunk = query.level() == 1 ? query.lv2_index_ : query.lv3_index_;
    if (!trunk)
      continue;
    if (code_map && !code_map->to_local.empty()) {
      for (const auto& [id, options] : spellings) {
        auto* node =
            find_node(trunk->begin(), trunk->end(), code_map->Local(id));
        if (node != trunk->end())
          visit(id, options, node->entries, node->next_level.get());
      }
    } else if (const auto* slots =
                   lookup.ForScan(current_pos, spellings.size(), trunk->size)) {
      for (const auto& node : *trunk) {
        if (static_cast<size_t>(node.key) >= slots->size())
          continue;
        if (const auto* options = (*slots)[node.key])
          visit(node.key, *options, node.entries, node.next_level.get());
      }
    } else if (trunk->size < spellings.size()) {
      for (const auto& node : *trunk) {
        auto spelling = spellings.find(node.key);
        if (spelling != spellings.end())
          visit(node.key, spelling->second, node.entries,
                node.next_level.get());
      }
    } else {
      auto* node = trunk->begin();
      for (const auto& [id, options] : spellings) {
        node = std::lower_bound(
            node, trunk->end(), id,
            [](const auto& child, auto key) { return child.key < key; });
        if (node == trunk->end())
          break;
        if (node->key == id)
          visit(id, options, node->entries, node->next_level.get());
      }
    }
  }
  return !result->empty();
}

string Table::GetEntryText(const table::Entry& entry) {
  return GetString(entry.text);
}

}  // namespace rime
