//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-05 GONG Chen <chen.sst@gmail.com>
//
#include <gtest/gtest.h>
#include <algorithm>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <string_view>
#include <tuple>
#include <rime_api.h>
#include <rime/dict/dict_settings.h>
#include <rime/dict/entry_collector.h>
#include <rime/common.h>
#include <rime/algo/encoder.h>
#include <rime/algo/syllabifier.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/dict_compiler.h>

class RimeDictionaryTest : public ::testing::Test {
 public:
  void SetUp() override {
    if (!dict_) {
      dict_ = std::make_unique<rime::Dictionary>(
          "dictionary_test", std::vector<std::string>{},
          std::vector<rime::of<rime::Table>>{
              rime::New<rime::Table>(rime::path{"dictionary_test.table.bin"})},
          rime::New<rime::Prism>(rime::path{"dictionary_test.prism.bin"}));
    }
    if (!rebuilt_) {
      dict_->Remove();
      rime::DictCompiler dict_compiler(dict_.get());
      dict_compiler.Compile(rime::path());  // no schema file
      rebuilt_ = true;
    }
    dict_->Load();
  }
  void TearDown() override { dict_.reset(); }

 protected:
  static rime::the<rime::Dictionary> dict_;
  static bool rebuilt_;
};

rime::the<rime::Dictionary> RimeDictionaryTest::dict_;
bool RimeDictionaryTest::rebuilt_ = false;

TEST_F(RimeDictionaryTest, Ready) {
  EXPECT_TRUE(dict_->loaded());
}

TEST_F(RimeDictionaryTest, SimpleLookup) {
  ASSERT_TRUE(dict_->loaded());
  rime::DictEntryIterator it;
  dict_->LookupWords(&it, "zhong", false);
  ASSERT_FALSE(it.exhausted());
  EXPECT_EQ("\xe4\xb8\xad", it.Peek()->text);  // 中
  ASSERT_EQ(1, it.Peek()->code.size());
  rime::RawCode raw_code;
  ASSERT_TRUE(dict_->Decode(it.Peek()->code, &raw_code));
  EXPECT_EQ("zhong", raw_code.ToString());
}

TEST_F(RimeDictionaryTest, PredictiveLookup) {
  ASSERT_TRUE(dict_->loaded());
  rime::DictEntryIterator it;
  dict_->LookupWords(&it, "z", true);
  ASSERT_FALSE(it.exhausted());
  EXPECT_EQ("\xe5\x88\x99", it.Peek()->text);  // 则
  ASSERT_EQ(1, it.Peek()->code.size());
  rime::RawCode raw_code;
  ASSERT_TRUE(dict_->Decode(it.Peek()->code, &raw_code));
  EXPECT_EQ("ze", raw_code.ToString());
}

TEST_F(RimeDictionaryTest, LookupWordsAcceptsStringView) {
  ASSERT_TRUE(dict_->loaded());
  // A view into a larger buffer is looked up like a standalone string.
  const rime::string buffer = "xxzhongyy";
  std::string_view code(buffer.data() + 2, 5);
  rime::DictEntryIterator it;
  EXPECT_EQ(1u, dict_->LookupWords(&it, code, false));
  ASSERT_FALSE(it.exhausted());
  EXPECT_EQ("\xe4\xb8\xad", it.Peek()->text);  // 中
}

TEST_F(RimeDictionaryTest, PredictiveLookupFromInputPrefixView) {
  ASSERT_TRUE(dict_->loaded());
  // The sentence translator hands the dictionary views of the current input,
  // so predictive lookups must work on prefixes that are not NUL-terminated.
  const rime::string input = "zheshiyigebijiaochangdeshurufa";
  std::string_view active_input(input);
  rime::DictEntryIterator it;
  EXPECT_GT(dict_->LookupWords(&it, active_input.substr(0, 1), true), 0u);
  ASSERT_FALSE(it.exhausted());
  EXPECT_FALSE(it.Peek()->text.empty());
}

