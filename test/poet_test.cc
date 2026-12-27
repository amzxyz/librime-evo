//
// Copyright RIME Developers
// Distributed under the BSD License
//

#include <algorithm>
#include <random>
#include <gtest/gtest.h>
#include <rime/gear/grammar.h>
#include <rime/gear/poet.h>
#include <rime/registry.h>

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
namespace rime {
namespace {

void AddWord(WordGraph& graph,
             int start,
             int end,
             const string& text,
             double weight,
             int reading = 1) {
  auto entry = New<DictEntry>();
  entry->text = text;
  entry->weight = weight;
  entry->code.push_back(reading);
  graph[start][end].push_back(entry);
}

TEST(PoetTest, FullBeamKeepsEarlierTiesAndAcceptsBetterDuplicates) {
  WordGraph graph;
  AddWord(graph, 0, 1, "A", 0);
  // Two requested sentences give a beam of six lines.
  for (char suffix = 'a'; suffix <= 'g'; ++suffix)
    AddWord(graph, 1, 2, string(1, suffix), -1);
  AddWord(graph, 1, 2, "a", -2);
  AddWord(graph, 1, 2, "f", 0);

  Poet poet(nullptr, nullptr);
  const auto sentences = poet.MakeSentences(graph, 2, "", 2, 1.0);
  ASSERT_EQ(sentences.size(), 2);
  EXPECT_EQ(sentences[0]->text(), "Af");
  EXPECT_EQ(sentences[1]->text(), "Aa");
}

TEST(PoetTest, EqualWeightDuplicateKeepsEarlierSegmentation) {
  WordGraph graph;
  AddWord(graph, 0, 1, "a", 0);
  AddWord(graph, 0, 2, "ab", 0);
  AddWord(graph, 1, 3, "bc", 0);
  AddWord(graph, 2, 3, "c", 0);
  AddWord(graph, 2, 3, "d", -1);

  Poet poet(nullptr, nullptr);
  const auto sentences = poet.MakeSentences(graph, 3, "", 2, 1.0);
  ASSERT_EQ(sentences.size(), 2);
  EXPECT_EQ(sentences[0]->text(), "abc");
  EXPECT_EQ(sentences[0]->word_lengths(), (vector<size_t>{1, 2}));
  EXPECT_EQ(sentences[1]->text(), "abd");
}

TEST(PoetTest, FilteredAlternativesDependOnCharacterPositionNotWordCuts) {
  WordQuery query{1, [](size_t, size_t, const string& text, const Code&) {
                    return text.find('x');
                  }};
  WordGraph graph;
  AddWord(graph, 0, query.Vertex(2, 1), "ax", -1);
  AddWord(graph, query.Vertex(2, 1), query.Vertex(3, 1), "b", -1);
  AddWord(graph, 0, query.Vertex(1), "c", -2);
  AddWord(graph, query.Vertex(1), query.Vertex(3, 1), "xd", -2);
  // ax|b and c|xd both match at the second character.
  Poet poet(nullptr, nullptr);
  auto lookup = [&] {
    return poet.MakeFilteredSentences(graph, 3, "", 1, 0.1, query);
  };
  auto sentences = lookup();
  ASSERT_EQ(1u, sentences.size());
  EXPECT_EQ("axb", sentences.front()->text());
  EXPECT_EQ((vector<size_t>{2, 1}), sentences.front()->word_lengths());
  // c|ex has the same word boundary as c|xd but matches one character later.
  AddWord(graph, query.Vertex(1), query.Vertex(3, 1), "ex", -3);
  sentences = lookup();
  ASSERT_EQ(2u, sentences.size());
  EXPECT_EQ("axb", sentences[0]->text());
  EXPECT_EQ("cex", sentences[1]->text());
  EXPECT_EQ((vector<size_t>{1, 2}), sentences[1]->word_lengths());
}

class CountingGrammar final : public Grammar {
 public:
  inline static size_t calls = 0;
  double Query(const string& left, const string& word, bool rear) override {
    ++calls;
    if (left == "苍茫的" && word == "天")
      return 8;
    if (left == "帮忙的" && word == "天" && rear)
      return 12;
    if (left == "苍茫的" && word == "天涯")
      return 24;
    if (left == "上文" && word == "甲")
      return 70;
    return double(std::hash<string>{}(left + word) % 13) / 16 +
           (rear ? double(std::hash<string>{}(word) % 3) : 0.0);
  }
};

class CountingComponent : public Grammar::Component {
 public:
  Grammar* Create(Config*) override { return new CountingGrammar; }
  Grammar* CreateContextual(Config*) override { return new CountingGrammar; }
};

class IncrementalSearchTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (Grammar::Require("grammar")) {
      const auto* module = RimeFindModule("grammar");
      if (!module || !module->initialize)
        GTEST_SKIP() << "Cannot restore the registered grammar component";
      restore = module->initialize;
    }
    Registry::instance().Register("grammar", new CountingComponent);
    registered = true;
    poet = std::make_unique<Poet>(nullptr, nullptr);
  }
  void TearDown() override {
    history.reset();
    poet.reset();
    if (restore)
      restore();
    else if (registered)
      Registry::instance().Unregister("grammar");
  }
  bool registered = false;
  void (*restore)() = nullptr;
  the<Poet> poet;
  an<SentenceHistory> history;

