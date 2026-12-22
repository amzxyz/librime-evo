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

TEST(CodeChoiceTest, SetRawInputAndByteCaretAtomically) {
  Context ctx;
  int updates = 0;
  ctx.update_notifier().connect([&](Context*) { ++updates; });
  EXPECT_TRUE(ctx.SetInputWithCaret("mǎng'33", 6));
  EXPECT_EQ(6u, ctx.caret_pos());
  EXPECT_EQ(1, updates);
  EXPECT_FALSE(ctx.SetInputWithCaret("mǎng'33", 2));
  EXPECT_FALSE(ctx.SetInputWithCaret("m", 2));
  EXPECT_EQ("mǎng'33", ctx.input());
  EXPECT_EQ(1, updates);
  ctx.composition().push_back(Segment(0, 6));
  ctx.composition().back().status = Segment::kConfirmed;
  EXPECT_FALSE(ctx.SetInputWithCaret("mang'33", 7));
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
  alphabet: "abcdefghijklmnopqrstuvwxyzU0123456789"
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
      - derive/^(bu|bù|bū|bi)$/28/shared_key/
      - derive/^(bu|bù|bū)$/bU/
      - xform/^(bu|bù)$/bU0/
      - xform/^bū$/bU7/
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
不	bù	100
呗	bu	100
逋	bū	100
比	bi	100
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
  auto verify_dictionary_display = [&] {
    ASSERT_TRUE(api->set_input(session_id, "28"));
    RimeCodeChoiceGraph graph{};
    ASSERT_TRUE(api->get_code_choice_graph(session_id, 0, &graph));
    EXPECT_EQ(0u, graph.num_relations);
    map<string, string> aliases;
    for (size_t i = 0; i < graph.num_nodes; ++i) {
      const auto& node = graph.nodes[i];
      EXPECT_TRUE(node.primary);
      aliases.emplace(node.detail.choice.label,
                      node.detail.display_code ? node.detail.display_code : "");
    }
    api->free_code_choice_graph(&graph);
    EXPECT_EQ(3u, aliases.size());
    EXPECT_EQ("bù", aliases["bU0"]);
    EXPECT_EQ("bū", aliases["bU7"]);
    EXPECT_EQ("bi", aliases["bi"]);
    ASSERT_TRUE(api->get_code_choice_details(session_id, &layer, &count));
    ASSERT_EQ(2u, count);
    EXPECT_STREQ("bU", layer[0].choice.label);
    EXPECT_EQ(nullptr, layer[0].display_code);
    ASSERT_TRUE(api->select_code_choice(session_id, layer[0].choice.start,
                                        layer[0].choice.end,
                                        layer[0].choice.replacement));
    api->free_code_choice_details(layer, count);

    ASSERT_TRUE(api->get_code_choice_details(session_id, &layer, &count));
    ASSERT_EQ(2u, count);
    EXPECT_STREQ("bU0", layer[0].choice.label);
    EXPECT_STREQ("bù", layer[0].display_code);
    EXPECT_STREQ("bū", layer[1].display_code);
    ASSERT_TRUE(api->select_code_choice(session_id, layer[0].choice.start,
                                        layer[0].choice.end,
                                        layer[0].choice.replacement));
    api->free_code_choice_details(layer, count);
    EXPECT_STREQ("bU0'", api->get_input(session_id));
  };
  verify_dictionary_display();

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
  verify_dictionary_display();
  ASSERT_TRUE(api->set_input(session_id, "64"));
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
        - derive/^ma$/84/shared_key/
        - derive/^[op]$/6/shared_key/
        - derive/^h$/4/shared_key/
      $short:
        - derive/^[mn]a$/64/shared_key/
        - derive/^[mn]a$/84/shared_key/
        - weak/^([mn]).$/$1/
        - derive/^[mnop]$/6/shared_key/
        - derive/^[mn]$/8/shared_key/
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

  // The shorter edge here has only abbreviated spellings.
  api->clear_composition(session_id);
  ASSERT_TRUE(api->set_input(session_id, "84"));
  ASSERT_TRUE(api->get_code_choice_details(session_id, &choices, &count));
  labels.clear();
  for (size_t i = 0; i < count; ++i) {
    const auto& choice = choices[i].choice;
    EXPECT_EQ(0u, choice.start);
    labels.emplace_back(choice.label, choice.end);
  }
  api->free_code_choice_details(choices, count);
  const vector<std::pair<string, size_t>> abbreviated_prefix = {
      {"ma", 2}, {"na", 2}, {"m", 1}, {"n", 1}};
  EXPECT_EQ(abbreviated_prefix, labels);
  EXPECT_TRUE(api->select_code_choice(session_id, 0, 1, "n'"));
  EXPECT_STREQ("n'4", api->get_input(session_id));
  api->destroy_session(session_id);
  for (const char* suffix : {".schema.yaml", ".dict.yaml", ".full.prism.bin",
                             ".short.prism.bin", ".table.bin", ".reverse.bin"})
    std::filesystem::remove(string(kSchema) + suffix);
}