TEST_F(RimeDictionaryTest, LookupWordsIgnoresEmptyCode) {
  // Darts reads a zero length as "NUL-terminated", so an empty view must be
  // rejected before it reaches the trie.
  const rime::string code = "zhong";
  // A zero-length view that still points at "zhong": Darts would resolve it.
  const std::string_view empty_prefix = std::string_view(code).substr(0, 0);
  ASSERT_EQ(code.data(), empty_prefix.data());
  rime::DictEntryIterator prefix;
  EXPECT_EQ(0u, dict_->LookupWords(&prefix, empty_prefix, false));
  EXPECT_TRUE(prefix.exhausted());

  // A default-constructed view has no data pointer at all.
  rime::DictEntryIterator it;
  EXPECT_EQ(0u, dict_->LookupWords(&it, std::string_view(), false));
  EXPECT_TRUE(it.exhausted());
}

TEST_F(RimeDictionaryTest, ScriptLookup) {
  ASSERT_TRUE(dict_->loaded());
  rime::SyllableGraph g;
  rime::Syllabifier s;
  rime::string input("shurufa");
  ASSERT_TRUE(s.BuildSyllableGraph(input, *dict_->prism(), &g) > 0);
  EXPECT_EQ(g.interpreted_length, g.input_length);
  auto c = dict_->Lookup(g, 0);
  ASSERT_TRUE(bool(c));

  ASSERT_TRUE(c->find(3) != c->end());
  rime::DictEntryIterator& d3((*c)[3]);
  EXPECT_FALSE(d3.exhausted());
  auto e1 = d3.Peek();
  ASSERT_TRUE(bool(e1));
  EXPECT_EQ(1, e1->code.size());
  EXPECT_EQ(3, e1->text.length());
  EXPECT_TRUE(d3.Next());

  ASSERT_TRUE(c->find(5) != c->end());
  rime::DictEntryIterator& d5((*c)[5]);
  EXPECT_FALSE(d5.exhausted());
  auto e2 = d5.Peek();
  ASSERT_TRUE(bool(e2));
  EXPECT_EQ(2, e2->code.size());

  ASSERT_TRUE(c->find(7) != c->end());
  rime::DictEntryIterator& d7((*c)[7]);
  EXPECT_FALSE(d7.exhausted());
  auto e3 = d7.Peek();
  ASSERT_TRUE(bool(e3));
  EXPECT_EQ(3, e3->code.size());
  EXPECT_EQ(9, e3->text.length());
  EXPECT_FALSE(d7.Next());
}

TEST_F(RimeDictionaryTest, CachedScriptLookupKeepsPredictiveAndExactOrder) {
  rime::SyllableGraph graph;
  const rime::string input = "buhaoyisi";
  ASSERT_EQ(input.size(), rime::Syllabifier().BuildSyllableGraph(
                              input, *dict_->prism(), &graph));
  rime::Dictionary::LookupCache cache(*dict_, graph, 0);
  auto candidates = [](const rime::an<rime::DictEntryCollector>& result) {
    std::vector<std::tuple<size_t, rime::string, rime::Code, size_t, double>>
        entries;
    if (result) {
      for (auto& [end, words] : *result) {
        for (; !words.exhausted(); words.Next()) {
          const auto word = words.Peek();
          entries.emplace_back(end, word->text, word->code,
                               word->matching_code_size, word->weight);
        }
      }
    }
    return entries;
  };

  const auto predictive = candidates(cache.Lookup(nullptr, true));
  const auto exact = candidates(cache.Lookup(nullptr));
  ASSERT_TRUE(std::any_of(exact.begin(), exact.end(), [](const auto& entry) {
    return std::get<2>(entry).size() > rime::Code::kIndexCodeMaxLength;
  }));
  EXPECT_EQ(candidates(dict_->Lookup(graph, 0, nullptr, true)), predictive);
  EXPECT_EQ(candidates(dict_->Lookup(graph, 0)), exact);
  EXPECT_EQ(candidates(cache.Lookup(nullptr, true)), predictive);
  for (bool predict : {false, true}) {
    for (size_t end = 1; end <= input.size(); ++end) {
      auto expected = predict ? predictive : exact;
      expected.erase(std::remove_if(expected.begin(), expected.end(),
                                    [end](const auto& entry) {
                                      return std::get<0>(entry) != end;
                                    }),
                     expected.end());
      EXPECT_EQ(expected, candidates(dict_->Lookup(graph, 0, nullptr, predict,
                                                   0.0, end)));
    }
  }
}

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST_F(RimeDictionaryTest, PrunedTailIsRecheckedAfterEditingItsFirstSyllable) {
  rime::SyllableGraph missing;
  rime::SyllableGraph matching;
  rime::Syllabifier syllabifier;
  ASSERT_EQ(9u, syllabifier.BuildSyllableGraph("buhaoyiba", *dict_->prism(),
                                               &missing));
  ASSERT_EQ(9u, syllabifier.BuildSyllableGraph("buhaoyisi", *dict_->prism(),
                                               &matching));
  const auto& table = dict_->primary_table();
  rime::TableQueryResult raw;
  ASSERT_TRUE(table->Query(missing, 0, &raw));
  ASSERT_FALSE(raw[7].empty());
  ASSERT_NE(nullptr, raw[7].back().extra_code());

  rime::TableQueryResult filtered;
  size_t dependency = 0;
  ASSERT_TRUE(table->Query(missing, 0, &filtered, nullptr,
                           rime::Table::TailMode::kMatchInput, &dependency));
  EXPECT_EQ(7u, dependency);
  EXPECT_EQ(0u, filtered.count(7));
  EXPECT_EQ(1u, filtered.count(5));

  rime::Dictionary::LookupCache cache(*dict_);
  auto has_word = [&](const rime::SyllableGraph& graph) {
    cache.Refresh(graph);
    auto entries = cache.Lookup(nullptr);
    return entries && entries->count(9) != 0;
  };
  EXPECT_FALSE(has_word(missing));
  EXPECT_TRUE(has_word(matching));
  EXPECT_FALSE(has_word(missing));
}
#endif

