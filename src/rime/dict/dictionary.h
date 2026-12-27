//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-05 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_DICTIONARY_H_
#define RIME_DICTIONARY_H_

#include <string_view>
#include <rime_api.h>
#include <rime/common.h>
#include <rime/component.h>
#include <rime/dict/prism.h>
#include <rime/dict/table.h>
#include <rime/dict/vocabulary.h>

namespace rime {

namespace dictionary {

struct Chunk;
struct QueryResult;

}  // namespace dictionary

class RIME_DLL DictEntryIterator : public DictEntryFilterBinder {
 public:
  DictEntryIterator();
  explicit DictEntryIterator(vector<an<DictEntry>> entries);
  ~DictEntryIterator() override = default;
  DictEntryIterator(const DictEntryIterator& other);
  DictEntryIterator& operator=(const DictEntryIterator& other);
  DictEntryIterator(DictEntryIterator&& other) = default;
  DictEntryIterator& operator=(DictEntryIterator&& other) = default;

  void AddChunk(dictionary::Chunk&& chunk);
  void Sort();
  void EnableInitialSorting();
  // Keep ordinary candidate order while placing abbreviated AUX entries
  // before ordinary entries of the same text length. For display only;
  // sentence search uses Lookup()'s matching priority and score order.
  void ApplyAuxiliaryOrdering();
  // A cursor-independent snapshot for rank anchoring; does not advance the live
  // translation.
  DictEntryIterator Fork() const;
  // O(number of indexed chunks) without a text admission constraint.
  // Used only for Q>0 automatic learning to find native per-code top weights.
  std::map<Code, double> TopWeightsByCode(bool separate_readings) const;
  void AddFilter(DictEntryFilter filter) override;
  // Admission constraints also apply to per-code weight anchors.
  void AddTextFilter(DictTextFilter filter);
  void AddWordFilter(DictWordFilter filter);
  an<DictEntry> Peek();
  bool Next();
  bool Skip(size_t num_entries);
  bool exhausted() const;
  size_t entry_count() const { return entry_count_; }

 protected:
  bool FindNextEntry();

 private:
  an<DictEntry> ReadEntry(const DictWordFilter* word_filter);
  bool SkipRejectedEntries();

  an<dictionary::QueryResult> query_result_;
  size_t chunk_index_ = 0;
  an<DictEntry> entry_ = nullptr;
  size_t entry_count_ = 0;
  vector<an<DictEntry>> ordered_entries_;
  size_t ordered_index_ = 0;
  bool ordered_mode_ = false;
  bool has_abbreviated_auxiliary_ = false;
  DictWordFilter word_filter_;
};

using DictEntryCollector = map<size_t, DictEntryIterator>;

class Config;
class Schema;
class EditDistanceCorrector;
struct SyllableGraph;
struct Ticket;

class Dictionary : public Class<Dictionary, const Ticket&> {
 public:
  // A query can share its table traversal with sentence assembly. A
  // composition can also keep results for spelling edges that stay valid.
  class LookupCache {
   public:
    explicit LookupCache(Dictionary& dictionary);
    RIME_DLL LookupCache(Dictionary& dictionary,
                         const SyllableGraph& graph,
                         size_t start_pos);
    RIME_DLL ~LookupCache();

    void Refresh(const SyllableGraph& graph);
    RIME_DLL an<DictEntryCollector> Lookup(const hash_set<string>* blacklist,
                                           bool predict_word = false);
    an<DictEntryCollector> Lookup(size_t start_pos,
                                  const hash_set<string>* blacklist,
                                  bool predict_word = false);
    vector<size_t> ChangedWordStarts(size_t before) const;

   private:
    struct State;
    the<State> state_;
  };

  RIME_DLL Dictionary(string name,
                      vector<string> packs,
                      vector<of<Table>> tables,
                      an<Prism> prism);
  RIME_DLL virtual ~Dictionary();

  bool Exists() const;
  RIME_DLL bool Remove();
  RIME_DLL bool Load();

