//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-03 GONG Chen <chen.sst@gmail.com>
//
#include <gtest/gtest.h>
#include <cstring>
#include <memory>
#include <vector>
#include <rime/algo/syllabifier.h>
#include <rime/dict/table.h>

class RimeTableTest : public ::testing::Test {
 public:
  void SetUp() override {
    if (!table_) {
      table_ = std::make_unique<rime::Table>(rime::path{"table_test.bin"});
      table_->Remove();
      rime::Syllabary syll;
      rime::Vocabulary voc;
      PrepareSampleVocabulary(syll, voc);
      ASSERT_TRUE(table_->Build(syll, voc, total_num_entries));
      ASSERT_TRUE(table_->Save());
    }
    table_->Load();
  }
  void TearDown() override { table_->Close(); }

 protected:
  static const int total_num_entries = 8;

  static void PrepareSampleVocabulary(rime::Syllabary& syll,
                                      rime::Vocabulary& voc);
  static rime::string Text(const rime::TableAccessor& a) {
    return table_->GetEntryText(*a.entry());
  }
  static rime::the<rime::Table> table_;
};

rime::the<rime::Table> RimeTableTest::table_;

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
class InspectableTable : public rime::Table {
 public:
  using Table::Table;
  bool has_builder() const { return bool(string_table_builder_); }
};
#endif

TEST(TableBuilder, CompactSingleSyllableOutputMatchesVocabulary) {
  auto compare_outputs = [](bool sort_by_weight, const char* suffix) {
    const rime::path vocabulary_path{std::string("table_vocabulary_") + suffix +
                                     ".bin"};
    const rime::path compact_path{std::string("table_compact_") + suffix +
                                  ".bin"};
    rime::Table vocabulary_table(vocabulary_path);
    rime::Table compact_table(compact_path);
    vocabulary_table.Remove();
    compact_table.Remove();

    rime::Syllabary syllabary{"a", "b", "c"};
    rime::Vocabulary vocabulary;
    rime::Code a_code;
    a_code.push_back(0);
    rime::Code b_code;
    b_code.push_back(1);
    vocabulary[0].entries.push_back({"first", a_code, 1.0});
    vocabulary[0].entries.push_back({"second", a_code, 2.0});
    vocabulary[1].entries.push_back({"third", b_code, 3.0});

    rime::CompactDictEntryList compact;
    compact.text = "firstsecondthird";
    compact.entries = {{0, 5, 0, 1.0}, {5, 6, 0, 2.0}, {11, 5, 1, 3.0}};
    compact.page_offsets = {0, 2, 3, 3};
    if (sort_by_weight) {
      vocabulary.SortHomophones();
      std::swap(compact.entries[0], compact.entries[1]);
    }

    ASSERT_TRUE(vocabulary_table.Build(syllabary, vocabulary, 3, 17));
    ASSERT_TRUE(compact_table.Build(syllabary, compact, 3, 17));
    ASSERT_TRUE(vocabulary_table.Save());
    ASSERT_TRUE(compact_table.Save());
    ASSERT_TRUE(vocabulary_table.Load());
    ASSERT_TRUE(compact_table.Load());

    // Keep the Rime-owned binary layout identical. MARISA 0.3.1's
    // FlatVector can serialize unused, uninitialized bits on 32-bit builds,
    // so comparing the entire opaque trie image is not a portable test.
    const auto* vocabulary_meta = vocabulary_table.metadata();
    const auto* compact_meta = compact_table.metadata();
    ASSERT_TRUE(vocabulary_meta);
    ASSERT_TRUE(compact_meta);
    ASSERT_TRUE(vocabulary_meta->string_table);
    ASSERT_TRUE(compact_meta->string_table);
    const auto vocabulary_index_size =
        vocabulary_meta->string_table.get() -
        reinterpret_cast<const char*>(vocabulary_meta);
    const auto compact_index_size = compact_meta->string_table.get() -
                                    reinterpret_cast<const char*>(compact_meta);
    ASSERT_GT(vocabulary_index_size, 0);
    ASSERT_EQ(vocabulary_index_size, compact_index_size);
    ASSERT_EQ(vocabulary_table.file_size(), compact_table.file_size());
    EXPECT_EQ(0, std::memcmp(vocabulary_meta, compact_meta,
                             static_cast<size_t>(vocabulary_index_size)));
    EXPECT_EQ(17u, compact_meta->dict_file_checksum);
    EXPECT_EQ(3u, compact_meta->num_syllables);
    EXPECT_EQ(3u, compact_meta->num_entries);

    // Verify every persisted entry, including order, weights and the empty
    // syllable page, rather than treating an opaque trie byte as a word.
    using WeightedText = std::pair<rime::string, float>;
    std::vector<std::vector<WeightedText>> expected{
        {{"first", 1.0f}, {"second", 2.0f}}, {{"third", 3.0f}}, {}};
    if (sort_by_weight)
      std::swap(expected[0][0], expected[0][1]);
    for (rime::SyllableId id = 0; id < 3; ++id) {
      EXPECT_EQ(vocabulary_table.GetSyllableById(id),
                compact_table.GetSyllableById(id));
      EXPECT_EQ(rime::string(1, static_cast<char>('a' + id)),
                compact_table.GetSyllableById(id));
      auto ordinary = vocabulary_table.QueryWords(id);
      auto compressed = compact_table.QueryWords(id);
      ASSERT_EQ(expected[id].size(), ordinary.remaining());
      ASSERT_EQ(expected[id].size(), compressed.remaining());
      for (const auto& [text, weight] : expected[id]) {
        ASSERT_FALSE(ordinary.exhausted());
        ASSERT_FALSE(compressed.exhausted());
        ASSERT_TRUE(ordinary.entry());
        ASSERT_TRUE(compressed.entry());
        EXPECT_EQ(text, vocabulary_table.GetEntryText(*ordinary.entry()));
        EXPECT_EQ(text, compact_table.GetEntryText(*compressed.entry()));
        EXPECT_FLOAT_EQ(weight, ordinary.entry()->weight);
        EXPECT_FLOAT_EQ(weight, compressed.entry()->weight);
        ordinary.Next();
        compressed.Next();
      }
      EXPECT_TRUE(ordinary.exhausted());
      EXPECT_TRUE(compressed.exhausted());
    }

    vocabulary_table.Close();
    compact_table.Close();

    vocabulary_table.Remove();
    compact_table.Remove();
  };
  compare_outputs(false, "original");
  compare_outputs(true, "sorted");
}

