//
// Copyright RIME Developers
// Distributed under the BSD License
//
// Temporary compact data used while compiling dictionaries.
//
#ifndef RIME_COMPACT_ENTRIES_H_
#define RIME_COMPACT_ENTRIES_H_

#include <cstdint>
#include <string_view>
#include <rime/common.h>
#include <rime/dict/vocabulary.h>

namespace rime {

// Build-time representation for a single-syllable dictionary entry. This path
// is also used for reverse lookup, without a per-entry code array.
struct CompactDictEntry {
  size_t text_offset = 0;
  uint32_t text_length = 0;
  SyllableId syllable_id = 0;
  double weight = 0.0;
};

struct CompactDictEntryList {
  string text;
  vector<CompactDictEntry> entries;
  vector<size_t> page_offsets;

  std::string_view text_of(const CompactDictEntry& entry) const {
    return std::string_view(text.data() + entry.text_offset, entry.text_length);
  }
};

// Build-time representation of one dictionary entry.
//
// Text and codes live in blobs owned by CompactVocabulary, so an entry only
// holds offsets. Both offsets are 32-bit, which bounds one compile to 4 GiB of
// entry text and 4 billion syllables.
struct CompactEntry {
  uint32_t text_offset = 0;
  uint32_t text_length = 0;
  uint32_t code_offset = 0;
  uint32_t code_length = 0;
  double weight = 0.0;
};

// Compact build-time vocabulary, for dictionary compilation.
//
// Entries must be ordered by their table index code (the first
// Code::kIndexCodeMaxLength syllables) and then by homophone order: the table
// index is built by scanning contiguous ranges.
struct CompactVocabulary {
  string text;
  vector<SyllableId> codes;
  vector<CompactEntry> entries;

  std::string_view text_of(const CompactEntry& entry) const {
    return std::string_view(text.data() + entry.text_offset, entry.text_length);
  }

  const SyllableId* code_of(const CompactEntry& entry) const {
    return codes.data() + entry.code_offset;
  }

  // Exact entries precede longer codes in the same node. All tails in a
  // node share a homophone list, irrespective of their remaining syllables.
  int CompareIndex(const CompactEntry& a, const CompactEntry& b) const {
    const auto* left = code_of(a);
    const auto* right = code_of(b);
    for (size_t i = 0; i < Code::kIndexCodeMaxLength; ++i) {
      if (i == a.code_length || i == b.code_length)
        break;
      if (left[i] != right[i])
        return left[i] < right[i] ? -1 : 1;
    }
    if (a.code_length == b.code_length ||
        (a.code_length > Code::kIndexCodeMaxLength &&
         b.code_length > Code::kIndexCodeMaxLength))
      return 0;
    return a.code_length < b.code_length ? -1 : 1;
  }
};

// Appends one entry to the vocabulary. Fails when the blobs outgrow the 32-bit
// offsets, or when the code is empty.
bool AppendCompactEntry(std::string_view text,
                        const SyllableId* code,
                        size_t code_length,
                        double weight,
                        CompactVocabulary* dest);

// Converts a legacy paged vocabulary into a compact one.
bool ConvertVocabulary(const Vocabulary& vocabulary, CompactVocabulary* dest);

// Validate ranges, syllable IDs and the grouping required by the table index.
bool ValidateCompactVocabulary(const CompactVocabulary& vocabulary,
                               size_t num_syllables);

}  // namespace rime

#endif  // RIME_COMPACT_ENTRIES_H_