  RIME_DLL an<DictEntryCollector> Lookup(
      const SyllableGraph& syllable_graph,
      size_t start_pos,
      const hash_set<string>* blacklist = nullptr,
      bool predict_word = false,
      double initial_credibility = 0.0);
  RIME_DLL an<DictEntryCollector> Lookup(const SyllableGraph& graph,
                                         size_t start,
                                         const hash_set<string>* blacklist,
                                         bool predict_word,
                                         double initial_credibility,
                                         size_t required_end);
  // if predictive is true, do an expand search with limit,
  // otherwise do an exact match.
  // return num of matching keys.
  // str_code is only read during the call, so callers may pass a view into
  // their own buffer (for example a prefix of the current input).
  RIME_DLL size_t LookupWords(DictEntryIterator* result,
                              std::string_view str_code,
                              bool predictive,
                              size_t limit = 0,
                              const hash_set<string>* blacklist = nullptr);
  // Keep the exported overload used by existing C++ plugins.
  RIME_DLL size_t LookupWords(DictEntryIterator* result,
                              const string& str_code,
                              bool predictive,
                              size_t limit = 0,
                              const hash_set<string>* blacklist = nullptr);
  size_t LookupWords(DictEntryIterator* result,
                     const char* str_code,
                     bool predictive,
                     size_t limit = 0,
                     const hash_set<string>* blacklist = nullptr) {
    return LookupWords(result, std::string_view(str_code), predictive, limit,
                       blacklist);
  }
  vector<an<DictEntry>> LookupReverseSequences(const SyllableGraph& graph,
                                               bool completion,
                                               size_t limit);
  // Exact single-unit spellings beginning at the same position, by length.
  DictEntryCollector LookupWordPrefixes(std::string_view input) const;
  // translate syllable id sequence to string code
  RIME_DLL bool Decode(const Code& code, vector<string>* result);
  bool Contains(const Code& code, const string& text);
  void LookupCharacters(SyllableId id, set<string>* result);
  bool uses_english_codes() const;
  void BuildEnglishCodeGraph(const string& input,
                             const string& delimiters,
                             SyllableGraph* graph,
                             bool allow_inner_starts = false);

  const string& name() const { return name_; }
  RIME_DLL bool loaded() const;

  const vector<string>& packs() const { return packs_; }
  const vector<of<Table>>& tables() const { return tables_; }
  const an<Table>& primary_table() const { return tables_[0]; }
  const an<Prism>& prism() const { return prism_; }
  bool AddPrism(const string& name, const an<Prism>& prism);
  bool PreparePrism(const string& name);
  bool SetPrism(const string& name);
  void SetFuzzyTypes(const vector<string>& groups);
  void PrepareCodeChoiceLayers(const function<bool()>& cancelled = {});
  vector<string> CodeChoiceSyllables(const string& code);
  const prism::CodeChoiceLayer* QueryCodeChoiceLayer(
      std::string_view code,
      prism::CodeChoiceLayer* unprepared_layer);
  uint32_t fuzzy_mask() const { return fuzzy_mask_; }
  const prism::SpellingView* spelling_view() const {
    return spelling_view_ && fuzzy_prism_ == prism_.get() &&
                   fuzzy_prism_generation_ == prism_->spelling_generation()
               ? spelling_view_.get()
               : nullptr;
  }

 private:
  struct TableBindings {
    vector<of<Table>> tables;
    vector<SyllableIdMap> code_maps;
  };
  bool LoadBindings(Prism* prism, TableBindings* bindings);
  void AppendSpelling(DictEntryIterator* result,
                      const Prism::Match& match,
                      size_t code_length) const;

  string name_;
  vector<string> packs_;
  vector<of<Table>> tables_;
  an<Prism> prism_;
  map<string, an<Prism>> prisms_;
  vector<SyllableIdMap> code_maps_;
  // Keep successful preflight bindings separate from the active lookup.
  an<Prism> prepared_prism_;
  TableBindings prepared_bindings_;
  bool bindings_valid_ = false;
  const Prism* fuzzy_prism_ = nullptr;
  size_t fuzzy_prism_generation_ = 0;
  vector<string> fuzzy_types_;
  uint32_t fuzzy_mask_ = 0;
  an<const prism::SpellingView> spelling_view_;
  an<const prism::CodeChoiceLayers> code_choice_layers_;
};

class ResourceResolver;

class DictionaryComponent : public Dictionary::Component {
 public:
  DictionaryComponent();
  ~DictionaryComponent() override;
  Dictionary* Create(const Ticket& ticket) override;
  Dictionary* Create(string dict_name, string prism_name, vector<string> packs);
  vector<of<Table>> LoadTables(const Ticket& ticket);

 private:
  string ResolvePrismName(Config* config,
                          const string& dict_name,
                          const string& prism_name);
  friend class Dictionary;
  an<Table> GetTable(const string& resource_name);
  an<Prism> GetPrism(const string& resource_name);

  map<string, weak<Prism>> prism_map_;
  map<string, weak<Table>> table_map_;
  the<ResourceResolver> prism_resource_resolver_;
  the<ResourceResolver> table_resource_resolver_;
};

}  // namespace rime

#endif  // RIME_DICTIONARY_H_
