//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2012-01-03 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_REVERSE_LOOKUP_TRANSLATOR_H_
#define RIME_REVERSE_LOOKUP_TRANSLATOR_H_

#include <rime/common.h>
#include <rime/config.h>
#include <rime/translator.h>
#include <rime/algo/algebra.h>

namespace rime {

class Dictionary;
class DictEntryIterator;
class ReverseLookupDictionary;
class Table;
class TranslatorOptions;

class ReverseLookupTranslator : public Translator {
 public:
  ReverseLookupTranslator(const Ticket& ticket);
  ~ReverseLookupTranslator() override;

  an<Translation> Query(const string& input, const Segment& segment) override;
  // Look up a bare code using the same spelling and completion as Query().
  DictEntryIterator LookupCode(const string& code, bool* exact = nullptr);
  bool PrepareSetting(const string& group,
                      const vector<string>& values) override;

 protected:
  void InitializeDictionary();
  void Initialize();

  string tag_;
  bool initialized_ = false;
  Config::SettingReads setting_reads_;
  bool syllable_lookup_ = false;
  the<Dictionary> dict_;
  the<ReverseLookupDictionary> rev_dict_;
  vector<of<Table>> rev_weight_tables_;
  the<TranslatorOptions> options_;
  string prefix_;
  string suffix_;
  string tips_;
};

}  // namespace rime

#endif  // RIME_REVERSE_LOOKUP_TRANSLATOR_H_
