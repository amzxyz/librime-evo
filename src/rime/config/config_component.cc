//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-04-06 Zou Xu <zouivex@gmail.com>
//

#include <string_view>
#include <utility>
#include <rime/resource.h>
#include <rime/service.h>
#include <rime/config/config_component.h>
#include <rime/config/config_compiler.h>
#include <rime/config/config_data.h>
#include <rime/config/config_types.h>
#include <rime/config/plugins.h>
#include <rime/config/resource_config.h>
#include <rime/context.h>

namespace rime {

namespace {
bool IsStaticConfigSection(std::string_view name) {
  return name == "build" || name == "runtime_settings";
}
}  // namespace

Config::Config() : ConfigItemRef(nullptr), data_(New<ConfigData>()) {
  ConfigItemRef::data_ = data_.get();
}

Config::~Config() = default;

Config::Config(an<ConfigData> data) : ConfigItemRef(data.get()), data_(data) {}

bool Config::Save() {
  return data_->Save();
}

bool Config::LoadFromStream(std::istream& stream) {
  return data_->LoadFromStream(stream);
}

bool Config::SaveToStream(std::ostream& stream) {
  return data_->SaveToStream(stream);
}

bool Config::LoadFromFile(const path& file_path) {
  return data_->LoadFromFile(file_path, nullptr);
}

bool Config::SaveToFile(const path& file_path) {
  return data_->SaveToFile(file_path);
}

bool Config::build_succeeded() const {
  return data_->build_succeeded;
}

bool Config::IsNull(const string& path) {
  auto p = GetItem(path);
  return !p || p->type() == ConfigItem::kNull;
}

bool Config::IsValue(const string& path) {
  auto p = GetItem(path);
  return !p || p->type() == ConfigItem::kScalar;
}

bool Config::IsList(const string& path) {
  auto p = GetItem(path);
  return !p || p->type() == ConfigItem::kList;
}

bool Config::IsMap(const string& path) {
  auto p = GetItem(path);
  return !p || p->type() == ConfigItem::kMap;
}

bool Config::GetBool(const string& path, bool* value) {
  auto p = GetValue(path);
  return p && p->GetBool(value);
}

bool Config::GetInt(const string& path, int* value) {
  auto p = GetValue(path);
  return p && p->GetInt(value);
}

bool Config::GetDouble(const string& path, double* value) {
  auto p = GetValue(path);
  return p && p->GetDouble(value);
}

bool Config::GetString(const string& path, string* value) {
  auto p = GetValue(path);
  return p && p->GetString(value);
}

bool Config::GetResource(const string& path, string* value) {
  string name;
  if (!value || !GetString(path, &name) || name.empty() ||
      !ResolveConfigResource(this, path, &name))
    return false;
  *value = std::move(name);
  return true;
}

size_t Config::GetListSize(const string& path) {
  DLOG(INFO) << "read: " << path;
  auto list = GetList(path);
  return list ? list->size() : 0;
}

an<ConfigItem> Config::GetItem(const string& path) {
  DLOG(INFO) << "read: " << path;
  if (!context_)
    return GetRawItem(path);
  const auto first = path.find_first_not_of('/');
  if (first != string::npos) {
    auto key = std::string_view(path).substr(first);
    if (IsStaticConfigSection(key.substr(0, key.find('/'))))
      return GetRawItem(path);
  }
  auto item = data_->Traverse(path, [this](an<ConfigItem> node) {
    return ResolveSetting(std::move(node));
  });
  return ResolveSettings(std::move(item), first == string::npos);
}

an<ConfigValue> Config::GetValue(const string& path) {
  return As<ConfigValue>(GetItem(path));
}

an<ConfigList> Config::GetList(const string& path) {
  return As<ConfigList>(GetItem(path));
}

an<ConfigMap> Config::GetMap(const string& path) {
  return As<ConfigMap>(GetItem(path));
}

an<ConfigItem> Config::GetRawItem(const string& path) {
  return data_->Traverse(path);
}

bool Config::GetRawString(const string& path, string* value) {
  auto item = As<ConfigValue>(GetRawItem(path));
  return item && item->GetString(value);
}

Config::SettingReads Config::TrackSettingReads(const function<void()>& read) {
  SettingReads reads;
  if (context_ && !context_->setting_groups().empty())
    reads = New<set<string>>();
  SettingReadScope scope(this, reads);
  read();
  return reads;
}

Config::SettingReadScope::SettingReadScope(Config* config,
                                           const SettingReads& reads)
    : config_(reads ? config : nullptr) {
  if (config_)
    previous_ = std::exchange(config_->setting_reads_, reads);
}

Config::SettingReadScope::~SettingReadScope() {
  if (config_)
    config_->setting_reads_ = std::move(previous_);
}

an<ConfigItem> Config::ResolveSetting(an<ConfigItem> item) {
  auto value = As<ConfigValue>(item);
  string group;
  if (!value || !ParseSettingReference(value->str(), &group))
    return item;
  if (setting_reads_)
    setting_reads_->insert(group);
  return context_->setting_item(group);
}

an<ConfigItem> Config::ResolveSettings(an<ConfigItem> item, bool root) {
  if (!item)
    return nullptr;
  if (item->type() == ConfigItem::kScalar)
    return ResolveSetting(std::move(item));
  if (auto list = As<ConfigList>(item)) {
    an<ConfigList> resolved;
    for (size_t i = 0; i < list->size(); ++i) {
      auto child = list->GetAt(i);
      auto value = ResolveSettings(child);
      if (value != child) {
        if (!resolved)
          resolved = New<ConfigList>(*list);
        resolved->SetAt(i, std::move(value));
      }
    }
    return resolved ? resolved : item;
  }
  if (auto map = As<ConfigMap>(item)) {
    an<ConfigMap> resolved;
    for (const auto& entry : *map) {
      if (root && IsStaticConfigSection(entry.first))
        continue;
      auto value = ResolveSettings(entry.second);
      if (value != entry.second) {
        if (!resolved)
          resolved = New<ConfigMap>(*map);
        resolved->Set(entry.first, std::move(value));
      }
    }
    return resolved ? resolved : item;
  }
  return item;
}

bool Config::SetBool(const string& path, bool value) {
  return SetItem(path, New<ConfigValue>(value));
}

bool Config::SetInt(const string& path, int value) {
  return SetItem(path, New<ConfigValue>(value));
}

bool Config::SetDouble(const string& path, double value) {
  return SetItem(path, New<ConfigValue>(value));
}

bool Config::SetString(const string& path, const char* value) {
  return SetItem(path, New<ConfigValue>(value));
}

bool Config::SetString(const string& path, const string& value) {
  return SetItem(path, New<ConfigValue>(value));
}

bool Config::SetItem(const string& path, an<ConfigItem> item) {
  return data_->TraverseWrite(path, item);
}

an<ConfigItem> Config::GetItem() const {
  return data_->root;
}

void Config::SetItem(an<ConfigItem> item) {
  data_->root = item;
  set_modified();
}

const ResourceType ConfigResourceProvider::kDefaultResourceType = {"config", "",
                                                                   ".yaml"};

ResourceResolver* ConfigResourceProvider::CreateResourceResolver(
    const ResourceType& resource_type) {
  return Service::instance().CreateResourceResolver(resource_type);
}

const ResourceType DeployedConfigResourceProvider::kDefaultResourceType = {
    "compiled_config", "", ".yaml"};

ResourceResolver* DeployedConfigResourceProvider::CreateResourceResolver(
    const ResourceType& resource_type) {
  return Service::instance().CreateDeployedResourceResolver(resource_type);
}

const ResourceType UserConfigResourceProvider::kDefaultResourceType = {
    "user_config", "", ".yaml"};

ResourceResolver* UserConfigResourceProvider::CreateResourceResolver(
    const ResourceType& resource_type) {
  return Service::instance().CreateUserSpecificResourceResolver(resource_type);
}

ConfigComponentBase::ConfigComponentBase(ResourceResolver* resource_resolver)
    : resource_resolver_(resource_resolver) {}

ConfigComponentBase::~ConfigComponentBase() = default;

Config* ConfigComponentBase::Create(const string& file_name) {
  return new Config(GetConfigData(file_name));
}

an<ConfigData> ConfigComponentBase::GetConfigData(const string& file_name) {
  auto config_id = resource_resolver_->ToResourceId(file_name);
  // keep a weak reference to the shared config data in the component
  weak<ConfigData>& wp(cache_[config_id]);
  if (wp.expired()) {  // create a new copy and load it
    auto data = LoadConfig(config_id);
    wp = data;
    return data;
  }
  // obtain the shared copy
  return wp.lock();
}

an<ConfigData> ConfigLoader::LoadConfig(ResourceResolver* resource_resolver,
                                        const string& config_id) const {
  auto data = New<ConfigData>();
  data->LoadFromFile(resource_resolver->ResolvePath(config_id), nullptr);
  data->set_auto_save(auto_save_);
  return data;
}

ConfigBuilder::ConfigBuilder() = default;

ConfigBuilder::~ConfigBuilder() = default;

void ConfigBuilder::InstallPlugin(ConfigCompilerPlugin* plugin) {
  plugins_.push_back(the<ConfigCompilerPlugin>(plugin));
}

template <class Container>
struct MultiplePlugins : ConfigCompilerPlugin {
  Container& plugins;