TEST(RimeAuxiliaryCompilationTest, SingleCharacterTableUsesPureCode) {
  rime::DictSettings settings;
  std::istringstream header(
      "name: single_test\nversion: 1.0\n"
      "sort: by_weight\n");
  ASSERT_TRUE(settings.LoadFromStream(header));
  rime::EntryCollector collector;
  collector.Configure(&settings);
  collector.CreateEntry("甲", "ab", "100");
  std::vector<rime::string> codes;
  ASSERT_TRUE(collector.TranslateWord("甲", &codes));
  ASSERT_EQ(1u, codes.size());
  EXPECT_EQ("ab", codes.front());
}

TEST(RimeAuxiliaryCompilationTest, HeaderlessImportedSourceKeepsFirstRow) {
  std::istringstream input("# data only\n甲\tcd\n家\tef\n");
  rime::DictSettings settings;
  ASSERT_TRUE(settings.LoadDictHeader(input, true));
  EXPECT_TRUE(settings.empty());
  std::string first;
  ASSERT_TRUE(bool(std::getline(input, first)));
  EXPECT_EQ("# data only", first);
  ASSERT_TRUE(bool(std::getline(input, first)));
  EXPECT_EQ("甲\tcd", first);
}

TEST_F(RimeDictionaryTest, ScriptLookupWithExclude) {
  ASSERT_TRUE(dict_->loaded());
  rime::SyllableGraph g;
  rime::Syllabifier s;
  rime::string input("gei");
  rime::hash_set<rime::string> blacklist{"\xe7\xbb\x99"};  // 给
  ASSERT_TRUE(s.BuildSyllableGraph(input, *dict_->prism(), &g) > 0);
  EXPECT_EQ(g.interpreted_length, g.input_length);
  auto c = dict_->Lookup(g, 0, &blacklist);
  EXPECT_TRUE(!c);
}

TEST_F(RimeDictionaryTest, TableLookupWithExclude) {
  ASSERT_TRUE(dict_->loaded());
  rime::string input("gei");
  rime::hash_set<rime::string> blacklist{"\xe7\xbb\x99"};  // 给
  rime::DictEntryIterator iter;
  size_t keys = dict_->LookupWords(&iter, input, true, 100, &blacklist);
  EXPECT_EQ(keys, 1);
  EXPECT_TRUE(iter.exhausted());
}

