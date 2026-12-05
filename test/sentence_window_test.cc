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
#include <rime/gear/script_sentence.h>
#include <rime/gear/translator_commons.h>
#include <rime/schema.h>

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
namespace rime {
namespace {

Sentence MakeWindowCandidate(const char* text,
                             SyllableId reading,
                             size_t first_end,
                             size_t end) {
  DictEntry first;
  first.text = text;
  first.code.push_back(reading);
  DictEntry rest;
  rest.text = "后文";
  rest.code.assign(4, 3);
  Sentence sentence(nullptr);
  sentence.Extend(first, first_end, 0);
  sentence.Extend(rest, end, 0);
  return sentence;
}

TEST(SentenceWindowStateTest, RequiresAgreementOnAnAppend) {
  Dictionary dict("sentence_window", {}, {}, nullptr);
  SentenceWindow window(dict, 0);
  const auto first = MakeWindowCandidate("甲", 1, 2, 6);
  window.Remember("abcdef", first);
  window.Remember("abcdef", first);
  EXPECT_EQ(0u, window.stable_prefix_end);

  window.Remember("abcdefg", MakeWindowCandidate("甲", 1, 2, 7));
  EXPECT_EQ(2u, window.stable_prefix_end);
  window.Remember("abcdefg", MakeWindowCandidate("甲", 1, 2, 7));
  EXPECT_EQ(2u, window.stable_prefix_end);

  window.Remember("abcdefgh", MakeWindowCandidate("乙", 1, 2, 8));
  EXPECT_EQ(0u, window.stable_prefix_end);
  window.Remember("abcdefghi", MakeWindowCandidate("甲", 1, 2, 9));
  EXPECT_EQ(0u, window.stable_prefix_end);
  window.Remember("abcdefghij", MakeWindowCandidate("甲", 1, 2, 10));
  EXPECT_EQ(2u, window.stable_prefix_end);
}

TEST(SentenceWindowStateTest, RechecksReadingSpanAndEdits) {
  Dictionary dict("sentence_window", {}, {}, nullptr);
  SentenceWindow window(dict, 0);
  window.Remember("abcdef", MakeWindowCandidate("甲", 1, 2, 6));
  window.Remember("abcdefg", MakeWindowCandidate("甲", 1, 2, 7));
  ASSERT_EQ(2u, window.stable_prefix_end);

  window.Remember("abcdefg", MakeWindowCandidate("甲", 2, 2, 7));
  EXPECT_EQ(0u, window.stable_prefix_end);
  window.Remember("abcdefgh", MakeWindowCandidate("甲", 2, 3, 8));
  EXPECT_EQ(0u, window.stable_prefix_end);
  window.Remember("abcdefghi", MakeWindowCandidate("甲", 2, 3, 9));
  ASSERT_EQ(3u, window.stable_prefix_end);

  window.Remember("abcdefg", MakeWindowCandidate("甲", 2, 3, 7));
  EXPECT_EQ(0u, window.stable_prefix_end);
  window.Remember("abcdefgh", MakeWindowCandidate("甲", 2, 3, 8));
  ASSERT_EQ(3u, window.stable_prefix_end);

  window.Remember("abcxefghi", MakeWindowCandidate("甲", 2, 3, 9));
  EXPECT_EQ(0u, window.stable_prefix_end);
}

class SentenceWindowTest : public ::testing::Test {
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
  max_sentences: 3
  sentence_cutoff_threshold: 100
)YAML";
    ASSERT_TRUE(
        DictCompiler::CompileDictionaries(path{"sentence_window.schema.yaml"}));
    auto config = std::make_unique<Config>();
    ASSERT_TRUE(config->LoadFromFile(path{"sentence_window.schema.yaml"}));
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

TEST_F(SentenceWindowTest, LongerExactWordCanReplaceAnExactFiveSyllableWord) {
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

TEST_F(SentenceWindowTest, LongDictionaryWordsContinueFromTheFrozenPrefix) {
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

TEST_F(SentenceWindowTest, ReopensTheWordIntersectingAnInteriorMatch) {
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

TEST_F(SentenceWindowTest, ExactWordCanUseAnAlternateReadingOfTheFrozenPrefix) {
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

}  // namespace
}  // namespace rime
#endif
