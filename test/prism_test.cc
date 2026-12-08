//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-05-17 Zou xu <zouivex@gmail.com>
//
#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>
#include <string_view>
#include <gtest/gtest.h>
#include <rime/dict/prism.h>
#include <rime/algo/algebra.h>

using namespace rime;

class RimePrismTest : public ::testing::Test {
 protected:
  RimePrismTest() {}

  void SetUp() override {
    prism_ = std::make_unique<Prism>(path{"prism_test.bin"});
    prism_->Remove();
    set<string> keyset;
    keyset.insert("google");   // 4
    keyset.insert("good");     // 2
    keyset.insert("goodbye");  // 3
    keyset.insert("microsoft");
    keyset.insert("macrosoft");
    keyset.insert("adobe");  // 0 == id
    keyset.insert("yahoo");
    keyset.insert("baidu");  // 1

    prism_->Build(keyset);
  }

  void TearDown() override {}

  the<Prism> prism_;
};

TEST_F(RimePrismTest, SaveAndLoad) {
  EXPECT_TRUE(prism_->Save());
  Prism test(prism_->file_path());
  EXPECT_TRUE(test.Load());

  EXPECT_EQ(prism_->array_size(), test.array_size());
}

TEST_F(RimePrismTest, Metadata) {
  EXPECT_EQ(prism_->max_key_length(), 9);  // "macrosoft"
}

TEST_F(RimePrismTest, HasKey) {
  EXPECT_TRUE(prism_->HasKey("google"));
  EXPECT_FALSE(prism_->HasKey("googlesoft"));

  EXPECT_TRUE(prism_->HasKey("microsoft"));
  EXPECT_FALSE(prism_->HasKey("peoplesoft"));
}

TEST_F(RimePrismTest, GetValue) {
  int value = -1;
  EXPECT_TRUE(prism_->GetValue("adobe", &value));
  EXPECT_EQ(value, 0);
  value = -1;
  EXPECT_TRUE(prism_->GetValue("baidu", &value));
  EXPECT_EQ(value, 1);
}

TEST_F(RimePrismTest, CommonPrefixMatch) {
  vector<Prism::Match> result;

  prism_->CommonPrefixSearch("goodbye", &result);
  // result is good and goodbye.
  ASSERT_EQ(result.size(), 2);
  EXPECT_EQ(result[0].value, 2);   // good
  EXPECT_EQ(result[0].length, 4);  // good
  EXPECT_EQ(result[1].value, 3);   // goodbye
  EXPECT_EQ(result[1].length, 7);  // goodbye
}
TEST_F(RimePrismTest, ExpandSearch) {
  vector<Prism::Match> result;

  prism_->ExpandSearch("goo", &result, 10);
  // result is good, google and goodbye (ordered by length asc).
  ASSERT_EQ(result.size(), 3);
  EXPECT_EQ(result[0].value, 2);   // good
  EXPECT_EQ(result[0].length, 4);  // good
  EXPECT_EQ(result[1].value, 4);   // google
  EXPECT_EQ(result[1].length, 6);  // google
  EXPECT_EQ(result[2].value, 3);   // goodbye
  EXPECT_EQ(result[2].length, 7);  // goodbye
}
TEST_F(RimePrismTest, ExpandSearchLimit) {
  vector<Prism::Match> result;
  prism_->ExpandSearch("goo", &result, 2);
  // result is good and google.

  ASSERT_EQ(result.size(), 2);
  EXPECT_EQ(result[0].value, 2);
  EXPECT_EQ(result[0].length, 4);
  EXPECT_EQ(result[1].value, 4);
  EXPECT_EQ(result[1].length, 6);
}

TEST_F(RimePrismTest, CommonPrefixSearchWithLength) {
  const string input("xxgoodbye");
  vector<Prism::Match> result;

  prism_->CommonPrefixSearch(std::string_view(input).substr(2, 4), &result);
  ASSERT_EQ(result.size(), 1);
  EXPECT_EQ(result[0].value, 2);
  EXPECT_EQ(result[0].length, 4);
}

TEST_F(RimePrismTest, ExpandSearchWithLength) {
  const string input("xxgoodbye");
  vector<Prism::Match> result;

  prism_->ExpandSearch(std::string_view(input).substr(2, 3), &result, 10);

  ASSERT_EQ(result.size(), 3);
  EXPECT_EQ(result[0].value, 2);
  EXPECT_EQ(result[0].length, 4);
  EXPECT_EQ(result[1].value, 4);
  EXPECT_EQ(result[1].length, 6);
  EXPECT_EQ(result[2].value, 3);
  EXPECT_EQ(result[2].length, 7);
}

