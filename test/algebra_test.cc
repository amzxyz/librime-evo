//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2012-01-19 GONG Chen <chen.sst@gmail.com>
//
#include <cmath>
#include <gtest/gtest.h>
#include <rime/common.h>
#include <rime/algo/algebra.h>

static const char* kTransliteration =
    "xlit/ABCDEFGHIJKLMNOPQRSTUVWXYZ/abcdefghijklmnopqrstuvwxyz/";
static const char* kTransformation = "xform/^([zcs])h(.*)$/$1$2/";

static const int kNumOfInstructions = 5;
static const char* kInstructions[kNumOfInstructions] = {
    "xform/^(\\l+)\\d$/$1/",       "erase/^[wxy].*$/",
    "derive/^([zcs])h(.*)$/$1$2/", "weak/^(\\l).+$/$1/",
    "weak/^([zcs]h).+$/$1/",
};

TEST(RimeAlgebraTest, SpellingManipulation) {
  auto c = rime::New<rime::ConfigList>();
  c->Append(rime::New<rime::ConfigValue>(kTransliteration));
  c->Append(rime::New<rime::ConfigValue>(kTransformation));
  rime::Projection p;
  ASSERT_TRUE(p.Load(c));

  rime::string str("Shang");
  EXPECT_TRUE(p.Apply(&str));
  EXPECT_EQ("sang", str);
}

TEST(RimeAlgebraTest, Projection) {
  auto c = rime::New<rime::ConfigList>();
  for (auto& kInstruction : kInstructions) {
    c->Append(rime::New<rime::ConfigValue>(kInstruction));
  }
  rime::Projection p;
  ASSERT_TRUE(p.Load(c));

  rime::Script s;
  s.AddSyllable("zhang1");
  s.AddSyllable("chang2");
  s.AddSyllable("shang3");
  s.AddSyllable("shang4");
  s.AddSyllable("zang1");
  s.AddSyllable("cang2");
  s.AddSyllable("bang3");
  s.AddSyllable("wang4");

  EXPECT_TRUE(p.Apply(&s));
  EXPECT_EQ(14, s.size());
  EXPECT_TRUE(s.find("zhang") != s.end());
  EXPECT_TRUE(s.find("chang") != s.end());
  EXPECT_TRUE(s.find("shang") != s.end());
  EXPECT_TRUE(s.find("zang") != s.end());
  EXPECT_TRUE(s.find("cang") != s.end());
  EXPECT_TRUE(s.find("sang") != s.end());
  EXPECT_TRUE(s.find("bang") != s.end());
  EXPECT_TRUE(s.find("zh") != s.end());
  EXPECT_TRUE(s.find("ch") != s.end());
  EXPECT_TRUE(s.find("sh") != s.end());
  EXPECT_TRUE(s.find("z") != s.end());
  EXPECT_TRUE(s.find("c") != s.end());
  EXPECT_TRUE(s.find("s") != s.end());
  EXPECT_TRUE(s.find("b") != s.end());
  EXPECT_FALSE(s.find("wang") != s.end());
  EXPECT_FALSE(s.find("wang4") != s.end());
  EXPECT_FALSE(s.find("zhang1") != s.end());
  EXPECT_FALSE(s.find("bang3") != s.end());
  EXPECT_EQ(2, s["z"].size());
  EXPECT_EQ(1, s["zh"].size());
  ASSERT_EQ(2, s["sh"].size());
  EXPECT_EQ(rime::kAbbreviation, s["sh"][0].properties.type);
  EXPECT_DOUBLE_EQ(log(0.5), s["sh"][0].properties.credibility);
}

TEST(RimeAlgebraTest, AuxiliaryAndNormalSpellingRemainDistinct) {
  auto settings = rime::New<rime::ConfigList>();
  settings->Append(
      rime::New<rime::ConfigValue>("aux|^([^;]+);([a-z]).*$|$1$2|"));
  settings->Append(rime::New<rime::ConfigValue>("erase|^.*;.*$|"));
  rime::Projection projection;
  ASSERT_TRUE(projection.Load(settings));
  rime::Script script;
  script.AddSyllable("ab;cd");
  ASSERT_TRUE(projection.Apply(&script));
  ASSERT_EQ(1u, script.count("abc"));
  ASSERT_EQ(1u, script["abc"].size());
  EXPECT_TRUE(script["abc"][0].properties.auxiliary);
  EXPECT_EQ("ab;cd", script["abc"][0].str);
  EXPECT_EQ(0u, script.count("ab;cd"));
}

TEST(RimeAlgebraTest, FuzzyPathsComposeAndAlternativesRemainIndependent) {
  auto settings = rime::New<rime::ConfigList>();
  for (const char* rule :
       {"fuzzy/^zh/z/z_zh", "fuzzy/^z(?!h)/zh/z_zh", "fuzzy/ang$/an/an_ang",
        "fuzzy/an$/ang/an_ang", "fuzzy/^zh/z/other"}) {
    settings->Append(rime::New<rime::ConfigValue>(rule));
  }
  rime::Projection projection;
  EXPECT_FALSE(projection.Load(settings));
  ASSERT_TRUE(projection.Load(settings, true));
  rime::Script script;
  for (const auto& syllable : {"zang", "zhang", "zan", "zhan"})
    script.AddSyllable(syllable);
  ASSERT_TRUE(projection.Apply(&script));
  rime::set<uint32_t> zhang;
  rime::set<uint32_t> zhan;
  size_t native = 0;
  for (const auto& spelling : script["zang"]) {
    EXPECT_EQ(rime::kNormalSpelling, spelling.properties.type);
    EXPECT_DOUBLE_EQ(0.0, spelling.properties.credibility);
    if (spelling.str == "zang") {
      EXPECT_EQ(0u, spelling.properties.fuzzy_mask);
      ++native;
    } else if (spelling.str == "zhang") {
      zhang.insert(spelling.properties.fuzzy_mask);
    } else if (spelling.str == "zhan") {
      zhan.insert(spelling.properties.fuzzy_mask);
    }
  }
  EXPECT_EQ(1u, native);
  EXPECT_EQ((rime::set<uint32_t>{1, 4}), zhang);
  EXPECT_EQ((rime::set<uint32_t>{3, 6}), zhan);
}
