// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_RUNTIME_SETTINGS_H_
#define RIME_RUNTIME_SETTINGS_H_

#include <rime/common.h>

namespace rime {
class Config;
class ConfigItem;
struct SettingChoice {
  string value;
  string label;
};

struct SettingGroupConfig {
  enum Mode { kBoolean = 0, kSingle = 1, kMultiple = 2 };

  RIME_DLL bool Load(Config* config, const string& group);
  static const SettingGroupConfig* Find(
      Config* config,
      const string& group,
      const map<string, SettingGroupConfig>* groups,
      SettingGroupConfig* fallback);
  RIME_DLL static bool LoadGroups(Config* config,
                                  map<string, SettingGroupConfig>* groups);
  using Selected = function<bool(const string&, const string&)>;
  bool Visible(const map<string, SettingGroupConfig>& groups,
               const Selected& selected) const;
  RIME_DLL bool Contains(const string& value) const;
  RIME_DLL bool Normalize(vector<string>* values) const;
  an<ConfigItem> MakeConfigItem(const vector<string>& values,
                                bool resource_reference = false) const;
  RIME_DLL vector<string> RestoreValues(Config* user,
                                        const string& schema,
                                        const string& group) const;
  RIME_DLL bool SaveValues(Config* user,
                           const string& schema,
                           const string& group,
                           vector<string> values) const;

  Mode mode = kSingle;
  vector<SettingChoice> options;
  vector<string> defaults;
  string resource_type;
  string label;
  bool fixed = false;
  string migrate_from;
  string visible_group;
  vector<string> visible_values;

  // Keep the option IDs used by the UI and user.yaml distinct from resources.
  struct Expression {
    string reference;
    string literal;
  };
  map<string, Expression> expressions;
  string selector;
  bool linked() const { return !selector.empty(); }
  vector<SettingChoice> outputs;
  string output_default;
  const vector<SettingChoice>& PossibleValues() const {
    return expressions.empty() ? options : outputs;
  }
  using Groups = map<string, SettingGroupConfig>;
  using Read = function<string(const string&)>;
  RIME_DLL static string Resolve(const Groups& groups,
                                 const string& group,
                                 const Read& read);

 private:
  bool Parse(Config* config, const string& group);
};

}  // namespace rime

#endif  // RIME_RUNTIME_SETTINGS_H_
