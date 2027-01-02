// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/config.h>
#include <rime/config/resource_config.h>
#include <rime/config/runtime_settings.h>
#include <rime/algo/spelling.h>
#include <rime/dict/prism_config.h>
#include <rime/dict/schema_resource_validation.h>
#include <rime/ticket.h>
#include <optional>

namespace rime {
namespace {

using Settings = map<string, SettingGroupConfig>;

const SettingGroupConfig* ReferencedSetting(const Settings& settings,
                                            const string& reference) {
  string group;
  if (!ParseSettingReference(reference, &group))
    return nullptr;
  auto found = settings.find(group);
  return found == settings.end() ? nullptr : &found->second;
}

template <typename Validate>
bool ValidateStringBinding(const Settings& settings,
                           const string& reference,
                           std::optional<std::string_view> setting_type,
                           Validate validate) {
  string group;
  if (!ParseSettingReference(reference, &group))
    return validate(reference);
  auto found = settings.find(group);
  if (found == settings.end())
    return false;
  const auto& setting = found->second;
  if (setting.mode != SettingGroupConfig::kSingle ||
      (setting_type && !setting.resource_type.empty() &&
       setting.resource_type != *setting_type))
    return false;
  for (const auto& choice : setting.PossibleValues()) {
    if (!validate(setting.resource_type.empty() ? choice.value
                                                : "$" + choice.value))
      return false;
  }
  return true;
}

bool ValidateMode(const Settings& settings,
                  const string& reference,
                  const set<string>& allowed) {
  if (reference.empty() || reference.front() != '$')
    return true;
  const auto* setting = ReferencedSetting(settings, reference);
  if (!setting || setting->mode != SettingGroupConfig::kSingle ||
      !setting->resource_type.empty())
    return false;
  for (const auto& choice : setting->PossibleValues())
    if (!allowed.count(choice.value))
      return false;
  return true;
}

bool ValidateRewrite(Config* config,
                     const Settings& settings,
                     const string& ns) {
  string data;
  // A setting can select an auxiliary table and a same-named rewrite table.
  return !config->GetString(ns + "/data", &data) ||
         ValidateStringBinding(settings, data, std::nullopt, [&](string name) {
           return ResolveResourceReference(config, "rewrite", &name);
         });
}

bool ValidateTranslator(Config* config,
                        const Settings& settings,
                        const string& ns) {
  string dictionary;
  config->GetString(ns + "/dictionary", &dictionary);
  if (!ValidateStringBinding(
          settings, dictionary, "dictionary", [&](string name) {
            PrismConfig prism;
            return ResolveResourceReference(config, "dictionary", &name) &&
                   prism.Load(config, ns, &settings, &name);
          }))
    return false;
  for (const auto& path : {ns + "/aux", ns + "/auxiliary_suffix/aux"}) {
    string aux;
    if (!config->GetString(path, &aux))
      continue;
    if (const auto* setting = ReferencedSetting(settings, aux)) {
      if (setting->mode != SettingGroupConfig::kSingle ||
          setting->resource_type != "auxiliary")
        return false;
      for (const auto& choice : setting->PossibleValues()) {
        string name = "$" + choice.value;
        if (!ResolveResourceReference(config, "auxiliary", &name))
          return false;
      }
    } else if (!ResolveResourceReference(config, "auxiliary", &aux)) {
      return false;
    }
  }
  string fuzzy;
  if (config->GetString(ns + "/fuzzy", &fuzzy)) {
    const auto* setting = ReferencedSetting(settings, fuzzy);
    if (!setting || setting->mode != SettingGroupConfig::kMultiple ||
        !setting->resource_type.empty() ||
        setting->options.size() > kMaxFuzzyGroups)
      return false;
  }
  string mode;
  if (config->GetString(ns + "/direct_aux_mode", &mode) &&
      !ValidateMode(settings, mode, {"off", "char", "word"}))
    return false;
  if (config->GetString(ns + "/user_dict_mode", &mode) &&
      !ValidateMode(settings, mode, {"off", "auto", "manual"}))
    return false;
  string charset;
  if (config->GetString(ns + "/charset", &charset)) {
    // charset identifies a policy namespace, not a compiled resource.
    return ValidateStringBinding(settings, charset, "", [&](const string& ns) {
      return (ns.empty() || ns.front() != '$') &&
             ValidateRewrite(config, settings, ns);
    });
  }
  return true;
}

// Schemas compiled directly by C++ callers may not have an engine list.
// Discover only dictionary consumers in this case; never rewrite arbitrary
// fields in the configuration tree.
bool ValidateStandalone(Config* config,
                        const Settings& settings,
                        const an<ConfigItem>& item,
                        const string& path) {
  auto map = As<ConfigMap>(item);
  if (!map)
    return true;
  if (map->HasKey("word_sources")) {
    vector<WordSourceConfig> sources;
    if (!LoadWordSources(config, path, &sources))
      return false;
  }
  if ((map->GetValue("dictionary") || map->GetValue("user_dict")) &&
      !ValidateTranslator(config, settings, path)) {
    LOG(ERROR) << "invalid resource binding in " << path;
    return false;
  }
  for (const auto& entry : *map) {
    if (path.empty() &&
        (entry.first == "build" || entry.first == "runtime_settings"))
      continue;
    const string child = path.empty() ? entry.first : path + "/" + entry.first;
    if (!ValidateStandalone(config, settings, entry.second, child))
      return false;
  }
  return true;
}

string Prescription(const an<ConfigItem>& item) {
  auto value = As<ConfigValue>(item);
  if (!value) {
    auto map = As<ConfigMap>(item);
    value = map ? map->GetValue("name") : nullptr;
  }
  return value ? value->str() : string();
}

}  // namespace

bool LoadWordSources(Config* config,
                     const string& name_space,
                     vector<WordSourceConfig>* sources) {
  const auto path = name_space + "/word_sources";
  auto item = config->GetItem(path);
  if (!item) {
    // Previously deployed schemas can still use an inline English dictionary.
    const auto english = name_space + "/mixed_english";
    if (config->GetItem(english + "/dictionary"))
      sources->push_back({english, true});
    return true;
  }
  const auto list = As<ConfigList>(item);
  if (!list) {
    LOG(ERROR) << path << " must list dictionary namespaces";
    return false;
  }
  set<string> seen{name_space};
  for (const auto& entry : *list) {
    const auto value = As<ConfigValue>(entry);
    const string ns = value ? value->str() : string();
    string dictionary;
    if (ns.empty() || ns.find_first_of("/@$") != string::npos ||
        !seen.insert(ns).second ||
        !config->GetRawString(ns + "/dictionary", &dictionary) ||
        dictionary.empty()) {
      LOG(ERROR) << "invalid or repeated word source '" << ns << "' in "
                 << path;
      return false;
    }
    sources->push_back({ns});
  }
  return true;
}

bool GetNativeTranslatorBindings(Config* config,
                                 vector<NativeTranslatorBinding>* bindings) {
  auto translators = config->GetList("engine/translators");
  if (!translators)
    return true;
  for (const auto& entry : *translators) {
    Ticket ticket(nullptr, "translator", Prescription(entry));
    const bool script = ticket.klass == "script_translator";
    const bool english = ticket.klass == "english_translator";
    const bool reverse = ticket.klass == "reverse_lookup_translator";
    if (!script && !english && !reverse && ticket.klass != "table_translator")
      continue;
    if (reverse && ticket.name_space == "translator")
      ticket.name_space = "reverse_lookup";
    const auto& ns = ticket.name_space;
    bindings->push_back({ns, !reverse});
    if (script) {
      vector<WordSourceConfig> sources;
      if (!LoadWordSources(config, ns, &sources))
        return false;
      for (const auto& source : sources) {
        const auto& name = source.name_space;
        bindings->push_back(
            {name, source.legacy_english ||
                       config->GetItem(name + "/user_dict") ||
                       config->GetItem(name + "/user_dict_mode")});
        if (config->GetItem(name + "/literal/dictionary"))
          bindings->push_back({name + "/literal", false});
      }
    }
    if (english && config->GetItem(ns + "/literal/dictionary"))
      bindings->push_back({ns + "/literal", false});
  }
  return true;
}

bool ValidateSchemaResources(Config* config) {
  Settings settings;
  if (!SettingGroupConfig::LoadGroups(config, &settings))
    return false;
  if (config->GetList("engine/translators")) {
    vector<NativeTranslatorBinding> bindings;
    if (!GetNativeTranslatorBindings(config, &bindings))
      return false;
    for (const auto& binding : bindings) {
      if (!ValidateTranslator(config, settings, binding.name_space)) {
        LOG(ERROR) << "invalid resource binding in " << binding.name_space;
        return false;
      }
    }
  } else if (!ValidateStandalone(config, settings, config->GetItem(""), "")) {
    return false;
  }
  if (auto filters = config->GetList("engine/filters")) {
    for (const auto& entry : *filters) {
      Ticket ticket(nullptr, "filter", Prescription(entry));
      if (ticket.klass == "rewriter") {
        const string ns =
            ticket.name_space == "filter" ? "rewriter" : ticket.name_space;
        if (!ValidateRewrite(config, settings, ns)) {
          LOG(ERROR) << "invalid resource binding in " << ns << "/data";
          return false;
        }
      }
    }
  }
  return true;
}

}  // namespace rime