static vector<string> ReadChoices(prism::CodeChoiceView choices) {
  vector<string> result;
  for (size_t i = 0; i < choices.size(); ++i)
    result.emplace_back(choices[i]);
  return result;
}

TEST_F(RimePrismTest, CodeChoicesUseCompiledSyllableSubsets) {
  Prism prism(path{"code_choices_test.prism.bin"});
  prism.Remove();
  const Syllabary syllables{"x1", "x2", "y1", "z1", "z2", "outside"};
  Script script;
  script["986"] = {Spelling("x1"), Spelling("x2"), Spelling("y1"),
                   Spelling("z1"), Spelling("z2")};
  script["alias"] = script["986"];
  script["xun"] = {Spelling("x1"), Spelling("x2")};
  script["xvn"] = script["xun"];
  script["Y"] = {Spelling("y1")};
  script["zuo"] = {Spelling("z1"), Spelling("z2")};
  script["zun"] = {Spelling("z1"), Spelling("outside")};
  script["xung"] = script["xun"];
  script["abbr"] = {Spelling("x1")};
  script["abbr"].front().properties.type = kAbbreviation;
  script["shared"] = {Spelling("x2")};
  script["shared"].front().properties.type = kAbbreviation;
  script["shared"].front().properties.shared_key = true;
  ASSERT_TRUE(prism.Build(syllables, &script));
  const vector<string> expected{"Y", "abbr", "xun", "zuo"};
  EXPECT_EQ(expected, ReadChoices(prism.QueryCodeChoices("986")));
  ASSERT_TRUE(prism.Save());
  ASSERT_TRUE(prism.Load());
  EXPECT_TRUE(prism.HasCodeChoices());
  EXPECT_EQ(expected, ReadChoices(prism.QueryCodeChoices("986")));
  EXPECT_EQ(expected, ReadChoices(prism.QueryCodeChoices("alias")));
  EXPECT_EQ(vector<string>{"abbr"}, ReadChoices(prism.QueryCodeChoices("xun")));
  EXPECT_TRUE(prism.QueryCodeChoices("9864").empty());
  EXPECT_TRUE(prism.QueryCodeChoices(-1).empty());
  int id = -1;
  ASSERT_TRUE(prism.GetValue("986", &id));
  EXPECT_EQ(expected, ReadChoices(prism.QueryCodeChoices(id)));
  ASSERT_TRUE(prism.GetValue("zuo", &id));
  EXPECT_TRUE(prism.QueryCodeChoices(id).empty());

  // The loader only exposes indexes with the supported file layout.
  prism.Close();
  for (const auto* format : {"Rime::Prism/7.0", "Rime::Prism/9.0"}) {
    {
      std::fstream file(prism.file_path().c_str(),
                        std::ios::in | std::ios::out | std::ios::binary);
      ASSERT_TRUE(file);
      file.write(format, 15);
    }
    EXPECT_FALSE(prism.Load()) << format;
    EXPECT_FALSE(prism.HasCodeChoices());
    EXPECT_TRUE(prism.QueryCodeChoices("986").empty());
  }
  prism.Remove();
}

TEST_F(RimePrismTest, SharedKeySpellingsAreSourcesWithOrdinaryTargets) {
  Prism prism(path{"shared_key_choices_test.prism.bin"});
  prism.Remove();
  const Syllabary syllables{"a", "b", "c"};
  Script script;
  Spelling shared_a("a");
  Spelling shared_b("b");
  Spelling shared_c("c");
  shared_a.properties.shared_key = true;
  shared_b.properties.shared_key = true;
  shared_c.properties.shared_key = true;
  script["2"] = {shared_a, shared_b, shared_c};
  script["20"] = {shared_a, shared_b};
  script["21"] = {shared_a, Spelling("b")};
  script["a"] = {Spelling("a")};
  script["b"] = {Spelling("b")};
  script["z"] = {Spelling("a"), Spelling("b")};
  ASSERT_TRUE(prism.Build(syllables, &script));
  ASSERT_TRUE(prism.Save());
  ASSERT_TRUE(prism.Load());
  EXPECT_EQ((vector<string>{"a", "b", "z"}),
            ReadChoices(prism.QueryCodeChoices("2")));
  EXPECT_EQ((vector<string>{"z", "a", "b"}),
            ReadChoices(prism.QueryCodeChoices("20")));
  EXPECT_EQ((vector<string>{"z", "a", "b"}),
            ReadChoices(prism.QueryCodeChoices("21")));
  EXPECT_EQ((vector<string>{"a", "b"}),
            ReadChoices(prism.QueryCodeChoices("z")));
  int id = -1;
  ASSERT_TRUE(prism.GetValue("2", &id));
  set<SyllableId> readings;
  for (auto spelling = prism.QuerySpelling(id); !spelling.exhausted();
       spelling.Next())
    readings.insert(spelling.syllable_id());
  EXPECT_EQ((set<SyllableId>{0, 1, 2}), readings);
  prism.Remove();
}

