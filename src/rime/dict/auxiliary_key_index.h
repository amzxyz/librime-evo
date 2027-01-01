// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_AUXILIARY_KEY_INDEX_H_
#define RIME_AUXILIARY_KEY_INDEX_H_

#include <array>
#include <rime/dict/auxiliary_db.h>

namespace rime {

class Config;

// One projected key can refer to several original AUX codes. Only those IDs
// live here. The character lists and display codes stay in the shared database.
class AuxiliaryKeyIndex : public MappedFile {
 public:
  static constexpr const char* kSuffix = ".auxidx.bin";
  static bool ReadMapping(Config* config, const string& group, string* xlit);
  static string Name(const string& group, const string& xlit);
  static bool Compile(const string& group, const string& xlit, bool rebuild);
  static the<AuxiliaryKeyIndex> Open(const AuxiliaryDb& db,
                                     const string& group,
                                     const string& xlit);

  bool HasCode(std::string_view code) const;
  void Fold(string* code) const;
  void PrefixCodeIds(const string& input, vector<StringId>* ids) const;
  void LookupPrefixes(const AuxiliaryDb& db,
                      const vector<StringId>& ids,
                      vector<pair<size_t, vector<AuxiliaryCharacter>>>* result,
                      const function<bool(const string&)>& accepts) const;

 private:
  explicit AuxiliaryKeyIndex(const path& file) : MappedFile(file) {}
  bool Load(const AuxiliaryDb& db, const string& xlit);
  bool Build(const AuxiliaryDb& db, const string& xlit);

  std::array<unsigned char, 256> mapping_;
  the<StringTable> keys_;
  const StringId* offsets_ = nullptr;
  const StringId* originals_ = nullptr;
};

// A binding belongs to a schema. Never attach a layout to a pooled AuxiliaryDb.
struct AuxiliaryBinding {
  static an<AuxiliaryBinding> Open(Config* config, const string& group);
  an<AuxiliaryDb> db;
  the<AuxiliaryKeyIndex> index;
};

}  // namespace rime

#endif  // RIME_AUXILIARY_KEY_INDEX_H_
