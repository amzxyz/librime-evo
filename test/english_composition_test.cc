// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <tuple>
#include <gtest/gtest.h>
#include <rime/candidate.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/dict/dict_compiler.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/prism.h>
#include <rime/dict/reverse_lookup_dictionary.h>
#include <rime/dict/schema_resource_validation.h>
#include <rime/engine.h>
#include <rime/gear/english_composition.h>
#include <rime/gear/exact_collocation.h>
#include <rime/gear/memory.h>
#include <rime/gear/translator_commons.h>
#include <rime/gear/user_rank.h>
#include <rime/gear/user_rank_actions.h>
#include <rime/key_event.h>
#include <rime/schema.h>
#include <rime/service.h>
#include <rime/ticket.h>
#include <rime_api.h>

using namespace rime;

class RimeEnglishCompositionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::ofstream("composition_han.dict.yaml") << R"YAML(---
name: composition_han
version: "1"
sort: by_weight
...
我	wo	100
用	yong	100
我用	wo yong	100
你	ni	100
完	wan	100
饿	ev	15
喔	evo	1
哦	o	1
拥	yon	5
开发	kai fa	100
开	kai	50
法	fa	50
蛙泳	wa yong	622
瓦窑	wa yao	12
贺	hel	10
和	he	80
合	he	50
何	he	40
从	co	80
哈利	ha li	100
哈喽	ha lou	80
咯	lo	10
可	ke	1000
或	ho	1000
哇	wa	1000
热	re	1000
哟	yo	1000
嶙峋	linu xun	1000
狸奴	li nu	1000
蝎	xie	1000
同	tong	1000
系统	xi tong	1000
)YAML";
    std::ofstream("composition_latin.dict.yaml") << R"YAML(---
name: composition_latin
version: "1"
sort: by_weight
...
I	i	90000
am	am	40000
IAM	iam	1
Linux	linux	5
WAN	wan	10
EVO	evo	140000
hello	hello	50
hell	hell	40
help	help	70
half	half	70
he	he	50
her	her	150000
Co	co	50
gw	gw	20
way	way	73272
ways	ways	11360
Li	li	856
like	like	117082
games	games	385000
how	how	77251
are	are	358409
you	you	529372
ware	ware	200
)YAML";
    std::ofstream("composition_mixed_test.schema.yaml") << R"YAML(
schema:
  schema_id: composition_mixed_test
  name: Mixed
engine:
  segmentors: [abc_segmentor, fallback_segmentor]
  translators: [script_translator]
speller:
  alphabet: abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ/\
  delimiter: " '"
translator:
  dictionary: $composition_han
  prism: $pinyin
  enable_completion: false
  user_dict_mode: off
  max_homophones: 4
  mixed_english:
    dictionary: $composition_latin
    prism: $letters
    option: english
build:
  $composition_han:
    type: dictionary
    prism:
      $pinyin:
        - derive/^yong$/ys/
        - abbrev/^y.+$/y/
        - abbrev/^xun$/x/
        - abbrev/^l.+$/l/
      $double:
        - xform/^yong$/ys/
        - xform/^kai$/kl/
        - xform/^xie$/xx/
        - xform/^tong$/ts/
  $composition_latin:
    type: dictionary
    prism:
      $letters:
        - derive/^.+$/\U$0/
      $mixed_letters:
        - derive|^(.{1,3})$|$1/|
      $shared:
        - xlit/gh/gg/shared_key/
  $composition_aux:
    type: auxiliary
    aux:
      $composition_aux:
        - "aux|^(.*)$|$1|"
        - "aux|^([a-z])[a-z]+$|$1|abbrev"
)YAML";
    ASSERT_TRUE(DictCompiler::CompileDictionaries(
        path{"composition_mixed_test.schema.yaml"}));
  }

  void TearDown() override {
    for (const auto* file :
         {"composition_han.dict.yaml", "composition_latin.dict.yaml",
          "composition_aux.yaml", "composition_aux.aux.bin",
          "composition_mixed_test.schema.yaml", "composition_han.table.bin",
          "composition_han.reverse.bin", "composition_han.pinyin.prism.bin",
          "composition_han.double.prism.bin", "composition_latin.table.bin",
          "composition_latin.reverse.bin",
          "composition_latin.letters.prism.bin",
          "composition_latin.mixed_letters.prism.bin",
          "composition_latin.shared.prism.bin", "composition_fixed.dict.yaml",
          "composition_fixed.table.bin", "composition_fixed.reverse.bin",
          "composition_fixed.double.prism.bin",
          "composition_fixed.pinyin.prism.bin"})
      std::remove(file);
    std::filesystem::remove_all("composition_english_learn.userdb");
    std::filesystem::remove_all("composition_chinese_learn.userdb");
  }

  the<Config> ReadConfig() {
    auto config = std::make_unique<Config>();
    EXPECT_TRUE(
        config->LoadFromFile(path{"composition_mixed_test.schema.yaml"}));
    return config;
  }

  void CompileLetterCodes() {
    const char* file = "composition_latin.dict.yaml";
    std::ifstream source(file);
    ASSERT_TRUE(source);
    string contents((std::istreambuf_iterator<char>(source)), {});
    source.close();
    const auto header_end = contents.find("\n...\n");
    ASSERT_NE(string::npos, header_end);
    contents.insert(header_end, "\ncode_type: english");
    std::ofstream(file) << contents << "I like\tilike\t900000\n"
                        << "account for\taccountfor\t500\n"
                        << "Linux kernel\tlinuxkernel\t500\n";
    ASSERT_TRUE(DictCompiler::CompileDictionaries(
        path{"composition_mixed_test.schema.yaml"}));
  }

  void ConfigureWordSources(Config* config) {
    std::ofstream("composition_han.dict.yaml", std::ios::app)
        << "吗\tma\t10\n好\thk\t500\n好吗\thk ma\t500\n呢\tne\t100\n"
        << "号码\thk ma\t1000\n求好\tqq hk\t500\n入门\tru men\t1000\n";
    std::ofstream("composition_latin.dict.yaml", std::ios::app)
        << "QQ\tqq\t100\niPhone\tiphone\t500\nrum\trum\t10\nfcitx\tfcitx\t2\n";
    std::ofstream("composition_fixed.dict.yaml") << R"YAML(---
name: composition_fixed
version: "1"
sort: by_weight
...
QQ号	qqhao	100
QQ号码	qqhaoma	500
C语言	cyuyan	500
我用IP	woyongip	100
iPhone 18 Pro	iphone	100
鄂N	en	10
fcitx5	fcitx5	100
)YAML";
    std::ofstream("composition_mixed_test.schema.yaml", std::ios::app)
        << R"YAML(  $composition_fixed:
    type: dictionary
    prism:
      $pinyin: []
      $double:
        - xform/hao/hk/
        - derive/^fcitx5$/fcitx6/
latin:
  dictionary: $composition_latin
  prism: $mixed_letters
  user_dict: composition_english_learn
  user_dict_mode: auto
  option: english
fixed:
  dictionary: $composition_fixed
  prism: $double
  user_dict_mode: off
  initial_quality: 2
)YAML";
    CompileLetterCodes();
    ASSERT_TRUE(
        config->LoadFromFile(path{"composition_mixed_test.schema.yaml"}));
    auto list = New<ConfigList>();
    list->Append(New<ConfigValue>("fixed"));
    list->Append(New<ConfigValue>("latin"));
    ASSERT_TRUE(config->SetItem("translator/word_sources", list));
    ASSERT_TRUE(config->SetItem("translator/mixed_english", nullptr));
    ASSERT_TRUE(
        config->SetString("translator/user_dict", "composition_chinese_learn"));
    ASSERT_TRUE(config->SetString("translator/user_dict_mode", "auto"));
    ASSERT_TRUE(ValidateSchemaResources(config));
  }

  CandidateList Query(Engine& engine, const string& input) {
    auto* context = engine.context();
    context->Clear();
    context->set_input(input);
    CandidateList results;
    if (context->composition().empty())
      return results;
    auto& segment = context->composition().back();
    for (size_t i = 0; i < 16; ++i) {
      auto candidate = segment.GetCandidateAt(i);
      if (!candidate)
        break;
      results.push_back(std::move(candidate));
    }
    return results;
  }

  void ConfigureEnglish(Config& config) {
    auto translators = New<ConfigList>();
    translators->Append(New<ConfigValue>("english_translator"));
    ASSERT_TRUE(config.SetItem("engine/translators", translators));
    ASSERT_TRUE(
        config.SetString("translator/dictionary", "$composition_latin"));
    ASSERT_TRUE(config.SetString("translator/prism", "$letters"));
    ASSERT_TRUE(config.SetBool("translator/enable_sentence", true));
  }

  bool Contains(const CandidateList& candidates, const string& text) {
    return std::any_of(candidates.begin(), candidates.end(),
                       [&](const auto& item) { return item->text() == text; });
  }
};

