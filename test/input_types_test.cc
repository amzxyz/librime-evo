//
// Copyright RIME Developers
// Distributed under the BSD License
//

#include <gtest/gtest.h>
#include <fstream>
#include <sstream>
#include <cstdio>

#include <rime/config.h>
#include <rime/config/config_data.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/registry.h>
#include <rime/schema.h>
#include <rime/translation.h>
#include <rime/translator.h>
#include <rime_api.h>

namespace rime {
namespace {

class InputTypesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    the<Config> user(Config::Require("user_config")->Create("user"));
    ASSERT_TRUE(
        user->SetString("var/type_groups/input_types_test/input_types", ""));
    engine_.reset(Engine::Create());
    auto* config = new Config;
    std::istringstream stream(R"yaml(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $zrm
    values:
      - {value: $zrm, label: 自然码}
      - {value: $pinyin, label: 全拼}

)yaml");
    ASSERT_TRUE(config->LoadFromStream(stream));
    engine_->ApplySchema(new Schema("input_types_test", config));
  }

  the<Engine> engine_;
};

TEST_F(InputTypesTest, DefaultsToFirstInputType) {
  EXPECT_FALSE(engine_->context()->setting_selected("input_types", "pinyin"));
  EXPECT_TRUE(engine_->context()->setting_selected("input_types", "zrm"));
}

TEST_F(InputTypesTest, SelectingInputTypeClearsOtherTypes) {
  ASSERT_TRUE(engine_->SelectSetting("input_types", {"pinyin"}));

  EXPECT_TRUE(engine_->context()->setting_selected("input_types", "pinyin"));
  EXPECT_FALSE(engine_->context()->setting_selected("input_types", "zrm"));

  ASSERT_TRUE(engine_->SelectSetting("input_types", {"zrm"}));

  EXPECT_FALSE(engine_->context()->setting_selected("input_types", "pinyin"));
  EXPECT_TRUE(engine_->context()->setting_selected("input_types", "zrm"));
}

class InputTypeQueryCounter : public Translator {
 public:
  explicit InputTypeQueryCounter(const Ticket& ticket) : Translator(ticket) {}

  an<Translation> Query(const string& input, const Segment& segment) override {
    ++queries;
    return New<UniqueTranslation>(
        New<SimpleCandidate>("test", segment.start, segment.end, input));
  }

  inline static size_t queries = 0;
};

TEST_F(InputTypesTest, SwitchingRecomposesOnceAfterTheRadioGroupSettles) {
  auto& registry = Registry::instance();
  registry.Register("input_type_counter", new Component<InputTypeQueryCounter>);
  auto* schema = engine_->schema();
  auto* config = schema->config();
  auto segmentors = New<ConfigList>();
  segmentors->Append(New<ConfigValue>("abc_segmentor"));
  config->SetItem("engine/segmentors", segmentors);
  auto translators = New<ConfigList>();
  translators->Append(New<ConfigValue>("input_type_counter"));
  config->SetItem("engine/translators", translators);
  engine_->ApplySchema(schema);
  engine_->context()->set_input("ni");
  InputTypeQueryCounter::queries = 0;
  ASSERT_TRUE(engine_->SelectSetting("input_types", {"pinyin"}));
  EXPECT_EQ(1u, InputTypeQueryCounter::queries);
  EXPECT_TRUE(engine_->context()->setting_selected("input_types", "pinyin"));
  EXPECT_FALSE(engine_->context()->setting_selected("input_types", "zrm"));
  engine_.reset();
  registry.Unregister("input_type_counter");
}

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST(TypeGroupsTest, ConfigBindingsResolvePerSessionWithoutChangingSource) {
  const string id = "runtime_config_binding_test";
  const string setting_path = "var/type_groups/" + id;
  the<Config> user(Config::Require("user_config")->Create("user"));
  ASSERT_TRUE(user->SetItem(setting_path, nullptr));
  auto data = New<ConfigData>();
  std::istringstream yaml(R"YAML(runtime_settings:
  rows:
    mode: single
    values: [{value: 5}, {value: 9}]
  correction:
    mode: single
    values: [{value: false}, {value: true}]
  labels:
    mode: multiple
    values: [{value: a}, {value: b}]
demo:
  fixed: true
  enabled: ${correction}
  labels: ${labels}
  text: 'prefix ${rows}'
  missing: ${unknown}
menu:
  page_size: ${rows}
)YAML");
  ASSERT_TRUE(data->LoadFromStream(yaml));
  the<Engine> first(Engine::Create());
  the<Engine> second(Engine::Create());
  first->ApplySchema(new Schema(id, new Config(data)));
  second->ApplySchema(new Schema(id, new Config(data)));
  Config source(data);
  auto* config = first->schema()->config();
  bool flag = true;
  ASSERT_TRUE(config->GetBool("demo/enabled", &flag));
  EXPECT_FALSE(flag);
  ASSERT_TRUE(config->GetBool("demo/fixed", &flag));
  EXPECT_TRUE(flag);
  EXPECT_TRUE(config->IsNull("demo/missing"));
  ASSERT_TRUE(config->GetList("demo/labels"));
  EXPECT_EQ(0u, config->GetListSize("demo/labels"));
  EXPECT_EQ(5, first->schema()->page_size());

  ASSERT_TRUE(first->SelectSetting("correction", {"true"}));
  ASSERT_TRUE(first->SelectSetting("labels", {"b"}));
  ASSERT_TRUE(first->SelectSetting("rows", {"9"}));
  ASSERT_TRUE(config->GetBool("demo/enabled", &flag));
  EXPECT_TRUE(flag);
  auto demo = config->GetMap("demo");
  ASSERT_TRUE(demo && demo->GetValue("enabled"));
  EXPECT_EQ("true", demo->GetValue("enabled")->str());
  string value;
  ASSERT_TRUE(config->GetString("demo/labels/@0", &value));
  EXPECT_EQ("b", value);
  ASSERT_TRUE(config->GetString("demo/text", &value));
  EXPECT_EQ("prefix ${rows}", value);
  double scalar = 0.0;
  ASSERT_TRUE(config->GetDouble("menu/page_size", &scalar));
  EXPECT_DOUBLE_EQ(9.0, scalar);
  EXPECT_EQ(9, first->schema()->page_size());
  EXPECT_EQ(5, second->schema()->page_size());
  ASSERT_TRUE(second->schema()->config()->GetBool("demo/enabled", &flag));
  EXPECT_FALSE(flag);
  ASSERT_TRUE(source.GetString("menu/page_size", &value));
  EXPECT_EQ("${rows}", value);
  EXPECT_TRUE(source.IsValue("demo/labels"));

  ASSERT_TRUE(user->SetItem(setting_path, nullptr));
  EXPECT_TRUE(user->Save());
}
#endif