  // A new lookup can materialize the same contents at different addresses.
  static WordGraph Clone(const WordGraph& graph) {
    WordGraph copy;
    for (const auto& [start, bucket] : graph)
      for (const auto& [end, entries] : bucket) {
        auto& list = copy[start][end];
        for (const auto& e : entries)
          list.push_back(New<DictEntry>(*e));
      }
    return copy;
  }
  void Compare(const WordGraph& graph, int n, const string& ctx = {}) {
    auto fresh = poet->MakeSentence(graph, n, ctx);
    auto saved = poet->ContinueSentence(Clone(graph), n, ctx, history);
    ASSERT_EQ(bool(fresh), bool(saved));
    if (!saved)
      return;
    ASSERT_EQ(fresh->text(), saved->text());
    ASSERT_EQ(fresh->weight(), saved->weight());
    ASSERT_EQ(fresh->code(), saved->code());
    ASSERT_EQ(fresh->word_lengths(), saved->word_lengths());
    ASSERT_EQ(fresh->size(), saved->size());
    for (size_t i = 0; i < fresh->size(); ++i) {
      const auto& a = fresh->components()[i];
      const auto& b = saved->components()[i];
      ASSERT_EQ(a.text, b.text);
      ASSERT_EQ(a.code, b.code);
      ASSERT_EQ(a.weight, b.weight);
      ASSERT_EQ(a.quality_len, b.quality_len);
      ASSERT_EQ(a.manual_version, b.manual_version);
    }
  }
};

TEST_F(IncrementalSearchTest,
       SameHitPositionCompetesUntilTheModelScoresTheTail) {
  const WordQuery query{
      1, [](size_t, size_t, const string&, const Code&) { return 1u; }};
  WordGraph graph;
  AddWord(graph, 0, query.Vertex(3, 1), "沧茫的", -1);
  AddWord(graph, 0, query.Vertex(3, 1), "苍茫的", -4);
  AddWord(graph, query.Vertex(3, 1), query.Vertex(5, 1), "天涯", -1);
  auto sentences = poet->MakeFilteredSentences(graph, 5, "", 1, 0.1, query);
  ASSERT_EQ(1u, sentences.size());
  EXPECT_EQ("苍茫的天涯", sentences.front()->text());
}

TEST_F(IncrementalSearchTest, OldFinalBonusExpiresAndAnAlternativeWins) {
  WordGraph graph;
  AddWord(graph, 0, 1, "帮忙的", 1);
  AddWord(graph, 0, 1, "苍茫的", 0);
  AddWord(graph, 1, 2, "天", 0);
  auto before = poet->ContinueSentence(Clone(graph), 2, "", history);
  ASSERT_TRUE(before);
  EXPECT_EQ("帮忙的天", before->text());
  AddWord(graph, 2, 3, "涯", 0);
  CountingGrammar::calls = 0;
  auto after = poet->ContinueSentence(Clone(graph), 3, "", history);
  ASSERT_TRUE(after);
  EXPECT_EQ("苍茫的天涯", after->text());
  // Both predecessors of 天 are rescored, then one transition to 涯.
  // The two scores ending at position 1 are reused.
  EXPECT_EQ(3u, CountingGrammar::calls);
  EXPECT_EQ("帮忙的天", before->text());
  Compare(graph, 3);
}