TEST_F(RimePrismTest, NineKeyWeakInitialsKeepFullSyllableChoices) {
  // "za" distinguishes the readings of "z" from those of "zh".
  const Syllabary syllables{"za", "zhu", "zhua", "zhuan", "zhuang"};
  const std::pair<const char*, bool> variants[] = {
      {"weak/^([zcs]h).+$/$1/", false},
      {"derive/^([zcs]h).+$/$1/weak", false},
      {"derive/^([zcs]h).+$/$1/shared_key,weak", true},
      {"derive|^([zcs]h).+$|$1|weak, shared_key|", true},
  };
  for (const auto& [formula, shared_key] : variants) {
    SCOPED_TRACE(formula);
    auto rules = New<ConfigList>();
    rules->Append(New<ConfigValue>(formula));
    rules->Append(New<ConfigValue>("weak/^([a-z]).*/$1/"));
    rules->Append(New<ConfigValue>(R"(derive/^(.*)$/\U$1)"));
    rules->Append(New<ConfigValue>("weak/^([A-Z]).*/$1/"));
    rules->Append(
        New<ConfigValue>("xlit/ABCDEFGHIJKLMNOPQRSTUVWXYZ/"
                         "22233344455566677778889999/shared_key"));
    Projection projection;
    ASSERT_TRUE(projection.Load(rules));
    Script script;
    for (const auto& syllable : syllables)
      script.AddSyllable(syllable);
    ASSERT_TRUE(projection.Apply(&script));
    vector<string> expected{"zhu", "zhua", "zhuan", "zhuang"};
    ASSERT_EQ(expected.size(), script["zh"].size());
    for (const auto& spelling : script.at("zh")) {
      EXPECT_EQ(shared_key, spelling.properties.shared_key);
      EXPECT_EQ(kAbbreviation, spelling.properties.type);
      EXPECT_DOUBLE_EQ(std::log(0.5), spelling.properties.credibility);
    }
    Prism prism(path{"shared_key_abbreviation_test.prism.bin"});
    prism.Remove();
    ASSERT_TRUE(prism.Build(syllables, &script));
    if (!shared_key)
      expected.insert(expected.begin(), "zh");
    EXPECT_EQ(expected, ReadChoices(prism.QueryCodeChoices("94")));
    EXPECT_EQ(vector<string>{"zhuang"},
              ReadChoices(prism.QueryCodeChoices("948264")));
    prism.Remove();
  }
}

TEST_F(RimePrismTest, NoCodeChoicesForIdentityOrEqualSets) {
  EXPECT_FALSE(prism_->HasCodeChoices());
  EXPECT_TRUE(prism_->QueryCodeChoices("good").empty());
  Prism prism(path{"equal_choices_test.prism.bin"});
  prism.Remove();
  const Syllabary syllables{"a", "b"};
  Script script;
  script["23"] = {Spelling("a"), Spelling("b")};
  script["ab"] = script["23"];
  ASSERT_TRUE(prism.Build(syllables, &script));
  ASSERT_TRUE(prism.Save());
  ASSERT_TRUE(prism.Load());
  EXPECT_FALSE(prism.HasCodeChoices());
  EXPECT_TRUE(prism.QueryCodeChoices("23").empty());
  EXPECT_TRUE(prism.QueryCodeChoices("ab").empty());
  prism.Remove();
}

