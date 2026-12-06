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
#include <rime/gear/exact_collocation.h>
#include <rime/gear/poet.h>
#include <rime/menu.h>
#include <rime/schema.h>
#include <rime_api.h>

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
namespace rime {
namespace {

class ScriptCorrectionTest : public ::testing::Test {
 protected:
  virtual const char* Entries() const {
    return R"YAML(甲	aa	100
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
显式	pq ua	1000
)YAML";
  }

  void SetUp() override {
    std::ofstream("script_correction.dict.yaml")
        << "---\nname: script_correction\nversion: '1.0'\n...\n"
        << Entries();
    std::ofstream("script_correction.schema.yaml") << R"YAML(build:
  $script_correction:
    type: dictionary
    prism:
      $plain:
        - xform/^qian[12]$/qm/
        - derive/^pq$/qp/
  $script_correction_aux:
    type: auxiliary
    aux:
      $script_correction_aux:
        - 'aux|^(.*)$|$1|'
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

  void Open(bool correction, bool auxiliary = false) {
    auto config = std::make_unique<Config>();
    ASSERT_TRUE(config->LoadFromFile(path{"script_correction.schema.yaml"}));
    ASSERT_TRUE(config->SetBool("translator/enable_correction", correction));
    if (auxiliary) {
      std::ofstream("script_correction_aux.yaml") << "橥\tqm\n祝\txx\n";
      ASSERT_TRUE(DictCompiler::CompileAuxiliary(
          path{"script_correction.schema.yaml"}));
      ASSERT_TRUE(config->SetString("translator/aux", "script_correction_aux"));
      ASSERT_TRUE(config->SetString("translator/direct_aux_mode", "char"));
    }
    engine_.reset(Engine::Create());
    engine_->ApplySchema(new Schema("script_correction", config.release()));
  }

  void TearDown() override {
    engine_.reset();
    for (const auto* file :
         {"script_correction.dict.yaml", "script_correction.schema.yaml",
          "script_correction.table.bin", "script_correction.reverse.bin",
          "script_correction.plain.prism.bin", "script_correction_aux.yaml",
          "script_correction_aux.aux.bin"}) {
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

TEST_F(ScriptCorrectionTest, DoesNotSwapKeysAcrossSyllables) {
  Open(true);
  for (const auto* input : {"aabc", "aa'bc"}) {
    engine_->context()->set_input(input);
    ASSERT_TRUE(CandidateAt(0));
    EXPECT_EQ("甲丙", CandidateAt(0)->text());
    for (size_t i = 0; auto candidate = CandidateAt(i); ++i)
      EXPECT_NE("乙丁", candidate->text());
    EXPECT_EQ(input, engine_->context()->input());
  }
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

TEST_F(ScriptCorrectionTest, RuntimeSettingTogglesCorrectionDuringComposition) {
  const string setting_path =
      "var/type_groups/script_correction/enable_correction";
  the<Config> user(Config::Require("user_config")->Create("user"));
  ASSERT_TRUE(user->SetItem(setting_path, nullptr));
  auto config = std::make_unique<Config>();
  ASSERT_TRUE(config->LoadFromFile(path{"script_correction.schema.yaml"}));
  ASSERT_TRUE(
      config->SetString("runtime_settings/enable_correction/mode", "boolean"));
  ASSERT_TRUE(config->SetString("translator/enable_correction",
                                "${enable_correction}"));
  engine_.reset(Engine::Create());
  engine_->ApplySchema(new Schema("script_correction", config.release()));
  auto* context = engine_->context();
  context->set_input("ccdd");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("原词", CandidateAt(0)->text());
  EXPECT_FALSE(CandidateAt(1));

  ASSERT_TRUE(engine_->SelectSetting("enable_correction", {"true"}));
  EXPECT_EQ("ccdd", context->input());
  EXPECT_EQ(4u, context->caret_pos());
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("原词", CandidateAt(0)->text());
  EXPECT_EQ("替词", CandidateAt(1)->text());

  ASSERT_TRUE(engine_->SelectSetting("enable_correction", {"false"}));
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("原词", CandidateAt(0)->text());
  EXPECT_FALSE(CandidateAt(1));

  ASSERT_TRUE(context->SetInputWithCaret("aaccdd", 2));
  ASSERT_TRUE(context->Select(0));
  auto prefix = context->composition().front().GetSelectedCandidate();
  ASSERT_TRUE(prefix);
  ASSERT_EQ("甲", prefix->text());
  ASSERT_TRUE(engine_->SelectSetting("enable_correction", {"true"}));
  EXPECT_EQ("aaccdd", context->input());
  EXPECT_EQ(6u, context->caret_pos());
  EXPECT_EQ(prefix, context->composition().front().GetSelectedCandidate());
  EXPECT_EQ("甲原词", context->GetCommitText());
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("替词", CandidateAt(1)->text());
  ASSERT_TRUE(engine_->SelectSetting("enable_correction", {"false"}));
  EXPECT_EQ(prefix, context->composition().front().GetSelectedCandidate());
  EXPECT_FALSE(CandidateAt(1));

  ASSERT_TRUE(user->SetItem(setting_path, nullptr));
  EXPECT_TRUE(user->Save());
}

TEST_F(ScriptCorrectionTest, NeighborCanFillMissingFullInputWord) {
  Open(true);
  engine_->context()->set_input("eegg");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("邻词", CandidateAt(0)->text());
}

TEST_F(ScriptCorrectionTest, DoesNotSwapKeysWithinOneSyllable) {
  Open(true);
  engine_->context()->set_input("deef");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("热掉", CandidateAt(0)->text());
  for (size_t i = 0; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("二调", candidate->text());
}

TEST_F(ScriptCorrectionTest, ExplicitSpellingRuleCanStillAcceptAReversedPair) {
  Open(false);
  engine_->context()->set_input("qpua");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("显式", CandidateAt(0)->text());
  EXPECT_EQ(4u, CandidateAt(0)->end());
}

TEST_F(ScriptCorrectionTest, ConfirmedPrefixIsOutsideEditedSegment) {
  Open(true);
  auto* context = engine_->context();
  context->set_input("aaccdd");
  ASSERT_TRUE(CandidateAt(1));
  ASSERT_EQ("甲", CandidateAt(1)->text());
  ASSERT_TRUE(context->Select(1));
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ(2u, CandidateAt(0)->start());
  EXPECT_EQ("原词", CandidateAt(0)->text());
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ(2u, CandidateAt(1)->start());
  EXPECT_EQ("替词", CandidateAt(1)->text());
  EXPECT_EQ("aaccdd", context->input());
}

class CorrectionTestGrammar : public ExactCollocationGrammar {
 public:
  double Query(const string& context, const string& word, bool) override {
    return LookupExactCollocation(context, word).value_or(-6.0);
  }

  std::optional<double> LookupExactCollocation(
      const string& context,
      const string& word) const override {
    if (context == "没演出" && word == "了")
      return 10.0;
    return std::nullopt;
  }

  bool HasExactCollocationModel() const override { return true; }
};

class CorrectionTestGrammarComponent : public Grammar::Component {
 public:
  Grammar* Create(Config*) override { return new CorrectionTestGrammar; }
  Grammar* CreateContextual(Config*) override { return nullptr; }
};

class ScriptCorrectionModelTest : public ScriptCorrectionTest {
 protected:
  const char* Entries() const override {
    return R"YAML(没删除	mz uj iu	100
没演出	mz yj iu	100
了	le	100
)YAML";
  }

  void SetUp() override {
    ScriptCorrectionTest::SetUp();
    if (HasFatalFailure())
      return;
    if (Grammar::Require("grammar")) {
      const auto* module = RimeFindModule("grammar");
      if (!module || !module->initialize)
        GTEST_SKIP() << "Cannot restore the registered grammar component";
      restore_grammar_ = module->initialize;
    }
    Registry::instance().Register("grammar",
                                  new CorrectionTestGrammarComponent);
    grammar_registered_ = true;
  }

  void TearDown() override {
    ScriptCorrectionTest::TearDown();
    if (restore_grammar_)
      restore_grammar_();
    else if (grammar_registered_)
      Registry::instance().Unregister("grammar");
  }

  void (*restore_grammar_)() = nullptr;
  bool grammar_registered_ = false;
};

TEST_F(ScriptCorrectionModelTest, ModelSentenceFollowsOriginalSentence) {
  Open(true);
  auto* context = engine_->context();
  context->set_input("mzujiu");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("没删除", CandidateAt(0)->text());

  context->set_input("mzujiule");
  const auto first = CandidateAt(0);
  const auto second = CandidateAt(1);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  EXPECT_EQ("没删除了", first->text());
  EXPECT_EQ("sentence", second->type());
  EXPECT_EQ("没演出了", second->text());
}

TEST_F(ScriptCorrectionModelTest, ModelSentenceCanFillAnEmptyMenu) {
  Open(false);
  engine_->context()->set_input("mztjiule");
  EXPECT_FALSE(CandidateAt(0));

  Open(true);
  engine_->context()->set_input("mztjiule");
  const auto first = CandidateAt(0);
  ASSERT_TRUE(first);
  EXPECT_EQ("没演出了", first->text());
  EXPECT_EQ(8u, first->end());
}

TEST_F(ScriptCorrectionModelTest, ModelEvidenceMustOverlapTheCorrectedKey) {
  Poet poet(nullptr, nullptr);
  Sentence sentence(nullptr);
  for (const auto* text : {"甲", "乙", "没", "演出", "了"}) {
    DictEntry word;
    word.text = text;
    sentence.Extend(word, sentence.end() + 2, 0);
  }
  sentence.Offset(3);
  EXPECT_FALSE(poet.SupportsCorrection(sentence, "", {3, 4}));
  EXPECT_TRUE(poet.SupportsCorrection(sentence, "", {7, 8}));
  EXPECT_TRUE(poet.SupportsCorrection(sentence, "", {10, 11}));
}

TEST_F(ScriptCorrectionModelTest, ExternalContextCanChangeTheCorrectionScore) {
  WordGraph graph;
  auto first = New<DictEntry>();
  first->text = "了";
  first->weight = -1.5;
  graph[0][1].push_back(first);
  auto last = New<DictEntry>();
  last->text = "甲";
  last->weight = -2.5;
  graph[1][2].push_back(last);

  Poet poet(nullptr, nullptr);
  auto sentence = poet.MakeSentence(graph, 2, "");
  ASSERT_TRUE(sentence);
  const auto isolated = poet.ScorePhrase(*sentence, "");
  ASSERT_TRUE(isolated);
  EXPECT_DOUBLE_EQ(sentence->weight(), isolated->weight);
  const auto contextual = poet.ScorePhrase(*sentence, "没演出", {{0, 1}});
  ASSERT_TRUE(contextual);
  EXPECT_GT(contextual->weight, isolated->weight);
}

class ScriptCorrectionAuxiliaryTest : public ScriptCorrectionTest {
 protected:
  const char* Entries() const override {
    return R"YAML(竹	vu	100000
祝	vu	1000
橥	vu	10
之	vi	100000
签	qian1	80000
前	qian2	100000
的	de	100000
人	dr	10000
外	dw	1000
色	se	1000
年	qn	1000
拽	vy	1000
竹签	vu qian1	100000
之前	vi qian2	600000
之前的	vi qian2 de	74044
祝的	vu de	10000
)YAML";
  }
};

TEST_F(ScriptCorrectionAuxiliaryTest,
       NeighborWordSurvivesOtherReadingsAndAuxiliary) {
  for (bool auxiliary : {false, true}) {
    Open(true, auxiliary);
    engine_->context()->set_input("vuqmde");
    ASSERT_TRUE(CandidateAt(0));
    ASSERT_TRUE(CandidateAt(1));
    EXPECT_EQ("竹签的", CandidateAt(0)->text());
    EXPECT_EQ("之前的", CandidateAt(1)->text());
    EXPECT_EQ("vu qm de", CandidateAt(1)->preedit());
    EXPECT_EQ("vuqmde", engine_->context()->input());
  }
  Open(false, true);
  engine_->context()->set_input("vuqmde");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("竹签的", CandidateAt(0)->text());
  for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("之前的", candidate->text());

  engine_->context()->set_input("viqmde");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("之前的", CandidateAt(0)->text());
}

TEST_F(ScriptCorrectionAuxiliaryTest,
       UneditedAuxiliaryStillSelectsItsCharacter) {
  Open(true, true);
  engine_->context()->set_input("vuxx");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("祝", CandidateAt(0)->text());

  engine_->context()->set_input("vuxxdr");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("祝人", CandidateAt(0)->text());
  EXPECT_EQ("祝的", CandidateAt(1)->text());

  engine_->context()->set_input("vuqmdr");
  for (size_t i = 0; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("祝的", candidate->text());
}

}  // namespace
}  // namespace rime
#endif
