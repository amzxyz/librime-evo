// Copyright RIME Developers
// Distributed under the BSD License
#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <rime/dict/dict_compiler.h>
#include <rime/context.h>

using namespace rime;

TEST(CodeChoiceTest, ReplaceInputPreservesSuffixAndNotifiesOnce) {
  Context context;
  context.set_input("64426tail");
  context.set_caret_pos(5);
  int updates = 0;
  context.update_notifier().connect([&](Context*) { ++updates; });
  EXPECT_TRUE(context.ReplaceInput(0, 2, "ni'"));
  EXPECT_EQ("ni'426tail", context.input());
  EXPECT_EQ(6, context.caret_pos());
  EXPECT_EQ(1, updates);
  EXPECT_FALSE(context.ReplaceInput(6, 8, "x"));
  EXPECT_FALSE(context.ReplaceInput(0, 3, "ni'"));
  EXPECT_EQ(1, updates);
}

TEST(CodeChoiceTest, NextLayerUsesCompiledKeysAndOriginalCodes) {
  constexpr auto kSchema = "choice_layers_test";
  const path schema_path("choice_layers_test.schema.yaml");
  std::ofstream(schema_path.c_str()) << R"YAML(schema:
  schema_id: choice_layers_test
  name: Code choice layers
engine:
  segmentors: [abc_segmentor]
  translators: [script_translator]
speller:
  alphabet: "abcdefghijklmnopqrstuvwxyz0123456789"
  delimiter: "'"
translator:
  dictionary: choice_layers_test
  user_dict_mode: off
  fuzzy: ${fuzzy_types}
runtime_settings:
  fuzzy_types:
    mode: multiple
    default: []
    values:
      - {value: variant, label: Variant}
build:
  $choice_layers_test:
    type: dictionary
    prism:
      - derive/^[mn][a-d]$/64/shared_key
      - derive/^[mn]a$/640/shared_key
      - derive/^m[a-d]$/mi/
      - derive/^n[a-d]$/ni/
      - xform/^ma$/m0/
      - xform/^mb$/m7/
      - xform/^mc$/m8/
      - xform/^md$/m9/
      - xform/^na$/n0/
      - xform/^nb$/n7/
      - xform/^nc$/n8/
      - xform/^nd$/n9/
      - fuzzy/^xc$/m0/variant
)YAML";
  std::ofstream("choice_layers_test.dict.yaml") << R"DICT(---
name: choice_layers_test
version: "1.0"
use_preset_vocabulary: false
...
一	ma	100
二	mb	100
三	mc	100
四	md	100
五	na	100
六	nb	100
七	nc	100
八	nd	100
九	xc	100
)DICT";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path));
  auto* api = rime_get_api();
  RimeStringList paths{};
  ASSERT_TRUE(api->prewarm_schema(kSchema, &paths));
  api->free_string_list(&paths);
  size_t polls = 0;
  auto cancel = [](void* opaque) -> Bool {
    return ++*static_cast<size_t*>(opaque) >= 3;
  };
  EXPECT_FALSE(
      api->prewarm_schema_interruptible(kSchema, &paths, True, cancel, &polls));
  EXPECT_EQ(0u, paths.size);
  EXPECT_EQ(nullptr, paths.list);
  ASSERT_TRUE(api->prewarm_schema_with_code_choices(kSchema, &paths));
  bool has_prism = false;
  for (size_t i = 0; i < paths.size; ++i) {
    has_prism |=
        path(paths.list[i]).filename() == "choice_layers_test.prism.bin";
  }
  api->free_string_list(&paths);
  EXPECT_TRUE(has_prism);
  EXPECT_FALSE(std::filesystem::exists("choice_layers_test.userdb"));
  const auto session_id = api->create_session();
  ASSERT_NE(0u, session_id);
  ASSERT_TRUE(api->select_schema(session_id, kSchema));
  api->set_option(session_id, "ascii_mode", False);
  ASSERT_TRUE(
      api->select_setting(session_id, kSchema, "fuzzy_types", nullptr, 0));
  RimeCodeChoiceDetail* layer = nullptr;
  size_t count = 0;
  ASSERT_TRUE(api->set_input(session_id, "640"));
  ASSERT_TRUE(api->get_code_choice_details(session_id, &layer, &count));
  ASSERT_EQ(2u, count);
  EXPECT_STREQ("m0", layer[0].choice.label);
  EXPECT_STREQ("n0", layer[1].choice.label);
  api->free_code_choice_details(layer, count);

  ASSERT_TRUE(api->set_input(session_id, "64"));
  EXPECT_FALSE(api->select_code_choice(session_id, 0, 2, "640'"));
  ASSERT_TRUE(api->get_code_choice_details(session_id, &layer, &count));
  ASSERT_EQ(2u, count);
  EXPECT_STREQ("mi", layer[0].choice.label);
  EXPECT_EQ(nullptr, layer[0].display_code);
  EXPECT_EQ(nullptr, layer[1].display_code);
  EXPECT_STREQ("ni", layer[1].choice.label);
  api->free_code_choice_details(layer, count);

  ASSERT_TRUE(api->prepare_code_choice_layers(session_id));
  api->release_prewarm();
  ASSERT_TRUE(api->prepare_code_choice_layers(session_id));
  ASSERT_TRUE(api->get_code_choice_details(session_id, &layer, &count));
  ASSERT_EQ(2u, count);
  EXPECT_STREQ("mi", layer[0].choice.label);
  EXPECT_EQ(nullptr, layer[0].display_code);
  EXPECT_EQ(nullptr, layer[1].display_code);
  EXPECT_STREQ("ni", layer[1].choice.label);

  const auto& parent = layer[0].choice;
  ASSERT_TRUE(api->select_code_choice(session_id, parent.start, parent.end,
                                      parent.replacement));
  api->free_code_choice_details(layer, count);
  ASSERT_TRUE(api->get_code_choice_details(session_id, &layer, &count));
  ASSERT_EQ(4u, count);
  EXPECT_STREQ("m9", layer[3].choice.label);
  EXPECT_STREQ("md", layer[3].display_code);
  const auto& child = layer[3].choice;
  ASSERT_TRUE(api->select_code_choice(session_id, child.start, child.end,
                                      child.replacement));
  api->free_code_choice_details(layer, count);
  RIME_STRUCT(RimeContext, context);
  ASSERT_TRUE(api->get_context(session_id, &context));
  ASSERT_GT(context.menu.num_candidates, 0);
  EXPECT_STREQ("四", context.menu.candidates[0].text);
  api->free_context(&context);

  ASSERT_TRUE(api->set_input(session_id, "mi"));
  ASSERT_TRUE(api->get_code_choice_details(session_id, &layer, &count));
  ASSERT_EQ(4u, count);
  EXPECT_STREQ("m0", layer[0].choice.label);
  api->free_code_choice_details(layer, count);
  const char* fuzzy = "variant";
  ASSERT_TRUE(
      api->select_setting(session_id, kSchema, "fuzzy_types", &fuzzy, 1));
  ASSERT_TRUE(api->get_code_choice_details(session_id, &layer, &count));
  EXPECT_EQ(3u, count);
  for (size_t i = 0; i < count; ++i)
    EXPECT_STRNE("m0", layer[i].choice.label);
  api->free_code_choice_details(layer, count);
  EXPECT_FALSE(api->select_code_choice(session_id, 0, 2, "m0'"));
  EXPECT_STREQ("mi", api->get_input(session_id));
  EXPECT_TRUE(
      api->select_setting(session_id, kSchema, "fuzzy_types", nullptr, 0));
  api->destroy_session(session_id);
  for (const char* suffix : {".schema.yaml", ".dict.yaml", ".prism.bin",
                             ".table.bin", ".reverse.bin"})
    std::filesystem::remove(string(kSchema) + suffix);
}

