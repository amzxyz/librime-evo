//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-05 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <filesystem>
#include <memory>
#include <gtest/gtest.h>
#include <rime/dict/prism.h>
#include <rime/algo/algebra.h>
#include <rime/algo/syllabifier.h>
#include <rime/dict/vocabulary.h>

using namespace rime;

class RimeSyllabifierTest : public ::testing::Test {
 public:
  void SetUp() override {
    vector<string> syllables;
    syllables.push_back("a");      // 0 == id
    syllables.push_back("an");     // 1
    syllables.push_back("cha");    // 2
    syllables.push_back("chan");   // 3
    syllables.push_back("chang");  // 4
    syllables.push_back("gan");    // 5
    syllables.push_back("han");    // 6
    syllables.push_back("hang");   // 7
    syllables.push_back("na");     // 8
    syllables.push_back("tu");     // 9
    syllables.push_back("tuan");   // 10
    std::sort(syllables.begin(), syllables.end());
    for (size_t i = 0; i < syllables.size(); ++i) {
      syllable_id_[syllables[i]] = i;
    }

    path file_path("syllabifier_test.bin");
    prism_ = std::make_unique<Prism>(file_path);
    set<string> keyset;
    std::copy(syllables.begin(), syllables.end(),
              std::inserter(keyset, keyset.begin()));
    prism_->Build(keyset);
  }

  void TearDown() override {}

 protected:
  map<string, SyllableId> syllable_id_;
  the<Prism> prism_;
};

TEST_F(RimeSyllabifierTest, CaseAlpha) {
  Syllabifier s;
  SyllableGraph g;
  const string input("a");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(1));
  EXPECT_EQ(kNormalSpelling, g.vertices[1]);
  SpellingMap& sp(g.edges[0][1]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["a"]));
  EXPECT_EQ(kNormalSpelling, sp[0].type);
  EXPECT_EQ(0.0, sp[0].credibility);
}

TEST_F(RimeSyllabifierTest, CaseFailure) {
  Syllabifier s;
  SyllableGraph g;
  const string input("ang");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length() - 1, g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_TRUE(g.vertices.end() == g.vertices.find(1));
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(2));
  EXPECT_EQ(kNormalSpelling, g.vertices[2]);
  SpellingMap& sp(g.edges[0][2]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["an"]));
}

TEST(RimeSyllabifierAbbreviationTest, PreparedReadingsMatchOrdinaryGraph) {
  Prism prism(path{"abbreviation_graph_test.bin"});
  Script script;
  script["a"] = {Spelling("alpha"), Spelling("alps")};
  for (auto& reading : script["a"])
    reading.properties.type = kAbbreviation;
  script["a"][1].properties.fuzzy_mask = 1;
  script["a'"] = {Spelling("beta")};
  script["aa"] = {Spelling("alpha")};
  script["b"] = {Spelling("beta")};
  ASSERT_TRUE(prism.Build({"alpha", "alps", "beta"}, &script, 0, 0, false,
                          {"variant"}));
  auto readings = [](const SyllableGraph& graph) {
    vector<std::tuple<size_t, size_t, SyllableId, SpellingType, uint32_t>>
        result;
    for (const auto& [start, index] : graph.indices)
      for (const auto& [id, options] : index)
        for (const auto* option : options)
          result.emplace_back(start, option->end_pos, id, option->type,
                              option->fuzzy_mask);
    return result;
  };
  for (uint32_t mask : {0u, 1u}) {
    const auto view = prism.PrepareSpellingView(mask);
    ASSERT_TRUE(view);
    for (bool strict : {false, true}) {
      Syllabifier syllabifier(" '", true, strict);
      syllabifier.SetFuzzyMask(mask);
      for (const string input : {"a", "ab", "aab", "a'b", "'aab", "aaba"}) {
        SCOPED_TRACE(input);
        SyllableGraph expected;
        SyllableGraph actual;
        EXPECT_EQ(
            syllabifier.BuildSyllableGraph(input, prism, &expected),
            syllabifier.BuildSyllableGraph(input, prism, &actual, view.get()));
        EXPECT_EQ(expected.vertices, actual.vertices);
        EXPECT_EQ(readings(expected), readings(actual));
      }
    }
  }
  prism.Remove();
}

