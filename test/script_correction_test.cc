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
#include <rime/gear/user_rank.h>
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
辛	av	100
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

  virtual const char* AdditionalSpellings() const { return ""; }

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
)YAML" << AdditionalSpellings() << R"YAML(  $script_correction_aux:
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

  void Open(bool correction, bool auxiliary = false, int max_sentences = 1) {
    auto config = std::make_unique<Config>();
    ASSERT_TRUE(config->LoadFromFile(path{"script_correction.schema.yaml"}));
    ASSERT_TRUE(config->SetBool("translator/enable_correction", correction));
    ASSERT_TRUE(config->SetInt("translator/max_sentences", max_sentences));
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

TEST_F(ScriptCorrectionTest, NeighborCorrectionUsesTheCanonicalSpelling) {
  auto config = std::make_unique<Config>();
  ASSERT_TRUE(config->LoadFromFile(path{"script_correction.schema.yaml"}));
  ASSERT_TRUE(config->SetBool("translator/enable_correction", true));
  auto rules = New<ConfigList>();
  rules->Append(New<ConfigValue>("xform/^ka$/cc/"));
  rules->Append(New<ConfigValue>("xform/^fd$/dd/"));
  rules->Append(New<ConfigValue>("xform/^fs$/ds/"));
  ASSERT_TRUE(config->SetItem("translator/canonicalize", rules));
  engine_.reset(Engine::Create());
  engine_->ApplySchema(new Schema("script_correction", config.release()));

  engine_->context()->set_input("kafd");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("原词", CandidateAt(0)->text());
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("替词", CandidateAt(1)->text());
  EXPECT_EQ("ka fd", CandidateAt(1)->preedit());
}

class ScriptCorrectionSpellingTest : public ScriptCorrectionTest {
 protected:
  const char* Entries() const override {
    return R"YAML(甲	j	1000
乙	k	1000
丙	l	1000
甲丙	j l	1000
春风化雨	wi fg hx yd	1000
春风化育	wi fg hx yf	1000
)YAML";
  }
};

TEST_F(ScriptCorrectionSpellingTest, SingleKeyFullSpellingsCanBeCorrected) {
  Open(true);
  engine_->context()->set_input("jk");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("甲乙", CandidateAt(0)->text());
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("甲丙", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionSpellingTest, WholeWordsCanExceedTheTableIndexDepth) {
  Open(true);
  engine_->context()->set_input("wifghxyd");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("春风化雨", CandidateAt(0)->text());
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("春风化育", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionSpellingTest, GapRepairCanCompleteALongWord) {
  Open(true);
  engine_->context()->set_input("wifghxyg");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("春风化育", CandidateAt(0)->text());
  EXPECT_EQ(8u, CandidateAt(0)->end());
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
  EXPECT_FALSE(user_rank::EditableWord(CandidateAt(0)));
}

TEST_F(ScriptCorrectionTest, CanSuggestAWordInASentenceWithoutAModel) {
  Open(true);
  engine_->context()->set_input("abavccdd");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("乙辛原词", CandidateAt(0)->text());
  EXPECT_EQ("乙丁原词", CandidateAt(1)->text());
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

size_t shared_context_queries = 0;
size_t unsupported_supplement_queries = 0;

class CorrectionTestGrammar : public ExactCollocationGrammar {
 public:
  double Query(const string& context, const string& word, bool) override {
    if (context + word == "起源于原生")
      return LookupExactCollocation("源", "于原生").value();
    if ((context == "昨天" && word == "于原生") ||
        (context == "于原生" && word == "的"))
      return LookupExactCollocation("于", "原生").value();
    if (context == "在这里" && word == "等你")
      ++shared_context_queries;
    if (context == "安" && word == "排")
      return 30.0;
    if (context == "看书" && word == "呀")
      return LookupExactCollocation("书", "呀").value_or(-6.0);
    if (context == "逻辑" && word == "服用") {
      ++unsupported_supplement_queries;
      return 8.8;  // A strong partial or rear match is not a full-key hit.
    }
    if (context == "逻辑服" && word == "用")
      return 1.0;  // Ordinary scoring can back off to the key "服用".
    if (context + word == "例行检察" || context + word == "例行检查时")
      return 7.0;  // Back off to "行检察" or "例行检查".
    if (context + word == "例行检察时")
      return 1.0;  // Back off to "行检察时".
    if ((context == "汇" && word.rfind("报安", 0) == 0) ||
        (context == "汇报" && word.rfind("安排", 0) == 0))
      return 8.0;  // Back off to "汇报安" or "报安排".
    if (context == "电子" && word.rfind("稿", 0) == 0)
      return 8.0;
    if (context == "常" && word.rfind("用", 0) == 0)
      return -5.5;
    if ((context == "电子过" || context == "电子应") &&
        word.rfind("校对", 0) == 0)
      return 8.0;
    if (context == "原" &&
        (word.rfind("稿", 0) == 0 || word.rfind("作", 0) == 0))
      return 8.0;
    // Match a shorter suffix and prefix around the changed character.
    const size_t character_bytes = string("稿").size();
    if (context.size() >= character_bytes && word.rfind("转换", 0) == 0) {
      if (const auto score = LookupExactCollocation(
              context.substr(context.size() - character_bytes), "转换"))
        return *score;
    }
    return LookupExactCollocation(context, word).value_or(-6.0);
  }

  std::optional<double> LookupExactCollocation(
      const string& context,
      const string& word) const override {
    const string text = context + word;
    if (text == "有原生")
      return 1.0;
    if (text == "于原生" || text == "源于原生")
      return 9.0;
    if (text == "安神时间" || text == "纸飞机翼检验")
      return 12.0;
    if (text == "借书" || text == "借书呀" || text == "挺起来")
      return 9.0;
    if (text == "打算借书")
      return 10.0;
    if (text == "书呀")
      return -3.0;
    if (text == "没演出了" || text == "没删除了")
      return 10.0;
    if (text == "亏欠了我" || text == "亏钱了我")
      return text == "亏欠了我" ? 8.0 : 10.0;
    if (text == "例行检查" || text == "行检察")
      return 7.0;
    if (text == "行检察时")
      return 1.0;
    if (context == "联" && (word == "系" || word == "谈"))
      return -5.5;
    if ((context == "漫" && word == "步") || (context == "测" && word == "试"))
      return -5.5;
    if (text == "能耐出来" || text == "测试一下")
      return 9.0;
    if (text == "那交河" || text == "那交河以后")
      return 9.0;
    if (text == "那结合" || text == "内结合" || text == "那结合以后" ||
        text == "内结合以后")
      return 8.0;
    if (!context.empty() && !word.empty() &&
        (text == "电子稿" || text == "过校对" || text == "应校对"))
      return 8.0;
    if (text == "稿转换" || text == "抓紧" || text == "联席" ||
        text == "联席会议" || text == "联系一句" || text == "蓝兔啦")
      return 8.0;
    if (text == "过转换" || text == "抓点")
      return 1.0;
    if (text == "汇报安" || text == "报安排")
      return 8.0;
    if (text == "专用项")
      return -0.9;
    if (text == "专用组")
      return 9.0;
    if (context == "应转换" && word == "器")
      return 10.0;
    if (text == "逻辑复用")
      return 10.0;
    if (text == "逻辑服从" || text == "逻辑服务" || text == "逻辑服务器")
      return 12.0;
    if (context == "服" && word == "用")
      return 1.0;
    if ((context == "甲" || context == "假" || context == "钾") && word == "在")
      return 10.0;
    if ((context == "在" || context == "甲在" || context == "假在" ||
         context == "钾在") &&
        (word == "这里" || word == "那里"))
      return 10.0;
    if ((context == "甲" && word == "乙丙") ||
        (context == "假乙" && word == "丙"))
      return 10.0;
    if (context == "在这里" && word == "等你")
      return 10.0;
    if (context == "乙中" && word == "尾")
      return 20.0;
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
例行	li xy	1000
检查	ji ca	100
检察	ji cs	110
时	si	1000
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

TEST_F(ScriptCorrectionModelTest, ReplacementMustCoverTheWeakSyllable) {
  Open(true);
  auto* context = engine_->context();
  context->set_input("mzujiu");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("没删除", CandidateAt(0)->text());

  context->set_input("mzujiule");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("没删除了", CandidateAt(0)->text());
  for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("没演出了", candidate->text());
}

TEST_F(ScriptCorrectionModelTest, ExactWordsDoNotNeedSentenceCorrection) {
  Open(true);
  auto* context = engine_->context();
  context->set_input("lixyjica");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("例行检查", CandidateAt(0)->text());
  for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("例行检察", candidate->text());
}

TEST_F(ScriptCorrectionModelTest, ModelHitDoesNotInventAReplacementWord) {
  Open(true);
  auto* context = engine_->context();
  context->set_input("lixyjicasi");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("例行检查时", CandidateAt(0)->text());
  for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("例行检察时", candidate->text());
}

TEST_F(ScriptCorrectionModelTest, GapRepairKeepsTheUnchangedSuffix) {
  Open(false);
  engine_->context()->set_input("mztjiule");
  EXPECT_FALSE(CandidateAt(0));

  Open(true);
  engine_->context()->set_input("mztjiule");
  const auto first = CandidateAt(0);
  ASSERT_TRUE(first);
  EXPECT_EQ("没演出了", first->text());
  EXPECT_EQ(8u, first->end());
  EXPECT_EQ("mz tj iu le", first->preedit());
}

class ScriptCorrectionSentenceRecoveryTest : public ScriptCorrectionTest {
 protected:
  const char* Entries() const override {
    return R"YAML(清晨	ab cd	1000
山谷	ef gh	1000
起雾	ij kl	1000
午后	mn op	1000
散了	qr st	1000
)YAML";
  }
};

TEST_F(ScriptCorrectionSentenceRecoveryTest, RepairsSeveralSpellingGaps) {
  const string input = "abcsefgjijllmnooqrst";
  Open(false);
  engine_->context()->set_input(input);
  EXPECT_FALSE(CandidateAt(0));

  Open(true);
  auto* context = engine_->context();
  context->set_input("abcdefghijklmnopqrst");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("清晨山谷起雾午后散了", CandidateAt(0)->text());

  context->set_input(input);
  const auto first = CandidateAt(0);
  ASSERT_TRUE(first);
  EXPECT_EQ("清晨山谷起雾午后散了", first->text());
  EXPECT_EQ(input.size(), first->end());
  EXPECT_EQ("ab cs ef gj ij ll mn oo qr st", first->preedit());
  EXPECT_EQ(input, context->input());
}

TEST_F(ScriptCorrectionSentenceRecoveryTest, RequiresACompleteSpellingPath) {
  Open(true);
  for (const string input : {"abcsefgjijllmnooqrs", "abcsefgjijllmnooqrsst"}) {
    engine_->context()->set_input(input);
    for (size_t i = 0; auto candidate = CandidateAt(i); ++i)
      EXPECT_NE("清晨山谷起雾午后散了", candidate->text());
  }
}

TEST_F(ScriptCorrectionSentenceRecoveryTest, KeepsAMajorityOfTypedSyllables) {
  Open(true);
  const string input = "ancsedgjikllmnooqrst";
  engine_->context()->set_input(input);
  const auto first = CandidateAt(0);
  EXPECT_FALSE(first && first->end() == input.size());
}

class ScriptCorrectionWordBoundaryTest : public ScriptCorrectionModelTest {
 protected:
  const char* Entries() const override {
    return R"YAML(安	an	100000
排	pl	100000
安排	an pl	1
安神	an pk	100
时间	sk jm	1000
纸飞机	vi fz ji	2000
紧	jk	1000
纸飞机翼	vi fz ji jl	1000
检验	jx yj	3000
看	kz	100
书	sy	100
呀	ya	100
借书	lz sy	1000
打算	ds sj	1000
听	tc	100
起	qi	100
来	li	100
起来	qi li	5000
挺起	yc qi	1000
)YAML";
  }
};

TEST_F(ScriptCorrectionWordBoundaryTest, AModelSplitDoesNotEraseAKnownWord) {
  Open(false);
  engine_->context()->set_input("anplskjm");
  auto raw = As<Sentence>(CandidateAt(0));
  ASSERT_TRUE(raw);
  ASSERT_EQ(3u, raw->components().size());
  EXPECT_EQ("安", raw->components()[0].text);
  EXPECT_EQ("排", raw->components()[1].text);

  Open(true);
  engine_->context()->set_input("anplskjm");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("安排时间", CandidateAt(0)->text());
  for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("安神时间", candidate->text());
}

TEST_F(ScriptCorrectionWordBoundaryTest,
       LongerDictionaryWordCanRepairALooseSyllable) {
  Open(true);
  engine_->context()->set_input("vifzjijkjxyj");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("纸飞机翼检验", CandidateAt(0)->text());
  EXPECT_EQ("纸飞机紧检验", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionWordBoundaryTest,
       LocalCorrectionThatCutsALooseRunStaysSecondary) {
  Open(false);
  engine_->context()->set_input("kzsyya");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("看书呀", CandidateAt(0)->text());

  Open(true);
  engine_->context()->set_input("kzsyya");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("看书呀", CandidateAt(0)->text());
  EXPECT_EQ("借书呀", CandidateAt(1)->text());

  engine_->context()->set_input("dssjkzsyya");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("打算看书呀", CandidateAt(0)->text());
  EXPECT_EQ("打算借书呀", CandidateAt(1)->text());

  engine_->context()->set_input("kzsy");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("借书", CandidateAt(0)->text());

  engine_->context()->set_input("dssjkzsy");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("打算借书", CandidateAt(0)->text());
}

TEST_F(ScriptCorrectionWordBoundaryTest,
       LocalCorrectionLeavingAWordFragmentStaysSecondary) {
  Open(false);
  engine_->context()->set_input("tcqili");
  auto raw = As<Sentence>(CandidateAt(0));
  ASSERT_TRUE(raw);
  ASSERT_EQ(2u, raw->components().size());
  EXPECT_EQ("起来", raw->components().back().text);

  Open(true);
  engine_->context()->set_input("tcqili");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("听起来", CandidateAt(0)->text());
  EXPECT_EQ("挺起来", CandidateAt(1)->text());
}

class ScriptCorrectionRankingTest : public ScriptCorrectionModelTest {
 protected:
  const char* Entries() const override {
    return R"YAML(联	la	100
说	bo	100
谈	bu	100
联系	la bi	1000
电子	dm zi	2000
垫子	fm zi	3000
凳子	dm xi	3000
担子	sm zi	3000
过	go	1200
电子稿	dm zi gi	10
应转换	fo vh hr	3000
转换器	vh hr qi	2000
校对	jx dv	200000
应校对	fo jx dv	200
原稿	dk gi	2000
原作	dk go	1000
器	qi	100
后	hz	100
抓点	ca do	1000
抓紧	ca di	10000
常用	wh bo	300000
项	xk	60000
组	zu	60000
专用项	eh bo xk	100
专用组	eh bo zu	120
练习	ly xi	1000
联席	ly xo	25
会议	hv yi	1000
回访	hr fj	1000
汇报	hr fk	3000
安排	an pl	2000
一句	yi ju	1000
说一句	bo yi ju	3000
蓝图	lj tu	1500
卡	ka	1000
蓝兔啦	lj tu la	8000
)YAML";
  }
};

TEST_F(ScriptCorrectionRankingTest, ExactWordCanReplaceAnUnsupportedPair) {
  Open(true);
  engine_->context()->set_input("labo");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("联系", CandidateAt(0)->text());
  EXPECT_EQ("联说", CandidateAt(1)->text());

  engine_->context()->set_input("labu");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("联谈", CandidateAt(0)->text());
  EXPECT_EQ("联系", CandidateAt(1)->text());
}

class ScriptCorrectionPromotionTest : public ScriptCorrectionModelTest {
 protected:
  const char* Entries() const override {
    return R"YAML(忙	mh	100
不	bu	100
漫步	mj bu	1000
测	ce	100
说	uo	100
测试	ce ui	1000
说一下	uo yi xw	1000
测试一下	ce ui yi xw	1000
能	ng	100
闹出来	nk iu ll	1000
出来	iu ll	1000
能耐	ng nl	1000
那	na	1000
内	na	100
结合	jx he	1000
那交河	na jc he	50
以后	yi hz	1000
有	yb	100
原生	yr ug	1000
于原生	yv yr ug	3
昨天	zo tm	1000
的	de	100
起源	qi yr	1000
)YAML";
  }
};

TEST_F(ScriptCorrectionPromotionTest, LongestAttestedContextDecidesPromotion) {
  Open(true);
  auto* context = engine_->context();
  auto expect = [&](const char* input, const char* first, const char* second) {
    SCOPED_TRACE(input);
    context->set_input(input);
    ASSERT_TRUE(CandidateAt(0));
    ASSERT_TRUE(CandidateAt(1));
    EXPECT_EQ(first, CandidateAt(0)->text());
    EXPECT_EQ(second, CandidateAt(1)->text());
  };
  expect("ybyrug", "有原生", "于原生");
  expect("zotmybyrug", "昨天有原生", "昨天于原生");
  expect("ybyrugde", "有原生的", "于原生的");
  expect("qiyrybyrug", "起源于原生", "起源有原生");
}

TEST_F(ScriptCorrectionPromotionTest, PromotionKeepsTheUneditedCharacter) {
  Open(true);
  auto* context = engine_->context();
  context->set_input("mhbu");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("忙不", CandidateAt(0)->text());
  EXPECT_EQ("漫步", CandidateAt(1)->text());

  context->set_input("ceuo");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("测试", CandidateAt(0)->text());
  EXPECT_EQ("测说", CandidateAt(1)->text());

  context->set_input("mjbu");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("漫步", CandidateAt(0)->text());
}

TEST_F(ScriptCorrectionPromotionTest, PromotionKeepsOriginalWordBoundaries) {
  Open(false);
  engine_->context()->set_input("ngnkiull");
  auto raw = As<Sentence>(CandidateAt(0));
  ASSERT_TRUE(raw);
  ASSERT_EQ(2u, raw->components().size());
  EXPECT_EQ("能", raw->components()[0].text);
  EXPECT_EQ("闹出来", raw->components()[1].text);

  Open(true);
  auto* context = engine_->context();
  context->set_input("ngnkiull");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("能闹出来", CandidateAt(0)->text());
  EXPECT_EQ("能耐出来", CandidateAt(1)->text());

  context->set_input("ceuoyixw");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("测试一下", CandidateAt(0)->text());
  EXPECT_EQ("测说一下", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionPromotionTest, EditInsideAWordKeepsItsOtherSyllables) {
  for (bool correction : {false, true}) {
    SCOPED_TRACE(correction);
    Open(correction, false, 2);
    engine_->context()->set_input("najxhe");
    ASSERT_TRUE(CandidateAt(0));
    ASSERT_TRUE(CandidateAt(1));
    EXPECT_EQ("那结合", CandidateAt(0)->text());
    EXPECT_EQ("内结合", CandidateAt(1)->text());
    if (correction) {
      ASSERT_TRUE(CandidateAt(2));
      EXPECT_EQ("那交河", CandidateAt(2)->text());
    }
    engine_->context()->set_input("najxheyihz");
    ASSERT_TRUE(CandidateAt(0));
    EXPECT_EQ("那结合以后", CandidateAt(0)->text());
    if (correction) {
      bool found = false;
      for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
        found |= candidate->text() == "那交河以后";
      EXPECT_TRUE(found);
    }
    engine_->context()->set_input("najche");
    ASSERT_TRUE(CandidateAt(0));
    EXPECT_EQ("那交河", CandidateAt(0)->text());
  }
}

TEST_F(ScriptCorrectionRankingTest, CrossWordModelMatchStaysSecondary) {
  Open(false);
  engine_->context()->set_input("laboyiju");
  auto raw = As<Sentence>(CandidateAt(0));
  ASSERT_TRUE(raw);
  ASSERT_EQ(2u, raw->components().size());
  EXPECT_EQ("联说一句", raw->text());
  EXPECT_EQ("说一句", raw->components()[1].text);

  Open(true);
  engine_->context()->set_input("laboyiju");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("联说一句", CandidateAt(0)->text());
  EXPECT_EQ("联系一句", CandidateAt(1)->text());
  EXPECT_EQ("la bo yi ju", CandidateAt(1)->preedit());
  EXPECT_EQ("laboyiju", engine_->context()->input());

  engine_->context()->set_input("dkgilaboyijuhz");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("原稿联说一句后", CandidateAt(0)->text());
  EXPECT_EQ("原稿联系一句后", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionRankingTest,
       CannotPromoteAnEditThatRewritesAnUntouchedWord) {
  Open(true);
  engine_->context()->set_input("ljtuka");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("蓝图卡", CandidateAt(0)->text());
  EXPECT_EQ("蓝兔啦", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionRankingTest, ShorterModelMatchPromotesCorrection) {
  CorrectionTestGrammar model;
  EXPECT_FALSE(model.LookupExactCollocation("电子稿", "转换器"));
  EXPECT_GT(model.Query("电子稿", "转换器", false),
            model.Query("电子过", "转换器", false));
  Open(true, false, 2);
  engine_->context()->set_input("dmzigovhhrqi");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("电子稿转换器", CandidateAt(0)->text());
  EXPECT_EQ("电子过转换器", CandidateAt(1)->text());
  EXPECT_EQ(12u, CandidateAt(0)->end());
}

TEST_F(ScriptCorrectionRankingTest,
       ShorterModelMatchAlsoPromotesLongCorrection) {
  Open(true, false, 2);
  engine_->context()->set_input("dmzigovhhrqihz");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("电子稿转换器后", CandidateAt(0)->text());
  EXPECT_EQ("电子过转换器后", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionRankingTest,
       LocalDictionaryGainKeepsTheBetterCorrectionWhenModelScoresTie) {
  CorrectionTestGrammar model;
  EXPECT_FALSE(model.LookupExactCollocation("电子稿", "校对"));
  EXPECT_FALSE(model.LookupExactCollocation("", "电子稿"));
  EXPECT_EQ(model.Query("电子", "稿校对", false),
            model.Query("电子过", "校对", false));

  Open(true, false, 2);
  auto* context = engine_->context();
  context->set_input("dmzigijxdv");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("电子稿校对", CandidateAt(0)->text());

  context->set_input("dmzigojxdv");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("电子过校对", CandidateAt(0)->text());
  EXPECT_EQ("电子稿校对", CandidateAt(1)->text());
  EXPECT_EQ(10u, CandidateAt(1)->end());
}

TEST_F(ScriptCorrectionRankingTest,
       TiedModelScoresDoNotSuggestAWeakerDictionaryPath) {
  Open(true, false, 2);
  engine_->context()->set_input("dkgijxdv");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("原稿校对", CandidateAt(0)->text());
  for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("原作校对", candidate->text());
}

TEST_F(ScriptCorrectionRankingTest,
       IsolatedModelHitCannotReplaceACompleteWord) {
  Open(true);
  engine_->context()->set_input("cado");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("抓点", CandidateAt(0)->text());
  EXPECT_EQ("抓紧", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionRankingTest,
       AnEditFarFromTheWeakSyllableStaysSecondary) {
  Open(true);
  auto* context = engine_->context();
  context->set_input("whboxk");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("常用项", CandidateAt(0)->text());
  EXPECT_EQ("专用项", CandidateAt(1)->text());

  context->set_input("ehboxk");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("专用项", CandidateAt(0)->text());

  context->set_input("whbozu");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("常用组", CandidateAt(0)->text());
  EXPECT_EQ("专用组", CandidateAt(1)->text());
}

TEST_F(ScriptCorrectionRankingTest,
       MoreFrequentExactWordKeepsFirstPlaceWithAnIsolatedModelHit) {
  Open(true);
  auto* context = engine_->context();
  context->set_input("lyxi");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("练习", CandidateAt(0)->text());
  EXPECT_EQ("联席", CandidateAt(1)->text());

  context->set_input("lyxo");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("联席", CandidateAt(0)->text());
}

TEST_F(ScriptCorrectionRankingTest,
       CompleteWordsAreKeptEvenWhenTheModelFavorsAnotherReading) {
  CorrectionTestGrammar model;
  EXPECT_FALSE(model.LookupExactCollocation("汇报", "安排"));
  EXPECT_GT(model.Query("汇报", "安排", false),
            model.Query("回访", "安排", false));
  Open(false);
  engine_->context()->set_input("hrfjanpl");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("回访安排", CandidateAt(0)->text());

  Open(true);
  engine_->context()->set_input("hrfjanpl");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("回访安排", CandidateAt(0)->text());
  for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("汇报安排", candidate->text());

  engine_->context()->set_input("hrfkanpl");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("汇报安排", CandidateAt(0)->text());
}

TEST_F(ScriptCorrectionRankingTest,
       ExactModelKeyDoesNotTriggerCorrectionOfCompleteWords) {
  Open(true);
  engine_->context()->set_input("lyxihvyi");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("练习会议", CandidateAt(0)->text());
  for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("联席会议", candidate->text());

  engine_->context()->set_input("lyxihvyihz");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("练习会议后", CandidateAt(0)->text());
  for (size_t i = 1; auto candidate = CandidateAt(i); ++i)
    EXPECT_NE("联席会议后", candidate->text());
}

void AddModelWord(WordGraph& graph,
                  int start,
                  int end,
                  const string& text,
                  double weight = 0.0) {
  auto entry = New<DictEntry>();
  entry->text = text;
  entry->weight = weight;
  graph[start][end].push_back(entry);
}

TEST_F(ScriptCorrectionModelTest, ScoreNextWordBeforePruningHomophones) {
  Poet poet(nullptr, nullptr);
  for (int split : {2, 3}) {
    SCOPED_TRACE(split);
    const string suffix = split == 2 ? "" : "了";
    WordGraph graph;
    for (const string word : {"亏欠", "窥倩", "盔钳", "亏前", "窥潜", "盔签"})
      AddModelWord(graph, 0, split, word + suffix);
    AddModelWord(graph, 0, split, "亏钱" + suffix, -1.0);
    AddModelWord(graph, split, 4, split == 2 ? "了我" : "我");

    const auto sentences = poet.MakeSentences(graph, 4, "", 2, 0.0);
    ASSERT_EQ(2u, sentences.size());
    EXPECT_EQ("亏欠了我", sentences[0]->text());
    EXPECT_EQ("亏钱了我", sentences[1]->text());
    EXPECT_GT(sentences[1]->weight(), sentences[0]->weight());
    const auto& words = sentences[1]->components();
    ASSERT_EQ(2u, words.size());
    EXPECT_EQ("亏钱" + suffix, words[0].text);
    EXPECT_EQ(split == 2 ? "了我" : "我", words[1].text);

    graph[0][split].pop_back();
    const auto without_word = poet.MakeSentences(graph, 4, "", 2, 0.0);
    ASSERT_EQ(1u, without_word.size());
    EXPECT_EQ("亏欠了我", without_word[0]->text());
  }
}

TEST_F(ScriptCorrectionModelTest, EqualModelPathsSurviveSharedTail) {
  WordGraph graph;
  for (const string word : {"甲", "假", "钾", "贾"})
    AddModelWord(graph, 0, 1, word);
  AddModelWord(graph, 1, 2, "在");
  AddModelWord(graph, 2, 3, "这里");
  AddModelWord(graph, 3, 4, "等你");
  Poet poet(nullptr, nullptr);
  shared_context_queries = 0;
  const auto sentences = poet.MakeSentences(graph, 4, "", 4, 1.0);
  ASSERT_EQ(3u, sentences.size());
  EXPECT_EQ("甲在这里等你", sentences[0]->text());
  EXPECT_EQ("假在这里等你", sentences[1]->text());
  EXPECT_EQ("钾在这里等你", sentences[2]->text());
  EXPECT_DOUBLE_EQ(sentences[0]->weight(), sentences[1]->weight());
  EXPECT_DOUBLE_EQ(sentences[0]->weight(), sentences[2]->weight());
  EXPECT_EQ(1u, shared_context_queries);
}

TEST_F(ScriptCorrectionModelTest,
       CloseScoreCannotAuthorizeUnsupportedSentence) {
  WordGraph graph;
  AddModelWord(graph, 0, 2, "逻辑", -10.0);
  // Preserve the dictionary order: 服用 has a higher weight than 复用.
  AddModelWord(graph, 2, 4, "服用", -1.0);
  AddModelWord(graph, 2, 4, "复用", -2.0);
  AddModelWord(graph, 2, 3, "服", -3.0);
  AddModelWord(graph, 3, 4, "用", -3.0);
  CorrectionTestGrammar model;
  EXPECT_TRUE(model.LookupExactCollocation("逻辑", "复用"));
  EXPECT_FALSE(model.LookupExactCollocation("逻辑", "服用"));
  EXPECT_TRUE(model.LookupExactCollocation("服", "用"));
  EXPECT_FALSE(model.LookupExactCollocation("逻辑服", "用"));
  Poet poet(nullptr, nullptr);
  const auto ordinary = poet.MakeSentences(graph, 4, "", 2, 0.1, false);
  ASSERT_EQ(2u, ordinary.size());
  EXPECT_EQ("逻辑复用", ordinary[0]->text());
  EXPECT_EQ("逻辑服用", ordinary[1]->text());
  const auto sentences = poet.MakeSentences(graph, 4, "", 2, 0.1);
  ASSERT_EQ(1u, sentences.size());
  EXPECT_EQ("逻辑复用", sentences.front()->text());
  unsupported_supplement_queries = 0;
  const auto supplements = poet.MakeModelSupplements(graph, 4, "");
  ASSERT_EQ(1u, supplements.size());
  EXPECT_EQ("逻辑复用", supplements.front()->text());
  EXPECT_EQ(0u, unsupported_supplement_queries);
}

class ScriptHomophoneModelTest : public ScriptCorrectionModelTest {
 protected:
  const char* Entries() const override {
    return R"YAML(逻辑	luo ji	1000
服用	fu yong	1000
复用	fu yong	900
服	fu	100
用	yong	100
)YAML";
  }
};

TEST_F(ScriptHomophoneModelTest, DictionaryOrderAndSentencePruning) {
  Open(false, false, 2);
  auto* context = engine_->context();
  context->set_input("fuyong");
  ASSERT_TRUE(CandidateAt(0));
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("服用", CandidateAt(0)->text());
  EXPECT_EQ("复用", CandidateAt(1)->text());

  context->set_input("luojifuyong");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("逻辑复用", CandidateAt(0)->text());
  EXPECT_EQ("sentence", CandidateAt(0)->type());
  for (size_t i = 1; i < 16; ++i) {
    auto candidate = CandidateAt(i);
    if (!candidate)
      break;
    EXPECT_NE("逻辑服用", candidate->text());
  }
}

class SharedKeySentenceTest : public ScriptCorrectionModelTest {
 protected:
  // 'uu' and 'pp' each have a full spelling as well as two initials.
  // 'q' is shared by four initials. Its ninth continuation needs the model.
  const char* AdditionalSpellings() const override {
    return R"YAML(        - weak/^([abwxyz]).+$/$1/
        - derive/^[ab]$/u/shared_key/
        - derive/^[ab]$/p/shared_key/
        - derive/^an$/uu/shared_key/
        - derive/^rr$/pp/shared_key/
        - weak/^sh$/gg/
        - derive/^zz$/gg/shared_key/
        - derive/^[wxyz]$/q/shared_key/
)YAML";
  }

  const char* Entries() const override {
    return R"YAML(安	an	100
神	sh	100
安神	an sh	1000
安置	an zz	2000
歧路	aa bb	100000
简拼词	aa bb yy	1000
缺字	rr ee	100
时光	tt xx	900
时刻	tt ww	800
时候	tt zz	700
时长	tt xx	600
时机	tt ww	500
时空	tt zz	400
时效	tt xx	300
时钟	tt ww	200
时间	tt yy	100
)YAML";
  }
};

TEST_F(SharedKeySentenceTest, SharedTailCompetesBeforeHomophonePruning) {
  Open(false);
  auto* context = engine_->context();
  context->set_input("uushtt");
  ASSERT_TRUE(context->PushInput('q'));
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("安神时间", CandidateAt(0)->text());
  ASSERT_TRUE(context->PopInput());
  ASSERT_TRUE(context->PushInput("yy"));
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("安神时间", CandidateAt(0)->text());
}

TEST_F(SharedKeySentenceTest, AWeakTailDoesNotSplitEarlierFullSpellings) {
  Open(false);
  engine_->context()->set_input("uuttq");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("安时光", CandidateAt(0)->text());
}

TEST_F(SharedKeySentenceTest, MultiKeyInitialKeepsItsModelReading) {
  Open(false);
  // 'gg' can mean a full syllable or an explicitly typed two-key initial.
  engine_->context()->set_input("uuggttq");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("安神时间", CandidateAt(0)->text());
}

TEST_F(SharedKeySentenceTest, WholeAbbreviatedWordsRemainSelectable) {
  Open(false);
  engine_->context()->set_input("uuq");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("安置", CandidateAt(0)->text());
  ASSERT_TRUE(CandidateAt(1));
  EXPECT_EQ("简拼词", CandidateAt(1)->text());
  EXPECT_EQ("phrase", CandidateAt(1)->type());
}

TEST_F(SharedKeySentenceTest, MissingWordReopensAbbreviations) {
  Open(false);
  // 'rr' exists only in a compound whose second syllable is absent.
  engine_->context()->set_input("ppttq");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("歧路时光", CandidateAt(0)->text());
}

TEST_F(ScriptCorrectionModelTest, DifferentHistoryCanWinAfterSharedWord) {
  WordGraph graph;
  AddModelWord(graph, 0, 1, "甲");
  AddModelWord(graph, 0, 1, "乙", -1);
  AddModelWord(graph, 1, 2, "中");
  AddModelWord(graph, 2, 3, "尾");
  Poet poet(nullptr, nullptr);
  const auto sentences = poet.MakeSentences(graph, 3, "", 3, 0.0);
  ASSERT_EQ(1u, sentences.size());
  EXPECT_EQ("乙中尾", sentences.front()->text());
}

TEST_F(ScriptCorrectionModelTest, MultipleChangesNeedTheirOwnModelEvidence) {
  WordGraph graph;
  AddModelWord(graph, 0, 1, "甲", 2);
  AddModelWord(graph, 0, 1, "假");
  AddModelWord(graph, 0, 1, "贾", -1);
  AddModelWord(graph, 1, 2, "在");
  AddModelWord(graph, 2, 3, "这里", 1);
  AddModelWord(graph, 2, 3, "那里");
  AddModelWord(graph, 2, 3, "远处", -1);
  Poet poet(nullptr, nullptr);
  const auto sentences = poet.MakeSentences(graph, 3, "", 4, 0.0);
  ASSERT_EQ(4u, sentences.size());
  EXPECT_EQ("甲在这里", sentences.front()->text());
  bool found = false;
  for (const auto& sentence : sentences) {
    EXPECT_EQ(string::npos, sentence->text().find("贾"));
    EXPECT_EQ(string::npos, sentence->text().find("远处"));
    found |= sentence->text() == "假在那里";
  }
  EXPECT_TRUE(found);
}

TEST_F(ScriptCorrectionModelTest, AlternativeSegmentationCanSurvive) {
  WordGraph graph;
  AddModelWord(graph, 0, 1, "甲");
  AddModelWord(graph, 1, 3, "乙丙");
  AddModelWord(graph, 0, 2, "假乙");
  AddModelWord(graph, 2, 3, "丙");
  Poet poet(nullptr, nullptr);
  const auto sentences = poet.MakeSentences(graph, 3, "", 3, 0.0);
  ASSERT_EQ(2u, sentences.size());
  EXPECT_NE(sentences[0]->word_lengths(), sentences[1]->word_lengths());
  EXPECT_NE(sentences[0]->text(), sentences[1]->text());
}

TEST_F(ScriptCorrectionModelTest, ModelSupplementsKeepDistinctFullTexts) {
  WordGraph graph;
  for (const string word : {"甲", "假", "钾", "贾"})
    AddModelWord(graph, 0, 1, word);
  AddModelWord(graph, 1, 2, "在");
  AddModelWord(graph, 2, 3, "这里");
  Poet poet(nullptr, nullptr);
  const auto sentences = poet.MakeModelSupplements(graph, 3, "");
  ASSERT_EQ(3u, sentences.size());
  EXPECT_EQ("甲在这里", sentences[0]->text());
  EXPECT_EQ("假在这里", sentences[1]->text());
  EXPECT_EQ("钾在这里", sentences[2]->text());
}

class ScriptMultiSentenceWindowTest : public ScriptCorrectionModelTest {
 protected:
  const char* Entries() const override {
    return R"YAML(甲	aa	1000
假	aa	1000
钾	aa	1000
在	bb	1000
这里	cc dd	1000
等你	ee ff	1000
先	gg	1000
走	hh	1000
吧	ii	1000
新	jj	1000
)YAML";
  }
};

TEST_F(ScriptMultiSentenceWindowTest, SingleSentenceReusesOnlyUnchangedScores) {
  Open(false, false, 1);
  auto* context = engine_->context();
  shared_context_queries = 0;
  context->set_input("jjbbccddeeffgg");
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("新在这里等你先", CandidateAt(0)->text());
  ASSERT_GT(shared_context_queries, 0u);

  // The connection from 在这里 to 等你 is upstream of the old sentence end.
  shared_context_queries = 0;
  ASSERT_TRUE(context->PushInput("hh"));
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("新在这里等你先走", CandidateAt(0)->text());
  EXPECT_EQ(0u, shared_context_queries);

  ASSERT_TRUE(context->PopInput(2));
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("新在这里等你先", CandidateAt(0)->text());
  EXPECT_GT(shared_context_queries, 0u);
}

TEST_F(ScriptMultiSentenceWindowTest, AppendingKeepsUnconfirmedHomophones) {
  Open(false, false, 3);
  auto* context = engine_->context();
  auto expect_three = [&](const string& tail) {
    set<string> texts;
    for (size_t i = 0; i < 3; ++i) {
      const auto candidate = CandidateAt(i);
      ASSERT_TRUE(candidate);
      EXPECT_EQ("sentence", candidate->type());
      EXPECT_EQ(context->input().size(), candidate->end());
      texts.insert(candidate->text());
    }
    EXPECT_EQ((set<string>{"甲" + tail, "假" + tail, "钾" + tail}), texts);
  };

  context->set_input("aabbccddeeffgg");
  expect_three("在这里等你先");
  ASSERT_TRUE(context->PushInput("hh"));
  expect_three("在这里等你先走");
  ASSERT_TRUE(context->PushInput("ii"));
  expect_three("在这里等你先走吧");

  ASSERT_TRUE(context->PopInput(2));
  expect_three("在这里等你先走");
  ASSERT_TRUE(context->PushInput("ii"));
  expect_three("在这里等你先走吧");

  ASSERT_TRUE(context->ReplaceInput(0, 2, "jj"));
  ASSERT_TRUE(CandidateAt(0));
  EXPECT_EQ("新在这里等你先走吧", CandidateAt(0)->text());
  ASSERT_TRUE(context->ReplaceInput(0, 2, "aa"));
  expect_three("在这里等你先走吧");

  // Compare the same final input with a completely fresh lookup cache.
  Open(false, false, 3);
  context = engine_->context();
  context->set_input("aabbccddeeffgghhii");
  expect_three("在这里等你先走吧");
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