TEST(TypeGroupsTest, TypeChoicesPersistButOrdinarySwitchesReset) {
  const string id = "type_reset_test";
  const string path = "var/type_groups/" + id;
  the<Config> user(Config::Require("user_config")->Create("user"));
  ASSERT_TRUE(user->SetItem(path, nullptr));
  auto schema = [&]() {
    auto* config = new Config;
    std::istringstream data(R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin}
      - {value: $zrm}
  aux_types:
    type: auxiliary
    mode: single
    default: $aux_primary
    values:
      - {value: $aux_primary}
      - {value: $aux_zrm}
switches:
  - name: test_toggle
    reset: 1
    states: [off, on]
  - options: [test_radio_a, test_radio_b]
    reset: 1
    states: [A, B]
)YAML");
    EXPECT_TRUE(config->LoadFromStream(data));
    return new Schema(id, config);
  };
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(schema());
  auto* context = engine->context();
  EXPECT_TRUE(context->setting_selected("input_types", "pinyin"));
  EXPECT_TRUE(context->setting_selected("aux_types", "aux_primary"));
  EXPECT_TRUE(context->get_option("test_toggle"));
  EXPECT_FALSE(context->get_option("test_radio_a"));
  EXPECT_TRUE(context->get_option("test_radio_b"));
  ASSERT_TRUE(engine->SelectSetting("input_types", {"zrm"}));
  ASSERT_TRUE(engine->SelectSetting("aux_types", {"aux_zrm"}));
  context->set_option("test_toggle", false);
  context->set_option("test_radio_a", true);
  context->set_option("test_radio_b", false);
  engine->ApplySchema(schema());
  EXPECT_TRUE(context->setting_selected("input_types", "zrm"));
  EXPECT_TRUE(context->setting_selected("aux_types", "aux_zrm"));
  EXPECT_TRUE(context->get_option("test_toggle"));
  EXPECT_FALSE(context->get_option("test_radio_a"));
  EXPECT_TRUE(context->get_option("test_radio_b"));
  ASSERT_TRUE(user->SetItem(path, nullptr));
  EXPECT_TRUE(user->Save());
}

