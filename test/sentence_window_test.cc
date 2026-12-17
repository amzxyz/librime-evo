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
#include <rime/gear/translator_commons.h>
#include <rime/schema.h>

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
namespace rime {
namespace {

class SentenceWindowTest : public ::testing::TestWithParam<int> {
 protected:
  void SetUp() override {
    std::ofstream("sentence_window.dict.yaml") << R"YAML(---
name: sentence_window
version: "1.0"
...
甲	a	100000
乙	b	100
异	b	100000
丙	c	100000
丁	d	100000
戊	e	100000
己	f	100000
庚	g	100000
辛	h	100000
壬	i	100000
癸	j	100000
昂	k	100000
窗	p	100000
前	q	100000
明	r	100000
月	s	100000
照	t	100000
青	u	100000
山	v	100000
万	w	100000
里	x	100000
竹	z	100
甲乙	a b	1000000000
壬乙丙丁戊	i b c d e	100000000
长词末端整段	i b c d e f	100000000
窗前明月照青山	p q r s t u v	1000000000
窗前明月照青山万里	p q r s t u v w x	1000000000
另丙丁戊己庚辛壬	b c d e f g h i	1000000000
竹甲乙丙丁戊己	z a b c d e f	1000000000
)YAML";
    std::ofstream("sentence_window.schema.yaml") << R"YAML(build:
  $sentence_window:
    type: dictionary
    prism:
      $plain:
        - derive/^z$/q/
engine:
  segmentors: [abc_segmentor, fallback_segmentor]
  translators: [script_translator]
speller:
  alphabet: abcdefghijklmnopqrstuvwxyz
translator:
  dictionary: sentence_window
  prism: plain
  user_dict_mode: off
  enable_completion: false
  max_homophones: 8
  sentence_cutoff_threshold: 100
)YAML";
    ASSERT_TRUE(
        DictCompiler::CompileDictionaries(path{"sentence_window.schema.yaml"}));
    auto config = std::make_unique<Config>();
    ASSERT_TRUE(config->LoadFromFile(path{"sentence_window.schema.yaml"}));
    ASSERT_TRUE(config->SetInt("translator/max_sentences", GetParam()));
    engine_.reset(Engine::Create());
    engine_->ApplySchema(new Schema("sentence_window", config.release()));
  }

  void TearDown() override {
    engine_.reset();
    for (const char* file :
         {"sentence_window.dict.yaml", "sentence_window.schema.yaml",
          "sentence_window.table.bin", "sentence_window.reverse.bin",
          "sentence_window.plain.prism.bin"}) {
      std::remove(file);
    }
  }

  the<Engine> engine_;
};

TEST_P(SentenceWindowTest, LongerExactWordCanReplaceAnExactFiveSyllableWord) {
  auto* context = engine_->context();
  context->set_input("ibcde");
  auto before = context->GetSelectedCandidate();
  ASSERT_TRUE(before);
  EXPECT_EQ(before->type(), "phrase");
  EXPECT_EQ(before->text(), "壬乙丙丁戊");

  context->PushInput('f');
  auto after = context->GetSelectedCandidate();
  ASSERT_TRUE(after);
  EXPECT_EQ(after->type(), "phrase");
  EXPECT_EQ(after->text(), "长词末端整段");
}

TEST_P(SentenceWindowTest, LongDictionaryWordsSurviveEdits) {
  auto* context = engine_->context();
  context->set_input("pqrst");
  ASSERT_TRUE(context->PushInput('u'));
  auto prefix = context->GetSelectedCandidate();
  ASSERT_TRUE(prefix);
  EXPECT_EQ(prefix->type(), "sentence");
  EXPECT_EQ(prefix->text(), "窗前明月照青");

  ASSERT_TRUE(context->PushInput('v'));
  auto verse = context->GetSelectedCandidate();
  ASSERT_TRUE(verse);
  EXPECT_EQ(verse->type(), "phrase");
  EXPECT_EQ(verse->text(), "窗前明月照青山");

  ASSERT_TRUE(context->PushInput('w'));
  ASSERT_TRUE(context->PushInput('x'));
  auto longer = context->GetSelectedCandidate();
  ASSERT_TRUE(longer);
  EXPECT_EQ(longer->type(), "phrase");
  EXPECT_EQ(longer->text(), "窗前明月照青山万里");

  ASSERT_TRUE(context->PopInput(2));
  auto shorter = context->GetSelectedCandidate();
  ASSERT_TRUE(shorter);
  EXPECT_EQ(verse->text(), shorter->text());
  ASSERT_TRUE(context->PushInput("wx"));
  auto repeated = context->GetSelectedCandidate();
  ASSERT_TRUE(repeated);
  EXPECT_EQ(longer->text(), repeated->text());
}

TEST_P(SentenceWindowTest, ReopensTheWordIntersectingAnInteriorMatch) {
  auto* context = engine_->context();
  for (const auto& suffix : {string("i"), string("ij")}) {
    SCOPED_TRACE(suffix);
    context->Clear();
    context->set_input("pabcde");
    ASSERT_TRUE(context->PushInput("fgh"));
    auto before = As<Sentence>(
        Candidate::GetGenuineCandidate(context->GetSelectedCandidate()));
    ASSERT_TRUE(before);
    ASSERT_GE(before->components().size(), 2u);
    EXPECT_EQ(before->components()[0].text, "窗");
    EXPECT_EQ(before->components()[1].text, "甲乙");

    ASSERT_TRUE(context->PushInput(suffix));
    auto after = As<Sentence>(
        Candidate::GetGenuineCandidate(context->GetSelectedCandidate()));
    ASSERT_TRUE(after);
    ASSERT_GE(after->components().size(), 3u);
    EXPECT_EQ(after->components()[0].text, "窗");
    EXPECT_EQ(after->components()[1].text, "甲");
    EXPECT_EQ(after->components()[2].text, "另丙丁戊己庚辛壬");
    EXPECT_EQ(after->end(), context->input().size());

    ASSERT_TRUE(context->ReplaceInput(0, 1, "k"));
    auto edited = context->GetSelectedCandidate();
    ASSERT_TRUE(edited);
    EXPECT_EQ(edited->text(), suffix == "i" ? "昂甲另丙丁戊己庚辛壬"
                                            : "昂甲另丙丁戊己庚辛壬癸");
  }
}

TEST_P(SentenceWindowTest, ExactWordCanUseAnAlternateReadingOfThePrefix) {
  auto* context = engine_->context();
  context->set_input("qabcde");
  auto before = context->GetSelectedCandidate();
  ASSERT_TRUE(before);
  EXPECT_EQ(before->text(), "前甲乙丙丁戊");

  ASSERT_TRUE(context->PushInput('f'));
  auto whole = context->GetSelectedCandidate();
  ASSERT_TRUE(whole);
  EXPECT_EQ(whole->type(), "phrase");
  EXPECT_EQ(whole->text(), "竹甲乙丙丁戊己");
}

INSTANTIATE_TEST_SUITE_P(SentenceCounts,
                         SentenceWindowTest,
                         ::testing::Values(1, 3));

}  // namespace
}  // namespace rime
#endif