TEST(CodeChoiceTest, FinalChoicesPreserveExplicitAbbreviations) {
  constexpr auto kSchema = "choice_abbreviation_test";
  const path schema_path("choice_abbreviation_test.schema.yaml");
  std::ofstream(schema_path.c_str()) << R"YAML(schema:
  schema_id: choice_abbreviation_test
  name: Code choice abbreviations
engine:
  segmentors: [abc_segmentor]
  translators: [script_translator]
speller:
  alphabet: "abcdefghijklmnopqrstuvwxyzX0123456789"
  delimiter: "'"
  code_choice_format:
    - xlit/āáǎà/aaaa/
    - 'xform/^([A-Z])$/\L$1/'
translator:
  dictionary: choice_abbreviation_test
  user_dict_mode: off
build:
  $choice_abbreviation_test:
    type: dictionary
    prism:
      - derive/^(mi|ni)$/64/shared_key/
      - weak/^([mo]).+$/$1/
      - abbrev/^(n).+$/$1/
      - derive/^[mno]$/6/shared_key/
      - derive/^(ma|de)$/md/
      - derive/^(ma|mi|de)$/7/shared_key/
      - derive/^(de|e)$/4/shared_key/
      - weak/^x[a-z]+$/X/
      - weak/^c[a-z]+$/c/
      - weak/^s[a-z]+$/x/
      - derive/^[Xc]$/2/shared_key/
      - derive/^[Xx]$/3/shared_key/
)YAML";
  std::ofstream("choice_abbreviation_test.dict.yaml") << R"DICT(---
