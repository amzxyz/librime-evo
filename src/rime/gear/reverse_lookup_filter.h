//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2013-11-05 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_REVERSE_LOOKUP_FILTER_H_
#define RIME_REVERSE_LOOKUP_FILTER_H_

#include <rime/common.h>
#include <rime/config.h>
#include <rime/filter.h>
#include <rime/algo/algebra.h>
#include <rime/gear/filter_commons.h>

namespace rime {

class ReverseLookupDictionary;
class Table;

class ReverseLookupFilter : public Filter, TagMatching {
 public:
  explicit ReverseLookupFilter(const Ticket& ticket);

  an<Translation> Apply(an<Translation> translation,
                        CandidateList* candidates) override;

  bool AppliesToSegment(Segment* segment) override {
    return TagsMatch(segment);
  }

  void Process(const an<Candidate>& cand);

 protected:
  void Initialize();

  bool initialized_ = false;
  Config::SettingReads setting_reads_;
  the<ReverseLookupDictionary> rev_dict_;
  vector<of<Table>> weight_tables_;
  // settings
  bool overwrite_comment_ = false;
  bool append_comment_ = false;
  Projection comment_formatter_;
};

}  // namespace rime

#endif  // RIME_REVERSE_LOOKUP_FILTER_H_
