// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/config.h>
#include <rime/dict/prism_config.h>

namespace rime {

bool PrismConfig::Load(Config* schema, const string& name_space) {
  return Load(schema, name_space, nullptr);
}

bool PrismConfig::Load(Config* schema,
                       const string& name_space,
                       const map<string, SettingGroupConfig>* groups,
                       const string* validation_dictionary) {
  name.clear();
  selections.clear();
  setting.clear();
  default_selection.clear();
  auto settings =
      schema ? As<ConfigMap>(schema->GetRawItem(name_space)) : nullptr;
  if (!settings)
    return true;
  if (settings->HasKey("prism") && settings->HasKey("prisms")) {
    LOG(ERROR) << name_space
               << ": prism and prisms cannot be configured together";
    return false;
  }
  if (!settings->HasKey("prism") && !settings->HasKey("prisms"))
    return true;
  string dictionary;
  if (validation_dictionary) {
    dictionary = *validation_dictionary;
  } else {
    schema->GetString(name_space + "/dictionary", &dictionary);
    if (!ResolveResourceReference(schema, "dictionary", &dictionary))
      return false;
  }
  if (settings->HasKey("prism")) {
    auto value = settings->GetValue("prism");
    if (!value || !value->GetString(&name)) {
      LOG(ERROR) << name_space << "/prism must be a string";
      return false;
    }
    if (ParseSettingReference(name, &setting)) {
      SettingGroupConfig fallback;
      const auto* types =
          SettingGroupConfig::Find(schema, setting, groups, &fallback);
      if (!types || types->mode != SettingGroupConfig::kSingle ||
          types->resource_type != "prism")
        return false;
      for (size_t i = 0; i < types->PossibleValues().size(); ++i) {
        const auto& choice = types->PossibleValues()[i];
        string resource = "$" + choice.value;
        if (!ResolvePrismReference(schema, dictionary, &resource)) {
          LOG(ERROR) << "invalid binding " << name_space << "/prism: " << name
                     << " -> runtime_settings/" << setting << "/values/@" << i
                     << "/value ($" << choice.value << "); missing build/$"
                     << dictionary << "/prism/$" << choice.value
                     << ". Declare the resource or remove the choice.";
          return false;
        }
        selections.push_back({resource, choice.value, choice.label});
      }
      default_selection = types->output_default;
      name.clear();
    } else if (!ResolvePrismReference(schema, dictionary, &name)) {
      return false;
    }
  }
  if (!settings->HasKey("prisms"))
    return true;
  auto list = schema->GetList(name_space + "/prisms");
  if (!list || list->empty()) {
    LOG(ERROR) << name_space << "/prisms must be a nonempty list";
    return false;
  }
  for (const auto& item : *list) {
    auto entry = As<ConfigMap>(item);
    auto prism = entry ? entry->GetValue("name") : nullptr;
    auto option = entry ? entry->GetValue("option") : nullptr;
    Selection selection;
    if (!prism || !option || !prism->GetString(&selection.name) ||
        !option->GetString(&selection.option) || selection.name.empty() ||
        selection.option.empty()) {
      LOG(ERROR) << name_space
                 << "/prisms entries require nonempty name and option";
      return false;
    }
    if (!ResolvePrismReference(schema, dictionary, &selection.name))
      return false;
    selections.push_back(std::move(selection));
  }
  return true;
}

}  // namespace rime