TEST(TableBuilder, CompactIndexKeepsExactAndTailOrder) {
  const rime::Syllabary syllabary{"a", "b", "c", "d"};
  rime::Table table(rime::path{"table_compact_phrases.bin"});
  table.Remove();
  rime::CompactVocabulary compact;
  compact.text = "ABCD";
  compact.codes = {0, 0, 1, 2, 0, 1, 2, 3, 0, 1, 2, 1, 0};
  compact.entries = {{0, 1, 0, 1, 1.0},
                     {1, 1, 1, 3, 2.0},
                     {2, 1, 4, 4, 4.0},
                     {3, 1, 8, 5, 3.0}};
  ASSERT_TRUE(table.Build(syllabary, std::move(compact), 4, 17));
  ASSERT_TRUE(table.Save());
  ASSERT_TRUE(table.Load());
  EXPECT_EQ(17u, table.dict_file_checksum());
  auto single = table.QueryWords(0);
  ASSERT_EQ(1u, single.remaining());
  EXPECT_EQ("A", table.GetEntryText(*single.entry()));
  rime::Code code;
  code.assign({0, 1, 2});
  auto exact = table.QueryPhrases(code);
  ASSERT_EQ(1u, exact.remaining());
  EXPECT_EQ("B", table.GetEntryText(*exact.entry()));
  code.push_back(3);
  auto tail = table.QueryPhrases(code);
  ASSERT_EQ(2u, tail.remaining());
  EXPECT_EQ("C", table.GetEntryText(*tail.entry()));
  EXPECT_EQ(code, tail.code());
  ASSERT_TRUE(tail.Next());
  EXPECT_EQ("D", table.GetEntryText(*tail.entry()));
  code.assign({0, 1, 2, 1, 0});
  EXPECT_EQ(code, tail.code());
  EXPECT_FALSE(tail.Next());
  table.Close();
  table.Remove();
}