namespace {

std::vector<std::string> DrainEntries(rime::Dictionary* dictionary,
                                      rime::DictEntryIterator& iterator) {
  std::vector<std::string> entries;
  while (!iterator.exhausted()) {
    auto entry = iterator.Peek();
    rime::RawCode code;
    if (!entry || !dictionary->Decode(entry->code, &code)) {
      ADD_FAILURE() << "invalid dictionary entry";
      break;
    }
    entries.push_back(entry->text + "\t" + code.ToString());
    iterator.Next();
  }
  return entries;
}

void ExpectBestFirst(rime::Dictionary* dictionary,
                     const rime::string& code,
                     size_t minimum) {
  rime::DictEntryIterator iterator;
  dictionary->LookupWords(&iterator, code, true);
  const size_t total = iterator.entry_count();
  ASSERT_GE(total, minimum);
  rime::an<rime::DictEntry> previous;
  rime::set<std::pair<rime::string, rime::string>> seen;
  size_t count = 0;
  while (!iterator.exhausted()) {
    auto entry = iterator.Peek();
    ASSERT_TRUE(entry);
    rime::RawCode spelling;
    ASSERT_TRUE(dictionary->Decode(entry->code, &spelling));
    EXPECT_TRUE(seen.emplace(entry->text, spelling.ToString()).second);
    // Predictive LookupWords now ranks the first candidate as well.
    if (count > 0) {
      if (previous->remaining_code_length == entry->remaining_code_length)
        EXPECT_GE(previous->weight, entry->weight);
      else
        EXPECT_LT(previous->remaining_code_length,
                  entry->remaining_code_length);
    }
    previous = entry;
    ++count;
    iterator.Next();
  }
  EXPECT_EQ(total, count);
}

}  // namespace

TEST_F(RimeDictionaryTest, PredictiveLookupOrder) {
  ExpectBestFirst(dict_.get(), "z", 50);
  ExpectBestFirst(dict_.get(), "", 1000);
}

TEST_F(RimeDictionaryTest, CopiedIteratorsAreIndependent) {
  for (bool heap : {false, true}) {
    SCOPED_TRACE(heap);
    rime::DictEntryIterator original;
    dict_->LookupWords(&original, "z", true);
    if (heap) {
      ASSERT_TRUE(original.Next());
    }
    const auto cached = original.Peek();
    ASSERT_TRUE(cached);
    rime::DictEntryIterator copy(original);
    rime::DictEntryIterator assigned;
    assigned = original;
    auto fork = original.Fork();
    const auto expected = DrainEntries(dict_.get(), copy);
    EXPECT_EQ(cached, original.Peek());
    EXPECT_EQ(expected, DrainEntries(dict_.get(), assigned));
    EXPECT_EQ(expected, DrainEntries(dict_.get(), fork));
    EXPECT_EQ(expected, DrainEntries(dict_.get(), original));
  }
}

TEST_F(RimeDictionaryTest, SkipDropsCachedEntryAndRebuildsHeap) {
  for (bool heap : {false, true}) {
    SCOPED_TRACE(heap);
    rime::DictEntryIterator cached;
    rime::DictEntryIterator fresh;
    dict_->LookupWords(&cached, "z", true);
    dict_->LookupWords(&fresh, "z", true);
    if (heap) {
      ASSERT_TRUE(cached.Next());
      ASSERT_TRUE(fresh.Next());
    }
    const auto first = cached.Peek();
    ASSERT_TRUE(first);
    ASSERT_TRUE(cached.Skip(0));
    EXPECT_EQ(first, cached.Peek());
    ASSERT_TRUE(cached.Skip(3));
    ASSERT_TRUE(fresh.Skip(3));
    EXPECT_EQ(DrainEntries(dict_.get(), fresh),
              DrainEntries(dict_.get(), cached));
  }
  rime::DictEntryIterator oversized;
  dict_->LookupWords(&oversized, "z", true);
  ASSERT_TRUE(oversized.Skip(1));
  EXPECT_FALSE(oversized.Skip(std::numeric_limits<size_t>::max()));
  EXPECT_TRUE(oversized.exhausted());
}

TEST_F(RimeDictionaryTest, TextAdmissionPreservesPredictiveOrder) {
  rime::DictEntryIterator entries;
  dict_->LookupWords(&entries, "z", true);
  const auto raw_count = entries.entry_count();
  auto raw = entries.Fork();
  ASSERT_TRUE(raw.Peek());
  const auto first = raw.Peek()->text;
  ASSERT_TRUE(raw.Next());
  const auto second = raw.Peek()->text;
  ASSERT_TRUE(raw.Next());
  const auto third = raw.Peek()->text;

  auto unfiltered = entries.Fork();
  auto expected = DrainEntries(dict_.get(), unfiltered);
  expected.erase(
      std::remove_if(expected.begin(), expected.end(),
                     [&](const auto& value) {
                       const auto text = value.substr(0, value.find('\t'));
                       return text == first || text == second || text == third;
                     }),
      expected.end());
  ASSERT_FALSE(expected.empty());

  entries.AddTextFilter([&](const auto& text) { return text != first; });
  entries.AddTextFilter([&](const auto& text) { return text != second; });
  entries.AddFilter([&](const auto& entry) { return entry->text != third; });
  EXPECT_EQ(raw_count, entries.entry_count());
  auto filtered_copy = entries.Fork();
  EXPECT_EQ(expected, DrainEntries(dict_.get(), filtered_copy));
  EXPECT_EQ(expected, DrainEntries(dict_.get(), entries));
}

