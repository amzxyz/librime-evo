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
  for (const auto& choice : setting.options) {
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
  for (const auto& choice : setting->options)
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
  string aux;
  if (config->GetString(ns + "/aux", &aux)) {
    if (const auto* setting = ReferencedSetting(settings, aux)) {
      if (setting->mode != SettingGroupConfig::kSingle ||
          setting->resource_type != "auxiliary")
        return false;
      for (const auto& choice : setting->options) {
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

bool ValidateSchemaResources(Config* config) {
  Settings settings;
  if (!SettingGroupConfig::LoadGroups(config, &settings))
    return false;
  auto translators = config->GetList("engine/translators");
  if (translators) {
    for (const auto& entry : *translators) {
      Ticket ticket(nullptr, "translator", Prescription(entry));
      if (ticket.klass != "script_translator" &&
          ticket.klass != "r10n_translator" &&
          ticket.klass != "table_translator" &&
          ticket.klass != "reverse_lookup_translator")
        continue;
      const string ns = ticket.klass == "reverse_lookup_translator" &&
                                ticket.name_space == "translator"
                            ? "reverse_lookup"
                            : ticket.name_space;
      if (!ValidateTranslator(config, settings, ns)) {
        LOG(ERROR) << "invalid resource binding in " << ns;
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