TEST(TableBuilder, RejectsMalformedCompactVocabulary) {
  rime::Syllabary syllabary{"0"};
  rime::Table table(rime::path{"table_malformed.bin"});
  table.Remove();

  auto make_vocabulary = [] {
    rime::CompactVocabulary compact;
    compact.text = "ab";
    compact.codes = {0};
    rime::CompactEntry entry;
    entry.text_length = 1;
    entry.code_length = 1;
    entry.weight = 1.0;
    compact.entries.push_back(entry);
    return compact;
  };

  auto compact = make_vocabulary();
  compact.entries[0].text_offset = 2;  // past the text blob
  EXPECT_FALSE(table.Build(syllabary, std::move(compact), 1));

  compact = make_vocabulary();
  compact.entries[0].code_offset = 1;  // past the code blob
  EXPECT_FALSE(table.Build(syllabary, std::move(compact), 1));

  compact = make_vocabulary();
  compact.entries[0].code_length = 0;  // empty code
  EXPECT_FALSE(table.Build(syllabary, std::move(compact), 1));

  compact = make_vocabulary();
  compact.codes.push_back(1);  // invalid syllable below the head index
  compact.entries[0].code_length = 2;
  EXPECT_FALSE(table.Build(syllabary, std::move(compact), 1));

  compact = make_vocabulary();
  compact.codes.push_back(0);
  compact.entries.push_back(compact.entries.front());
  compact.entries[0].code_length = 2;  // exact code after a longer code
  EXPECT_FALSE(table.Build(syllabary, std::move(compact), 2));

  table.Remove();
}

void RimeTableTest::PrepareSampleVocabulary(rime::Syllabary& syll,
                                            rime::Vocabulary& voc) {
  rime::ShortDictEntry d;
  syll.insert("0");
  // no entries for '0', however
  syll.insert("1");
  d.code.push_back(1);
  d.text = "yi";
  d.weight = 1.0;
  voc[1].entries.push_back(d);
  syll.insert("2");
  d.code.back() = 2;
  d.text = "er";
  voc[2].entries.push_back(d);
  d.text = "liang";
  voc[2].entries.push_back(d);
  d.text = "lia";
  voc[2].entries.push_back(d);
  syll.insert("3");
  d.code.back() = 3;
  d.text = "san";
  voc[3].entries.push_back(d);
  d.text = "sa";
  voc[3].entries.push_back(d);
  syll.insert("4");
  auto lv2 = rime::New<rime::Vocabulary>();
  voc[1].next_level = lv2;
  auto lv3 = rime::New<rime::Vocabulary>();
  (*lv2)[2].next_level = lv3;
  auto lv4 = rime::New<rime::Vocabulary>();
  (*lv3)[3].next_level = lv4;
  d.code.back() = 1;
  d.code.push_back(2);
  d.code.push_back(3);
  d.text = "yi-er-san";
  (*lv3)[3].entries.push_back(d);
  d.code.push_back(4);
  d.text = "yi-er-san-si";
  (*lv4)[-1].entries.push_back(d);
  d.code.resize(3);
  d.code.push_back(2);
  d.code.push_back(1);
  d.text = "yi-er-san-er-yi";
  (*lv4)[-1].entries.push_back(d);
}

TEST_F(RimeTableTest, IntegrityTest) {
  table_ = std::make_unique<rime::Table>(rime::path{"table_test.bin"});
  ASSERT_TRUE(bool(table_));
  ASSERT_TRUE(table_->Load());
}

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST_F(RimeTableTest, BuilderReleasedAfterSuccessfulRetry) {
  InspectableTable table(rime::path{"table_retry_test.bin"});
  table.Remove();
  rime::Syllabary syll;
  rime::Vocabulary voc;
  PrepareSampleVocabulary(syll, voc);

  auto tail = (*(*voc[1].next_level)[2].next_level)[3].next_level;
  auto entries = std::move((*tail)[-1].entries);
  tail->erase(-1);
  EXPECT_FALSE(table.Build(syll, voc, total_num_entries));
  EXPECT_TRUE(table.has_builder());

  (*tail)[-1].entries = std::move(entries);
  table.Remove();
  ASSERT_TRUE(table.Build(syll, voc, total_num_entries));
  EXPECT_FALSE(table.has_builder());
  ASSERT_TRUE(table.Save());
  ASSERT_TRUE(table.Load());
  auto result = table.QueryWords(2);
  ASSERT_EQ(3, result.remaining());
  EXPECT_EQ("er", table.GetEntryText(*result.entry()));
  ASSERT_TRUE(result.Next());
  EXPECT_EQ("liang", table.GetEntryText(*result.entry()));
  ASSERT_TRUE(result.Next());
  EXPECT_EQ("lia", table.GetEntryText(*result.entry()));
  table.Remove();
}
#endif

