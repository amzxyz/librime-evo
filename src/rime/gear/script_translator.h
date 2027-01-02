//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-08-07 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_SCRIPT_TRANSLATOR_H_
#define RIME_SCRIPT_TRANSLATOR_H_

#include <rime/common.h>
#include <rime/translation.h>
#include <rime/translator.h>
#include <rime/algo/algebra.h>
#include <rime/dict/prism_config.h>
#include <rime/gear/memory.h>
#include <rime/gear/translator_commons.h>

namespace rime {

class Code;
class Corrector;
class AuxiliaryMatcher;
struct AuxiliaryBinding;
struct DictEntry;
class Dictionary;
class EnglishTranslator;
class FixedWordSource;
class Poet;
class ReverseLookupTranslator;
class ScriptTranslation;
class SentenceWindow;
class UserDictionary;
struct SyllableGraph;
struct AuxiliarySuffixLookup;

class ScriptTranslator : public Translator,
                         public Memory,
                         public TranslatorOptions,
                         public PrismCodeChoiceProvider {
 public:
  ScriptTranslator(const Ticket& ticket);
  ~ScriptTranslator() override;
  bool SharesManualOrderWith(const Memory* source) const;

  an<Translation> Query(const string& input, const Segment& segment) override;
  void GetCodeChoices(const string& input,
                      const Segment& segment,
                      vector<CodeChoice>* result) override;
  void GetCodeChoiceDetails(const string& input,
                            const Segment& segment,
                            vector<CodeChoiceDetail>* result) override;
  Dictionary* CodeChoiceDictionary() const override {
    return canonicalizer_ ? nullptr : dict_.get();
  }
  void GetCodeChoiceDetailsFrom(const string& input,
                                const Segment& segment,
                                size_t from,
                                vector<CodeChoiceDetail>* result) override;
  void PrepareCodeChoiceLayers() override;
  bool AppliesToCodeChoice(const Segment& segment) override;
  vector<string> CodeChoiceSyllables(const string& code) override;
  bool SupportsAuxiliarySuffix() const override {
    return !suffix_sources_.empty();
  }
  bool Memorize(const CommitEntry& commit_entry) override;
  bool PrepareForReload() override;
  bool PrepareSetting(const string& group,
                      const vector<string>& values) override;

  string FormatPreedit(const string& preedit);
  string Spell(const Code& code);
  string SyllableReading(SyllableId id);
  string GetPrecedingText(size_t start) const;
  bool SelectPrism();
  uint32_t fuzzy_mask() const;

  // options
  bool enable_aux_yield() const { return enable_aux_yield_; }
  int max_homophones() const { return max_homophones_; }
  int spelling_hints() const { return spelling_hints_; }
  bool always_show_comments() const { return always_show_comments_; }
  bool enable_word_completion() const { return enable_word_completion_; }
  std::shared_ptr<AuxiliaryMatcher> auxiliary_matcher() const {
    return auxiliary_matcher_;
  }
  Projection* canonicalizer() const { return canonicalizer_.get(); }

 protected:
  int max_homophones_ = 1;
  int spelling_hints_ = 0;
  int max_word_length_ = 0;
  bool always_show_comments_ = false;
  bool enable_aux_yield_ = false;
  bool enable_correction_ = false;
  bool enable_word_completion_ = false;
  the<Projection> canonicalizer_;
  the<Corrector> corrector_;
  std::shared_ptr<AuxiliaryMatcher> auxiliary_matcher_;
  an<AuxiliaryBinding> auxiliary_source_;
  map<string, an<AuxiliaryBinding>> auxiliary_sources_;
  string suffix_auxiliary_type_;
  string auxiliary_type_;
  string auxiliary_setting_;
  string active_auxiliary_type_;
  enum class DirectAuxMode { kOff, kChar, kWord };
  DirectAuxMode direct_aux_mode_ = DirectAuxMode::kOff;
  the<Poet> poet_;

  bool LearnFromCommit(Context* ctx, Memory* writer) override;

 private:
  the<EnglishTranslator> english_translator_;
  vector<the<FixedWordSource>> fixed_sources_;
  enum class SuffixSource { kAux, kReverse };
  vector<SuffixSource> suffix_sources_;
  vector<the<ReverseLookupTranslator>> suffix_reverse_lookups_;
  double first_chinese_word_margin_ = 0.;
  bool compose_mixed_english_ = true;
  bool allow_ambiguous_mixed_english_ = false;
  the<SentenceWindow> sentence_window_;
  boost::signals2::scoped_connection window_input_connection_;
  boost::signals2::scoped_connection window_option_connection_;
  boost::signals2::scoped_connection window_delete_connection_;
  bool CollectSelectedPhrase(Context* ctx, DictEntry* entry);
  void LoadSources(Config* config);
  void LoadAuxiliarySuffixSources(Config* config);
  vector<an<const AuxiliarySuffixLookup>> LookupAuxiliarySuffix(
      const string& code);
  bool WritePhrase(Memory* writer, const DictEntry& entry, bool learn);
  bool PrepareAuxiliary(const string& value);
  bool LoadAuxiliaryMatcher();
  an<Translation> ApplyKeyCorrection(const string& input,
                                     size_t start,
                                     ScriptTranslation& original,
                                     an<Translation> ordinary,
                                     UserDictionary* user_dict,
                                     const DictTextFilter& charset);
  an<Translation> ApplyLocalKeyCorrection(const string& input,
                                          size_t start,
                                          ScriptTranslation& original,
                                          an<Translation> ordinary,
                                          UserDictionary* user_dict,
                                          const DictTextFilter& charset);
  an<Translation> QueryDirectWordAuxiliary(const string& input,
                                           size_t start,
                                           const DictTextFilter& charset);
  static an<Translation> MergeFallback(an<Translation> ordinary,
                                       an<Translation> fallback);
};

}  // namespace rime

#endif  // RIME_SCRIPT_TRANSLATOR_H_