name: choice_abbreviation_test
version: "1.0"
use_preset_vocabulary: false
...
妈	ma	100
米	mi	100
拿	na	100
你	ni	100
哦	o	100
欧	ou	100
的	de	100
额	e	100
下	xia	100
乡	xiang	100
草	cao	100
猜	cai	100
随	sui	100
苏	su	100
)DICT";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path));
  auto* api = rime_get_api();
  const auto session = api->create_session();
  ASSERT_NE(0u, session);
  ASSERT_TRUE(api->select_schema(session, kSchema));
  api->set_option(session, "ascii_mode", False);

  using Choice = pair<string, size_t>;
  auto choices = [&](size_t from) {
    RimeCodeChoiceGraph graph{};
    vector<Choice> result;
    EXPECT_TRUE(api->get_code_choice_graph(session, from, &graph));
    EXPECT_EQ(0u, graph.num_relations);
    for (size_t i = 0; i < graph.num_nodes; ++i) {
      const auto& node = graph.nodes[i];
      EXPECT_TRUE(node.primary);
      EXPECT_EQ(from, node.detail.choice.start);
      result.emplace_back(node.detail.choice.label, node.detail.choice.end);
    }
    api->free_code_choice_graph(&graph);
    return result;
  };
  const vector<Choice> single_key = {{"m", 1}, {"n", 1}, {"o", 1}};
  const vector<Choice> two_keys = {
      {"mi", 2}, {"ni", 2}, {"m", 1}, {"n", 1}, {"o", 1}};
  for (bool prepare : {false, true}) {
    if (prepare) {
      ASSERT_TRUE(api->prepare_code_choice_layers(session));
    }
    ASSERT_TRUE(api->set_input(session, "6"));
    EXPECT_EQ(single_key, choices(0));
    ASSERT_TRUE(api->set_input(session, "64"));
    EXPECT_EQ(two_keys, choices(0));
  }

  ASSERT_TRUE(api->select_code_choice(session, 0, 1, "n'"));
  EXPECT_STREQ("n'4", api->get_input(session));
  EXPECT_EQ((vector<Choice>{{"de", 3}, {"e", 3}}), choices(2));
  // A complete spelling can still expose a reading shared with a short code.
  ASSERT_TRUE(api->set_input(session, "7"));
  EXPECT_EQ((vector<Choice>{{"de", 1}, {"m", 1}, {"ma", 1}}), choices(0));

  for (const string input : {"24", "34"}) {
    SCOPED_TRACE(input);
    ASSERT_TRUE(api->set_input(session, input.c_str()));
    RimeCodeChoiceGraph graph{};
    ASSERT_TRUE(api->get_code_choice_graph(session, 0, &graph));
    ASSERT_EQ(2u, graph.num_nodes);
    const auto& upper = graph.nodes[0].detail;
    EXPECT_STREQ("X", upper.choice.label);
    EXPECT_EQ(1u, upper.choice.end);
    EXPECT_STREQ("X'", upper.choice.replacement);
    EXPECT_STREQ(input == "24" ? "x" : "X",
                 upper.display_code ? upper.display_code : upper.choice.label);
    const auto& lower = graph.nodes[1].detail;
    EXPECT_STREQ(input == "24" ? "c" : "x",
                 lower.display_code ? lower.display_code : lower.choice.label);
    EXPECT_STREQ(input == "24" ? "c'" : "x'", lower.choice.replacement);
    ASSERT_TRUE(api->select_code_choice(session, upper.choice.start,
                                        upper.choice.end,
                                        upper.choice.replacement));
    EXPECT_STREQ("X'4", api->get_input(session));
    api->free_code_choice_graph(&graph);
  }
  ASSERT_TRUE(api->set_input(session, "34"));
  ASSERT_TRUE(api->select_code_choice(session, 0, 1, "x'"));
  EXPECT_STREQ("x'4", api->get_input(session));

  api->destroy_session(session);
  for (const char* suffix : {".schema.yaml", ".dict.yaml", ".prism.bin",
                             ".table.bin", ".reverse.bin"}) {
    std::filesystem::remove(string(kSchema) + suffix);
  }
}

TEST(CodeChoiceTest, FinalChoicesDependOnlyOnCurrentInputAndPosition) {
  constexpr auto kSchema = "choice_sequence_test";
  const path schema_path("choice_sequence_test.schema.yaml");
  std::ofstream(schema_path.c_str()) << R"YAML(schema:
  schema_id: choice_sequence_test
  name: Code choice sequence
engine:
  segmentors: [abc_segmentor]
  translators: [script_translator]
speller:
  alphabet: "abcdefghijklmnopqrstuvwxyz0123456789"
  delimiter: "'"
translator:
  dictionary: choice_sequence_test
  user_dict_mode: off
build:
  $choice_sequence_test:
    type: dictionary
    prism:
      - derive/^(bang|cāng|cáng)$/2264/shared_key/
      - derive/^(cāng|cáng)$/cang/
      - xform/^cāng$/cang7/
      - xform/^cáng$/cang8/
      - derive/^(mang|nang)$/6264/shared_key/
      - derive/^(mang|ma|nang)$/5/shared_key/
      - derive/^(mang|ma)$/m/
      - derive/^(de|e)$/33/shared_key/
      - derive/^(na|ni)$/n/shared_key/
)YAML";
  std::ofstream("choice_sequence_test.dict.yaml") << R"DICT(---
