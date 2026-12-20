// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_SCHEMA_RESOURCE_VALIDATION_H_
#define RIME_SCHEMA_RESOURCE_VALIDATION_H_

#include <rime/common.h>

namespace rime {
class Config;

struct NativeTranslatorBinding {
  string name_space;
  bool uses_user_dict;
};

struct WordSourceConfig {
  string name_space;
  bool legacy_english = false;
};

bool LoadWordSources(Config* config,
                     const string& name_space,
                     vector<WordSourceConfig>* sources);
bool GetNativeTranslatorBindings(Config* config,
                                 vector<NativeTranslatorBinding>* bindings);
RIME_DLL bool ValidateSchemaResources(Config* config);
}  // namespace rime

#endif  // RIME_SCHEMA_RESOURCE_VALIDATION_H_
