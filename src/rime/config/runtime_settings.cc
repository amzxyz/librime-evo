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
  if (!user)
    return defaults;
  const string path = ChoicePath(schema, group);
  if (!migrate_from.empty() && ValidId(schema) && ValidSymbol(group)) {
    const string old_path = ChoicePath(schema, migrate_from);
    auto old = user->GetValue(old_path);
    if (old && Contains(old->str())) {
      auto current = user->GetItem(path);
      auto value = As<ConfigValue>(current);
      bool keep = value && Contains(value->str());
      // Save the move as one edit. A failed write must not lose the choice
      // or change which option the user sees in this session.
      if ((!keep && !user->SetItem(path, old)) ||
          !user->SetItem(old_path, nullptr) || !user->Save()) {
        user->SetItem(path, current);
        user->SetItem(old_path, old);
        if (!fixed && !keep)
          return {old->str()};
      }
    }
  }
  if (fixed)
    return defaults;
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
  if (!Parse(config, group))
    return false;
  if (expressions.empty() && migrate_from.empty()) {
    if (mode == kSingle)
      output_default = defaults.front();
    return true;
  }
  Groups groups;
  if (!LoadGroups(config, &groups) || !groups.count(group))
    return false;
  *this = std::move(groups.at(group));
  return true;
}