TEST(CodeChoiceTest, PrefixChoicesFollowExistingChoicesAndPreserveTheSuffix) {
  constexpr auto kSchema = "choice_prefix_test";
  const path schema_path("choice_prefix_test.schema.yaml");
  std::ofstream(schema_path.c_str()) << R"YAML(schema:
  schema_id: choice_prefix_test
  name: Code choice prefixes
engine:
  segmentors: [abc_segmentor]
  translators: [script_translator, script_translator@shortcuts]
speller:
  alphabet: "abcdefghijklmnopqrstuvwxyz0123456789"
  delimiter: "'"
translator:
  dictionary: $choice_prefix_test
  prism: $full
  user_dict_mode: off
shortcuts:
  dictionary: $choice_prefix_test
  prism: $short
  user_dict_mode: off
build:
  $choice_prefix_test:
    type: dictionary
    prism:
      $full:
        - erase/^na$/
        - derive/^ma$/64/shared_key/
        - derive/^[op]$/6/shared_key/
        - derive/^h$/4/shared_key/
      $short:
        - derive/^[mn]a$/64/shared_key/
        - derive/^([mn]).$/$1/
        - derive/^[mnop]$/6/shared_key/
        - derive/^h$/4/shared_key/
)YAML";
  std::ofstream("choice_prefix_test.dict.yaml") << R"DICT(---
name: choice_prefix_test
version: "1.0"
use_preset_vocabulary: false
...
甲	ma	100
乙	me	100
丙	na	100
丁	ne	100
戊	o	100
己	p	100
庚	h	100
)DICT";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path));
  auto* api = rime_get_api();
  const auto session_id = api->create_session();
  ASSERT_NE(0u, session_id);
  ASSERT_TRUE(api->select_schema(session_id, kSchema));
  api->set_option(session_id, "ascii_mode", False);
  ASSERT_TRUE(api->prepare_code_choice_layers(session_id));
  ASSERT_TRUE(api->set_input(session_id, "64"));

  RimeCodeChoiceDetail* choices = nullptr;
  size_t count = 0;
  ASSERT_TRUE(api->get_code_choice_details(session_id, &choices, &count));
  vector<std::pair<string, size_t>> labels;
  for (size_t i = 0; i < count; ++i) {
    const auto& choice = choices[i].choice;
    EXPECT_EQ(0u, choice.start);
    labels.emplace_back(choice.label, choice.end);
  }
  api->free_code_choice_details(choices, count);
  const vector<std::pair<string, size_t>> expected = {
      {"ma", 2}, {"na", 2}, {"o", 1}, {"p", 1}, {"m", 1}, {"n", 1}};
  EXPECT_EQ(expected, labels);
  EXPECT_FALSE(api->select_code_choice(session_id, 0, 2, "m'"));
  EXPECT_TRUE(api->select_code_choice(session_id, 0, 1, "m'"));
  EXPECT_STREQ("m'4", api->get_input(session_id));
  api->destroy_session(session_id);
  for (const char* suffix : {".schema.yaml", ".dict.yaml", ".full.prism.bin",
                             ".short.prism.bin", ".table.bin", ".reverse.bin"})
    std::filesystem::remove(string(kSchema) + suffix);
}