TEST_F(RimePrismTest, ConditionalMappingsRoundTripWithoutChangingCodeChoices) {
  Prism prism(path{"fuzzy_choices_test.prism.bin"});
  prism.Remove();
  const Syllabary syllables{"a", "b", "c", "d"};
  Script script;
  script["23"] = {Spelling("a"), Spelling("b"), Spelling("c"), Spelling("d")};
  script["23"][1].properties.fuzzy_mask = 1;
  script["23"][2].properties.fuzzy_mask = 2;
  script["23"][3].properties.fuzzy_mask = 3;
  Spelling alternative("b");
  alternative.properties.fuzzy_mask = 2;
  script["23"].push_back(alternative);
  script["24"] = {Spelling("a"), Spelling("b")};
  script["A"] = {Spelling("a")};
  script["B"] = {Spelling("b")};
  script["C"] = {Spelling("c")};
  script["D"] = {Spelling("d")};
  script["only"] = {Spelling("b")};
  script["only"].front().properties.fuzzy_mask = 1;
  script["ranked"] = {Spelling("b"), Spelling("b"), Spelling("b"),
                      Spelling("c")};
  auto& ranked = script["ranked"];
  ranked[0].properties.type = kWeakSpelling;
  ranked[1].properties.fuzzy_mask = 1;
  ranked[1].properties.is_correction = true;
  ranked[1].properties.tips = "correction";
  ranked[2].properties.fuzzy_mask = 3;
  ranked[2].properties.tips = "combined";
  ranked[3].properties.fuzzy_mask = 3;
  script["native"] = {Spelling("a"), Spelling("a")};
  script["native"][0].properties.credibility = -1;
  ASSERT_TRUE(prism.Build(syllables, &script, 0, 0, false, {"z_zh", "an_ang"}));
  ASSERT_TRUE(prism.Save());
  ASSERT_TRUE(prism.Load());
  EXPECT_EQ(2u, prism.FuzzyMask({"an_ang"}));
  EXPECT_EQ(3u, prism.FuzzyMask({"an_ang", "z_zh"}));
  int id = -1;
  ASSERT_TRUE(prism.GetValue("23", &id));
  auto read = [&](uint32_t mask) {
    set<string> result;
    for (auto a = prism.QuerySpelling(id, mask); !a.exhausted(); a.Next()) {
      EXPECT_EQ(kNormalSpelling, a.properties().type);
      EXPECT_DOUBLE_EQ(0.0, a.properties().credibility);
      EXPECT_TRUE(result.insert(prism.GetSyllableById(a.syllable_id())).second);
    }
    return result;
  };
  EXPECT_EQ((set<string>{"a"}), read(0));
  EXPECT_EQ((set<string>{"a", "b"}), read(1));
  EXPECT_EQ((set<string>{"a", "b", "c"}), read(2));
  EXPECT_EQ((set<string>{"a", "b", "c", "d"}), read(3));
  EXPECT_TRUE(prism.QueryCodeChoices("23").empty());
  // Equal native sets use their first key ("23" rather than "A").
  EXPECT_EQ((vector<string>{"23", "B"}),
            ReadChoices(prism.QueryCodeChoices("24")));
  vector<Prism::Match> matches;
  prism.ExpandSearch("on", &matches, 1, 0, kNormalSpelling);
  EXPECT_TRUE(matches.empty());
  prism.ExpandSearch("on", &matches, 1, 1, kNormalSpelling);
  EXPECT_EQ(1u, matches.size());
  for (uint32_t mask : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(mask);
    const auto view = prism.PrepareSpellingView(mask);
    ASSERT_TRUE(view);
    EXPECT_EQ(view, prism.PrepareSpellingView(mask));
    for (const auto& entry : script) {
      ASSERT_TRUE(prism.GetValue(entry.first, &id));
      auto expected = prism.QuerySpelling(id, mask);
      auto selected = prism.QuerySpelling(id, mask, view.get());
      for (; !expected.exhausted(); expected.Next(), selected.Next()) {
        ASSERT_FALSE(selected.exhausted());
        EXPECT_EQ(expected.syllable_id(), selected.syllable_id());
        const auto a = expected.properties();
        const auto b = selected.properties();
        EXPECT_EQ(a.type, b.type);
        EXPECT_DOUBLE_EQ(a.credibility, b.credibility);
        EXPECT_EQ(a.is_correction, b.is_correction);
        EXPECT_EQ(a.tips, b.tips);
        EXPECT_EQ(a.fuzzy_mask, b.fuzzy_mask);
      }
      EXPECT_TRUE(selected.exhausted());
    }
    for (auto max_type : {kNormalSpelling, kWeakSpelling, kInvalidSpelling}) {
      vector<Prism::Match> expected;
      prism.ExpandSearch("", &expected, 4, mask, max_type);
      prism.ExpandSearch("", &matches, 4, mask, max_type, view.get());
      ASSERT_EQ(expected.size(), matches.size());
      for (size_t i = 0; i < matches.size(); ++i) {
        EXPECT_EQ(expected[i].value, matches[i].value);
        EXPECT_EQ(expected[i].length, matches[i].length);
      }
    }
  }
  const auto previous_mapping = prism.PrepareSpellingView(1);
  ASSERT_TRUE(prism.Load());
  EXPECT_NE(previous_mapping, prism.PrepareSpellingView(1));
  prism.Remove();
}