bool SettingGroupConfig::Parse(Config* config, const string& group) {
  if (!config || !ValidSymbol(group))
    return false;
  auto definition = config->GetMap("runtime_settings/" + group);
  if (!definition)
    return false;
  if (definition->Get("derive"))
    return false;
  if (auto select = definition->GetValue("select")) {
    if (!ParseSettingReference(select->str(), &selector) ||
        definition->HasKey("mode") || definition->HasKey("default") ||
        definition->HasKey("fixed") || definition->HasKey("visible_if"))
      return false;
    fixed = true;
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
  if (!kind && !linked())
    return false;
  if (!kind)
    mode = kSingle;
  else if (kind->str() == "boolean")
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
  auto add_choice = [&](const string& raw, const string& title, string id) {
    Expression expr;
    if (raw.compare(0, 2, "${") == 0) {
      auto end = raw.find('}');
      if (mode != kSingle || end == string::npos ||
          !ParseSettingReference(raw.substr(0, end + 1), &expr.reference))
        return false;
      expr.literal = raw.substr(end + 1);
      if (!expr.literal.empty() &&
          (resource_type.empty() || !ValidSymbol(expr.literal)))
        return false;
      if (id.empty())
        id = expr.reference;
    } else {
      if (!parse_value(raw, &expr.literal))
        return false;
      if (id.empty())
        id = expr.literal;
    }
    if (id.empty() || id.front() == '$' || !names.insert(id).second)
      return false;
    if (linked() || !expr.reference.empty() || id != expr.literal) {
      if (mode != kSingle)
        return false;
      expressions.emplace(id, std::move(expr));
    }
    options.push_back({id, title.empty() ? id : title});
    return true;
  };
  auto choices = definition->Get("values");
  if (linked()) {
    auto cases = As<ConfigMap>(choices);
    if (!cases || cases->empty())
      return false;
    for (const auto& [id, item] : *cases) {
      auto value = As<ConfigValue>(item);
      if (!value || !ValidSymbol(id) || !add_choice(value->str(), "", id))
        return false;
    }
    return true;
  }
  if (auto values = As<ConfigList>(choices)) {
    for (const auto& item : *values) {
      auto entry = As<ConfigMap>(item);
      auto value = entry ? entry->GetValue("value") : nullptr;
      auto title = entry ? entry->GetValue("label") : nullptr;
      auto id = entry ? entry->GetValue("id") : nullptr;
      if (!value || (id && !ValidSymbol(id->str())) ||
          !add_choice(value->str(), title ? title->str() : string(),
                      id ? id->str() : string()))
        return false;
    }
  } else if (mode == kBoolean && !choices) {
    add_choice("false", "", "");
    add_choice("true", "", "");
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
      if (!scalar)
        return false;
      if (expressions.count(scalar->str()))
        value = scalar->str();
      else if (ParseSettingReference(scalar->str(), &value)) {
        if (!expressions.count(value))
          return false;
      } else if (!parse_value(scalar->str(), &value)) {
        return false;
      }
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

  an<ConfigMap> previous;
  if (definition->HasKey("migrate_from")) {
    auto old = definition->GetValue("migrate_from");
    if (!old || !ValidSymbol(old->str()) || group == old->str() ||
        mode != kSingle)
      return false;
    migrate_from = old->str();
    previous = config->GetMap("runtime_settings/" + migrate_from);
  }
  // An old custom patch can leave a partial group after a schema update.
  auto selection = [&](const string& key) {
    auto item = definition->Get(key);
    if (previous && (!item || key == "default") && previous->Get(key))
      return previous->Get(key);
    return item;
  };
  if (auto item = selection("default")) {
    if (!read_selection(item))
      return false;
  } else if (mode == kBoolean) {
    defaults.push_back("false");
  } else if (mode == kSingle) {
    defaults.push_back(options.front().value);
  }
  if (auto item = selection("fixed")) {
    fixed = true;
    if (!read_selection(item))
      return false;
  }
  return true;
}

bool SettingGroupConfig::Visible(const map<string, SettingGroupConfig>& groups,
                                 const Selected& selected) const {
  if (linked())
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

// Only validated groups reach this path. Follow the selected branch, never
// interpreting the resulting resource name as another setting.
string SettingGroupConfig::Resolve(const Groups& groups,
                                   const string& group,
                                   const Read& read) {
  const auto& setting = groups.at(group);
  string id = read(setting.linked() ? setting.selector : group);
  auto it = setting.expressions.find(id);
  if (it == setting.expressions.end())
    return id;
  const auto& expr = it->second;
  if (expr.reference.empty())
    return expr.literal;
  return Resolve(groups, expr.reference, read) + expr.literal;
}

bool SettingGroupConfig::LoadGroups(Config* config, Groups* groups) {
  if (!groups)
    return false;
  groups->clear();
  if (!config)
    return false;
  if (config->IsNull("runtime_settings"))
    return true;
  auto definitions = config->GetMap("runtime_settings");
  if (!definitions)
    return false;
  set<string> renamed;
  for (const auto& [name, item] : *definitions) {
    auto def = As<ConfigMap>(item);
    if (!def || !def->HasKey("migrate_from"))
      continue;
    auto old = def->GetValue("migrate_from");
    if (!old || def->HasKey("select") || !renamed.insert(old->str()).second)
      return false;
    if (definitions->HasKey(old->str())) {
      auto patch = As<ConfigMap>(definitions->Get(old->str()));
      if (!patch)
        return false;
      for (const auto& field : *patch)
        if (field.first != "fixed" && field.first != "default")
          return false;
    }
  }
  Groups loaded;
  for (const auto& entry : *definitions) {
    if (renamed.count(entry.first))
      continue;
    if (!loaded[entry.first].Parse(config, entry.first)) {
      LOG(ERROR) << "invalid runtime setting: " << entry.first;
      return false;
    }
  }
  for (auto& [name, setting] : loaded) {
    if (setting.linked()) {
      auto parent = loaded.find(setting.selector);
      if (parent == loaded.end() || parent->second.linked() ||
          parent->second.mode == kMultiple ||
          parent->second.options.size() != setting.options.size())
        return false;
      for (const auto& choice : parent->second.options)
        if (!setting.Contains(choice.value))
          return false;
      setting.defaults = parent->second.defaults;
    }
    auto parent = loaded.find(setting.visible_group);
    for (const auto& value : setting.visible_values) {
      if (parent == loaded.end() || parent->second.linked() ||
          !parent->second.Contains(value))
        return false;
    }
    if (!setting.linked() &&
        !setting.Visible(loaded, [](const auto&, const auto&) { return true; }))
      return false;
  }

  // Validate even inactive branches and collect all possible resources once.
  // A zero depth marks an unfinished node, so back edges fail before
  // evaluation.
  map<string, size_t> depths;
  constexpr size_t kMaxDepth = 64;
  function<bool(const string&, size_t)> visit = [&](const string& name,
                                                    size_t level) {
    if (level > kMaxDepth)
      return false;
    auto [it, fresh] = depths.emplace(name, 0);
    if (!fresh)
      return it->second != 0;
    auto& setting = loaded.at(name);
    size_t depth = 1;
    set<string> seen;
    auto add = [&](const string& value) {
      if (seen.insert(value).second)
        setting.outputs.push_back({value, value});
    };
    if (!setting.expressions.empty()) {
      for (const auto& option : setting.options) {
        auto branch = setting.expressions.find(option.value);
        if (branch == setting.expressions.end()) {
          add(option.value);
          continue;
        }
        const auto& expr = branch->second;
        if (expr.reference.empty()) {
          add(expr.literal);
          continue;
        }
        auto source = loaded.find(expr.reference);
        if (source == loaded.end() || source->second.mode == kMultiple ||
            source->second.resource_type != setting.resource_type ||
            !visit(expr.reference, level + 1))
          return false;
        depth = std::max(depth, depths.at(expr.reference) + 1);
        if (depth > kMaxDepth)
          return false;
        for (const auto& choice : source->second.PossibleValues()) {
          add(choice.value + expr.literal);
          // Bound combinatorial growth when many branches append suffixes.
          if (seen.size() > 4096)
            return false;
        }
      }
    }
    it->second = depth;
    return true;
  };
  for (auto& [name, setting] : loaded) {
    if (!visit(name, 1)) {
      LOG(ERROR) << "invalid or cyclic runtime reference: " << name;
      return false;
    }
    if (setting.mode == kSingle)
      setting.output_default = Resolve(loaded, name, [&](const string& id) {
        return loaded.at(id).defaults.front();
      });
  }
  *groups = std::move(loaded);
  return true;
}

}  // namespace rime