name: choice_sequence_test
version: "1.0"
use_preset_vocabulary: false
...
帮	bang	100
苍	cāng	100
藏	cáng	100
茫	mang	100
囊	nang	100
的	de	100
额	e	100
拿	na	100
你	ni	100
擦	ca	100
八	ba	100
马	ma	100
哥	g	100
苍茫的	cāng mang de	10000
帮囊的	bang nang de	10000
)DICT";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path));
  auto* api = rime_get_api();
  const auto session = api->create_session();
  ASSERT_NE(0u, session);
  ASSERT_TRUE(api->select_schema(session, kSchema));
  api->set_option(session, "ascii_mode", False);
  ASSERT_TRUE(api->prepare_code_choice_layers(session));
  RimeCodeChoiceGraph graph{};
  auto query = [&](size_t from) {
    api->free_code_choice_graph(&graph);
    return api->get_code_choice_graph(session, from, &graph);
  };
  auto node = [&](const string& label) {
    for (size_t i = 0; i < graph.num_nodes; ++i)
      if (graph.nodes[i].detail.choice.label == label)
        return i;
    return graph.num_nodes;
  };
  ASSERT_TRUE(api->set_input_with_caret(session, "533", 3));
  ASSERT_TRUE(query(0));
  const auto mang = node("mang");
  const auto nang = node("nang");
  ASSERT_LT(mang, graph.num_nodes);
  ASSERT_LT(nang, graph.num_nodes);
  EXPECT_EQ(graph.num_nodes, node("m"));
  EXPECT_EQ(0u, graph.num_relations);
  EXPECT_TRUE(graph.nodes[mang].primary);
  EXPECT_TRUE(graph.nodes[nang].primary);
  const string full = graph.nodes[mang].detail.choice.replacement;
  EXPECT_EQ("mang'", full);
  EXPECT_EQ(0u, graph.nodes[mang].detail.choice.start);
  EXPECT_EQ(1u, graph.nodes[mang].detail.choice.end);

  ASSERT_TRUE(
      api->set_input_with_caret(session, (full + "33").c_str(), full.size()));
  EXPECT_STREQ("mang'33", api->get_input(session));
  EXPECT_EQ(5u, api->get_caret_pos(session));
  api->set_caret_pos(session, 7);
  ASSERT_TRUE(query(5));
  ASSERT_LT(node("de"), graph.num_nodes);
  EXPECT_EQ(5u, graph.nodes[node("de")].detail.choice.start);

  // The caret can precede a separator outside the active segment.
  ASSERT_TRUE(api->set_input_with_caret(session, "5'33", 1));
  ASSERT_TRUE(query(0));
  ASSERT_LT(node("mang"), graph.num_nodes);
  EXPECT_STREQ("mang", graph.nodes[node("mang")].detail.choice.replacement);

  // No selection API was called. Identical input and offset give the same
  // results even after a query at a different position.
  for (const auto& prefix : {string("cang"), string("bang")}) {
    const string raw = prefix + "'626433";
    ASSERT_TRUE(api->set_input_with_caret(session, raw.c_str(), raw.size()));
    const char* expected = prefix == "cang" ? "mang" : "nang";
    for (int i = 0; i < 2; ++i) {
      ASSERT_TRUE(query(0));
      ASSERT_TRUE(query(5));
      ASSERT_GT(graph.num_nodes, 0u);
      EXPECT_STREQ(expected, graph.nodes[0].detail.choice.label);
      for (size_t j = 0; j < graph.num_nodes; ++j)
        EXPECT_EQ(5u, graph.nodes[j].detail.choice.start);
    }
    EXPECT_STREQ(raw.c_str(), api->get_input(session));
  }
  EXPECT_FALSE(query(100));
  EXPECT_EQ(nullptr, graph.nodes);
  api->free_code_choice_graph(&graph);
  api->destroy_session(session);
  for (const char* suffix : {".schema.yaml", ".dict.yaml", ".prism.bin",
                             ".table.bin", ".reverse.bin"})
    std::filesystem::remove(string(kSchema) + suffix);
}