TEST_F(RimeEnglishCompositionTest, BindsLetterAndWholeCodesByDictionaryType) {
  auto config = std::make_unique<Config>();
  ConfigureWordSources(config.get());
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  context->set_option("english", true);
  EXPECT_TRUE(Contains(Query(*engine, "woyonglinux"), "我用Linux"));
  auto candidates = Query(*engine, "qqhkma");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("QQ号码", candidates.front()->text());
  EXPECT_EQ("mixed_phrase", candidates.front()->type());
  EXPECT_TRUE(Contains(candidates, "QQ号吗"));
  EXPECT_EQ(1,
            std::count_if(candidates.begin(), candidates.end(),
                          [](const auto& c) { return c->text() == "QQ号码"; }));

  // Only the English prism accepts the slash. The same output now has
  // two independently looked-up words, not the fixed dictionary entry.
  candidates = Query(*engine, "qq/hkma");
  ASSERT_FALSE(candidates.empty());
  auto split = As<ComposedSentence>(candidates.front());
  ASSERT_TRUE(split);
  ASSERT_EQ("QQ号码", split->text());
  ASSERT_EQ(2, split->words().size());
  EXPECT_EQ(ComposedWord::Source::kEnglish, split->words()[0].source);
  EXPECT_EQ(ComposedWord::Source::kChinese, split->words()[1].source);
  EXPECT_EQ("号码", split->words()[1].entry->text);
  EXPECT_FALSE(Contains(Query(*engine, "qq/jkma"), "QQ号码"));

  context->set_option("english", false);
  EXPECT_FALSE(Contains(Query(*engine, "woyonglinux"), "我用Linux"));
  EXPECT_TRUE(Contains(Query(*engine, "qqhkma"), "QQ号码"));
  EXPECT_FALSE(Contains(Query(*engine, "qq/hkma"), "QQ号码"));
  EXPECT_TRUE(Contains(Query(*engine, "cyuyankaifa"), "C语言开发"));
  EXPECT_TRUE(Contains(Query(*engine, "woyongqqhk"), "我用QQ号"));
  EXPECT_FALSE(Contains(Query(*engine, "qqhaoma"), "QQ号码"));
  candidates = Query(*engine, "woyongqqhkmakaifa");
  ASSERT_FALSE(candidates.empty());
  auto composed = As<ComposedSentence>(candidates.front());
  ASSERT_TRUE(composed);
  ASSERT_EQ("我用QQ号码开发", composed->text());
  EXPECT_EQ("wo yong qqhkma kai fa", composed->preedit());
  ASSERT_EQ(3, composed->words().size());
  EXPECT_EQ(ComposedWord::Source::kFixed, composed->words()[1].source);
  EXPECT_EQ(6, composed->words()[1].start);
  EXPECT_EQ(12, composed->words()[1].end);
  ASSERT_TRUE(context->Commit());
  candidates = Query(*engine, "woyong");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("user_phrase_auto", candidates.front()->type());
  candidates = Query(*engine, "qqhkma");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("mixed_phrase", candidates.front()->type());
}

TEST_F(RimeEnglishCompositionTest, CompletesFixedSourcesOnlyWhenEnabled) {
  auto config = std::make_unique<Config>();
  ConfigureWordSources(config.get());
  ASSERT_TRUE(config->SetDouble("fixed/initial_quality", 100.));
  auto defaults = std::make_unique<Config>();
  ASSERT_TRUE(defaults->SetItem("", config->GetItem("")));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", defaults.release()));
  engine->context()->set_option("english", true);
  EXPECT_FALSE(Contains(Query(*engine, "fcitx"), "fcitx5"));
  const auto original = Query(*engine, "qqhk");
  ASSERT_FALSE(original.empty());
  const string original_first = original.front()->text();

  ASSERT_TRUE(config->SetBool("fixed/enable_completion", true));
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);
  auto candidates = Query(*engine, "fcitx");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("fcitx", candidates[0]->text());
  EXPECT_EQ("fcitx5", candidates[1]->text());
  EXPECT_EQ("mixed_completion", candidates[1]->type());
  EXPECT_EQ(5, candidates[1]->end());
  EXPECT_EQ(1,
            std::count_if(candidates.begin(), candidates.end(),
                          [](const auto& c) { return c->text() == "fcitx5"; }));

  EXPECT_FALSE(Contains(Query(*engine, "fcitx'"), "fcitx5"));
  EXPECT_FALSE(Contains(Query(*engine, "fcitxkaifa"), "fcitx5开发"));
  candidates = Query(*engine, "qqhk");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ(original_first, candidates.front()->text());
  EXPECT_TRUE(Contains(candidates, "QQ号码"));
  candidates = Query(*engine, "qqhkma");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("QQ号码", candidates.front()->text());
  EXPECT_EQ("mixed_phrase", candidates.front()->type());
}

TEST_F(RimeEnglishCompositionTest, FixedCodesRespectEnglishWordBoundaries) {
  auto config = std::make_unique<Config>();
  ConfigureWordSources(config.get());
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);
  for (const auto& [input, expected] :
       {std::pair{"woyongiphone", "我用iPhone"},
        std::pair{"cyuyanrumen", "C语言入门"},
        std::pair{"woyongqq/hkma", "我用QQ号码"},
        std::pair{"woyongqqhkma", "我用QQ号码"},
        std::pair{"helloqqhkma", "hello QQ号码"}}) {
    SCOPED_TRACE(input);
    const auto candidates = Query(*engine, input);
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(expected, candidates.front()->text());
  }
}

TEST_F(RimeEnglishCompositionTest, FixedCodeKeepsStrongerChineseSentence) {
  auto config = std::make_unique<Config>();
  ConfigureWordSources(config.get());
  std::ofstream("composition_han.dict.yaml", std::ios::app)
      << "测试报告\tce shi bao gao\t5000\n"
      << "已经保存\tyi jing bao cun\t5000\n"
      << "测试报\tce shi bao\t30\n"
      << "经保存\tjing bao cun\t30\n";
  std::ofstream("composition_fixed.dict.yaml", std::ios::app)
      << "G1\tgaoyi\t1\n";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(
      path{"composition_mixed_test.schema.yaml"}));

  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  const auto candidates = Query(*engine, "ceshibaogaoyijingbaocun");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("测试报告已经保存", candidates[0]->text());
  EXPECT_EQ("测试报G1经保存", candidates[1]->text());
}

TEST_F(RimeEnglishCompositionTest, ValidatesSourceNamesAndIndependentPrisms) {
  auto config = std::make_unique<Config>();
  ConfigureWordSources(config.get());
  ASSERT_TRUE(config->SetString("fixed/prism", "$missing"));
  EXPECT_FALSE(ValidateSchemaResources(config.get()));
  ASSERT_TRUE(config->SetString("fixed/prism", "$pinyin"));
  ASSERT_TRUE(ValidateSchemaResources(config.get()));
  auto list = config->GetList("translator/word_sources");
  for (const auto& invalid :
       {"fixed", "translator", "unknown", "table@fixed"}) {
    auto copy = New<ConfigList>();
    copy->Append(list->GetAt(0));
    copy->Append(New<ConfigValue>(invalid));
    ASSERT_TRUE(config->SetItem("translator/word_sources", copy));
    EXPECT_FALSE(ValidateSchemaResources(config.get())) << invalid;
  }
  ASSERT_TRUE(config->SetString("translator/word_sources", "fixed"));
  EXPECT_FALSE(ValidateSchemaResources(config.get()));
  ASSERT_TRUE(config->SetItem("translator/word_sources", list));
  ASSERT_TRUE(config->SetString("fixed/option", "enable_fixed"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  EXPECT_FALSE(Contains(Query(*engine, "qqhaoma"), "QQ号码"));
  engine->context()->set_option("enable_fixed", true);
  EXPECT_TRUE(Contains(Query(*engine, "qqhaoma"), "QQ号码"));
  EXPECT_FALSE(Contains(Query(*engine, "qq/hkma"), "QQ号码"));
}

TEST_F(RimeEnglishCompositionTest, UsesWordsFromBothDictionariesInOneSegment) {
  auto config = ReadConfig();
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);
  for (const auto& [code, text] :
       vector<pair<string, string>>{{"woyonglinux", "我用Linux"},
                                    {"linuxkaifa", "Linux开发"},
                                    {"woyonglinuxkaifa", "我用Linux开发"},
                                    {"woyongLINUXkaifa", "我用LINUX开发"},
                                    {"niiam", "你I am"}}) {
    SCOPED_TRACE(code);
    const auto candidates = Query(*engine, code);
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(text, candidates.front()->text());
    EXPECT_EQ("mixed_sentence", candidates.front()->type());
    EXPECT_EQ(code.size(), candidates.front()->end());
  }
  string committed;
  auto connection =
      engine->sink().connect([&](const string& text) { committed = text; });
  engine->context()->Commit();
  EXPECT_EQ("你I am", committed);
  connection.disconnect();
  auto candidates = Query(*engine, "woyongwan");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用完", candidates.front()->text());
  EXPECT_FALSE(Contains(candidates, "我用WAN"));
  candidates = Query(*engine, "woyongWAN");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用WAN", candidates.front()->text());

  EXPECT_FALSE(Contains(Query(*engine, "woyongi"), "我用I"));
  engine->context()->set_option("english", false);
  EXPECT_FALSE(Contains(Query(*engine, "woyonglinux"), "我用Linux"));
}

TEST_F(RimeEnglishCompositionTest, CodeChoiceAliasesKeepTheirScriptReading) {
  const path schema_file("composition_mixed_test.schema.yaml");
  std::ofstream("composition_han.dict.yaml", std::ios::app)
      << "河\thé\t500\n鹤\thè\t500\n拿\tna\t500\n我和\two he\t600\n";
  auto config = ReadConfig();
  auto rules = config->GetList("build/$composition_han/prism/$pinyin");
  for (auto rule :
       {"derive/^(he|hé|hè)$/hE/", "derive/^he$/hE7/", "derive/^hé$/hE8/",
        "derive/^hè$/hE0/", "derive/^(he|hé|hè|ho)$/h/",
        "derive/^(he|hé|hè)$/he/", "derive/^ho$/he/shared_key/",
        "derive/^(he|hé|hè|ho|wa)$/xy/shared_key/",
        "derive/^(na|ni|nu)$/nv/shared_key/",
        "derive/^(ni|nu)$/nt/shared_key/"}) {
    rules->Append(New<ConfigValue>(rule));
  }
  auto format = New<ConfigList>();
  format->Append(New<ConfigValue>("xlit/éè/ee/"));
  format->Append(New<ConfigValue>("xform/^n[iu]$/n/"));
  ASSERT_TRUE(config->SetItem("speller/code_choice_format", format));
  ASSERT_TRUE(
      config->SetString("translator/mixed_english/prism", "$mixed_letters"));
  ASSERT_TRUE(config->SaveToFile(schema_file));
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_file));

  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);
  Query(*engine, "xy");
  const auto& graph = engine->GetCodeChoiceGraph(0);
  EXPECT_TRUE(graph.relations.empty());
  EXPECT_EQ(
      1, std::count_if(graph.choices.begin(), graph.choices.end(),
                       [](const auto& c) { return c.display_code == "he"; }));
  EXPECT_TRUE(std::any_of(
      graph.choices.begin(), graph.choices.end(),
      [](const auto& c) { return c.label == "hE" && c.display_code == "he"; }));
  EXPECT_FALSE(std::any_of(graph.choices.begin(), graph.choices.end(),
                           [](const auto& c) {
                             return c.label == "h" || c.label == "hE0" ||
                                    c.label == "hE7" || c.label == "hE8";
                           }));

  Query(*engine, "nv");
  const auto& separate = engine->GetCodeChoiceGraph(0).choices;
  ASSERT_EQ(3u, separate.size());
  EXPECT_EQ("na", separate[0].display_code);
  EXPECT_EQ("ni", separate[1].display_code);
  EXPECT_EQ("nu", separate[2].display_code);

  Query(*engine, "nt");
  const auto& confirmed = engine->GetCodeChoiceGraph(0).choices;
  ASSERT_EQ(1u, confirmed.size());
  EXPECT_EQ("n", confirmed[0].display_code);
  EXPECT_EQ("nt'", confirmed[0].replacement);

  Query(*engine, "wohe");
  const auto& choices = engine->GetCodeChoiceGraph(0).choices;
  auto selected =
      std::find_if(choices.begin(), choices.end(), [](const auto& c) {
        return c.start == 2 && c.end == 4 && c.label == "hE";
      });
  ASSERT_NE(choices.end(), selected);
  EXPECT_EQ("he", selected->display_code);
  EXPECT_EQ("'hE'", selected->replacement);
  auto candidates = Query(*engine, "wo" + selected->replacement);
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我和", candidates.front()->text());
  EXPECT_FALSE(Contains(candidates, "我hE"));
  EXPECT_TRUE(Contains(Query(*engine, "wo'HE'"), "我HE"));
  EXPECT_TRUE(Contains(Query(*engine, "wo'hE/'"), "我hE"));
}

