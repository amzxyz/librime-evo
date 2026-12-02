//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <fstream>
#include <gtest/gtest.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/dict/dict_compiler.h>
#include <rime/engine.h>
#include <rime/menu.h>
#include <rime/schema.h>

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
namespace rime {
namespace {

class ScriptCorrectionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::ofstream("script_correction.dict.yaml") << R"YAML(---
name: script_correction
version: "1.0"
...
甲	aa	100
乙	ab	100
丙	bc	100
丁	ac	100
乙丁	ab ac	1000
原词	cc dd	100
替词	cc ds	10000
邻词	ee gh	100
热	de	100
掉	ef	100
二调	ed ef	1000
)YAML";
    std::ofstream("script_correction.schema.yaml") << R"YAML(build:
  $script_correction:
    type: dictionary
    prism:
      $plain: []
engine:
  segmentors: [abc_segmentor, fallback_segmentor]
  translators: [script_translator]
speller:
  alphabet: abcdefghijklmnopqrstuvwxyz
  delimiter: " '"
translator:
  dictionary: script_correction
  prism: plain
  user_dict_mode: off
  enable_completion: false
  max_homophones: 8
)YAML";
    ASSERT_TRUE(DictCompiler::CompileDictionaries(
        path{"script_correction.schema.yaml"}));
  }

  void Open(bool correction) {
    auto config = std::make_unique<Config>();
    ASSERT_TRUE(config->LoadFromFile(path{"script_correction.schema.yaml"}));
    ASSERT_TRUE(config->SetBool("translator/enable_correction", correction));
    engine_.reset(Engine::Create());
    engine_->ApplySchema(new Schema("script_correction", config.release()));
  }

  void TearDown() override {
    engine_.reset();
    for (const auto* file :
         {"script_correction.dict.yaml", "script_correction.schema.yaml",
          "script_correction.table.bin", "script_correction.reverse.bin",
          "script_correction.plain.prism.bin"}) {
      std::remove(file);
    }
  }

  an<Candidate> CandidateAt(size_t index) {
    const auto& composition = engine_->context()->composition();
    if (composition.empty() || !composition.back().menu)
      return nullptr;
    auto menu = composition.back().menu;
    menu->Prepare(index + 1);
    return menu->GetCandidateAt(index);
  }

  the<Engine> engine_;
};

TEST_F(ScriptCorrectionTest, CrossBoundaryWordCanLeadTwoSingleCharacters) {
  Open(true);
  engine_->context()->set_input("aabc");
  auto corrected = CandidateAt(0);
  auto original = CandidateAt(1);
  ASSERT_TRUE(corrected);
  ASSERT_TRUE(original);
  EXPECT_EQ("乙丁", corrected->text());
  EXPECT_EQ("aa bc", corrected->preedit());
  EXPECT_EQ(4u, corrected->end());
  EXPECT_EQ("甲丙", original->text());
  EXPECT_EQ("aabc", engine_->context()->input());

  engine_->context()->set_input("aa'bc");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("乙丁", CandidateAt(0)->text());
  EXPECT_EQ("aa'bc", CandidateAt(0)->preedit());
}

TEST_F(ScriptCorrectionTest, ExactOriginalWordKeepsFirstPlace) {
  Open(true);
  engine_->context()->set_input("ccdd");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("原词", CandidateAt(0)->text());
  EXPECT_EQ("替词", CandidateAt(1)->text());

  Open(false);
  engine_->context()->set_input("ccdd");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("原词", CandidateAt(0)->text());
  EXPECT_FALSE(CandidateAt(1));
}

TEST_F(ScriptCorrectionTest, NeighborCanFillMissingFullInputWord) {
  Open(true);
  engine_->context()->set_input("eegg");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("邻词", CandidateAt(0)->text());
}

TEST_F(ScriptCorrectionTest, CompleteSpellingWithinOneSyllableIsAmbiguous) {
  Open(true);
  engine_->context()->set_input("deef");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("热掉", CandidateAt(0)->text());
  EXPECT_EQ("二调", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionTest, ConfirmedPrefixIsOutsideEditedSegment) {
  Open(true);
  auto* context = engine_->context();
  context->set_input("aaaabc");
  ASSERT_TRUE(CandidateAt(1));
  ASSERT_EQ("甲", CandidateAt(1)->text());
  ASSERT_TRUE(context->Select(1));
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ(2u, CandidateAt(0)->start());
  EXPECT_EQ("乙丁", CandidateAt(0)->text());
  EXPECT_EQ("aaaabc", context->input());
}

}  // namespace
}  // namespace rime
#endif
