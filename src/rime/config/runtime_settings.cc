// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <iterator>
#include <rime/config.h>
#include <rime/config/resource_config.h>
#include <rime/config/runtime_settings.h>

namespace rime {
namespace {
string ChoicePath(const string& schema, const string& group) {
  return "var/type_groups/" + schema + "/" + group;
}

bool ValidId(const string& id) {
  return !id.empty() && id.find('/') == string::npos && id.front() != '_';
}
bool ValidSymbol(const string& name) {
  string parsed;
  return ParseResourceSymbol("$" + name, &parsed);
}
}  // namespace

bool SettingGroupConfig::Contains(const string& value) const {
  return std::any_of(options.begin(), options.end(),
                     [&](const auto& item) { return item.value == value; });
}

bool SettingGroupConfig::Normalize(vector<string>* values) const {
  if (!values || (mode != kMultiple && values->size() != 1))
    return false;
  set<string> unique;
  for (const auto& value : *values) {
    if (!Contains(value) || !unique.insert(value).second)
      return false;
  }
  values->clear();
  for (const auto& item : options) {
    if (unique.count(item.value))
      values->push_back(item.value);
  }
  return true;
}

an<ConfigItem> SettingGroupConfig::MakeConfigItem(
    const vector<string>& values,
    bool resource_reference) const {
  if (mode == kMultiple) {
    auto list = New<ConfigList>();
    for (const auto& value : values)
      list->Append(New<ConfigValue>(value));
    return list;
  }
  if (values.empty())
    return nullptr;
  if (mode == kBoolean)
    return New<ConfigValue>(values.front() == "true");
  if (resource_reference && !resource_type.empty())
    return New<ConfigValue>("$" + values.front());
  return New<ConfigValue>(values.front());
}

vector<string> SettingGroupConfig::RestoreValues(Config* user,
                                                 const string& schema,
                                                 const string& group) const {
  if (fixed || !user)
    return defaults;
  const string path = ChoicePath(schema, group);
  vector<string> values;
  if (mode == kMultiple) {
    auto list = user->GetList(path);
    if (!list)
      return defaults;
    for (const auto& item : *list) {
      auto value = As<ConfigValue>(item);
      if (value && Contains(value->str()) &&
          std::find(values.begin(), values.end(), value->str()) == values.end())
        values.push_back(value->str());
    }
  } else if (mode == kBoolean) {
    bool value = false;
    if (!user->GetBool(path, &value))
      return defaults;
    values.push_back(value ? "true" : "false");
  } else {
    string value;
    if (!user->GetString(path, &value) || !Contains(value))
      return defaults;
    values.push_back(value);
  }
  return Normalize(&values) ? values : defaults;
}

bool SettingGroupConfig::SaveValues(Config* user,
                                    const string& schema,
                                    const string& group,
                                    vector<string> values) const {
  if (fixed || !ValidId(schema) || !ValidId(group) || !Normalize(&values))
    return false;
  if (!user)
    return false;
  const string path = ChoicePath(schema, group);
  auto previous = user->GetItem(path);
  if (previous && RestoreValues(user, schema, group) == values) {
    // A missing or invalid saved value must not suppress an explicit choice.
    bool exact = false;
    if (mode == kMultiple) {
      auto list = As<ConfigList>(previous);
      exact = list && list->size() == values.size();
      for (size_t i = 0; exact && i < values.size(); ++i) {
        auto item = list->GetValueAt(i);
        exact = item && item->str() == values[i];
      }
    } else {
      auto value = As<ConfigValue>(previous);
      exact = value && value->str() == values.front();
    }
    if (exact)
      return true;
  }
  if (!user->SetItem(path, MakeConfigItem(values)))
    return false;
  if (user->Save())
    return true;
  user->SetItem(path, previous);
  return false;
}

const SettingGroupConfig* SettingGroupConfig::Find(
    Config* config,
    const string& group,
    const map<string, SettingGroupConfig>* groups,
    SettingGroupConfig* fallback) {
  if (groups) {
    auto found = groups->find(group);
    return found == groups->end() ? nullptr : &found->second;
  }
  return fallback && fallback->Load(config, group) ? fallback : nullptr;
}

bool SettingGroupConfig::Load(Config* config, const string& group) {
  *this = SettingGroupConfig();
  if (!config || !ValidSymbol(group))
    return false;
  auto definition = config->GetMap("runtime_settings/" + group);
  if (!definition)
    return false;
  if (definition->Get("derive")) {
    map<string, SettingGroupConfig> groups;
    if (!LoadGroups(config, &groups))
      return false;
    *this = groups.at(group);
    return true;
  }
  if (auto condition = definition->Get("visible_if")) {
    auto pair = As<ConfigMap>(condition);
    if (!pair || pair->empty() || std::next(pair->begin()) != pair->end())
      return false;
    visible_group = pair->begin()->first;
    auto append = [&](const an<ConfigItem>& item) {
      auto value = As<ConfigValue>(item);
      if (!value || value->str().empty())
        return false;
      auto raw = value->str();
      visible_values.push_back(raw.substr(raw.front() == '$' ? 1 : 0));
      return true;
    };
    auto item = pair->Get(visible_group);
    if (auto list = As<ConfigList>(item)) {
      if (list->empty() || !std::all_of(list->begin(), list->end(), append))
        return false;
    } else if (!append(item)) {
      return false;
    }
  }
  auto kind = definition->GetValue("mode");
  if (!kind)
    return false;
  if (kind->str() == "boolean")
    mode = kBoolean;
  else if (kind->str() == "multiple")
    mode = kMultiple;
  else if (kind->str() != "single")
    return false;
  if (auto type = definition->GetValue("type")) {
    resource_type = type->str();
    if ((resource_type != "prism" && resource_type != "auxiliary" &&
         resource_type != "dictionary") ||
        mode != kSingle)
      return false;
  }
  if (auto title = definition->GetValue("label"))
    label = title->str();

  auto parse_value = [&](const string& raw, string* value) {
    if (!resource_type.empty())
      return ParseResourceSymbol(raw, value);
    if (!ValidId(raw) || raw.front() == '$')
      return false;
    *value = raw;
    return true;
  };
  set<string> names;
  auto add_choice = [&](const string& raw, const string& title) {
    string value;
    if (!parse_value(raw, &value) || !names.insert(value).second)
      return false;
    options.push_back({value, title.empty() ? value : title});
    return true;
  };
  auto choices = definition->Get("values");
  if (auto values = As<ConfigList>(choices)) {
    for (const auto& item : *values) {
      auto entry = As<ConfigMap>(item);
      auto value = entry ? entry->GetValue("value") : nullptr;
      auto title = entry ? entry->GetValue("label") : nullptr;
      if (!value || !add_choice(value->str(), title ? title->str() : string()))
        return false;
    }
  } else if (mode == kBoolean && !choices) {
    add_choice("false", "");
    add_choice("true", "");
  } else {
    return false;
  }
  if (options.empty() ||
      (mode == kBoolean &&
       (options.size() != 2 || !Contains("true") || !Contains("false"))))
    return false;

  auto read_selection = [&](const an<ConfigItem>& item) {
    vector<string> values;
    auto append = [&](const an<ConfigItem>& node) {
      auto scalar = As<ConfigValue>(node);
      string value;
      if (!scalar || !parse_value(scalar->str(), &value))
        return false;
      values.push_back(std::move(value));
      return true;
    };
    if (mode == kMultiple) {
      auto list = As<ConfigList>(item);
      if (!list)
        return false;
      for (const auto& value : *list)
        if (!append(value))
          return false;
    } else if (!append(item)) {
      return false;
    }
    if (!Normalize(&values))
      return false;
    defaults = std::move(values);
    return true;
  };

  if (auto item = definition->Get("default")) {
    if (!read_selection(item))
      return false;
  } else if (mode == kBoolean) {
    defaults.push_back("false");
  } else if (mode == kSingle) {
    defaults.push_back(options.front().value);
  }
  if (auto item = definition->Get("fixed")) {
    fixed = true;
    if (!read_selection(item))
      return false;
  }
  return true;
}

bool SettingGroupConfig::Visible(const map<string, SettingGroupConfig>& groups,
                                 const Selected& selected) const {
  if (derived())
    return false;
  auto* current = this;
  for (size_t depth = 0; !current->visible_group.empty(); ++depth) {
    auto parent = groups.find(current->visible_group);
    if (depth >= groups.size() || parent == groups.end() ||
        !std::any_of(current->visible_values.begin(),
                     current->visible_values.end(), [&](const string& value) {
                       return selected(parent->first, value);
                     }))
      return false;
    current = &parent->second;
  }
  return true;
}

string SettingGroupConfig::Derive(const Read& read) const {
  const auto& branch = branches.at(read(selector));
  return branch.from.empty() ? branch.value : read(branch.from) + branch.value;
}

// Enumerate every possible result at deployment so resource validation sees
// all tables, including those not selected by default. Only leaf settings can
// be inputs, keeping evaluation independent of declaration order.
static bool LoadDerived(const an<ConfigMap>& definition,
                        const map<string, SettingGroupConfig>& groups,
                        SettingGroupConfig* out) {
  auto rules = As<ConfigMap>(definition->Get("derive"));
  if (!rules || rules->empty() || std::next(rules->begin()) != rules->end())
    return false;
  out->fixed = true;
  out->selector = rules->begin()->first;
  auto cases = As<ConfigMap>(rules->begin()->second);
  auto input = groups.find(out->selector);
  if (!cases || input == groups.end() || input->second.derived() ||
      input->second.mode == SettingGroupConfig::kMultiple ||
      size_t(std::distance(cases->begin(), cases->end())) !=
          input->second.options.size())
    return false;
  if (auto type = definition->GetValue("type")) {
    out->resource_type = type->str();
    if (out->resource_type != "auxiliary" && out->resource_type != "prism" &&
        out->resource_type != "dictionary")
      return false;
  }
  auto add = [&](const string& value) {
    if (!out->Contains(value))
      out->options.push_back({value, value});
  };
  for (const auto& option : input->second.options) {
    auto& branch = out->branches[option.value];
    if (auto literal = cases->GetValue(option.value)) {
      if (out->resource_type.empty()) {
        branch.value = literal->str();
        if (!ValidId(branch.value) || branch.value.front() == '$')
          return false;
      } else if (!ParseResourceSymbol(literal->str(), &branch.value)) {
        return false;
      }
      add(branch.value);
      continue;
    }
    auto rule = As<ConfigMap>(cases->Get(option.value));
    auto from = rule ? rule->GetValue("from") : nullptr;
    auto source = from ? groups.find(from->str()) : groups.end();
    if (source == groups.end() || source->second.derived() ||
        source->second.mode == SettingGroupConfig::kMultiple ||
        source->second.resource_type != out->resource_type)
      return false;
    branch.from = source->first;
    if (auto suffix = rule->GetValue("suffix"))
      branch.value = suffix->str();
    for (const auto& choice : source->second.options) {
      auto value = choice.value + branch.value;
      if (out->resource_type.empty() ? !ValidId(value) : !ValidSymbol(value))
        return false;
      add(value);
    }
  }
  out->defaults = {out->Derive(
      [&](const string& id) { return groups.at(id).defaults.front(); })};
  return true;
}

bool SettingGroupConfig::LoadGroups(Config* config,
                                    map<string, SettingGroupConfig>* groups) {
  if (!config || !groups)
    return false;
  groups->clear();
  if (config->IsNull("runtime_settings"))
    return true;
  auto definitions = config->GetMap("runtime_settings");
  if (!definitions)
    return false;
  map<string, SettingGroupConfig> loaded;
  for (const auto& entry : *definitions) {
    auto definition = As<ConfigMap>(entry.second);
    if (definition && definition->Get("derive"))
      continue;
    SettingGroupConfig setting;
    if (!setting.Load(config, entry.first)) {
      LOG(ERROR) << "invalid runtime setting: " << entry.first;
      return false;
    }
    loaded.emplace(entry.first, std::move(setting));
  }
  for (const auto& [name, setting] : loaded) {
    auto parent = loaded.find(setting.visible_group);
    for (const auto& value : setting.visible_values) {
      if (parent == loaded.end() || !parent->second.Contains(value))
        return false;
    }
    if (!setting.Visible(loaded,
                         [](const auto&, const auto&) { return true; })) {
      LOG(ERROR) << "invalid or cyclic visible_if for " << name;
      return false;
    }
  }
  for (const auto& [name, item] : *definitions) {
    if (loaded.count(name))
      continue;
    SettingGroupConfig setting;
    if (!ValidSymbol(name) ||
        !LoadDerived(As<ConfigMap>(item), loaded, &setting)) {
      LOG(ERROR) << "invalid derived runtime setting: " << name;
      return false;
    }
    loaded.emplace(name, std::move(setting));
  }
  *groups = std::move(loaded);
  return true;
}

}  // namespace rime