TEST_F(RimeEnglishCompositionTest, CanOfferAmbiguousLowercaseReading) {
  auto config = ReadConfig();
  ASSERT_TRUE(
      config->SetBool("translator/mixed_english/allow_ambiguous", true));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);
  auto candidates = Query(*engine, "woyongwan");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("我用完", candidates[0]->text());
  EXPECT_EQ("我用WAN", candidates[1]->text());
}

TEST_F(RimeEnglishCompositionTest, ScoresCompleteReadingsOverTheSameInput) {
  std::ofstream("composition_han.dict.yaml", std::ios::app)
      << R"YAML(拆	il	100
超额	ik ee	100
能力	ng li	100
桑	sh	100
打出来	da iu ll	10000
的	de	100000
不是	bu ui	10000
我想	wo xd	10000
要	yk	10000
数	uu	10
欻	iw	1
)YAML";
  std::ofstream("composition_latin.dict.yaml", std::ios::app)
      << R"YAML(English	english	17700
deb	deb	30
ox	ox	141
dy	dy	7
kde	kde	4
)YAML";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(
      path{"composition_mixed_test.schema.yaml"}));
  auto config = ReadConfig();
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  const string latin = "ilikeenglish";
  const string han = "daiulldebuuiwoxdykde";
  const string chinese = "打出来的不是我想要的";
  auto first = [&](const string& input) {
    const auto candidates = Query(*engine, input);
    EXPECT_FALSE(candidates.empty()) << input;
    return candidates.empty() ? string{} : candidates.front()->text();
  };
  EXPECT_EQ("拆超额能力桑", first(latin));
  EXPECT_EQ(chinese, first(han));
  engine->context()->set_option("english", true);
  EXPECT_EQ("I like English", first(latin));
  EXPECT_EQ(chinese, first(han));
  EXPECT_EQ("我用I like English", first("woyong" + latin));
  EXPECT_EQ("I like English" + chinese, first(latin + han));
}

TEST_F(RimeEnglishCompositionTest, KeepsStrongerChineseBesideEnglishReadings) {
  std::ofstream("composition_han.dict.yaml", std::ios::app)
      << "好\thao\t90000000\n了\tle\t90000000\n";
  std::ofstream("composition_latin.dict.yaml", std::ios::app)
      << "haole\thaole\t1\n";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(
      path{"composition_mixed_test.schema.yaml"}));
  auto config = ReadConfig();
  ASSERT_TRUE(
      config->SetBool("translator/mixed_english/allow_ambiguous", true));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);
  auto candidates = Query(*engine, "wohaole");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("我好了", candidates[0]->text());
  EXPECT_EQ("我haole", candidates[1]->text());
  candidates = Query(*engine, "woHAOLE");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我HAOLE", candidates.front()->text());
}

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST_F(RimeEnglishCompositionTest, ChargesAtMostOneBackoffPerEnglishRun) {
  class Model : public ExactCollocationGrammar {
   public:
    double Query(const string&, const string&, bool) override { return -6.; }
    bool HasExactCollocationModel() const override { return true; }
    std::optional<double> LookupExactCollocation(const string&,
                                                 const string&) const override {
      return std::nullopt;
    }
  };
  class Component : public Grammar::Component {
   public:
    Grammar* Create(Config*) override { return new Model; }
    Grammar* CreateContextual(Config*) override { return nullptr; }
  };
  auto config = ReadConfig();
  ConfigureEnglish(*config);
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* dictionaries = Dictionary::Require("dictionary");
  ASSERT_TRUE(dictionaries);
  the<Dictionary> dictionary(
      dictionaries->Create(Ticket(engine.get(), "translator")));
  ASSERT_TRUE(dictionary && dictionary->Load());

  // The poet owns its grammar. Restore the registry before querying it.
  void (*restore)() = nullptr;
  if (Grammar::Require("grammar")) {
    const auto* module = RimeFindModule("grammar");
    if (!module || !module->initialize)
      GTEST_SKIP() << "Cannot restore the registered grammar component";
    restore = module->initialize;
  }
  Registry::instance().Register("grammar", new Component);
  Poet poet(nullptr, nullptr);
  if (restore)
    restore();
  else
    Registry::instance().Unregister("grammar");

  WordGraph graph;
  auto prefix = New<DictEntry>();
  prefix->text = "我";
  graph[0][2].push_back(prefix);
  const string delimiters = " '";
  const hash_set<string> blacklist;
  auto check = [&](const string& input, const string& text, double cost) {
    SCOPED_TRACE(input);
    EnglishWordLookup words(*dictionary, input, delimiters, 4, true, blacklist);
    const auto result = ComposeWordSequence(input, 0, &words, &graph, &poet, 4);
    ASSERT_TRUE(result);
    EXPECT_EQ(text, result->text());
    double expected = poet.ScoreWord({}, prefix->text, 0., false) + cost;
    for (const auto& word : result->words())
      expected += word.entry->weight;
    EXPECT_NEAR(expected, result->weight(), 1e-9);
  };
  const double backoff = poet.ScoreWord({}, {}, 0., false);
  check("wolike", "我like", backoff);
  check("woilike", "我I like", backoff);
  check("wogames", "我games", 0.);
  check("wogamesgames", "我games games", 0.);
  check("wogamesyou", "我games you", 0.);
  check("wogameshe", "我games he", backoff);
}
#endif

TEST_F(RimeEnglishCompositionTest, ChecksAbbreviationAtTheLanguageBoundary) {
  std::ofstream("composition_han.dict.yaml", std::ios::app)
      << "合理\the li\t9000000\n"
      << "寻隙\txun xi\t9000000\n"
      << "袭用\txi yong\t9000000\n"
      << "义\tiy\t100\n";
  std::ofstream("composition_latin.dict.yaml", std::ios::app)
      << "helix\thelix\t5\n";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(
      path{"composition_mixed_test.schema.yaml"}));
  auto config = ReadConfig();
  ASSERT_TRUE(
      config->SetBool("translator/mixed_english/allow_ambiguous", true));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));

  // In he li | x xi | tong, the x abbreviated from xun is inside helix.
  auto candidates = Query(*engine, "helixxitong");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("合理寻隙同", candidates.front()->text());
  engine->context()->set_option("english", true);
  candidates = Query(*engine, "helixxitong");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("helix系统", candidates.front()->text());

  // In he li | xi y, only y is abbreviated. It lies outside helix.
  candidates = Query(*engine, "helixiy");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("合理袭用", candidates.front()->text());
  EXPECT_TRUE(Contains(candidates, "helix义"));
}