TEST(TableCompletion, SkipsPreviousBatchBeforeExcludingCandidates) {
  const rime::path dict_file{"predictive_batch_test.dict.yaml"};
  const rime::path schema_file{"predictive_batch_test.schema.yaml"};
  std::ofstream(dict_file.c_str())
      << "---\nname: predictive_batch_test\nversion: '1'\n...\n"
      << "first\tpa\t100\nblocked\tpb\t1000\n"
      << "c\tpc\t1\nd\tpd\t1\ne\tpe\t1\nf\tpf\t1\n"
      << "g\tpg\t1\nh\tph\t1\ni\tpi\t1\nj\tpj\t1\n"
      << "second\tpk\t20\nalso-blocked\tpl\t500\nthird\tpm\t10\n";
  std::ofstream(schema_file.c_str()) << R"yaml(schema:
  schema_id: predictive_batch_test
  name: Predictive batch test
engine:
  processors: [speller]
  segmentors: [abc_segmentor]
  translators: [table_translator]
speller:
  alphabet: abcdefghijklmnopqrstuvwxyz
translator:
  dictionary: predictive_batch_test
  enable_user_dict: false
  enable_sentence: false
  dictionary_exclude: [blocked, also-blocked]
)yaml";

  rime::Dictionary dict(
      "predictive_batch_test", {},
      {rime::New<rime::Table>(rime::path{"predictive_batch_test.table.bin"})},
      rime::New<rime::Prism>(rime::path{"predictive_batch_test.prism.bin"}));
  dict.Remove();
  rime::DictCompiler compiler(&dict);
  ASSERT_TRUE(compiler.Compile(rime::path{}));
  auto* api = rime_get_api();
  auto session = api->create_session();
  ASSERT_NE(0, session);
  EXPECT_TRUE(api->select_schema(session, "predictive_batch_test"));
  EXPECT_TRUE(api->process_key(session, 'p', 0));
  rime::vector<rime::string> candidates;
  RimeCandidateListIterator iter{};
  if (api->candidate_list_begin(session, &iter)) {
    while (api->candidate_list_next(&iter))
      candidates.emplace_back(iter.candidate.text);
    api->candidate_list_end(&iter);
  }
  api->destroy_session(session);
  dict.Remove();
  std::filesystem::remove("predictive_batch_test.reverse.bin");
  std::filesystem::remove(schema_file);
  std::filesystem::remove(dict_file);

  const rime::vector<rime::string> expected{
      "first", "c", "d", "e", "f", "g", "h", "i", "j", "second", "third"};
  EXPECT_EQ(expected, candidates);
}

TEST(CompactDictionaryTest, CompilesAndQueriesAllSingleSyllables) {
  rime::the<rime::Dictionary> dict(new rime::Dictionary(
      "compact_dictionary_test", {},
      {rime::New<rime::Table>(rime::path{"compact_dictionary_test.table.bin"})},
      rime::New<rime::Prism>(rime::path{"compact_dictionary_test.prism.bin"})));
  dict->Remove();
  rime::DictCompiler compiler(dict.get());
  ASSERT_TRUE(compiler.Compile(rime::path()));
  ASSERT_TRUE(dict->Load());

  rime::DictEntryIterator entries;
  ASSERT_EQ(1u, dict->LookupWords(&entries, "a", false));
  ASSERT_EQ(2u, entries.entry_count());
  ASSERT_FALSE(entries.exhausted());
  EXPECT_EQ("one", entries.Peek()->text);
  ASSERT_TRUE(entries.Next());
  EXPECT_EQ("two", entries.Peek()->text);
  EXPECT_FALSE(entries.Next());

  ASSERT_EQ(1u, dict->LookupWords(&entries, "b", false));
  ASSERT_FALSE(entries.exhausted());
  EXPECT_EQ("three", entries.Peek()->text);

  dict->Remove();
}