TEST(CodeChoiceTest, AmbiguousInitialsUseSteppedLookupAndComposeSuffix) {
  constexpr auto kSchema = "ambiguous_initials_test";
  const path schema_path("ambiguous_initials_test.schema.yaml");
  std::ofstream(schema_path.c_str()) << R"YAML(schema:
  schema_id: ambiguous_initials_test
  name: Ambiguous initials
engine:
  processors: [speller]
  segmentors: [abc_segmentor]
  translators: [script_translator]
speller:
  alphabet: "abcdefghijklmnopqrstuvwxyz9"
translator:
  dictionary: ambiguous_initials_test
  user_dict_mode: off
  enable_word_completion: true
build:
  $ambiguous_initials_test:
    type: dictionary
    prism:
      - derive/^[a-d][a-h]$/9/
)YAML";
  {
    std::ofstream dict("ambiguous_initials_test.dict.yaml");
    dict << R"DICT(---
name: ambiguous_initials_test
version: "1.0"
use_preset_vocabulary: false
...
好	hao	100
甲乙	aa ab	10000
甲乙丙	aa ab ac	10000
四字整词保留	aa ab ac ad	100000
五字整词仍保留	aa ab ac ad ae	100000
六字整词	aa ab ac ad ae af	100000
七字整词	aa ab ac ad ae af ag	100000
四键整词接尾	aa ab ac ad hao	100000
这是一个完整词组	aa ab ac ad ae af ag ah	100000
这是一条九位长词组	aa ab ac ad ae af ag ah ba	100000
)DICT";
    for (char first = 'a'; first <= 'd'; ++first) {
      for (char second = 'a'; second <= 'h'; ++second) {
        dict << "字" << first << second << '\t' << first << second << "\t100\n";
      }
    }
  }
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path));
  auto* api = rime_get_api();
  const auto session = api->create_session();
  ASSERT_NE(0u, session);
  ASSERT_TRUE(api->select_schema(session, kSchema));
  api->set_option(session, "ascii_mode", False);

  api->set_option(session, "_auto_commit", True);

  for (const string input : {"9999", "99999", "999999", "9999999", "9999999999",
                             "9999hao", "9999999999hao"}) {
    api->clear_composition(session);
    for (const char key : input)
      ASSERT_TRUE(api->process_key(session, key, 0));
    EXPECT_STREQ(input.c_str(), api->get_input(session));
    RIME_STRUCT(RimeContext, context);
    ASSERT_TRUE(api->get_context(session, &context));
    ASSERT_NE(nullptr, context.commit_text_preview);
    const string preview = context.commit_text_preview;
    api->free_context(&context);
    EXPECT_EQ(string::npos, preview.find('9')) << preview;
    if (input == "9999") {
      EXPECT_EQ("四字整词保留", preview);
    }
    if (input == "99999") {
      EXPECT_EQ("五字整词仍保留", preview);
    }
    if (input == "9999hao") {
      EXPECT_EQ("四键整词接尾", preview);
    }
    if (input.back() == '9') {
      RimeCandidateListIterator iter{};
      ASSERT_TRUE(api->candidate_list_begin(session, &iter));
      bool has_two = false;
      bool has_three = false;
      bool has_six = false;
      bool has_eight = false;
      while (api->candidate_list_next(&iter)) {
        const string candidate = iter.candidate.text;
        has_two |= candidate == "甲乙";
        has_three |= candidate == "甲乙丙";
        has_six |= candidate == "六字整词";
        has_eight |= candidate == "这是一个完整词组";
      }
      api->candidate_list_end(&iter);
      EXPECT_EQ(input.size() < 5, has_six);
      EXPECT_EQ(input.size() < 5, has_eight);
      EXPECT_EQ(input.size() < 7, has_two);
      EXPECT_EQ(input.size() < 6, has_three);
    }
    if (input == "9999999999hao") {
      const string suffix = "好";
      ASSERT_GE(preview.size(), suffix.size());
      EXPECT_EQ(suffix, preview.substr(preview.size() - suffix.size()));
    }
    ASSERT_TRUE(api->select_candidate_on_current_page(session, 0));
    RIME_STRUCT(RimeCommit, commit);
    ASSERT_TRUE(api->get_commit(session, &commit));
    EXPECT_STREQ(preview.c_str(), commit.text);
    api->free_commit(&commit);
    EXPECT_STREQ("", api->get_input(session));
  }

  api->destroy_session(session);
  for (const char* suffix : {".schema.yaml", ".dict.yaml", ".prism.bin",
                             ".table.bin", ".reverse.bin"})
    std::filesystem::remove(string(kSchema) + suffix);
}