TEST(RimeSyllabifierAbbreviationTest, WeakInitialsYieldButAbbrevSurvives) {
  auto rules = New<ConfigList>();
  rules->Append(New<ConfigValue>("weak/^([nhm]).+$/$1/"));
  rules->Append(New<ConfigValue>("abbrev/^nihk$/nh/"));
  Projection projection;
  ASSERT_TRUE(projection.Load(rules));
  const Syllabary syllables{"hk", "ma", "nh", "ni", "nihk"};
  Script script;
  for (const auto& syllable : syllables)
    script.AddSyllable(syllable);
  ASSERT_TRUE(projection.Apply(&script));
  Prism prism(path{"weak_initials_test.prism.bin"});
  ASSERT_TRUE(prism.Build(syllables, &script));
  Syllabifier syllabifier;
  SyllableGraph short_form;
  ASSERT_EQ(2, syllabifier.BuildSyllableGraph("nh", prism, &short_form));
  EXPECT_EQ(0u, short_form.vertices.count(1));         // n + h yields.
  EXPECT_EQ(2u, short_form.edges.at(0).at(2).size());  // nh and nihk.
  SyllableGraph initials;
  ASSERT_EQ(3, syllabifier.BuildSyllableGraph("nhm", prism, &initials));
  EXPECT_EQ(1u, initials.edges.at(0).count(1));  // n + h + m is available.
  EXPECT_EQ(1u, initials.edges.at(1).count(2));
  EXPECT_EQ(1u, initials.edges.at(2).count(3));
  prism.Remove();
}

TEST(RimeSyllabifierAbbreviationTest, SharedReadingsKeepPriorityAfterPruning) {
  Prism prism(path{"shared_reading_order.prism.bin"});
  Script script;
  auto& readings = script["2"];
  readings = {Spelling("d"), Spelling("c"), Spelling("a"), Spelling("b"),
              Spelling("d")};
  readings[0].properties.tips = "first";
  readings[0].properties.type = kAbbreviation;
  readings[1].properties.type = kAbbreviation;
  readings[2].properties.type = kAbbreviation;
  readings[4].properties.tips = "last";
  ASSERT_TRUE(prism.Build({"a", "b", "c", "d"}, &script));

  SyllableGraph graph;
  ASSERT_EQ(1, Syllabifier().BuildSyllableGraph("2", prism, &graph));
  const auto& edge = graph.edges.at(0).at(1);
  ASSERT_EQ(2u, edge.size());
  EXPECT_EQ(1, edge.begin()->first);
  EXPECT_EQ(kNormalSpelling, edge.at(3).type);
  EXPECT_EQ("first", edge.at(3).tips);
  const auto& index = graph.indices.at(0);
  EXPECT_EQ(&edge.at(1), index.at(1).at(0));
  EXPECT_EQ(&edge.at(3), index.at(3).at(0));
  prism.Remove();
}

TEST(RimeSyllabifierAbbreviationTest, CompletionKeepsFirstEligibleReading) {
  Prism prism(path{"completion_reading_order.prism.bin"});
  Script script;
  script["xa"] = {Spelling("b"), Spelling("a")};
  script["xb"] = {Spelling("a"), Spelling("b")};
  script["xa"][0].properties.tips = "first b";
  script["xa"][1].properties.type = kAbbreviation;
  script["xb"][0].properties.tips = "eligible a";
  script["xb"][1].properties.tips = "second b";
  ASSERT_TRUE(prism.Build({"a", "b"}, &script));

  Syllabifier syllabifier(" '", true);
  SyllableGraph graph;
  ASSERT_EQ(1, syllabifier.BuildSyllableGraph("x", prism, &graph));
  const auto& edge = graph.edges.at(0).at(1);
  ASSERT_EQ(2u, edge.size());
  EXPECT_EQ("eligible a", edge.at(0).tips);
  EXPECT_EQ("first b", edge.at(1).tips);
  EXPECT_EQ(kCompletion, edge.at(1).type);
  prism.Remove();
}

TEST_F(RimeSyllabifierTest, CaseChangan) {
  Syllabifier s;
  SyllableGraph g;
  const string input("changan");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(4, g.vertices.size());
  // not c'han'gan or c'hang'an
  EXPECT_TRUE(g.vertices.end() == g.vertices.find(1));
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(4));
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(5));
  EXPECT_EQ(kNormalSpelling, g.vertices[4]);
  EXPECT_EQ(kNormalSpelling, g.vertices[5]);
  // chan, chang but not cha
  EndVertexMap& e0(g.edges[0]);
  EXPECT_EQ(2, e0.size());
  ASSERT_FALSE(e0.end() == e0.find(4));
  ASSERT_FALSE(e0.end() == e0.find(5));
  EXPECT_FALSE(e0[4].end() == e0[4].find(syllable_id_["chan"]));
  EXPECT_FALSE(e0[5].end() == e0[5].find(syllable_id_["chang"]));
  // gan$
  EndVertexMap& e4(g.edges[4]);
  EXPECT_EQ(1, e4.size());
  ASSERT_FALSE(e4.end() == e4.find(7));
  EXPECT_FALSE(e4[7].end() == e4[7].find(syllable_id_["gan"]));
  // an$
  EndVertexMap& e5(g.edges[5]);
  EXPECT_EQ(1, e5.size());
  ASSERT_FALSE(e5.end() == e5.find(7));
  EXPECT_FALSE(e5[7].end() == e5[7].find(syllable_id_["an"]));
}