  MultiplePlugins(Container& _plugins) : plugins(_plugins) {}
  bool ReviewCompileOutput(ConfigCompiler* compiler,
                           an<ConfigResource> resource) override {
    return ReviewedByAll(&ConfigCompilerPlugin::ReviewCompileOutput, compiler,
                         resource);
  }
  bool ReviewLinkOutput(ConfigCompiler* compiler,
                        an<ConfigResource> resource) override {
    return ReviewedByAll(&ConfigCompilerPlugin::ReviewLinkOutput, compiler,
                         resource);
  }
  using Reviewer = bool (ConfigCompilerPlugin::*)(ConfigCompiler* compiler,
                                                  an<ConfigResource> resource);
  bool ReviewedByAll(Reviewer reviewer,
                     ConfigCompiler* compiler,
                     an<ConfigResource> resource);
};

template <class Container>
bool MultiplePlugins<Container>::ReviewedByAll(Reviewer reviewer,
                                               ConfigCompiler* compiler,
                                               an<ConfigResource> resource) {
  for (const auto& plugin : plugins) {
    if (!((*plugin).*reviewer)(compiler, resource))
      return false;
  }
  return true;
}

an<ConfigData> ConfigBuilder::LoadConfig(ResourceResolver* resource_resolver,
                                         const string& config_id) {
  MultiplePlugins<decltype(plugins_)> multiple_plugins(plugins_);
  ConfigCompiler compiler(resource_resolver, &multiple_plugins);
  auto resource = compiler.Compile(config_id);
  resource->data->build_succeeded = resource->loaded && compiler.Link(resource);
  if (!resource->data->build_succeeded)
    LOG(ERROR) << "error building config: " << config_id;
  return resource->data;
}

}  // namespace rime