TEST(TypeGroupsTest, RemovedChoiceFallsBackToFirstOption) {
  const string id = "removed_type_test";
  const string path = "var/type_groups/" + id + "/input_types";
  the<Config> user(Config::Require("user_config")->Create("user"));
  ASSERT_TRUE(user->SetString(path, "zrm"));
  auto* config = new Config;
  std::istringstream data(R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin}
      - {value: $flypy}
)YAML");
  ASSERT_TRUE(config->LoadFromStream(data));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema(id, config));
  EXPECT_TRUE(engine->context()->setting_selected("input_types", "pinyin"));
  // Restoring a default does not save until the user explicitly selects it.
  EXPECT_EQ("zrm", user->GetValue(path)->str());
  ASSERT_TRUE(user->SetItem(path, nullptr));
  EXPECT_TRUE(user->Save());
}

TEST(TypeGroupsTest, ApiEnumeratesDisplayReadyOptions) {
  const string id = "type_options_api_test";
  const string filename = id + ".schema.yaml";
  {
    std::ofstream file(filename);
    file << R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin, label: 全拼}
      - {value: $zrm}
  aux_types:
    type: auxiliary
    mode: single
    default: $aux_primary
    values:
      - {value: $aux_primary, label: 主辅助}
      - {value: $aux_zrm, label: ""}
  detail:
    mode: boolean
    visible_if: {input_types: $zrm}
schema: {schema_id: type_options_api_test}
)YAML";
    ASSERT_TRUE(file.good());
  }
  auto* api = rime_get_api();
  the<Config> user(Config::Require("user_config")->Create("user"));
  const string path = "var/type_groups/" + id;
  ASSERT_TRUE(user->SetItem(path, nullptr));
  ASSERT_TRUE(user->Save());
  auto visible = [&] {
    RimeStringList groups{};
    EXPECT_TRUE(api->get_settings(id.c_str(), &groups));
    set<string> names;
    for (size_t i = 0; i < groups.size; ++i)
      names.insert(groups.list[i]);
    api->free_string_list(&groups);
    return names.count("detail") != 0;
  };
  EXPECT_FALSE(visible());
  RimeTypeOption* items = nullptr;
  size_t count = 0;
  ASSERT_TRUE(
      api->get_type_options(0, id.c_str(), "input_types", &items, &count));
  ASSERT_EQ(2u, count);
  EXPECT_STREQ("pinyin", items[0].option);
  EXPECT_STREQ("全拼", items[0].label);
  EXPECT_TRUE(items[0].selected);
  EXPECT_STREQ("zrm", items[1].label);
  EXPECT_FALSE(items[1].selected);
  api->free_type_options(items, count);
  ASSERT_TRUE(api->select_type_option(0, id.c_str(), "aux_types", "aux_zrm"));
  ASSERT_TRUE(
      api->get_type_options(0, id.c_str(), "aux_types", &items, &count));
  ASSERT_EQ(2u, count);
  EXPECT_STREQ("主辅助", items[0].label);
  EXPECT_FALSE(items[0].selected);
  EXPECT_STREQ("aux_zrm", items[1].label);
  EXPECT_TRUE(items[1].selected);
  api->free_type_options(items, count);
  EXPECT_FALSE(api->get_type_options(0, id.c_str(), "unknown", &items, &count));
  EXPECT_EQ(nullptr, items);
  EXPECT_EQ(0u, count);

  const auto session = api->create_session();
  ASSERT_NE(0u, session);
  ASSERT_TRUE(api->select_schema(session, id.c_str()));
  ASSERT_TRUE(
      api->select_type_option(session, id.c_str(), "input_types", "zrm"));
  EXPECT_TRUE(visible());
  RimeSettingMode mode = kRimeSettingBoolean;
  RimeSettingValue* values = nullptr;
  EXPECT_TRUE(api->get_setting(session, id.c_str(), "input_types", &mode,
                               &values, &count));
  EXPECT_EQ(kRimeSettingSingle, mode);
  EXPECT_EQ(2u, count);
  if (count == 2) {
    EXPECT_FALSE(values[0].selected);
    EXPECT_TRUE(values[1].selected);
  }
  api->free_setting_values(values, count);
  api->destroy_session(session);
  ASSERT_TRUE(user->SetItem(path, nullptr));
  EXPECT_TRUE(user->Save());
  std::remove(filename.c_str());
}

TEST(TypeGroupsTest, CandidateEditRejectsMissingTarget) {
  auto* api = rime_get_api();
  EXPECT_FALSE(api->edit_candidate(0, 0, True, "manual_up"));
  const auto session = api->create_session();
  ASSERT_NE(0u, session);
  EXPECT_FALSE(api->edit_candidate(session, 0, True, "auto_delete"));
  EXPECT_FALSE(api->edit_candidate(session, 0, False, "manual_delete"));
  EXPECT_FALSE(api->edit_candidate(session, 0, False, "manual_down"));
  EXPECT_FALSE(api->edit_candidate(session, 0, False, "unknown"));
  EXPECT_FALSE(api->edit_candidate(session, 0, False, nullptr));
  api->destroy_session(session);
}