TEST_F(RimeSyllabifierTest, CaseTuan) {
  Syllabifier s;
  SyllableGraph g;
  const string input("tuan");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(3, g.vertices.size());
  // both tu'an and tuan
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(2));
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(4));
  EXPECT_EQ(kAmbiguousSpelling, g.vertices[2]);
  EXPECT_EQ(kNormalSpelling, g.vertices[4]);
  EndVertexMap& e0(g.edges[0]);
  EXPECT_EQ(2, e0.size());
  ASSERT_FALSE(e0.end() == e0.find(2));
  ASSERT_FALSE(e0.end() == e0.find(4));
  EXPECT_FALSE(e0[2].end() == e0[2].find(syllable_id_["tu"]));
  EXPECT_FALSE(e0[4].end() == e0[4].find(syllable_id_["tuan"]));
  // an$
  EndVertexMap& e2(g.edges[2]);
  EXPECT_EQ(1, e2.size());
  ASSERT_FALSE(e2.end() == e2.find(4));
  EXPECT_FALSE(e2[4].end() == e2[4].find(syllable_id_["an"]));
}

TEST_F(RimeSyllabifierTest, CaseChainingAmbiguity) {
  Syllabifier s;
  SyllableGraph g;
  const string input("anana");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(input.length() + 1, g.vertices.size());
}

TEST_F(RimeSyllabifierTest, TransposedSyllableGraph) {
  Syllabifier s;
  SyllableGraph g;
  const string input("changan");
  s.BuildSyllableGraph(input, *prism_, &g);
  ASSERT_FALSE(g.indices.end() == g.indices.find(0));
  EXPECT_EQ(2, g.indices[0].size());
  EXPECT_FALSE(g.indices[0].end() == g.indices[0].find(syllable_id_["chan"]));
  EXPECT_FALSE(g.indices[0].end() == g.indices[0].find(syllable_id_["chang"]));
  ASSERT_EQ(1, g.indices[0][syllable_id_["chan"]].size());
  ASSERT_FALSE(nullptr == g.indices[0][syllable_id_["chan"]][0]);
  EXPECT_EQ(4, g.indices[0][syllable_id_["chan"]][0]->end_pos);
}

TEST_F(RimeSyllabifierTest, MoveAndRebuildGraphWithAuxiliaryAlternatives) {
  Syllabifier syllabifier;
  const auto id = syllable_id_.at("chan");
  auto allowed = std::make_shared<const set<string>>(set<string>{"产"});
  syllabifier.SetAuxiliaryLookup([&](std::string_view input,
                                     const vector<Prism::Match>&,
                                     vector<AuxGraphMatch>* matches) {
    if (input == "changan")
      matches->push_back({4, id, allowed});
  });
  SyllableGraph graph;
  ASSERT_EQ(7, syllabifier.BuildSyllableGraph("changan", *prism_, &graph));
  SyllableGraph moved = std::move(graph);
  ASSERT_TRUE(moved.has_auxiliary);
  const auto& edge = moved.edges.at(0).at(4).at(id);
  const auto& readings = moved.indices.at(0).at(id);
  ASSERT_EQ(1u, edge.alternatives.size());
  ASSERT_EQ(2u, readings.size());
  EXPECT_EQ(&edge, readings[0]);
  EXPECT_EQ(&edge.alternatives.front(), readings[1]);

  ASSERT_EQ(2, syllabifier.BuildSyllableGraph("tu", *prism_, &moved));
  EXPECT_FALSE(moved.has_auxiliary);
  ASSERT_EQ(1u, moved.indices.size());
  EXPECT_EQ(0u, moved.indices.at(0).count(id));
  const auto tu = syllable_id_.at("tu");
  EXPECT_EQ(&moved.edges.at(0).at(2).at(tu), moved.indices.at(0).at(tu).at(0));
  EXPECT_EQ(0, syllabifier.BuildSyllableGraph("", *prism_, &moved));
  EXPECT_TRUE(moved.edges.empty());
  EXPECT_TRUE(moved.indices.empty());
}

