//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-05-08 GONG Chen <chen.sst@gmail.com>
//
#include <boost/algorithm/string.hpp>
#include <rime/schema.h>

namespace rime {

Schema::Schema() : schema_id_(".default") {
  config_.reset(Config::Require("config")->Create("default"));
  FetchUsefulConfigItems();
}

Schema::Schema(const string& schema_id) : schema_id_(schema_id) {
  config_.reset(boost::starts_with(schema_id_, ".")
                    ? Config::Require("config")->Create(schema_id.substr(1))
                    : Config::Require("schema")->Create(schema_id));
  FetchUsefulConfigItems();
}

void Schema::FetchUsefulConfigItems() {
  select_labels_.clear();
  if (!config_) {
    schema_name_ = schema_id_ + "?";
    return;
  }
  if (!config_->GetString("schema/name", &schema_name_)) {
    schema_name_ = schema_id_;
  }
  if (!config_->GetInt("menu/page_size", &page_size_) || page_size_ < 1) {
    page_size_ = 5;
  }
  if (!config_->GetString("menu/alternative_select_keys", &select_keys_))
    select_keys_.clear();
  if (an<ConfigList> labels =
          config_->GetList("menu/alternative_select_labels")) {
    select_labels_.reserve(labels->size());
    for (size_t i = 0; i < labels->size(); ++i) {
      an<ConfigValue> value = labels->GetValueAt(i);
      select_labels_.push_back(value ? value->str() : string());
    }
  }
  if (!config_->GetBool("menu/page_down_cycle", &page_down_cycle_))
    page_down_cycle_ = false;
}

Config* SchemaComponent::Create(const string& schema_id) {
  return config_component_->Create(schema_id + ".schema");
}

}  // namespace rime
