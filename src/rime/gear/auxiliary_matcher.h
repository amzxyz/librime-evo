//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_AUXILIARY_MATCHER_H_
#define RIME_AUXILIARY_MATCHER_H_

#include <array>
#include <string_view>
#include <rime/common.h>
#include <rime/algo/syllabifier.h>
#include <rime/dict/auxiliary_db.h>

namespace rime {

class Dictionary;
struct AuxiliaryBinding;

// Shared AUX lookup and matching logic for direct and indirect AUX input.
class AuxiliaryMatcher {
 public:
  AuxiliaryMatcher(Dictionary* primary, AuxiliaryDb* database = nullptr);
  AuxiliaryMatcher(Dictionary* primary, an<AuxiliaryDb> database);

  AuxiliaryMatcher(Dictionary* primary, an<AuxiliaryBinding> source);
  bool HasCode(std::string_view code) const;

  void Lookup(const string& input, vector<AuxGraphMatch>* result);
  void Lookup(std::string_view input,
              const vector<Prism::Match>& prefixes,
              vector<AuxGraphMatch>* result,
              const function<bool(const string&)>& accepts_character = {});
  bool LookupAuxiliary(const string& text, vector<string>* result);
  // First matching character in a word, or string::npos.
  size_t Find(const string& text, std::string_view input);
  bool Match(const string& text, const string& input);
  bool MatchWord(const string& text, std::string_view code);

 private:
  const vector<string>& CodesForCharacter(const string& text);
  struct ForwardMatches {
    vector<SyllableId> readings;
    vector<StringId> prefixes;
    vector<pair<size_t, vector<AuxiliaryCharacter>>> matches;
  };

  Dictionary* primary_ = nullptr;
  an<AuxiliaryBinding> source_;
  AuxiliaryDb* database_ = nullptr;
  map<SyllableId, set<string>> characters_by_syllable_;
  std::array<ForwardMatches, 32> forward_cache_;
  map<string, vector<string>> auxiliary_cache_;
};

}  // namespace rime

#endif  // RIME_AUXILIARY_MATCHER_H_