TEST_F(RimeTableTest, SimpleQuery) {
  EXPECT_STREQ("0", table_->GetSyllableById(0).c_str());
  EXPECT_STREQ("3", table_->GetSyllableById(3).c_str());
  EXPECT_STREQ("4", table_->GetSyllableById(4).c_str());

  rime::TableAccessor v = table_->QueryWords(1);
  ASSERT_FALSE(v.exhausted());
  ASSERT_EQ(1, v.remaining());
  ASSERT_TRUE(v.entry() != nullptr);
  EXPECT_STREQ("yi", Text(v).c_str());
  EXPECT_EQ(1.0, v.entry()->weight);
  EXPECT_FALSE(v.Next());

  v = table_->QueryWords(2);
  ASSERT_EQ(3, v.remaining());
  EXPECT_STREQ("er", Text(v).c_str());
  v.Next();
  EXPECT_STREQ("liang", Text(v).c_str());
  v.Next();
  EXPECT_STREQ("lia", Text(v).c_str());

  v = table_->QueryWords(3);
  ASSERT_EQ(2, v.remaining());
  EXPECT_STREQ("san", Text(v).c_str());
  v.Next();
  EXPECT_STREQ("sa", Text(v).c_str());

  rime::Code code;
  code.push_back(1);
  code.push_back(2);
  code.push_back(3);
  v = table_->QueryPhrases(code);
  ASSERT_FALSE(v.exhausted());
  ASSERT_EQ(1, v.remaining());
  ASSERT_TRUE(v.entry() != nullptr);
  EXPECT_STREQ("yi-er-san", Text(v).c_str());
  ASSERT_TRUE(v.extra_code() == nullptr);
  EXPECT_FALSE(v.Next());

  code.push_back(4);
  v = table_->QueryPhrases(code);
  EXPECT_FALSE(v.exhausted());
  EXPECT_EQ(2, v.remaining());
  ASSERT_TRUE(v.entry() != nullptr);
  EXPECT_STREQ("yi-er-san-si", Text(v).c_str());
  ASSERT_TRUE(v.extra_code() != nullptr);
  ASSERT_EQ(1, v.extra_code()->size);
  EXPECT_EQ(4, *v.extra_code()->at);
  EXPECT_TRUE(v.Next());
  ASSERT_TRUE(v.entry() != nullptr);
  EXPECT_STREQ("yi-er-san-er-yi", Text(v).c_str());
  ASSERT_TRUE(v.extra_code() != nullptr);
  ASSERT_EQ(2, v.extra_code()->size);
  EXPECT_EQ(2, v.extra_code()->at[0]);
  EXPECT_EQ(1, v.extra_code()->at[1]);
}

TEST_F(RimeTableTest, QueryWithSyllableGraph) {
  const rime::string input("yiersansi");
  rime::SyllableGraph g;
  g.input_length = input.length();
  g.interpreted_length = g.input_length;
  g.vertices[0] = rime::kNormalSpelling;
  g.vertices[2] = rime::kNormalSpelling;
  g.vertices[4] = rime::kNormalSpelling;
  g.vertices[7] = rime::kNormalSpelling;
  g.vertices[9] = rime::kNormalSpelling;
  g.edges[0][2][1].type = rime::kNormalSpelling;
  g.edges[0][2][1].end_pos = 2;
  g.edges[2][4][2].type = rime::kNormalSpelling;
  g.edges[2][4][2].end_pos = 4;
  g.edges[4][7][3].type = rime::kNormalSpelling;
  g.edges[4][7][3].end_pos = 7;
  g.edges[7][9][4].type = rime::kNormalSpelling;
  g.edges[7][9][4].end_pos = 9;
  g.indices[0][1].push_back(&g.edges[0][2][1]);
  g.indices[2][2].push_back(&g.edges[2][4][2]);
  g.indices[4][3].push_back(&g.edges[4][7][3]);
  g.indices[7][4].push_back(&g.edges[7][9][4]);

  rime::TableQueryResult result;
  ASSERT_TRUE(table_->Query(g, 0, &result));
  EXPECT_EQ(2, result.size());
  ASSERT_TRUE(result.find(2) != result.end());
  ASSERT_EQ(1, result[2].size());
  EXPECT_STREQ("yi", Text(result[2].front()).c_str());
  ASSERT_TRUE(result.find(7) != result.end());
  ASSERT_EQ(2, result[7].size());
  EXPECT_STREQ("yi-er-san", Text(result[7].front()).c_str());
  EXPECT_STREQ("yi-er-san-si", Text(result[7].back()).c_str());
  ASSERT_EQ(1, result[7].back().extra_code()->size);
  EXPECT_EQ(4, result[7].back().extra_code()->at[0]);
  ASSERT_TRUE(result.find(6) == result.end());
  ASSERT_TRUE(result.find(7) != result.end());

  ASSERT_TRUE(table_->Query(g, 2, &result));
  EXPECT_EQ(1, result.size());
  ASSERT_TRUE(result.find(4) != result.end());
  ASSERT_EQ(1, result[4].size());
  EXPECT_STREQ("er", Text(result[4].front()).c_str());
  EXPECT_TRUE(result[4].front().Next());
  EXPECT_STREQ("liang", Text(result[4].front()).c_str());
  EXPECT_TRUE(result[4].front().Next());
  EXPECT_STREQ("lia", Text(result[4].front()).c_str());
  EXPECT_FALSE(result[4].front().Next());
}

