//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-10 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_TABLE_TRANSLATOR_H_
#define RIME_TABLE_TRANSLATOR_H_

#include <rime/common.h>
#include <rime/config.h>
#include <rime/translation.h>
#include <rime/translator.h>
#include <rime/algo/algebra.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/memory.h>
#include <rime/gear/translator_commons.h>

namespace rime {

class Poet;
class UnityTableEncoder;

class TableTranslator : public Translator,
                        public Memory,
                        public TranslatorOptions,
                        public PrismCodeChoiceProvider {
 public:
  TableTranslator(const Ticket& ticket);
  ~TableTranslator() override;

  an<Translation> Query(const string& input, const Segment& segment) override;
  void GetCodeChoices(const string& input,
                      const Segment& segment,
                      vector<CodeChoice>* result) override;
  Dictionary* CodeChoiceDictionary() const override { return dict_.get(); }
  void GetCodeChoiceDetailsFrom(const string& input,
                                const Segment& segment,
                                size_t from,
                                vector<CodeChoiceDetail>* result) override;
  void GetCodeChoiceDetails(const string& input,
                            const Segment& segment,
                            vector<CodeChoiceDetail>* result) override;
  void PrepareCodeChoiceLayers() override;
  bool AppliesToCodeChoice(const Segment& segment) override;
  vector<string> CodeChoiceSyllables(const string& code) override;
  bool Memorize(const CommitEntry& commit_entry) override;
  bool PrepareForReload() override { return FinishSession(); }
  bool PrepareSetting(const string& group,
                      const vector<string>& values) override {
    return PreparePrismSetting(dict_.get(), group, values);
  }

  an<Translation> MakeSentence(const string& input,
                               size_t start,
                               bool include_prefix_phrases = false,
                               const Segment* segment = nullptr);
  string GetPrecedingText(size_t start) const;
  string FormatCodeComment(const DictEntry& entry);
  string FormatSentenceComment(const Sentence& sentence);
  UnityTableEncoder* encoder() const { return encoder_.get(); }

 protected:
  TableTranslator(const Ticket& ticket, bool allow_table_sentences);
  an<Translation> QueryTable(const string& input,
                             const Segment& segment,
                             bool allow_completion,
                             size_t* last_manual_position = nullptr);

  bool enable_encoder_ = false;
  bool enable_sentence_ = true;
  bool sentence_over_completion_ = false;
  bool encode_commit_history_ = true;
  int max_phrase_length_ = 5;
  int max_homographs_ = 1;
  the<Poet> poet_;
  the<UnityTableEncoder> encoder_;

 private:
  an<Translation> MakeSentenceWithCharset(const string& input,
                                          size_t start,
                                          bool include_prefix_phrases,
                                          const DictTextFilter& charset);
  string OriginalCode(const DictEntry& entry) const;
  bool show_original_code_ = true;
};

class TableTranslation : public Translation {
 public:
  TableTranslation(TableTranslator& translator,
                   const string& input,
                   size_t start,
                   size_t end,
                   const string& preedit,
                   DictEntryIterator&& iter = {},
                   UserDictEntryIterator&& uter = {});
  TableTranslation(TranslatorOptions* options,
                   const Language* language,
                   const string& input,
                   size_t start,
                   size_t end,
                   const string& preedit,
                   DictEntryIterator&& iter = {},
                   UserDictEntryIterator&& uter = {});

  bool Next() override;
  an<Candidate> Peek() override;

 protected:
  virtual bool FetchMoreUserPhrases() { return false; }
  virtual bool FetchMoreTableEntries() { return false; }

  bool CheckEmpty();
  bool PreferUserPhrase();

  an<DictEntry> PreferredEntry(bool prefer_user_phrase) {
    return prefer_user_phrase ? uter_.Peek() : iter_.Peek();
  }

  TranslatorOptions* options_;
  const Language* language_;
  string input_;
  size_t start_;
  size_t end_;
  string preedit_;
  DictEntryIterator iter_;
  UserDictEntryIterator uter_;
  size_t emitted_position_ = 0;

 private:
  TableTranslator* table_translator_ = nullptr;
};

}  // namespace rime

#endif  // RIME_TABLE_TRANSLATOR_H_