TEST_F(RimeSyllabifierTest, PruneDisconnectedExternalWordBoundaries) {
  Syllabifier syllabifier;
  SyllableGraph graph;
  // "an | xy | tu" reaches the end. "a | nx" stops at the unspellable y.
  auto words = [](size_t start, vector<size_t>* ends) {
    if (start == 1 || start == 2)
      ends->push_back(start + 2);
  };
  ASSERT_EQ(6,
            syllabifier.BuildSyllableGraph("anxytu", *prism_, &graph, nullptr,
                                           false, kNormalSpelling, words));
  EXPECT_EQ(4u, graph.vertices.size());
  EXPECT_EQ(0u, graph.vertices.count(1));
  EXPECT_EQ(0u, graph.vertices.count(3));
  EXPECT_EQ(1u, graph.vertices.count(2));
  EXPECT_EQ(1u, graph.vertices.count(4));
  ASSERT_TRUE(graph.edges.count(0));
  EXPECT_EQ(0u, graph.edges.at(0).count(1));
  EXPECT_EQ(1u, graph.edges.at(0).count(2));
}

TEST_F(RimeSyllabifierTest, TrimLeadingDelimiters) {
  Syllabifier s(" '");
  SyllableGraph g;
  const string input("''a");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(3));
  EXPECT_EQ(kNormalSpelling, g.vertices[1]);
  SpellingMap& sp(g.edges[0][3]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["a"]));
  EXPECT_EQ(kNormalSpelling, sp[0].type);
  EXPECT_EQ(0.0, sp[0].credibility);
}

TEST_F(RimeSyllabifierTest, TrimTrailingDelimiters) {
  Syllabifier s(" '");
  SyllableGraph g;
  const string input("a''");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(3));
  EXPECT_EQ(kNormalSpelling, g.vertices[1]);
  SpellingMap& sp(g.edges[0][3]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["a"]));
  EXPECT_EQ(kNormalSpelling, sp[0].type);
  EXPECT_EQ(0.0, sp[0].credibility);
}

TEST_F(RimeSyllabifierTest, TrimBothLeadingAndTrailingDelimiters) {
  Syllabifier s(" '");
  SyllableGraph g;
  const string input("''a''");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(5));
  EXPECT_EQ(kNormalSpelling, g.vertices[1]);
  SpellingMap& sp(g.edges[0][5]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["a"]));
  EXPECT_EQ(kNormalSpelling, sp[0].type);
  EXPECT_EQ(0.0, sp[0].credibility);
}

class CanonicalizeSyllabifierTest : public ::testing::Test {
 protected:
  void SetUp() override {
    test_prism_path_ =
        std::filesystem::temp_directory_path() / "test_canonicalize.prism.bin";

    // 宮保拼音並擊碼
    Syllabary syllabary = {
        "ZF",     // zhi
        "ZFUR",   // zhui
        "ZFURO",  // zhong
        "SA",     // sa
        "HE",     // he
        "GE",     // ge
        "HGE"     // re
    };

    Prism prism(test_prism_path_);
    ASSERT_TRUE(prism.Build(syllabary));
    ASSERT_TRUE(prism.Save());

    loaded_prism_ = std::make_unique<Prism>(test_prism_path_);
    ASSERT_TRUE(loaded_prism_->Load());

    auto rules = New<ConfigList>();
    // 宮保拼音 3.0 標準鍵序
    rules->Append(New<ConfigValue>("reorder SCZHLFGDBKTPIUÜANREO"));
    canonicalizer_ = std::make_unique<Projection>();
    ASSERT_TRUE(canonicalizer_->Load(rules));
  }

  void TearDown() override {
    loaded_prism_.reset();
    if (std::filesystem::exists(test_prism_path_)) {
      std::filesystem::remove(test_prism_path_);
    }
  }

  std::filesystem::path test_prism_path_;
  std::unique_ptr<Prism> loaded_prism_;
  std::unique_ptr<Projection> canonicalizer_;
};

// 測試 1: 基礎聲母同手倒錯 (FZ -> ZF) 與多鍵倒錯 (FZURO -> ZFURO)
TEST_F(CanonicalizeSyllabifierTest, BasicInversion) {
  Syllabifier syllabifier("'", false, false, canonicalizer_.get());
  SyllableGraph graph;

  // 輸入亂序碼 FZURO (意圖打 zhong)，標準碼為 ZFURO
  int farthest =
      syllabifier.BuildSyllableGraph("FZURO", *loaded_prism_, &graph);

  EXPECT_EQ(5, farthest);
  EXPECT_EQ(5, graph.interpreted_length);

  // 驗證圖上是否存在從起點 0 到終點 5 的邊
  ASSERT_NE(graph.edges.find(0), graph.edges.end());
  auto& end_vertices = graph.edges[0];
  ASSERT_NE(end_vertices.find(5), end_vertices.end());

  // 取得該邊匹配到的音節 ID，確認對應 Prism 內的 "ZFURO"
  int expected_syll_id = -1;
  ASSERT_TRUE(loaded_prism_->GetValue("ZFURO", &expected_syll_id));
  EXPECT_NE(end_vertices[5].find(expected_syll_id), end_vertices[5].end());
}