TEST_F(IncrementalSearchTest, LongEdgeStartsBeforeTheRecomputedSuffix) {
  WordGraph graph;
  AddWord(graph, 0, 1, "帮忙的", 1);
  AddWord(graph, 0, 1, "苍茫的", 0);
  AddWord(graph, 1, 2, "天", 0);
  Compare(graph, 2);
  AddWord(graph, 1, 3, "天涯", 0);
  AddWord(graph, 2, 3, "啊", 0);
  auto after = poet->ContinueSentence(Clone(graph), 3, "", history);
  ASSERT_TRUE(after);
  EXPECT_EQ("苍茫的天涯", after->text());
  EXPECT_EQ((vector<size_t>{1, 2}), after->word_lengths());
  Compare(graph, 3);
}

TEST_F(IncrementalSearchTest, PreviousWholeWordCanBecomeTheFirstComponent) {
  WordGraph graph;
  AddWord(graph, 0, 1, "甲", 0);
  AddWord(graph, 1, 2, "乙", 0);
  AddWord(graph, 0, 2, "成词", 100);
  Compare(graph, 2);
  AddWord(graph, 2, 3, "丙", 0);
  auto sentence = poet->ContinueSentence(Clone(graph), 3, "", history);
  ASSERT_TRUE(sentence);
  EXPECT_EQ("成词丙", sentence->text());
  Compare(graph, 3);
}

TEST_F(IncrementalSearchTest, ChangesInWeightsReadingsOrderAndContext) {
  WordGraph graph;
  AddWord(graph, 0, 1, "甲", 0);
  AddWord(graph, 0, 1, "乙", 3);
  for (int i = 1; i < 12; ++i)
    AddWord(graph, i, i + 1, "同", 0);
  Compare(graph, 12);
  Compare(graph, 12, "上文");
  Compare(graph, 12, "别处");
  graph[0][1][0]->weight = 99;
  Compare(graph, 12);
  graph[0][1][0]->code[0] = 55;
  graph[0][1][0]->manual_version = 41;
  graph[0][1][0]->quality_len = 2;
  Compare(graph, 12);
  graph[0][1].erase(graph[0][1].begin());
  Compare(graph, 12);
  graph.erase(4);
  Compare(graph, 12);
  AddWord(graph, 0, 6, "新词", 4);
  Compare(graph, 12);
  graph[2][3].clear();
  Compare(graph, 12);
}

TEST_F(IncrementalSearchTest, FiveThousandGraphChangesAgainstFreshSearch) {
  std::mt19937 rng(728917);
  for (int test = 0; test < 125; ++test) {
    history.reset();
    WordGraph graph;
    int n = 0;
    for (int step = 0; step < 40; ++step) {
      if (n > 3 && rng() % 7 == 0) {
        --n;
        graph.erase(n);
        for (auto& [from, edges] : graph)
          edges.erase(n + 1);
      } else {
        ++n;
        const int count = 1 + rng() % 10;
        for (int k = 0; k < count; ++k)
          AddWord(graph, n - 1, n, std::to_string(rng() % 14),
                  double(rng() % 8), rng() % 32);
        if (n > 2 && rng() % 2 == 0)
          AddWord(graph, rng() % (n - 1), n, "长" + std::to_string(rng() % 7),
                  rng() % 7);
      }
      if (n > 2 && rng() % 4 == 0) {
        int from = rng() % (n - 1);
        auto& words = graph[from][from + 1];
        if (rng() % 3 == 0)
          words.clear();
        AddWord(graph, from, from + 1, "变" + std::to_string(rng() % 9),
                rng() % 18, rng() % 67);
        if (rng() % 3 == 0)
          std::reverse(words.begin(), words.end());
      }
      SCOPED_TRACE(::testing::Message() << "case=" << test << " step=" << step);
      Compare(graph, n, rng() % 11 == 0 ? "上文" : "");
      if (HasFatalFailure())
        return;
    }
  }
}

}  // namespace
}  // namespace rime
#endif