TEST(TypeGroupsTest, IndependentGroupsPersistAcrossSessions) {
  const string schema_id = "saved_type_groups_test";
  const string path = "var/type_groups/" + schema_id;
  the<Config> user(Config::Require("user_config")->Create("user"));
  ASSERT_TRUE(user->SetItem(path, nullptr));
  auto schema = [&]() {
    auto* config = new Config;
    std::istringstream data(R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin}
      - {value: $flypy}
  aux_types:
    type: auxiliary
    mode: single
    default: $aux_primary
    values:
      - {value: $aux_primary}
      - {value: $aux_zrm}
)YAML");
    EXPECT_TRUE(config->LoadFromStream(data));
    return new Schema(schema_id, config);
  };
  {
    the<Engine> engine(Engine::Create());
    engine->ApplySchema(schema());
    EXPECT_TRUE(engine->context()->setting_selected("input_types", "pinyin"));
    EXPECT_TRUE(
        engine->context()->setting_selected("aux_types", "aux_primary"));
    ASSERT_TRUE(engine->SelectSetting("input_types", {"flypy"}));
    ASSERT_TRUE(engine->SelectSetting("aux_types", {"aux_zrm"}));
    EXPECT_TRUE(engine->context()->setting_selected("input_types", "flypy"));
    EXPECT_TRUE(engine->context()->setting_selected("aux_types", "aux_zrm"));
    EXPECT_FALSE(
        engine->context()->setting_selected("aux_types", "aux_primary"));
  }
  {
    the<Engine> engine(Engine::Create());
    engine->ApplySchema(schema());
    EXPECT_TRUE(engine->context()->setting_selected("input_types", "flypy"));
    EXPECT_TRUE(engine->context()->setting_selected("aux_types", "aux_zrm"));
    EXPECT_FALSE(engine->context()->setting_selected("input_types", "pinyin"));
    EXPECT_FALSE(
        engine->context()->setting_selected("aux_types", "aux_primary"));
    EXPECT_FALSE(engine->SelectSetting("aux_types", {}));
    EXPECT_TRUE(engine->context()->setting_selected("aux_types", "aux_zrm"));
  }
  ASSERT_TRUE(user->SetItem(path, nullptr));
  EXPECT_TRUE(user->Save());
}
TEST(TypeGroupsTest, TypedSettingsPersistValuesNotOptions) {
  const string id = "typed_settings_test";
  const string path = "var/type_groups/" + id;
  the<Config> user(Config::Require("user_config")->Create("user"));
  ASSERT_TRUE(user->SetItem(path, nullptr));
  auto make_schema = [&]() {
    auto* config = new Config;
    std::istringstream data(R"YAML(
runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin}
      - {value: $zrm}
  feature:
    mode: boolean
    default: true
  categories:
    mode: multiple
    values: [{value: a}, {value: b}, {value: c}]
    default: [a]
)YAML");
    EXPECT_TRUE(config->LoadFromStream(data));
    return new Schema(id, config);
  };
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(make_schema());
  auto* ctx = engine->context();
  EXPECT_TRUE(ctx->setting_selected("feature", "true"));
  EXPECT_TRUE(ctx->setting_selected("categories", "a"));
  EXPECT_FALSE(ctx->get_option("pinyin"));
  ctx->set_option("zrm", true);
  EXPECT_TRUE(ctx->setting_selected("input_types", "pinyin"));
  ASSERT_TRUE(engine->SelectSetting("input_types", {"zrm"}));
  ASSERT_TRUE(engine->SelectSetting("feature", {"false"}));
  ASSERT_TRUE(engine->SelectSetting("categories", {"b", "a"}));
  EXPECT_FALSE(engine->SelectSetting("categories", {"unknown"}));
  EXPECT_FALSE(engine->SelectSetting("categories", {"a", "a"}));
  EXPECT_FALSE(engine->SelectSetting("input_types", {"zrm", "pinyin"}));
  EXPECT_EQ((vector<string>{"a", "b"}), ctx->setting_values("categories"));
  ASSERT_TRUE(engine->SelectSetting("categories", {}));
  engine->ApplySchema(make_schema());
  EXPECT_TRUE(ctx->setting_selected("input_types", "zrm"));
  EXPECT_TRUE(ctx->setting_selected("feature", "false"));
  EXPECT_TRUE(ctx->setting_values("categories").empty());
  auto saved = user->GetList(path + "/categories");
  ASSERT_TRUE(saved);
  EXPECT_TRUE(saved->empty());
  ASSERT_TRUE(user->SetItem(path, nullptr));
  EXPECT_TRUE(user->Save());
}
}  // namespace
}  // namespace rime