TEST(CompactDictionaryTest, CompilesAllSingleSyllablePack) {
  rime::the<rime::Dictionary> dict(new rime::Dictionary(
      "compact_dictionary_test", {"compact_dictionary_pack_test"},
      {rime::New<rime::Table>(
           rime::path{"compact_dictionary_test_pack.table.bin"}),
       rime::New<rime::Table>(
           rime::path{"compact_dictionary_pack_test.table.bin"})},
      rime::New<rime::Prism>(
          rime::path{"compact_dictionary_test_pack.prism.bin"})));
  dict->Remove();
  rime::DictCompiler compiler(dict.get());
  ASSERT_TRUE(compiler.Compile(rime::path()));
  ASSERT_TRUE(dict->Load());

  rime::DictEntryIterator entries;
  ASSERT_EQ(1u, dict->LookupWords(&entries, "a", false));
  ASSERT_EQ(3u, entries.entry_count());
  EXPECT_FALSE(entries.exhausted());
  EXPECT_EQ("one", entries.Peek()->text);
  ASSERT_TRUE(entries.Next());
  EXPECT_EQ("two", entries.Peek()->text);
  ASSERT_TRUE(entries.Next());
  EXPECT_EQ("four", entries.Peek()->text);
  EXPECT_FALSE(entries.Next());

  dict->Remove();
}

// Seven original codes collapse to one Prism key. The first Peek() must
// return the highest-weight entry even when it is not in the first chunk.
// Regression for rime/librime#1294.
TEST(AmbiguousCodeTest, SortsBeforeFirstPeek) {
  rime::the<rime::Dictionary> dict(new rime::Dictionary(
      "ambiguous_code_test", {},
      {rime::New<rime::Table>(rime::path{"ambiguous_code_test.table.bin"})},
      rime::New<rime::Prism>(rime::path{"ambiguous_code_test.prism.bin"})));
  dict->Remove();
  ASSERT_TRUE(rime::DictCompiler::CompileDictionaries(
      rime::path{"ambiguous_code_test.schema.yaml"}));
  ASSERT_TRUE(dict->Load());

  // chunks are added in syllabary order, that is by the code as the first
  // transform leaves it: w2, w4, w6, w9 then w8, w7, w5, w3
  auto collect = [&](const rime::hash_set<rime::string>* blacklist,
                     rime::vector<rime::string>* texts) {
    rime::DictEntryIterator it;
    EXPECT_EQ(1u, dict->LookupWords(&it, "code", false, 0, blacklist));
    ASSERT_FALSE(it.exhausted());
    EXPECT_EQ(8u, it.entry_count());
    rime::set<rime::string> seen;
    double prev_weight = 0.0;
    while (!it.exhausted()) {
      auto e = it.Peek();
      ASSERT_TRUE(bool(e));
      EXPECT_TRUE(seen.insert(e->text).second) << "duplicate entry " << e->text;
      if (!texts->empty()) {
        EXPECT_GT(prev_weight, e->weight)
            << texts->back() << " then " << e->text;
      }
      prev_weight = e->weight;
      texts->push_back(e->text);
      it.Next();
    }
  };

  rime::DictEntryIterator probe;
  EXPECT_EQ(1u, dict->LookupWords(&probe, "code", false));
  ASSERT_FALSE(probe.exhausted());
  auto first = probe.Peek();
  ASSERT_TRUE(bool(first));
  EXPECT_EQ("w9", first->text);

  const rime::vector<rime::string> expected{"w9", "w8", "w7", "w6",
                                            "w5", "w4", "w3", "w2"};
  rime::vector<rime::string> all;
  collect(nullptr, &all);
  EXPECT_EQ(expected, all);

  // the runner-up shares a chunk with the entry that is filtered out
  rime::hash_set<rime::string> excludes_best{"w9"};
  rime::vector<rime::string> without_best;
  collect(&excludes_best, &without_best);
  EXPECT_EQ(rime::vector<rime::string>(expected.begin() + 1, expected.end()),
            without_best);

  // the filtered entry heads the first chunk, so AddFilter() has to move on
  // through the already sorted result
  rime::hash_set<rime::string> excludes_first_chunk{"w2"};
  rime::vector<rime::string> without_first_chunk;
  collect(&excludes_first_chunk, &without_first_chunk);
  EXPECT_EQ(rime::vector<rime::string>(expected.begin(), expected.end() - 1),
            without_first_chunk);

  dict->Remove();
}