namespace {

rime::SyllableGraph MakeGraph(const std::vector<std::vector<int>>& readings) {
  rime::SyllableGraph graph;
  graph.input_length = graph.interpreted_length = readings.size();
  for (size_t pos = 0; pos < readings.size(); ++pos) {
    for (int id : readings[pos])
      graph.edges[pos][pos + 1][id].end_pos = pos + 1;
  }
  // Finish building the flat maps before taking addresses of their edges.
  for (auto& [pos, ends] : graph.edges) {
    for (auto& [id, edge] : ends.begin()->second)
      graph.indices[pos][id].push_back(&edge);
  }
  return graph;
}

}  // namespace

TEST_F(RimeTableTest, WideSharedKeysKeepEveryReadingAndExactPrefix) {
  // A combined spelling index can contain IDs absent from this table.
  std::vector<int> wide;
  for (int id = 0; id < 32; ++id)
    wide.push_back(id);
  auto graph = MakeGraph({{0}, {1}, wide, wide, {2}, {1}});
  rime::TableQueryResult result;
  ASSERT_TRUE(table_->Query(graph, 1, &result));
  ASSERT_EQ(1u, result[2].size());
  EXPECT_EQ("yi", Text(result[2].front()));
  ASSERT_EQ(2u, result[4].size());
  EXPECT_EQ("yi-er-san", Text(result[4].front()));
  auto& tails = result[4].back();
  EXPECT_EQ("yi-er-san-si", Text(tails));
  ASSERT_TRUE(tails.Next());
  EXPECT_EQ("yi-er-san-er-yi", Text(tails));
}

TEST_F(RimeTableTest, RemappedChildrenUseGlobalReadings) {
  rime::SyllableIdMap ids;
  ids.to_local = {4, 3, 2, 1, 0};
  ids.to_global = {4, 3, 2, 1, 0};
  auto graph = MakeGraph({{3}, {2}, {1}, {0}});
  rime::TableQueryResult result;
  ASSERT_TRUE(table_->Query(graph, 0, &result, &ids));
  ASSERT_EQ(2u, result[3].size());
  EXPECT_EQ("yi-er-san", Text(result[3].front()));
  EXPECT_EQ("yi-er-san-si", Text(result[3].back()));
  const auto code = result[3].back().code();
  ASSERT_EQ(4u, code.size());
  EXPECT_EQ(0, code.back());
}

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST_F(RimeTableTest, ASecondTailCanMatchWhenTheFirstCannot) {
  auto graph = MakeGraph({{1}, {2}, {3}, {2}, {1}});
  rime::TableQueryResult result;
  ASSERT_TRUE(table_->Query(graph, 0, &result, nullptr,
                            rime::Table::TailMode::kMatchInput, nullptr));
  ASSERT_EQ(2u, result[3].size());
  auto& tails = result[3].back();
  ASSERT_TRUE(tails.Next());
  EXPECT_EQ("yi-er-san-er-yi", Text(tails));
}

TEST_F(RimeTableTest, MissingThirdSyllableStillTracksItsPosition) {
  auto graph = MakeGraph({{1}, {2}, {4}});
  rime::TableQueryResult result;
  size_t dependency = 0;
  ASSERT_TRUE(table_->Query(graph, 0, &result, nullptr,
                            rime::Table::TailMode::kMatchInput, &dependency));
  EXPECT_EQ(2u, dependency);
  ASSERT_EQ(1u, result.size());
  ASSERT_EQ(1u, result[1].size());
  EXPECT_EQ("yi", Text(result[1].front()));
}

TEST_F(RimeTableTest, PrefixCompletionsDoNotNeedAnotherInputEdge) {
  auto graph = MakeGraph({{1}, {2}});
  rime::TableQueryResult result;
  std::vector<rime::TablePrefixMatch> completions;
  ASSERT_TRUE(table_->Query(graph, 0, &result, nullptr,
                            rime::Table::TailMode::kMatchInput, nullptr, 0,
                            &completions));
  ASSERT_EQ(2u, completions.size());
  EXPECT_EQ(2u, completions.front().matched_code_size);
  EXPECT_EQ("yi-er-san", Text(completions.front().entries));
  EXPECT_EQ("yi-er-san-si", Text(completions.back().entries));
}
#endif