// 測試 2: 雙手交錯落鍵 (UZRF -> ZFUR)
TEST_F(CanonicalizeSyllabifierTest, CrossHandInterleaving) {
  Syllabifier syllabifier("'", false, false, canonicalizer_.get());
  SyllableGraph graph;

  // 右手 U/R 與左手 Z/F 交錯落鍵: U-Z-R-F
  int farthest = syllabifier.BuildSyllableGraph("UZRF", *loaded_prism_, &graph);

  EXPECT_EQ(4, farthest);
  int expected_syll_id = -1;
  ASSERT_TRUE(loaded_prism_->GetValue("ZFUR", &expected_syll_id));

  ASSERT_NE(graph.edges[0].find(4), graph.edges[0].end());
  EXPECT_NE(graph.edges[0][4].find(expected_syll_id), graph.edges[0][4].end());
}

// 測試 3: 連續多音節串流切分 (FZURO'SA 與無分隔符 FZUROSA)
TEST_F(CanonicalizeSyllabifierTest, MultiSyllableStreaming) {
  Syllabifier syllabifier("'", false, false, canonicalizer_.get());

  int id_zfuro = -1;
  int id_sa = -1;
  ASSERT_TRUE(loaded_prism_->GetValue("ZFURO", &id_zfuro));
  ASSERT_TRUE(loaded_prism_->GetValue("SA", &id_sa));

  // 情況 A: 帶隔音符號 FZURO'SA
  {
    SyllableGraph graph;
    int farthest =
        syllabifier.BuildSyllableGraph("FZURO'SA", *loaded_prism_, &graph);
    EXPECT_EQ(8, farthest);

    // 第一音節: 匹配長度 5 + 吞入 1 位分隔符 '\'' -> 終點爲 6，即邊 [0, 6)
    ASSERT_NE(graph.edges[0].find(6), graph.edges[0].end());
    EXPECT_NE(graph.edges[0][6].find(id_zfuro), graph.edges[0][6].end());

    // 第二音節: 承接頂點 6，終點爲 8，即邊 [6, 8)
    ASSERT_NE(graph.edges.find(6), graph.edges.end());
    ASSERT_NE(graph.edges[6].find(8), graph.edges[6].end());
    EXPECT_NE(graph.edges[6][8].find(id_sa), graph.edges[6][8].end());
  }

  // 情況 B: 無隔音符號連續連打 FZUROSA
  {
    SyllableGraph graph;
    int farthest =
        syllabifier.BuildSyllableGraph("FZUROSA", *loaded_prism_, &graph);
    EXPECT_EQ(7, farthest);

    // 第一音節邊: [0, 5)
    ASSERT_NE(graph.edges[0].find(5), graph.edges[0].end());
    EXPECT_NE(graph.edges[0][5].find(id_zfuro), graph.edges[0][5].end());

    // 第二音節邊: [5, 7)
    ASSERT_NE(graph.edges.find(5), graph.edges.end());
    ASSERT_NE(graph.edges[5].find(7), graph.edges[5].end());
    EXPECT_NE(graph.edges[5][7].find(id_sa), graph.edges[5][7].end());
  }
}

// 測試 4: 回退保證 (當 canonicalizer 爲 nullptr 時恢復原生前綴匹配)
TEST_F(CanonicalizeSyllabifierTest, NullCanonicalizerFallback) {
  // 不傳入 canonicalizer_，此時應走原生 CommonPrefixSearch
  Syllabifier syllabifier("'", false, false, nullptr);
  SyllableGraph graph;

  // 1. 輸入標準順序 ZFURO -> 必須成功
  int farthest_ordered =
      syllabifier.BuildSyllableGraph("ZFURO", *loaded_prism_, &graph);
  EXPECT_EQ(5, farthest_ordered);

  // 2. 輸入亂序 FZURO -> 未開重排時必須無法切分（或者長度無法推進到 5）
  SyllableGraph graph_disordered;
  int farthest_disordered = syllabifier.BuildSyllableGraph(
      "FZURO", *loaded_prism_, &graph_disordered);
  EXPECT_NE(5, farthest_disordered);
}