TEST_F(RimeEnglishCompositionTest, EnglishLookupKeepsItsPrismInDoublePinyin) {
  auto config = ReadConfig();
  ASSERT_TRUE(config->SetString("translator/prism", "$double"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);
  const auto candidates = Query(*engine, "woyslinuxklfa");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用Linux开发", candidates.front()->text());
  EXPECT_EQ("mixed_sentence", candidates.front()->type());
  EXPECT_EQ("wo ys linux kl fa", candidates.front()->preedit());
}

TEST_F(RimeEnglishCompositionTest, EnglishHeaderCompilesLetterCodes) {
  ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
  auto config = ReadConfig();
  ConfigureEnglish(*config);
  ASSERT_TRUE(config->SetBool("translator/enable_completion", true));
  auto comments = New<ConfigList>();
  comments->Append(New<ConfigValue>("xform/^.*$//"));
  ASSERT_TRUE(config->SetItem("translator/comment_format", comments));
  ASSERT_TRUE(
      config->SetString("translator/user_dict", "composition_english_learn"));
  ASSERT_TRUE(config->SetString("translator/user_dict_mode", "auto"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* dictionaries = Dictionary::Require("dictionary");
  ASSERT_TRUE(dictionaries);
  the<Dictionary> dictionary(
      dictionaries->Create(Ticket(engine.get(), "translator")));
  ASSERT_TRUE(dictionary && dictionary->Load());
  EXPECT_TRUE(dictionary->uses_english_codes());
  EXPECT_TRUE(dictionary->prism()->HasKey("h"));
  EXPECT_FALSE(dictionary->prism()->HasKey("hello"));
  ReverseDb inverse(path{"composition_latin.reverse.bin"});
  ASSERT_TRUE(inverse.Load());
  string reversed;
  EXPECT_TRUE(inverse.Lookup("hello", &reversed));
  EXPECT_EQ("hello", reversed);

  DictEntryIterator all_completions;
  DictEntryIterator first_page;
  const string prefix_code = "h";
  const hash_set<string> blacklist{"how"};
  ASSERT_GT(dictionary->LookupWords(&all_completions, prefix_code, true, 0,
                                    &blacklist),
            1);
  ASSERT_EQ(
      dictionary->LookupWords(&first_page, prefix_code, true, 1, &blacklist),
      1);
  EXPECT_EQ(first_page.Peek()->text, all_completions.Peek()->text);
  EXPECT_NE(first_page.Peek()->text, "how");

  auto candidates = Query(*engine, "hello");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("hello", candidates.front()->text());
  EXPECT_EQ("hello", candidates.front()->preedit());
  EXPECT_TRUE(candidates.front()->comment().empty());
  auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(candidates.front()));
  ASSERT_TRUE(phrase);
  vector<string> code;
  ASSERT_TRUE(dictionary->Decode(phrase->code(), &code));
  EXPECT_EQ((vector<string>{"h", "e", "l", "l", "o"}), code);

  candidates = Query(*engine, "HELLO");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("HELLO", candidates.front()->text());
  EXPECT_EQ("HELLO", candidates.front()->preedit());

  candidates = Query(*engine, "ilike");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("I like", candidates.front()->text());
  EXPECT_EQ("i like", candidates.front()->preedit());

  for (const string prefix : {"h", "he", "hel'"}) {
    SCOPED_TRACE(prefix);
    candidates = Query(*engine, prefix);
    EXPECT_FALSE(Contains(candidates, "hello"));
    EXPECT_TRUE(std::none_of(candidates.begin(), candidates.end(),
                             [](const auto& candidate) {
                               return candidate->type() == "english_completion";
                             }));
  }
  candidates = Query(*engine, "hel");
  const auto help = std::find_if(
      candidates.begin(), candidates.end(),
      [](const auto& candidate) { return candidate->text() == "help"; });
  ASSERT_NE(candidates.end(), help);
  EXPECT_EQ("english_completion", (*help)->type());
  EXPECT_TRUE((*help)->comment().empty());
  EXPECT_FALSE(Contains(Query(*engine, "hel/"), "help"));
  EXPECT_TRUE(Contains(Query(*engine, "he"), "he"));
  EXPECT_TRUE(Contains(Query(*engine, "co"), "Co"));
  EXPECT_TRUE(Contains(Query(*engine, "am"), "am"));
  EXPECT_FALSE(Contains(Query(*engine, "accountf"), "account for"));
  EXPECT_FALSE(Contains(Query(*engine, "accountfo"), "account for"));
  EXPECT_TRUE(Contains(Query(*engine, "accountfor"), "account for"));
  EXPECT_FALSE(Contains(Query(*engine, "linuxker"), "Linux kernel"));
  EXPECT_TRUE(Contains(Query(*engine, "linuxkern"), "Linux kernel"));
  EXPECT_FALSE(Contains(Query(*engine, "hello/"), "hello"));
  EXPECT_FALSE(Contains(Query(*engine, "he/llo"), "hello"));
  EXPECT_FALSE(Contains(Query(*engine, "hell/"), "hello"));

  candidates = Query(*engine, "hell");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("hell", candidates.front()->text());
  auto completion = std::find_if(
      candidates.begin(), candidates.end(),
      [](const auto& candidate) { return candidate->text() == "hello"; });
  ASSERT_NE(candidates.end(), completion);
  EXPECT_EQ("english_completion", (*completion)->type());
  ASSERT_TRUE(engine->context()->Highlight(completion - candidates.begin()));
  ASSERT_TRUE(engine->context()->Commit());
  candidates = Query(*engine, "hello");
  ASSERT_FALSE(candidates.empty());
  auto learned = As<Phrase>(Candidate::GetGenuineCandidate(candidates.front()));
  ASSERT_TRUE(learned);
  EXPECT_EQ("user_table", learned->type());
  EXPECT_EQ("hello ", learned->entry().custom_code);
}

TEST_F(RimeEnglishCompositionTest, UsesSlashDerivationInMixedInput) {
  ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
  auto config = ReadConfig();
  ASSERT_TRUE(
      config->SetString("translator/mixed_english/prism", "$mixed_letters"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);

  for (const auto& [code, han, english] :
       {std::tuple{"he", "和", "he"}, std::tuple{"co", "从", "Co"}}) {
    SCOPED_TRACE(code);
    auto candidates = Query(*engine, code);
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(han, candidates.front()->text());
    EXPECT_FALSE(Contains(candidates, english));
    EXPECT_FALSE(Contains(Query(*engine, string(code) + "'"), english));

    const string derived = string(code) + "/";
    candidates = Query(*engine, derived);
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(english, candidates.front()->text());
    EXPECT_EQ("english", candidates.front()->type());
    EXPECT_EQ(derived.size(), candidates.front()->end());
    EXPECT_EQ(code, candidates.front()->comment());
  }
  auto candidates = Query(*engine, "hel");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("贺", candidates.front()->text());
  EXPECT_TRUE(Contains(candidates, "help"));

  candidates = Query(*engine, "hal");
  ASSERT_GE(candidates.size(), 3);
  EXPECT_EQ("哈利", candidates[0]->text());
  EXPECT_EQ("half", candidates[1]->text());
  EXPECT_EQ("english_completion", candidates[1]->type());
  EXPECT_EQ("哈喽", candidates[2]->text());
  EXPECT_TRUE(Contains(Query(*engine, "ilike"), "I like"));
  engine->context()->set_option("english", false);
  EXPECT_FALSE(Contains(Query(*engine, "he/"), "he"));
}

TEST_F(RimeEnglishCompositionTest, DirectAuxiliaryPrecedesShortEnglishWord) {
  ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
  std::ofstream("composition_aux.yaml") << "合\tr\n何\trk\n";
  ASSERT_TRUE(DictCompiler::CompileAuxiliary(
      path{"composition_mixed_test.schema.yaml"}));
  auto config = ReadConfig();
  ASSERT_TRUE(config->SetString("translator/aux", "composition_aux"));
  ASSERT_TRUE(config->SetString("translator/direct_aux_mode", "char"));
  ASSERT_TRUE(
      config->SetString("translator/mixed_english/prism", "$mixed_letters"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", false);
  const auto chinese = Query(*engine, "her");
  ASSERT_GE(chinese.size(), 2);
  const CandidateList direct_auxiliary{chinese[0], chinese[1]};
  EXPECT_TRUE(Contains(direct_auxiliary, "合"));
  EXPECT_TRUE(Contains(direct_auxiliary, "何"));

  engine->context()->set_option("english", true);
  auto candidates = Query(*engine, "her");
  ASSERT_GE(candidates.size(), 3);
  EXPECT_EQ(chinese[0]->text(), candidates[0]->text());
  EXPECT_EQ(chinese[1]->text(), candidates[1]->text());
  EXPECT_EQ("her", candidates[2]->text());

  candidates = Query(*engine, "her/");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("her", candidates.front()->text());
  EXPECT_EQ("english", candidates.front()->type());
}

TEST_F(RimeEnglishCompositionTest, UppercaseAuxiliaryKeepsEnglishAlternatives) {
  std::ofstream("composition_latin.dict.yaml", std::ios::app)
      << "R\tr\t100\nRE\tre\t100\n";
  std::ofstream("composition_aux.yaml") << "你\tR\n你\tRE\n好\tN\n";
  auto config = ReadConfig();
  ASSERT_NO_FATAL_FAILURE(ConfigureWordSources(config.get()));
  ASSERT_TRUE(DictCompiler::CompileAuxiliary(
      path{"composition_mixed_test.schema.yaml"}));
  ASSERT_TRUE(config->SetString("translator/aux", "composition_aux"));
  ASSERT_TRUE(config->SetString("translator/direct_aux_mode", "char"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);

  for (const string suffix : {"R", "RE"}) {
    SCOPED_TRACE(suffix);
    auto candidates = Query(*engine, "ni" + suffix);
    ASSERT_GE(candidates.size(), 2);
    EXPECT_EQ("你", candidates.front()->text());
    EXPECT_EQ(2 + suffix.size(), candidates.front()->end());
    EXPECT_TRUE(Contains(candidates, "你" + suffix));
    EXPECT_EQ(1,
              std::count_if(candidates.begin(), candidates.end(),
                            [](const auto& c) { return c->text() == "你"; }));
  }
  auto sentence = Query(*engine, "niRhkN");
  ASSERT_FALSE(sentence.empty());
  EXPECT_EQ("你好", sentence.front()->text());
  // The same English word still wins when it is not an AUX code for 我.
  auto mixed = Query(*engine, "woR");
  ASSERT_FALSE(mixed.empty());
  EXPECT_EQ("我R", mixed.front()->text());
}

TEST_F(RimeEnglishCompositionTest, SharesLearnedCodesAcrossKeyLayouts) {
  ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
  auto config = ReadConfig();
  ConfigureEnglish(*config);
  ASSERT_TRUE(config->SetString("translator/prism", "$shared"));
  ASSERT_TRUE(config->SetBool("translator/enable_completion", true));
  ASSERT_TRUE(
      config->SetString("translator/user_dict", "composition_english_learn"));
  ASSERT_TRUE(config->SetString("translator/user_dict_mode", "auto"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto candidates = Query(*engine, "gello");
  ASSERT_FALSE(candidates.empty());
  ASSERT_EQ("hello", candidates.front()->text());
  ASSERT_TRUE(engine->context()->Commit());

  candidates = Query(*engine, "gello");
  ASSERT_FALSE(candidates.empty());
  auto learned = As<Phrase>(Candidate::GetGenuineCandidate(candidates.front()));
  ASSERT_TRUE(learned);
  EXPECT_EQ("user_table", learned->type());
  EXPECT_EQ("hello ", learned->entry().custom_code);

  candidates = Query(*engine, "gell");
  const auto completion = std::find_if(
      candidates.begin(), candidates.end(),
      [](const auto& candidate) { return candidate->text() == "hello"; });
  ASSERT_NE(candidates.end(), completion);
  const auto predicted =
      As<Phrase>(Candidate::GetGenuineCandidate(*completion));
  ASSERT_TRUE(predicted);
  EXPECT_EQ("hello ", predicted->entry().custom_code);
  EXPECT_EQ("english_completion", (*completion)->type());

  config = ReadConfig();
  ConfigureEnglish(*config);
  ASSERT_TRUE(
      config->SetString("translator/user_dict", "composition_english_learn"));
  ASSERT_TRUE(config->SetString("translator/user_dict_mode", "auto"));
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  EXPECT_FALSE(Contains(Query(*engine, "gello"), "hello"));
  candidates = Query(*engine, "hello");
  ASSERT_FALSE(candidates.empty());
  learned = As<Phrase>(Candidate::GetGenuineCandidate(candidates.front()));
  ASSERT_TRUE(learned);
  EXPECT_EQ("user_table", learned->type());
  EXPECT_EQ("hello ", learned->entry().custom_code);
}

TEST_F(RimeEnglishCompositionTest, MarkedEnglishWordKeepsChineseHomophones) {
  std::ofstream("composition_han.dict.yaml", std::ios::app)
      << "好\thk\t100\n号\thk\t90\n秋\tqq\t20\n";
  std::ofstream("composition_latin.dict.yaml", std::ios::app)
      << "QQ\tqq\t1\nHK\thk\t20\n";
  for (const bool letter_codes : {false, true}) {
    SCOPED_TRACE(letter_codes);
    if (letter_codes) {
      ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
    } else {
      ASSERT_TRUE(DictCompiler::CompileDictionaries(
          path{"composition_mixed_test.schema.yaml"}));
    }
    auto config = ReadConfig();
    ASSERT_TRUE(
        config->SetString("translator/mixed_english/prism", "$mixed_letters"));
    the<Engine> engine(Engine::Create());
    engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
    auto candidates = Query(*engine, "qq/hk");
    EXPECT_FALSE(Contains(candidates, "QQ号"));

    engine->context()->set_option("english", true);
    candidates = Query(*engine, "qq/");
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ("QQ", candidates.front()->text());

    candidates = Query(*engine, "qq/hk");
    ASSERT_GE(candidates.size(), 2);
    EXPECT_EQ("QQ好", candidates[0]->text());
    EXPECT_EQ("QQ号", candidates[1]->text());
    EXPECT_EQ(5, candidates[1]->end());
    EXPECT_EQ("qq/ hk", candidates[1]->preedit());
    EXPECT_FALSE(Contains(candidates, "QQ HK"));
    string committed;
    auto connection =
        engine->sink().connect([&](const string& text) { committed = text; });
    ASSERT_TRUE(engine->context()->Highlight(1));
    ASSERT_TRUE(engine->context()->Commit());
    EXPECT_EQ("QQ号", committed);
    connection.disconnect();
    EXPECT_TRUE(Contains(Query(*engine, "woqq/hk"), "我QQ号"));
    EXPECT_FALSE(Contains(Query(*engine, "qqhk"), "QQ号"));
    EXPECT_FALSE(Contains(Query(*engine, "qq//hk"), "QQ号"));

    config = ReadConfig();
    engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
    engine->context()->set_option("english", true);
    EXPECT_FALSE(Contains(Query(*engine, "qq/hk"), "QQ号"));
  }
}

TEST_F(RimeEnglishCompositionTest, KeepsChineseBeforeUnseparatedShortWords) {
  std::ofstream("composition_han.dict.yaml", std::ios::app)
      << "可以\tke yi\t4000\n";
  std::ofstream("composition_latin.dict.yaml", std::ios::app)
      << "key\tkey\t10000\nid\tid\t1000\nai\tai\t1000\n";
  ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
  auto config = ReadConfig();
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);

  auto candidates = Query(*engine, "keyidai");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("可以", candidates[0]->text());
  EXPECT_EQ("key id ai", candidates[1]->text());
  EXPECT_EQ(4, candidates[0]->end());

  candidates = Query(*engine, "key'id'ai");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("key id ai", candidates.front()->text());
}

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST_F(RimeEnglishCompositionTest, UsesModelForUnfinishedTailBesideAuxiliary) {
  class Model : public ExactCollocationGrammar {
   public:
    double Query(const string& context, const string& word, bool) override {
      return LookupExactCollocation(context, word).value_or(-6.);
    }
    bool HasExactCollocationModel() const override { return true; }
    std::optional<double> LookupExactCollocation(
        const string& context,
        const string& word) const override {
      if ((context == "可以" && word == "打出") ||
          (context == "可以打" && word == "出") ||
          (context == "可以" && word == "大厂")) {
        return 8.;
      }
      return std::nullopt;
    }
  };
  class Component : public Grammar::Component {
   public:
    Grammar* Create(Config*) override { return new Model; }
    Grammar* CreateContextual(Config*) override { return nullptr; }
  };

  std::ofstream("composition_han.dict.yaml", std::ios::app)
      << R"YAML(以	yi	1000
义	yi	50000
哎	ai	1000
打	da	1000
达	da	1000
大	da	1000
出	iu	3000
成	ig	3000
厂	ih	3000
可以	ke yi	4000
可以打	ke yi da	3000
可以达成	ke yi da ig	5000
打出	da iu	3000
大厂	da ih	30000
)YAML";
  std::ofstream("composition_latin.dict.yaml", std::ios::app)
      << "key\tkey\t10000\nid\tid\t1000\nai\tai\t1000\n";
  std::ofstream("composition_aux.yaml") << "义\td\n";
  ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
  ASSERT_TRUE(DictCompiler::CompileAuxiliary(
      path{"composition_mixed_test.schema.yaml"}));
  auto read_config = [&](const char* aux_mode) {
    auto config = ReadConfig();
    EXPECT_TRUE(config->SetString("translator/aux", "composition_aux"));
    EXPECT_TRUE(config->SetString("translator/direct_aux_mode", aux_mode));
    EXPECT_TRUE(config->SetBool("translator/enable_completion", true));
    EXPECT_TRUE(config->SetInt("translator/max_sentences", 2));
    return config;
  };
  void (*restore)() = nullptr;
  if (Grammar::Require("grammar")) {
    const auto* module = RimeFindModule("grammar");
    if (!module || !module->initialize)
      GTEST_SKIP() << "Cannot restore the registered grammar component";
    restore = module->initialize;
  }
  Registry::instance().Register("grammar", new Component);
  the<Engine> with_aux(Engine::Create());
  the<Engine> without_aux(Engine::Create());
  with_aux->ApplySchema(
      new Schema("composition_mixed_test", read_config("char").release()));
  without_aux->ApplySchema(
      new Schema("composition_mixed_test", read_config("off").release()));
  if (restore)
    restore();
  else
    Registry::instance().Unregister("grammar");

  const auto auxiliary = Query(*with_aux, "yid");
  ASSERT_FALSE(auxiliary.empty());
  EXPECT_EQ("义", auxiliary.front()->text());
  EXPECT_EQ(3, auxiliary.front()->end());
  for (auto* engine : {with_aux.get(), without_aux.get()}) {
    SCOPED_TRACE(engine == with_aux.get());
    for (const bool english : {false, true}) {
      SCOPED_TRACE(english);
      engine->context()->set_option("english", english);
      for (const auto& [code, text] : {std::pair{"keyida", "可以打"},
                                       {"keyidai", "可以打出"},
                                       {"keyidaiu", "可以打出"}}) {
        SCOPED_TRACE(code);
        auto candidates = Query(*engine, code);
        ASSERT_FALSE(candidates.empty());
        EXPECT_EQ(text, candidates.front()->text());
        EXPECT_EQ(std::char_traits<char>::length(code),
                  candidates.front()->end());
      }
    }
  }
}
#endif

TEST_F(RimeEnglishCompositionTest, LetterCodesKeepWholeWordsInMixedPreedit) {
  ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
  auto config = ReadConfig();
  ASSERT_TRUE(
      config->SetBool("translator/mixed_english/enable_completion", true));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);

  auto candidates = Query(*engine, "woyonghello");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用hello", candidates.front()->text());
  EXPECT_EQ("wo yong hello", candidates.front()->preedit());

  EXPECT_FALSE(Contains(Query(*engine, "woyonghowareyo"), "我用how are you"));
  candidates = Query(*engine, "woyongilikegame");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用I like games", candidates.front()->text());
  EXPECT_EQ("wo yong i like game", candidates.front()->preedit());
}

TEST_F(RimeEnglishCompositionTest,
       ReplacesLooseCharactersAcrossLanguageBoundary) {
  std::ofstream("composition_aux.yaml") << "蝎\ti\n";
  ASSERT_TRUE(DictCompiler::CompileAuxiliary(
      path{"composition_mixed_test.schema.yaml"}));
  auto config = ReadConfig();
  ASSERT_TRUE(config->SetString("translator/prism", "$double"));
  ASSERT_TRUE(config->SetString("translator/aux", "composition_aux"));
  ASSERT_TRUE(config->SetString("translator/direct_aux_mode", "char"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));

  auto candidates = Query(*engine, "linuxxits");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("狸奴蝎同", candidates.front()->text());

  engine->context()->set_option("english", true);
  candidates = Query(*engine, "linuxxits");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("Linux系统", candidates.front()->text());
  EXPECT_EQ("linux xi ts", candidates.front()->preedit());
  EXPECT_FALSE(Contains(candidates, "狸奴蝎同"));
  EXPECT_TRUE(Contains(candidates, "狸奴"));
}

TEST_F(RimeEnglishCompositionTest, EnglishPhraseAndWholeWordBothRemain) {
  auto config = ReadConfig();
  ASSERT_NO_FATAL_FAILURE(ConfigureEnglish(*config));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto candidates = Query(*engine, "iam");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("I am", candidates.front()->text());
  EXPECT_EQ("english_sentence", candidates.front()->type());
  EXPECT_TRUE(Contains(candidates, "IAM"));
  candidates = Query(*engine, "IAM");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("IAM", candidates.front()->text());
  EXPECT_EQ("english", candidates.front()->type());
  candidates = Query(*engine, "i'am");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("I am", candidates.front()->text());
  EXPECT_EQ(4, candidates.front()->end());
}

TEST_F(RimeEnglishCompositionTest, FullEnglishWordsCompeteByWeight) {
  auto config = ReadConfig();
  ASSERT_TRUE(
      config->SetBool("translator/mixed_english/enable_completion", true));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);
  auto candidates = Query(*engine, "evo");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("EVO", candidates[0]->text());
  EXPECT_EQ("english", candidates[0]->type());
  EXPECT_TRUE(As<Phrase>(Candidate::GetGenuineCandidate(candidates[0])));
  EXPECT_EQ("喔", candidates[1]->text());

  candidates = Query(*engine, "wan");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("完", candidates[0]->text());
  EXPECT_EQ("WAN", candidates[1]->text());

  candidates = Query(*engine, "ev");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("饿", candidates[0]->text());
  EXPECT_FALSE(Contains(candidates, "EVO"));

  candidates = Query(*engine, "linu");
  const auto completion = std::find_if(
      candidates.begin(), candidates.end(),
      [](const auto& candidate) { return candidate->text() == "Linux"; });
  ASSERT_NE(candidates.end(), completion);
  EXPECT_EQ("english_completion", (*completion)->type());

  candidates = Query(*engine, "hello");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("hello", candidates.front()->text());
  EXPECT_FALSE(Contains(candidates, "hell哦"));
  EXPECT_FALSE(Contains(Query(*engine, "woyongw"), "我拥gw"));
}

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST_F(RimeEnglishCompositionTest, ManualOrderSpansAttachedEnglishOnly) {
  using user_rank::EditAction;
  auto config = ReadConfig();
  ConfigureWordSources(config.get());
  ASSERT_TRUE(config->SetDouble("latin/first_chinese_word_margin", 0.34));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  context->set_option("english", true);
  auto order = [&]() {
    auto list = Query(*engine, "way");
    vector<string> result;
    for (const auto& item : list)
      if (item->end() == 3)
        result.push_back(item->text());
    return result;
  };
  const vector<string> normal{"蛙泳", "way", "瓦窑"};
  ASSERT_EQ(normal, order());
  auto can = [&](size_t index, EditAction action) {
    return user_rank::CanEdit(engine.get(), context, index, action);
  };
  auto edit = [&](size_t index, EditAction action) {
    return user_rank::ApplyEditAction(engine.get(), context, action, index);
  };
  auto read = [&](size_t index, const string& expected_code,
                  UserDbState* state) {
    auto word = user_rank::EditableWord(
        context->composition().back().GetCandidateAt(index));
    if (!word)
      return false;
    auto source = Memory::FindManualSource(engine.get(), word->language());
    if (!source)
      return false;
    string code;
    if (!source->user_dict()->GetEntryCode(word->entry(), &code))
      return false;
    EXPECT_EQ(expected_code, code);
    return source->user_dict()->GetUserState(word->entry(), state);
  };
  EXPECT_FALSE(can(0, EditAction::kMoveUp));
  EXPECT_TRUE(can(1, EditAction::kMoveUp));
  EXPECT_FALSE(can(1, EditAction::kResetManual));
  EXPECT_FALSE(can(2, EditAction::kMoveDown));
  EXPECT_EQ(0u, context->composition().back().selected_index);
  UserDbState state;
  EXPECT_FALSE(read(1, "way ", &state));
  ASSERT_TRUE(edit(1, EditAction::kMoveUp));
  EXPECT_EQ((vector<string>{"way", "蛙泳", "瓦窑"}), order());
  ASSERT_TRUE(read(0, "way ", &state));
  EXPECT_EQ(1, state.position);
  EXPECT_EQ(0, state.commits);
  EXPECT_FALSE(read(1, "wa yong ", &state));
  ASSERT_TRUE(edit(0, EditAction::kMoveDown));
  EXPECT_EQ(normal, order());
  ASSERT_TRUE(edit(1, EditAction::kMoveDown));
  EXPECT_EQ((vector<string>{"蛙泳", "瓦窑", "way"}), order());
  ASSERT_TRUE(read(2, "way ", &state));
  EXPECT_EQ(3, state.position);
  // Move the Chinese word down onto an already pinned English word.
  ASSERT_TRUE(edit(1, EditAction::kMoveDown));
  ASSERT_EQ(normal, order());
  ASSERT_TRUE(read(1, "way ", &state));
  EXPECT_EQ(2, state.position);
  ASSERT_TRUE(read(2, "wa yao ", &state));
  EXPECT_EQ(3, state.position);
  ASSERT_TRUE(edit(1, EditAction::kMoveDown));
  ASSERT_EQ((vector<string>{"蛙泳", "瓦窑", "way"}), order());
  ASSERT_TRUE(read(1, "wa yao ", &state));
  EXPECT_EQ(2, state.position);
  ASSERT_TRUE(edit(1, EditAction::kResetManual));
  ASSERT_TRUE(edit(2, EditAction::kResetManual));
  ASSERT_EQ(normal, order());
  ASSERT_TRUE(edit(2, EditAction::kMoveUp));
  EXPECT_EQ((vector<string>{"蛙泳", "瓦窑", "way"}), order());
  ASSERT_TRUE(read(1, "wa yao ", &state));
  EXPECT_EQ(2, state.position);
  ASSERT_TRUE(edit(1, EditAction::kMoveUp));
  EXPECT_EQ((vector<string>{"瓦窑", "蛙泳", "way"}), order());
  context->set_option("english", false);
  auto full = Query(*engine, "wayao");
  ASSERT_FALSE(full.empty());
  EXPECT_EQ("瓦窑", full.front()->text());
  ASSERT_TRUE(user_rank::EditableWord(full.front()));
  EXPECT_EQ(1, user_rank::EditableWord(full.front())->entry().manual_position);
  context->set_option("english", true);
  for (const string input : {"qqhkma", "woyonglinux"}) {
    auto list = Query(*engine, input);
    ASSERT_FALSE(list.empty());
    EXPECT_FALSE(can(0, EditAction::kMoveDown)) << input;
    EXPECT_FALSE(can(0, EditAction::kResetAuto)) << input;
    EXPECT_FALSE(edit(0, EditAction::kMoveDown)) << input;
  }
}

TEST_F(RimeEnglishCompositionTest, EnglishPinIsUsedInsideAMixedSentence) {
  using user_rank::EditAction;
  std::ofstream("composition_latin.dict.yaml", std::ios::app)
      << "HELLO\thello\t1\n";
  auto config = ReadConfig();
  ConfigureWordSources(config.get());
  ASSERT_TRUE(config->SetInt("translator/max_homophones", 1));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  context->set_option("english", true);
  auto first = [&](const string& input) {
    auto list = Query(*engine, input);
    return list.empty() ? string{} : list.front()->text();
  };
  ASSERT_EQ("我用hello", first("woyonghello"));
  auto words = Query(*engine, "hello");
  ASSERT_GE(words.size(), 2);
  ASSERT_EQ("hello", words[0]->text());
  ASSERT_EQ("HELLO", words[1]->text());
  ASSERT_TRUE(user_rank::ApplyEditAction(engine.get(), context,
                                         EditAction::kMoveUp, 1));
  EXPECT_EQ("HELLO", first("hello"));
  EXPECT_EQ("我用HELLO", first("woyonghello"));
  ASSERT_EQ("HELLO", first("hello"));
  ASSERT_TRUE(user_rank::ApplyEditAction(engine.get(), context,
                                         EditAction::kResetManual, 0));
  EXPECT_EQ("我用hello", first("woyonghello"));
}
#endif

TEST_F(RimeEnglishCompositionTest,
       FirstChineseWordMarginKeepsOtherEnglishRanks) {
  std::ofstream("composition_han.dict.yaml", std::ios::app)
      << "我们\two men\t1000\n";
  std::ofstream("composition_latin.dict.yaml", std::ios::app)
      << "women\twomen\t30000\n";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(
      path{"composition_mixed_test.schema.yaml"}));
  auto config = ReadConfig();
  ASSERT_TRUE(config->SetDouble(
      "translator/mixed_english/first_chinese_word_margin", 0.34));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);

  auto candidates = Query(*engine, "way");
  ASSERT_GE(candidates.size(), 3);
  EXPECT_EQ("蛙泳", candidates[0]->text());
  EXPECT_EQ("way", candidates[1]->text());
  EXPECT_EQ("瓦窑", candidates[2]->text());
  EXPECT_FALSE(Contains(candidates, "ways"));
  engine->context()->set_option("english", false);
  const auto chinese_only = Query(*engine, "way");
  vector<string> chinese;
  for (const auto& candidate : candidates) {
    if (candidate->type() != "english")
      chinese.push_back(candidate->text());
  }
  vector<string> expected;
  for (const auto& candidate : chinese_only)
    expected.push_back(candidate->text());
  EXPECT_EQ(expected, chinese);
  engine->context()->set_option("english", true);

  candidates = Query(*engine, "ways");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("蛙泳", candidates[0]->text());
  EXPECT_EQ("ways", candidates[1]->text());

  // A complete Chinese word keeps its margin. An abbreviation (linu + x
  // for linu + xun) must earn its rank against the complete English word.
  candidates = Query(*engine, "women");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("我们", candidates[0]->text());
  EXPECT_EQ("women", candidates[1]->text());
  candidates = Query(*engine, "linux");
  ASSERT_GE(candidates.size(), 2);
  EXPECT_EQ("Linux", candidates[0]->text());
  EXPECT_EQ("嶙峋", candidates[1]->text());

  candidates = Query(*engine, "hello");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("hello", candidates.front()->text());
  EXPECT_FALSE(Contains(candidates, "贺咯"));
  EXPECT_TRUE(Contains(candidates, "贺"));

  candidates = Query(*engine, "woyonglinux");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用Linux", candidates.front()->text());
}

TEST_F(RimeEnglishCompositionTest,
       UsesTheFullEnglishRunAcrossAmbiguousChineseBoundaries) {
  auto config = ReadConfig();
  ASSERT_TRUE(
      config->SetBool("translator/mixed_english/enable_completion", true));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  engine->context()->set_option("english", true);

  auto candidates = Query(*engine, "ilike");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("I like", candidates.front()->text());
  EXPECT_EQ("i like", candidates.front()->preedit());
  EXPECT_FALSE(Contains(candidates, "I Li可"));

  candidates = Query(*engine, "howareyou");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("how are you", candidates.front()->text());

  candidates = Query(*engine, "howareyo");
  EXPECT_FALSE(Contains(candidates, "how are you"));

  candidates = Query(*engine, "woyonghowareyo");
  EXPECT_FALSE(Contains(candidates, "我用how are you"));

  candidates = Query(*engine, "woyongilikegame");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用I like games", candidates.front()->text());
  EXPECT_EQ("wo yong i like game", candidates.front()->preedit());

  candidates = Query(*engine, "woyonglinux");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("wo yong linux", candidates.front()->preedit());
  EXPECT_FALSE(Contains(candidates, "我用嶙峋"));

  engine->context()->set_option("english", false);
  candidates = Query(*engine, "woyonghowareyo");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用或哇热哟", candidates.front()->text());
  EXPECT_TRUE(Contains(Query(*engine, "woyonglinux"), "我用嶙峋"));
}

TEST_F(RimeEnglishCompositionTest,
       LearnsEnglishWordsFromSelectedMixedSentence) {
  auto config = ReadConfig();
  ASSERT_TRUE(
      config->SetString("translator/user_dict", "composition_chinese_learn"));
  ASSERT_TRUE(config->SetString("translator/user_dict_mode", "auto"));
  ASSERT_TRUE(config->SetString("translator/mixed_english/user_dict",
                                "composition_english_learn"));
  ASSERT_TRUE(
      config->SetString("translator/mixed_english/user_dict_mode", "auto"));
  ASSERT_TRUE(
      config->SetBool("translator/mixed_english/enable_completion", true));
  ASSERT_TRUE(config->SetString("translator/mixed_english/trigger", "\\"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  context->set_option("english", true);
  auto candidates = Query(*engine, "woyonglinuxkaifa");
  ASSERT_FALSE(candidates.empty());
  ASSERT_EQ("我用Linux开发", candidates.front()->text());
  context->Commit();

  candidates = Query(*engine, "woyong");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用", candidates.front()->text());
  EXPECT_EQ("user_phrase_auto", candidates.front()->type());

  candidates = Query(*engine, "linux");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("Linux", candidates.front()->text());
  auto learned = As<Phrase>(Candidate::GetGenuineCandidate(candidates.front()));
  ASSERT_TRUE(learned);
  EXPECT_EQ("linux ", learned->entry().custom_code);
  EXPECT_EQ("user_table", learned->type());

  candidates = Query(*engine, "woyongilikegame");
  ASSERT_FALSE(candidates.empty());
  ASSERT_EQ("我用I like games", candidates.front()->text());
  ASSERT_TRUE(context->Commit());

  candidates = Query(*engine, "games");
  ASSERT_FALSE(candidates.empty());
  learned = As<Phrase>(Candidate::GetGenuineCandidate(candidates.front()));
  ASSERT_TRUE(learned);
  EXPECT_EQ("games ", learned->entry().custom_code);
  EXPECT_EQ("user_table", learned->type());

  candidates = Query(*engine, "Qzrynthar\\\\");
  ASSERT_FALSE(candidates.empty());
  ASSERT_EQ("english_literal", candidates.front()->type());
  ASSERT_TRUE(context->Commit());
  candidates = Query(*engine, "woyongilikeqzryntha");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用I like Qzrynthar", candidates.front()->text());
  EXPECT_EQ("wo yong i like qzryntha", candidates.front()->preedit());

  context->set_option("private_mode", true);
  candidates = Query(*engine, "woyonghowareyou");
  ASSERT_FALSE(candidates.empty());
  ASSERT_EQ("我用how are you", candidates.front()->text());
  context->Commit();
  context->set_option("private_mode", false);
  candidates = Query(*engine, "how");
  ASSERT_FALSE(candidates.empty());
  const auto before =
      As<Phrase>(Candidate::GetGenuineCandidate(candidates.front()));
  ASSERT_TRUE(before);
  EXPECT_EQ("table", before->type());

  context->Commit();
  candidates = Query(*engine, "how");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("user_table",
            Candidate::GetGenuineCandidate(candidates.front())->type());
  ASSERT_TRUE(context->DeleteCandidate(0));
  candidates = Query(*engine, "how");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("table",
            Candidate::GetGenuineCandidate(candidates.front())->type());
}

TEST_F(RimeEnglishCompositionTest, ExplicitEnglishWordIsReusedInMixedInput) {
  auto config = ReadConfig();
  ASSERT_TRUE(config->SetInt("translator/max_word_length", 7));
  ASSERT_TRUE(config->SetString("translator/mixed_english/user_dict",
                                "composition_english_learn"));
  ASSERT_TRUE(
      config->SetString("translator/mixed_english/user_dict_mode", "manual"));
  ASSERT_TRUE(config->SetString("translator/mixed_english/trigger", "\\"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  context->set_option("english", true);
  auto candidates = Query(*engine, "Neologism\\\\");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("Neologism", candidates.front()->text());
  EXPECT_EQ("english_literal", candidates.front()->type());
  context->Commit();
  candidates = Query(*engine, "neologism");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("Neologism", candidates.front()->text());
  candidates = Query(*engine, "woyongneologism");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("我用Neologism", candidates.front()->text());
}

TEST_F(RimeEnglishCompositionTest, EnglishSpacingUsesTheCommittedContext) {
  auto config = ReadConfig();
  ASSERT_NO_FATAL_FAILURE(ConfigureEnglish(*config));
  ASSERT_TRUE(config->SetString("translator/english_spacing", "smart"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  const auto candidates = Query(*engine, "linux");
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ("Linux", candidates.front()->text());
  engine->context()->Commit();
  auto next = Query(*engine, "am");
  ASSERT_FALSE(next.empty());
  EXPECT_EQ(" am", next.front()->text());
  engine->context()->Clear();
  engine->ProcessKey(KeyEvent(XK_space, 0));
  next = Query(*engine, "am");
  ASSERT_FALSE(next.empty());
  EXPECT_EQ("am", next.front()->text());
}

TEST_F(RimeEnglishCompositionTest, SmartSpacingRecognizesEditorTokens) {
  auto config = ReadConfig();
  ASSERT_NO_FATAL_FAILURE(ConfigureEnglish(*config));
  ASSERT_TRUE(config->SetString("translator/english_spacing", "smart"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  context->SetEditorContext(Context::EditorContext{1, "", "", false});
  ASSERT_FALSE(Query(*engine, "linux").empty());
  ASSERT_TRUE(context->Commit());
  auto check = [&](string before, string after, bool selected,
                   const char* expected) {
    SCOPED_TRACE(before + "|" + after);
    context->SetEditorContext(
        Context::EditorContext{1, before, after, selected});
    const auto candidates = Query(*engine, "am");
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(expected, candidates.front()->text());
  };
  for (const auto& text :
       {"Linux.", "Linux，", "Linux/", "Linux\\", "https://example.org/Linux",
        "www.Linux", "mail@Linux", "/usr/Linux", "C:\\Users\\Linux",
        "\\\\server\\Linux", "git+ssh://host/repo?ref=Linux", "#Linux",
        "foo_Linux", "user-Linux"}) {
    check(text, "", false, "am");
  }
  check("Linux", ".org", false, "am");
  check("Linux", "@example.org", false, "am");
  check("Linux", "User@example.org", false, "am");
  check("Linux", "/bin", false, "am");
  check("Linux", "", true, "am");
  check("Linux", ".", false, " am");
  check("Linux", ". Next", false, " am");
  check("Linux", ", next", false, " am");
  check("visit https://example.org/ Linux", "", false, " am");
  check("C:\\path\nLinux", "", false, " am");
  check("https://example.org，Linux", "", false, " am");
  check("我用Linux", "", false, " am");
}

TEST_F(RimeEnglishCompositionTest, SmartSpacingKeepsPathAcrossCommits) {
  auto config = ReadConfig();
  ASSERT_TRUE(
      config->SetString("translator/mixed_english/english_spacing", "smart"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  context->set_option("english", true);
  auto commit = [&](const char* input, const char* expected) {
    const auto candidates = Query(*engine, input);
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(expected, candidates.front()->text());
    ASSERT_TRUE(context->Commit());
  };
  // Only the initial snapshot is available while the editor refreshes.
  context->SetEditorContext(Context::EditorContext{1, "/usr/", "", false});
  commit("linux", "Linux");
  commit("hello", "hello");
  commit("help", "help");
  context->SetEditorContext(Context::EditorContext{1, "lohelp", "", false});
  commit("howareyou", "howareyou");
  // A changed editor must discard path state even without an intervening
  // space or a new snapshot of the surrounding text.
  context->SetEditorContext(Context::EditorContext{2, {}, {}, false});
  commit("linux", "Linux");
  commit("hello", " hello");
  context->SetEditorContext(
      Context::EditorContext{2, "/usr/Linuxhellohelp ", "", false});
  commit("linux", "Linux");
  commit("hello", " hello");
  // Frontends without surrounding text can still send the separator to Rime.
  context->SetEditorContext(std::nullopt);
  engine->CommitText("\\");
  commit("linux", "Linux");
  commit("hello", "hello");
  engine->CommitText(" ");
  commit("linux", "Linux");
  commit("hello", " hello");
  engine->CommitText("@");
  commit("linux", "Linux");
  engine->ProcessKey(KeyEvent(XK_Return, 0));
  commit("linux", "Linux");
  commit("hello", " hello");
}

TEST_F(RimeEnglishCompositionTest, SmartSpacingUsesOnePolicyForEnglishPhrases) {
  ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
  for (bool standalone : {true, false}) {
    SCOPED_TRACE(standalone);
    auto config = ReadConfig();
    if (standalone) {
      ASSERT_NO_FATAL_FAILURE(ConfigureEnglish(*config));
    }
    ASSERT_TRUE(config->SetString(
        standalone ? "translator/english_spacing"
                   : "translator/mixed_english/english_spacing",
        "smart"));
    the<Engine> engine(Engine::Create());
    engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
    auto* context = engine->context();
    context->set_option("english", true);
    for (const auto& [code, phrase] : vector<pair<string, string>>{
             {"howareyou", "how are you"}, {"ilike", "I like"}}) {
      SCOPED_TRACE(code);
      context->SetEditorContext(Context::EditorContext{1, "/usr/", "", false});
      auto candidates = Query(*engine, code);
      ASSERT_FALSE(candidates.empty());
      EXPECT_EQ(code, candidates.front()->text());
      EXPECT_EQ("english_raw", candidates.front()->type());
      EXPECT_EQ(code, candidates.front()->preedit());
      EXPECT_TRUE(Contains(candidates, phrase));
      ASSERT_TRUE(context->Commit());
      context->SetEditorContext(
          Context::EditorContext{1, "/usr/" + code + " ", "", false});
      ASSERT_FALSE(Query(*engine, "linux").empty());
      ASSERT_TRUE(context->Commit());
      candidates = Query(*engine, code);
      ASSERT_FALSE(candidates.empty());
      EXPECT_EQ(" " + phrase, candidates.front()->text());
      EXPECT_FALSE(Contains(candidates, code));
    }
    context->SetEditorContext(Context::EditorContext{1, "", ".org", false});
    auto candidates = Query(*engine, "howareyou");
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ("howareyou", candidates.front()->text());
    if (!standalone) {
      candidates = Query(*engine, "woyonglinux");
      ASSERT_FALSE(candidates.empty());
      EXPECT_EQ("我用Linux", candidates.front()->text());
    }
    for (const auto* before : {"hello?", "say:", "你好，", "hello! "}) {
      SCOPED_TRACE(before);
      context->SetEditorContext(Context::EditorContext{1, before, "", false});
      candidates = Query(*engine, "ilike");
      ASSERT_FALSE(candidates.empty());
      EXPECT_EQ("I like", candidates.front()->text());
    }
  }
}

TEST_F(RimeEnglishCompositionTest, SmartSpacingLearnsOnlySelectedWords) {
  ASSERT_NO_FATAL_FAILURE(CompileLetterCodes());
  auto config = ReadConfig();
  ASSERT_NO_FATAL_FAILURE(ConfigureEnglish(*config));
  ASSERT_TRUE(config->SetString("translator/english_spacing", "smart"));
  ASSERT_TRUE(
      config->SetString("translator/user_dict", "composition_english_learn"));
  ASSERT_TRUE(config->SetString("translator/user_dict_mode", "auto"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  context->SetEditorContext(Context::EditorContext{1, "C:\\dir\\", "", false});
  auto candidates = Query(*engine, "ilike");
  ASSERT_FALSE(candidates.empty());
  ASSERT_EQ("ilike", candidates.front()->text());
  ASSERT_TRUE(context->Commit());

  context->SetEditorContext(Context::EditorContext{2, "", "", false});
  ASSERT_FALSE(Query(*engine, "linux").empty());
  ASSERT_TRUE(context->Commit());
  for (const auto* type : {"table", "user_table"}) {
    candidates = Query(*engine, "ilike");
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(" I like", candidates.front()->text());
    const auto genuine = Candidate::GetGenuineCandidate(candidates.front());
    ASSERT_TRUE(genuine);
    EXPECT_EQ(type, genuine->type());
    EXPECT_EQ("I like", genuine->text());
    if (genuine->type() == "user_table") {
      const auto learned = As<Phrase>(genuine);
      ASSERT_TRUE(learned);
      EXPECT_EQ("ilike ", learned->entry().custom_code);
    }
    ASSERT_TRUE(context->Commit());
  }
}

TEST_F(RimeEnglishCompositionTest, SmartSpacingRechecksCaretAfterFocusChanges) {
  auto config = ReadConfig();
  ASSERT_NO_FATAL_FAILURE(ConfigureEnglish(*config));
  ASSERT_TRUE(config->SetString("translator/english_spacing", "smart"));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  const auto check = [&](uint64_t id, string before, string after,
                         bool selected, const char* expected) {
    SCOPED_TRACE(before + "|" + after);
    context->SetEditorContext(
        Context::EditorContext{id, before, after, selected});
    const auto candidates = Query(*engine, "hello");
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(expected, candidates.front()->text());
  };
  check(1, "I am", "", false, " hello");
  ASSERT_TRUE(context->Commit());
  check(1, "I am hello", "there", false, "hello");
  check(2, "/usr/local/", "", false, "hello");
  ASSERT_TRUE(context->Commit());
  check(1, "I am hello", ".", false, " hello");
  check(3, "我用Linux", "", false, " hello");
  check(4, "Linux", "Kernel", false, "hello");
  check(5, "Linux", ".org", false, "hello");
  check(6, "mail@Linux", "", false, "hello");
  check(7, "C:\\Linux", "", false, "hello");
  check(8, "Linux ", "", false, "hello");
  check(9, "Linux，", "", false, "hello");
  check(10, "Linux", "", true, "hello");
  check(11, "", "Linux", false, "hello");
  check(12, "www", "", false, "hello");
  context->SetEditorContext(std::nullopt);
  check(1, "Linux", "", false, " hello");
}

TEST_F(RimeEnglishCompositionTest,
       EnglishSpacingChecksTheEditorInsertionPoint) {
  auto config = ReadConfig();
  ASSERT_NO_FATAL_FAILURE(ConfigureEnglish(*config));
  ASSERT_TRUE(config->SetString("translator/english_spacing", "smart"));
  struct ScopedSession {
    RimeApi* api = rime_get_api();
    RimeSessionId id = api->create_session();
    ~ScopedSession() { api->destroy_session(id); }
  } session;
  ASSERT_NE(0u, session.id);
  auto* engine = Service::instance().GetSession(session.id)->engine();
  engine->ApplySchema(new Schema("composition_mixed_test", config.release()));
  auto* context = engine->context();
  RIME_STRUCT(RimeEditorContext, editor);
  editor.id = 1;
  editor.text_before = {"", 0};
  editor.text_after = {"", 0};
  editor.selection = RIME_EDITOR_SELECTION_CARET;
  ASSERT_TRUE(session.api->set_editor_context(session.id, &editor));
  ASSERT_FALSE(Query(*engine, "linux").empty());
  ASSERT_TRUE(context->Commit());
  ASSERT_TRUE(context->editor_context());
  EXPECT_FALSE(context->editor_context()->text_before);

  const auto check_spacing = [&](const char* expected) {
    const auto candidates = Query(*engine, "am");
    ASSERT_FALSE(candidates.empty());
    EXPECT_EQ(expected, candidates.front()->text());
  };
  check_spacing(" am");
  editor.text_before = {"nux", 3};
  ASSERT_TRUE(session.api->set_editor_context(session.id, &editor));
  check_spacing(" am");
  editor.text_before = {"\xff", 1};
  EXPECT_FALSE(session.api->set_editor_context(session.id, &editor));
  check_spacing(" am");
  editor.text_before = {"Linux ", 6};
  ASSERT_TRUE(session.api->set_editor_context(session.id, &editor));
  check_spacing("am");
  editor.text_before = {"", 0};
  editor.text_after = {"Linux", 5};
  editor.selection = RIME_EDITOR_SELECTION_RANGE;
  ASSERT_TRUE(session.api->set_editor_context(session.id, &editor));
  check_spacing("am");
  editor.id = 2;
  editor.text_before = {};
  editor.text_after = {};
  editor.selection = RIME_EDITOR_SELECTION_UNKNOWN;
  ASSERT_TRUE(session.api->set_editor_context(session.id, &editor));
  check_spacing("am");
  EXPECT_EQ("Linux", context->commit_history().latest_text());

  ASSERT_TRUE(context->Commit());
  ASSERT_TRUE(session.api->set_editor_context(session.id, nullptr));
  check_spacing("am");
}
