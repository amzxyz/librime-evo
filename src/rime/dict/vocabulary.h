//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-10 GONG Chen <chen.sst@gmail.com>
//

#ifndef RIME_VOCABULARY_H_
#define RIME_VOCABULARY_H_

#include <stdint.h>
#include <rime_api.h>
#include <rime/common.h>

namespace rime {

using Syllabary = set<string>;

using SyllableId = int32_t;

class Code : public vector<SyllableId> {
 public:
  Code() = default;
  Code(const Code::const_iterator& begin, const Code::const_iterator& end)
      : vector<SyllableId>(begin, end) {}

  static const size_t kIndexCodeMaxLength = 3;

  bool operator<(const Code& other) const;
  bool operator==(const Code& other) const;

  string ToString() const;
};

struct DictEntry {
  // Log weight of one occurrence on the fixed dictionary's 1e8 scale.
  static constexpr double kUnitWeight = -18.420680743952367;
  string text;
  string comment;
  string preedit;
  Code code;           // multi-syllable code from prism
  string custom_code;  // user defined code
  double weight = 0.0;
  // 全碼匹配長度積分，記錄該詞條對應的路徑中，屬於「全拼」部分的字符總長度
  double quality_len = 0.0;
  int commit_count = 0;
  // Only populated by UserDictionary. 0: no fixed position (including a
  // versioned reset); positive: explicitly pinned. Not a weight bonus.
  int manual_position = 0;
  uint64_t manual_version = 0;  // v, for deterministic equal-slot tie
  unsigned int remaining_code_length = 0;
  unsigned int matching_code_size = 0;
  bool abbreviated_auxiliary = false;

  DictEntry() = default;
  bool IsExactMatch() const {
    return matching_code_size == 0 ||
           static_cast<size_t>(matching_code_size) == code.size();
  }
  bool IsPredictiveMatch() const {
    return matching_code_size != 0 &&
           static_cast<size_t>(matching_code_size) < code.size();
  }
  bool operator<(const DictEntry& other) const;
};

class DictEntryList : public vector<of<DictEntry>> {
 public:
  void Sort();
  void SortRange(size_t start, size_t count);
};

using DictEntryFilter = function<bool(an<DictEntry> entry)>;
using DictTextFilter = function<bool(const string& text)>;
// The code is the reading of this particular record, including polyphones.
using DictWordFilter = function<bool(const string& text, const Code& code)>;

class RIME_DLL DictEntryFilterBinder {
 public:
  virtual ~DictEntryFilterBinder() = default;
  virtual void AddFilter(DictEntryFilter filter);

 protected:
  DictEntryFilter filter_;
};

// word -> { code, ... }
using ReverseLookupTable =
    hash_map<string, set<string>, StringHash, std::equal_to<>>;

}  // namespace rime

#endif  // RIME_VOCABULARY_H_
