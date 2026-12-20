// Copyright RIME Developers
// Distributed under the BSD License
//
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <boost/scope_exit.hpp>
#include <gtest/gtest.h>
#include <rime_api.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/dict/db.h>
#include <rime/dict/dict_compiler.h>
#include <rime/dict/dict_settings.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/prism.h>
#include <rime/dict/schema_resource_validation.h>
#include <rime/dict/table.h>
#include <rime/dict/reverse_lookup_dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/engine.h>
#include <rime/gear/grammar.h>
#include <rime/gear/script_translator.h>
#include <rime/gear/table_translator.h>
#include <rime/gear/unity_table_encoder.h>
#include <rime/key_event.h>
#include <rime/language.h>
#include <rime/menu.h>
#include <rime/processor.h>
#include <rime/segmentation.h>
#include <rime/lever/deployment_tasks.h>
#include <rime/service.h>
#include <rime/schema.h>
#include <rime/ticket.h>

using namespace rime;

class RimeBuildDictionaryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    schema_id_ =
        string("build_dictionary_") +
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    schema_path_ = path{schema_id_ + ".schema.yaml"};
    std::ofstream("build_dict_test.dict.yaml") << R"YAML(---
name: build_dict_test
version: "1.0"
sort: original
use_preset_vocabulary: false
import_tables: [build_dict_source]
encoder:
  rules:
    - length_equal: 2
      formula: AaBa
...
)YAML";
    std::ofstream("build_dict_source.dict.yaml") << R"YAML(---
name: build_dict_source
version: "1.0"
columns: [code, text, weight, stem]
...
ni	拟	1	n
ni	你	100	nr
hao	好	100	h
ni hao	你好	100
)YAML";
    std::ofstream("build_dict_other.dict.yaml") << R"YAML(---
name: build_dict_other
version: "1.0"
...
号	hao	100
)YAML";
  }

  void TearDown() override {
    Service::instance().ReleasePrewarm();
    std::filesystem::remove(schema_path_);
    std::remove((schema_id_ + ".custom.yaml").c_str());
    for (const char* name : {"build_dict_test", "build_dict_other",
                             "build_dict_pack_a", "build_dict_pack_b"}) {
      for (const char* suffix :
           {".dict.yaml", ".table.bin", ".reverse.bin", ".prism.bin",
            ".packs.table.bin", ".packs.reverse.bin", ".pinyin.prism.bin",
            ".zrm.prism.bin", ".dictionary.prism.bin", ".prism.prism.bin",
            ".prisms.prism.bin"}) {
        std::remove((string(name) + suffix).c_str());
      }
    }
    std::remove("build_dict_source.dict.yaml");
    std::remove("build_external.prism.bin");
    std::remove("build_external_full.prism.bin");
    std::remove("build_saved.prism.bin");
    std::remove("zrm.prism.bin");
    std::remove("build_dict_rules.yaml");
    std::remove("build_dict_encoder.userdb.tsv");
    std::filesystem::remove(path{"build_dict_用户.dict.yaml"});
  }

  void WriteSchema(const string& definitions, bool translator = false) {
    std::ofstream file(schema_path_.c_str());
    file << "schema:\n  schema_id: " << schema_id_
         << "\n  name: build dictionary test\n  version: '1.0'\n";
    if (translator) {
      file << R"YAML(engine:
  processors: [speller, selector, express_editor]
  segmentors: [abc_segmentor]
  translators: [script_translator]
translator:
  dictionary: build_dict_test
  user_dict_mode: off
  prisms:
    - {name: pinyin, option: pinyin}
    - {name: zrm, option: zrm}
)YAML";
    }
    file << definitions;
  }

  static string Lookup(Schema& schema, const string& code) {
    the<Dictionary> dict(
        Dictionary::Require("dictionary")->Create({&schema, "translator"}));
    if (!dict || !dict->Load())
      return {};
    DictEntryIterator entries;
    dict->LookupWords(&entries, code, false);
    return entries.exhausted() ? string() : entries.Peek()->text;
  }

  static string Lookup(const string& dictionary,
                       const string& prism,
                       const string& code) {
    Schema schema("build_lookup", new Config);
    schema.config()->SetString("translator/dictionary", dictionary.c_str());
    schema.config()->SetString("translator/prism", prism.c_str());
    return Lookup(schema, code);
  }

  static string Candidates(RimeSessionId session, const char* input) {
    auto* api = rime_get_api();
    api->clear_composition(session);
    for (const char* key = input; *key; ++key)
      api->process_key(session, static_cast<unsigned char>(*key), 0);
    RIME_STRUCT(RimeContext, context);
    string result;
    if (api->get_context(session, &context)) {
      for (int i = 0; i < context.menu.num_candidates; ++i) {
        if (i)
          result += '|';
        result += context.menu.candidates[i].text;
      }
      api->free_context(&context);
    }
    return result;
  }

  the<Engine> OpenEngine() {
    the<Config> config = std::make_unique<Config>();
    EXPECT_TRUE(config->LoadFromFile(schema_path_));
    the<Engine> engine(Engine::Create());
    engine->ApplySchema(new Schema(schema_id_, config.release()));
    return engine;
  }

  static string Query(Translator* translator,
                      const string& input,
                      const string& tag = "abc") {
    Segment segment(0, input.size());
    segment.tags.insert(tag);
    auto translation = translator->Query(input, segment);
    string result;
    while (translation && !translation->exhausted()) {
      if (!result.empty())
        result += '|';
      result += translation->Peek()->text();
      translation->Next();
    }
    return result;
  }

  static constexpr const char* kDefinitions = R"YAML(build:
  $build_dict_test:
    type: dictionary
    prism:
      $pinyin: []
      $zrm:
        - xform/^hao$/hk/
  $build_dict_other:
    type: dictionary
    prism:
      $pinyin: []
      $zrm:
        - xform/^hao$/hx/
)YAML";

  string schema_id_;
  path schema_path_;
};

class RimeSequentialUserPhraseTest : public RimeBuildDictionaryTest {
 protected:
  void SetUp() override {
    RimeBuildDictionaryTest::SetUp();
    user_db_ = schema_id_ + ".userdb";
    std::filesystem::remove_all(path{user_db_});
    WriteSchema(kDefinitions, true);
    SchemaUpdate update(schema_path_);
    ASSERT_TRUE(update.Run(&Service::instance().deployer()));
  }

  void TearDown() override {
    reader_.reset();
    engine_.reset();
    std::filesystem::remove_all(path{user_db_});
    RimeBuildDictionaryTest::TearDown();
  }

  void Start(const string& mode, bool shared_writer = false) {
    reader_.reset();
    engine_.reset(Engine::Create());
    auto config = std::make_unique<Config>();
    ASSERT_TRUE(config->LoadFromFile(schema_path_));
    config->SetString("translator/user_dict", schema_id_);
    config->SetString("translator/user_dict_mode", mode);
    if (shared_writer) {
      std::istringstream engine_settings(R"YAML(translators:
  - {name: script_translator@writer, when: unused}
  - script_translator
)YAML");
      Config settings;
      ASSERT_TRUE(settings.LoadFromStream(engine_settings));
      config->SetItem("engine/translators", settings.GetList("translators"));
      config->SetString("writer/dictionary", "build_dict_other");
      config->SetString("writer/prism", "pinyin");
      config->SetString("writer/user_dict", schema_id_);
      config->SetString("writer/user_dict_mode", "auto");
    }
    engine_->ApplySchema(new Schema(schema_id_, config.release()));
    engine_->context()->set_option("pinyin", true);
    engine_->sink().connect([&](const string& text) { committed_ = text; });
    reader_.reset(UserDictionary::Require("user_dictionary")
                      ->Create(Ticket(engine_->schema(), "translator")));
    if (mode == "off") {
      EXPECT_FALSE(reader_);
    } else {
      ASSERT_TRUE(reader_);
      ASSERT_TRUE(reader_->Load());
    }
  }

  size_t CandidateIndex(const string& word) {
    auto& composition = engine_->context()->composition();
    if (composition.empty() || !composition.back().menu)
      return string::npos;
    auto menu = composition.back().menu;
    const size_t count = menu->Prepare(20);
    for (size_t i = 0; i < count; ++i) {
      if (menu->GetCandidateAt(i)->text() == word)
        return i;
    }
    return string::npos;
  }

  void Select(const string& word) {
    const size_t index = CandidateIndex(word);
    ASSERT_NE(string::npos, index) << word;
    ASSERT_TRUE(engine_->context()->Select(index));
  }

  bool Read(const string& code, const string& word, UserDbState* state) {
    DictEntry entry;
    entry.text = word;
    entry.custom_code = code;
    return reader_->GetUserState(entry, state);
  }

  void Input(const string& code) {
    ASSERT_TRUE(engine_);
    engine_->context()->set_input(code);
  }
  void Press(int key, int modifiers = 0) {
    ASSERT_TRUE(engine_->ProcessKey(KeyEvent(key, modifiers)));
  }

  string user_db_;
  string committed_;
  the<Engine> engine_;
  the<UserDictionary> reader_;
};

TEST_F(RimeSequentialUserPhraseTest, ManualCreatesOnceAndUsesOrdinaryRanking) {
  ASSERT_NO_FATAL_FAILURE(Start("manual"));
  UserDbState state;

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_BackSpace));
  const size_t whole = CandidateIndex("你好");
  ASSERT_NE(string::npos, whole);
  engine_->context()->Highlight(whole);
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  EXPECT_EQ("你好", committed_);
  EXPECT_FALSE(Read("ni hao", "拟好", &state));

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("你"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  EXPECT_EQ("你好", committed_);
  EXPECT_FALSE(Read("ni hao", "你好", &state));

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  EXPECT_EQ("拟好", committed_);
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_EQ(0.0, state.dynamic);
  EXPECT_EQ(0u, state.last_tick);
  EXPECT_EQ(0u, state.manual_stamp);
  EXPECT_EQ(0u, reader_->tick());
  const auto created = state.Pack();
  EXPECT_EQ("1,0,0,0,0", created);
  EXPECT_FALSE(engine_->ProcessKey(KeyEvent(XK_BackSpace, 0)));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(created, state.Pack());

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟好"));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(created, state.Pack());

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(created, state.Pack());

  Input("nihao");
  const size_t index = CandidateIndex("拟好");
  ASSERT_NE(string::npos, index);
  engine_->context()->Highlight(index);
  EXPECT_FALSE(
      engine_->ProcessKey(KeyEvent(XK_Delete, kControlMask | kShiftMask)));
  string deleted_candidate;
  auto deletion =
      engine_->context()->delete_notifier().connect([&](Context* ctx) {
        if (auto candidate = ctx->GetSelectedCandidate())
          deleted_candidate = candidate->text();
      });
  ASSERT_NO_FATAL_FAILURE(Press(XK_Delete, kControlMask));
  deletion.disconnect();
  EXPECT_EQ("拟好", deleted_candidate);
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(-1, state.commits);
  EXPECT_EQ(0u, reader_->tick());
  EXPECT_EQ(string::npos, CandidateIndex("拟好"));

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ("2,0,0,0,0", state.Pack());
}

TEST_F(RimeSequentialUserPhraseTest, ExplicitFirstPlaceAppliesBeforePruning) {
  ASSERT_NO_FATAL_FAILURE(Start("manual"));
  Input("nihaohao");
  ASSERT_EQ(0u, CandidateIndex("你好好"));

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  ASSERT_EQ("拟好", committed_);
  Input("nihaohao");
  EXPECT_EQ(0u, CandidateIndex("你好好"));

  Input("nihao");
  ASSERT_EQ(1u, CandidateIndex("拟好"));
  engine_->context()->Highlight(1);
  ASSERT_NO_FATAL_FAILURE(Press(XK_Up, kControlMask));
  EXPECT_EQ(0u, CandidateIndex("拟好"));
  UserDbState state;
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  ASSERT_EQ(1, state.position);
  const auto pinned = state.Pack();
  Input("nihaohao");
  EXPECT_EQ(0u, CandidateIndex("拟好好"));
  Input("haonihao");
  EXPECT_EQ(0u, CandidateIndex("好拟好"));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(pinned, state.Pack());

  Input("nihao");
  ASSERT_EQ(0u, CandidateIndex("拟好"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_Delete, kShiftMask));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_FALSE(state.has_manual_position());
  EXPECT_EQ(0u, reader_->tick());
  Input("nihaohao");
  EXPECT_EQ(0u, CandidateIndex("你好好"));
  Input("haonihao");
  EXPECT_EQ(0u, CandidateIndex("好你好"));
}

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST_F(RimeSequentialUserPhraseTest, ModelCanOutscoreExplicitFirstPlace) {
  class Model : public Grammar {
   public:
    double Query(const string& context, const string& word, bool) override {
      return context == "你好" && word == "好" ? 0. : -6.;
    }
  };
  class Component : public Grammar::Component {
   public:
    Grammar* Create(Config*) override { return new Model; }
    Grammar* CreateContextual(Config*) override { return nullptr; }
  };
  void (*restore)() = nullptr;
  if (Grammar::Require("grammar")) {
    const auto* module = RimeFindModule("grammar");
    if (!module || !module->initialize)
      GTEST_SKIP() << "Cannot restore the registered grammar component";
    restore = module->initialize;
  }
  Registry::instance().Register("grammar", new Component);
  Start("manual");
  if (restore)
    restore();
  else
    Registry::instance().Unregister("grammar");
  if (HasFatalFailure())
    return;

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  Input("nihao");
  ASSERT_EQ(1u, CandidateIndex("拟好"));
  engine_->context()->Highlight(1);
  ASSERT_NO_FATAL_FAILURE(Press(XK_Up, kControlMask));
  ASSERT_EQ(0u, CandidateIndex("拟好"));
  // Even at max_homophones=1, the language model gets to compare both
  // readings. The opposite word order has no corresponding model evidence.
  Input("nihaohao");
  EXPECT_EQ(0u, CandidateIndex("你好好"));
  Input("haonihao");
  EXPECT_EQ(0u, CandidateIndex("好拟好"));
  Input("nihao");
  EXPECT_EQ(0u, CandidateIndex("拟好"));
}
#endif

TEST_F(RimeSequentialUserPhraseTest, CtrlDeleteCanMarkWordFromAnotherSession) {
  ASSERT_NO_FATAL_FAILURE(Start("manual"));
  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  auto first_session = std::move(engine_);

  ASSERT_NO_FATAL_FAILURE(Start("manual"));
  ASSERT_TRUE(engine_);
  Input("nihao");
  const size_t index = CandidateIndex("拟好");
  ASSERT_NE(string::npos, index);
  engine_->context()->Highlight(index);
  ASSERT_NO_FATAL_FAILURE(Press(XK_Delete, kControlMask));
  EXPECT_EQ(string::npos, CandidateIndex("拟好"));
  UserDbState state;
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(-1, state.commits);
  EXPECT_EQ(0u, reader_->tick());
}

TEST_F(RimeSequentialUserPhraseTest, AnotherWindowCanCreateAndRankPhrases) {
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  Input("ni");
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  auto first = std::move(engine_);

  ASSERT_NO_FATAL_FAILURE(Start("manual"));
  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  UserDbState state;
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_EQ(0u, state.last_tick);
  EXPECT_EQ(1u, reader_->tick());
  Input("nihao");
  auto index = CandidateIndex("拟好");
  ASSERT_NE(string::npos, index);
  engine_->context()->Highlight(index);
  ASSERT_NO_FATAL_FAILURE(Press(index ? XK_Up : XK_Down, kControlMask));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_TRUE(state.has_manual_position());

  first.reset();
  Input("haoni");
  ASSERT_NO_FATAL_FAILURE(Select("好"));
  ASSERT_NO_FATAL_FAILURE(Select("你"));
  ASSERT_EQ("好你", committed_);
  ASSERT_TRUE(Read("hao ni", "好你", &state));
  ASSERT_NO_FATAL_FAILURE(Start("manual"));
  Input("haoni");
  EXPECT_NE(string::npos, CandidateIndex("好你"));
}

TEST_F(RimeSequentialUserPhraseTest, UndoAndCloseOnlyAffectOwnLearningBatch) {
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  Input("ni");
  ASSERT_NO_FATAL_FAILURE(Select("你"));
  ASSERT_EQ("你", committed_);
  auto first = std::move(engine_);
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  Input("hao");
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  UserDbState state;
  ASSERT_TRUE(Read("hao", "好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_FALSE(first->ProcessKey(KeyEvent(XK_BackSpace, 0)));
  first.reset();
  EXPECT_FALSE(engine_->ProcessKey(KeyEvent(XK_BackSpace, 0)));
  EXPECT_FALSE(Read("hao", "好", &state));
  ASSERT_TRUE(Read("ni", "你", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_EQ(1u, reader_->tick());

  Input("hao");
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  engine_.reset();
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  ASSERT_TRUE(Read("hao", "好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_EQ(2u, reader_->tick());
}

TEST_F(RimeSequentialUserPhraseTest, AlternatingWindowsShareLearningCounts) {
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  auto other = std::move(engine_);
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  for (int i = 0; i < 6; ++i) {
    Input("hao");
    ASSERT_NO_FATAL_FAILURE(Press(XK_space));
    engine_.swap(other);
  }
  other.reset();
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  UserDbState state;
  ASSERT_TRUE(Read("hao", "好", &state));
  EXPECT_EQ(6, state.commits);
  EXPECT_EQ(6u, state.last_tick);
  EXPECT_EQ(6u, reader_->tick());
}

TEST_F(RimeSequentialUserPhraseTest,
       AutoLearnsWordsWithoutSavingGuessedSentence) {
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  UserDbState state;
  Input("haohao");
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  EXPECT_EQ("好好", committed_);
  EXPECT_FALSE(Read("hao hao", "好好", &state));
  ASSERT_TRUE(Read("hao", "好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_FALSE(engine_->ProcessKey(KeyEvent(XK_BackSpace, 0)));
  EXPECT_FALSE(Read("hao", "好", &state));

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  EXPECT_EQ("拟好", committed_);
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_FALSE(engine_->ProcessKey(KeyEvent(XK_BackSpace, 0)));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_FALSE(Read("ni", "拟", &state));

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟好"));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(2, state.commits);
  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("你好"));
  Input("nihao");
  ASSERT_TRUE(Read("ni hao", "你好", &state));
  EXPECT_EQ(1, state.commits);
  ASSERT_NO_FATAL_FAILURE(Start("manual"));
  Input("nihao");
  EXPECT_NE(string::npos, CandidateIndex("拟好"));
  const auto menu = engine_->context()->composition().back().menu;
  ASSERT_TRUE(menu);
  const auto count = menu->Prepare(20);
  size_t fixed_word_count = 0;
  for (size_t i = 0; i < count; ++i) {
    const auto word = menu->GetCandidateAt(i);
    if (word->text() == "你好") {
      EXPECT_EQ("phrase", word->type());
      ++fixed_word_count;
    }
  }
  EXPECT_EQ(1u, fixed_word_count);
}

TEST_F(RimeSequentialUserPhraseTest, OffDoesNotOpenUserDictionary) {
  ASSERT_NO_FATAL_FAILURE(Start("off"));
  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  EXPECT_EQ("拟好", committed_);
  EXPECT_FALSE(std::filesystem::exists(path{user_db_}));
}

TEST_F(RimeSequentialUserPhraseTest, PrivateModeCommitsWithoutLearning) {
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  auto* context = engine_->context();
  context->set_option("private_mode", true);
  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  EXPECT_EQ("拟好", committed_);
  UserDbState state;
  EXPECT_FALSE(Read("ni hao", "拟好", &state));
  EXPECT_FALSE(Read("ni", "拟", &state));
  EXPECT_FALSE(Read("hao", "好", &state));

  context->set_option("private_mode", false);
  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(1, state.commits);
}

TEST_F(RimeSequentialUserPhraseTest, DisconnectTransfersWriterWithinEngine) {
  ASSERT_NO_FATAL_FAILURE(Start("auto"));
  Input("ni");
  auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(
      engine_->context()->GetSelectedCandidate()));
  ASSERT_TRUE(phrase);
  auto* original = Memory::FindManualSource(engine_.get(), phrase->language());
  ASSERT_TRUE(original);
  class CallbackTranslator : public ScriptTranslator {
   public:
    using ScriptTranslator::ScriptTranslator;
    bool Memorize(const CommitEntry& entry) override {
      ++calls;
      return ScriptTranslator::Memorize(entry);
    }
    size_t calls = 0;
  } replacement(Ticket(engine_.get(), "translator"));
  EXPECT_EQ(original, replacement.UserDbWriter());
  ASSERT_TRUE(original->StartSession());

  original->Disconnect();
  EXPECT_EQ(nullptr,
            Memory::FindManualSource(engine_.get(), phrase->language()));
  EXPECT_EQ(&replacement, replacement.UserDbWriter());
  EXPECT_FALSE(original->user_dict()->write_owner());
  EXPECT_TRUE(replacement.user_dict()->write_owner());
  ASSERT_TRUE(replacement.StartSession());
  original->Disconnect();
  EXPECT_EQ(&replacement, replacement.UserDbWriter());
  EXPECT_TRUE(replacement.FinishSession());

  auto& segment = engine_->context()->composition().back();
  auto translation = replacement.Query("ni", segment);
  ASSERT_TRUE(translation);
  segment.menu = New<Menu>();
  segment.menu->AddTranslation(translation);
  segment.selected_index = 0;
  const string selected_text = segment.GetSelectedCandidate()->text();
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  EXPECT_EQ(1u, replacement.calls);
  EXPECT_TRUE(replacement.FinishSession());
  UserDbState state;
  ASSERT_TRUE(Read("ni", selected_text, &state));
  EXPECT_EQ(1, state.commits);
}

TEST_F(RimeSequentialUserPhraseTest,
       ChordSyntheticKeysPreserveExplicitWordCreation) {
  ASSERT_NO_FATAL_FAILURE(Start("manual"));
  auto* config = engine_->schema()->config();
  config->SetString("chord_composer/alphabet", "abc");
  auto rules = New<ConfigList>();
  rules->Append(New<ConfigValue>("xform/^ab$/ni/"));
  rules->Append(New<ConfigValue>("xform/^c$/hao/"));
  config->SetItem("chord_composer/output_format", rules);
  the<Processor> chord(Processor::Require("chord_composer")
                           ->Create(Ticket(engine_.get(), "processor")));
  ASSERT_TRUE(chord);

  EXPECT_EQ(kAccepted, chord->ProcessKeyEvent(KeyEvent('a', 0)));
  EXPECT_EQ(kAccepted, chord->ProcessKeyEvent(KeyEvent('b', 0)));
  EXPECT_TRUE(engine_->context()->input().empty());
  EXPECT_EQ(kAccepted, chord->ProcessKeyEvent(KeyEvent('b', kReleaseMask)));
  EXPECT_TRUE(engine_->context()->input().empty());
  EXPECT_EQ(kAccepted, chord->ProcessKeyEvent(KeyEvent('a', kReleaseMask)));
  EXPECT_EQ("ni", engine_->context()->input());
  EXPECT_EQ(kAccepted, chord->ProcessKeyEvent(KeyEvent('c', 0)));
  EXPECT_EQ(kAccepted, chord->ProcessKeyEvent(KeyEvent('c', kReleaseMask)));
  EXPECT_EQ("nihao", engine_->context()->input());
  EXPECT_TRUE(engine_->context()->commit_history().empty());

  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  EXPECT_EQ("拟好", committed_);
  UserDbState state;
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_EQ(0u, state.last_tick);
  EXPECT_EQ(0u, reader_->tick());
}

TEST_F(RimeSequentialUserPhraseTest,
       KeypadAndPartialCommitPreserveProcessorChain) {
  ASSERT_NO_FATAL_FAILURE(Start("manual"));
  auto* schema = engine_->schema();
  auto* config = schema->config();
  auto processors = New<ConfigList>();
  for (const char* name :
       {"keypad_processor", "partial_commit", "key_binder", "speller",
        "selector", "navigator", "express_editor"})
    processors->Append(New<ConfigValue>(name));
  config->SetItem("engine/processors", processors);
  config->SetString("keypad_processor/mode", "auto");
  config->SetBool("partial_commit/control_digits", true);
  engine_->ApplySchema(schema);

  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Press(XK_1, kControlMask));
  EXPECT_EQ("你", committed_);
  EXPECT_EQ("hao", engine_->context()->input());
  Input("ni");
  ASSERT_NO_FATAL_FAILURE(Press(XK_KP_4));
  EXPECT_EQ("ni4", engine_->context()->GetCommitText());
  EXPECT_FALSE(engine_->context()->HasMenu());
  ASSERT_NO_FATAL_FAILURE(Press('x'));
  ASSERT_NO_FATAL_FAILURE(Press(XK_BackSpace));
  engine_->context()->set_option("zrm", true);
  EXPECT_EQ("ni4", engine_->context()->GetCommitText());
  EXPECT_FALSE(engine_->context()->HasMenu());
  ASSERT_NO_FATAL_FAILURE(Press(XK_Return));
  EXPECT_EQ("ni4", committed_);

  Input("ni");
  auto candidate = engine_->context()->GetSelectedCandidate();
  ASSERT_TRUE(candidate);
  const string selected = candidate->text();
  ASSERT_NO_FATAL_FAILURE(Press(XK_1));
  EXPECT_EQ(selected, committed_);
  EXPECT_TRUE(engine_->context()->input().empty());
  UserDbState state;
  EXPECT_FALSE(Read("ni", selected, &state));
}

TEST_F(RimeSequentialUserPhraseTest, SharedWriterUsesActiveTranslatorsMode) {
  ASSERT_NO_FATAL_FAILURE(Start("manual", true));
  Input("nihao");
  ASSERT_NO_FATAL_FAILURE(Select("拟"));
  ASSERT_NO_FATAL_FAILURE(Press(XK_space));
  UserDbState state;
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_EQ(0u, reader_->tick());
  Input("nihao");
  const size_t index = CandidateIndex("拟好");
  ASSERT_NE(string::npos, index);
  engine_->context()->Highlight(index);
  ASSERT_NO_FATAL_FAILURE(Press(index ? XK_Up : XK_Down, kControlMask));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_EQ(1, state.commits);
  EXPECT_TRUE(state.has_manual_position());
  EXPECT_EQ(0u, reader_->tick());

  const size_t pinned = CandidateIndex("拟好");
  ASSERT_NE(string::npos, pinned);
  engine_->context()->Highlight(pinned);
  ASSERT_NO_FATAL_FAILURE(Press(XK_Delete, kShiftMask));
  ASSERT_TRUE(Read("ni hao", "拟好", &state));
  EXPECT_FALSE(state.has_manual_position());
  EXPECT_EQ(1, state.commits);
}

TEST_F(RimeBuildDictionaryTest,
       BuildsWithoutConsumersAndKeepsNamespacesSeparate) {
  WriteSchema(kDefinitions);
  SchemaUpdate update(schema_path_);
  ASSERT_TRUE(update.Run(&Service::instance().deployer()));
  for (const char* name : {"build_dict_test", "build_dict_other"}) {
    for (const char* suffix : {".table.bin", ".reverse.bin",
                               ".pinyin.prism.bin", ".zrm.prism.bin"}) {
      EXPECT_TRUE(std::filesystem::exists(string(name) + suffix));
    }
    EXPECT_FALSE(std::filesystem::exists(string(name) + ".prism.bin"));
  }
  EXPECT_EQ("好", Lookup("build_dict_test", "zrm", "hk"));
  EXPECT_EQ("号", Lookup("build_dict_other", "zrm", "hx"));
  EXPECT_TRUE(Lookup("build_dict_other", "zrm", "hk").empty());
}

TEST_F(RimeBuildDictionaryTest, ExactLookupRanksAllSpellingsBeforeFiltering) {
  std::ofstream("build_dict_other.dict.yaml")
      << "---\nname: build_dict_other\nversion: '1'\nsort: by_weight\n...\n"
         "low\txa\t1\nhigh\txb\t9\nnext\txb\t8\n";
  WriteSchema(R"YAML(build:
  $build_dict_other:
    type: dictionary
    prism: ["xform/^x[ab]$/x/"]
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  Dictionary dict("build_dict_other", {},
                  {New<Table>(path{"build_dict_other.table.bin"})},
                  New<Prism>(path{"build_dict_other.prism.bin"}));
  ASSERT_TRUE(dict.Load());
  auto lookup = [&](const hash_set<string>& excluded) {
    DictEntryIterator entries;
    EXPECT_EQ(1u, dict.LookupWords(&entries, "x", false, 0, &excluded));
    vector<string> texts;
    for (; !entries.exhausted(); entries.Next())
      texts.push_back(entries.Peek()->text);
    return texts;
  };
  EXPECT_EQ((vector<string>{"high", "next", "low"}), lookup({}));
  EXPECT_EQ((vector<string>{"next", "low"}), lookup({"high"}));
}

TEST_F(RimeBuildDictionaryTest,
       ResolvesAlgebraPatchesThroughSchemaCompilation) {
  std::ofstream("build_dict_rules.yaml") << R"YAML(natural:
  __append:
    - xform/^hao$/hk/
)YAML";
  WriteSchema(R"YAML(build:
  $build_dict_test:
    type: dictionary
    prism:
      $zrm:
        __patch:
          - build_dict_rules:/natural
)YAML");
  SchemaUpdate update(schema_path_);
  ASSERT_TRUE(update.Run(&Service::instance().deployer()));
  EXPECT_EQ("好", Lookup("build_dict_test", "zrm", "hk"));
}

TEST_F(RimeBuildDictionaryTest, CustomPatchesNamedAlgebraAndAddsDictionary) {
  std::ofstream("build_dict_rules.yaml") << R"YAML(natural:
  __append:
    - xform/^hao$/hk/
)YAML";
  WriteSchema(R"YAML(build:
  $build_dict_test:
    type: dictionary
    prism:
      $zrm: []
)YAML");
  std::ofstream(schema_id_ + ".custom.yaml") << R"YAML(patch:
  build/$build_dict_test/prism/$zrm:
    __patch:
      - build_dict_rules:/natural
  build/$build_dict_other:
    type: dictionary
)YAML";
  SchemaUpdate update(schema_path_);
  ASSERT_TRUE(update.Run(&Service::instance().deployer()));
  EXPECT_EQ("好", Lookup("build_dict_test", "zrm", "hk"));
  EXPECT_TRUE(Lookup("build_dict_test", "zrm", "hao").empty());
  EXPECT_EQ("号", Lookup("build_dict_other", "build_dict_other", "hao"));
}

TEST_F(RimeBuildDictionaryTest, PrewarmSharesReadOnlyDictionaryMappings) {
  WriteSchema(kDefinitions, true);
  Config config;
  ASSERT_TRUE(config.LoadFromFile(schema_path_));
  ASSERT_TRUE(config.SetString("translator/user_dict", schema_id_));
  ASSERT_TRUE(config.SetString("translator/learning_mode", "auto"));
  ASSERT_TRUE(config.SaveToFile(schema_path_));
  SchemaUpdate update(schema_path_);
  ASSERT_TRUE(update.Run(&Service::instance().deployer()));

  auto* api = rime_get_api();
  RimeStringList files{};
  EXPECT_FALSE(api->prewarm_schema("missing_prewarm_schema", &files));
  ASSERT_TRUE(api->prewarm_schema(schema_id_.c_str(), &files));
  set<string> names;
  for (size_t i = 0; i < files.size; ++i) {
    path file(files.list[i]);
    EXPECT_TRUE(file.is_absolute());
    names.insert(file.filename().u8string());
  }
  api->free_string_list(&files);
  EXPECT_TRUE(names.count("build_dict_test.table.bin"));
  EXPECT_TRUE(names.count("build_dict_test.pinyin.prism.bin"));
  EXPECT_FALSE(std::filesystem::exists(path(schema_id_ + ".userdb")));

  Schema schema(schema_id_);
  auto* component = Dictionary::Require("dictionary");
  ASSERT_TRUE(component);
  the<Dictionary> dictionary(component->Create({&schema, "translator"}));
  ASSERT_TRUE(dictionary);
  EXPECT_TRUE(dictionary->primary_table()->IsOpen());
  EXPECT_TRUE(dictionary->prism()->IsOpen());
  ASSERT_TRUE(dictionary->Load());
  dictionary.reset();
  // A real session may be short-lived; the idle prewarm pin survives it.
  auto session = api->create_session();
  ASSERT_NE(0u, session);
  api->destroy_session(session);
  dictionary.reset(component->Create({&schema, "translator"}));
  ASSERT_TRUE(dictionary);
  EXPECT_TRUE(dictionary->primary_table()->IsOpen());
  dictionary.reset();
  api->release_prewarm();
  dictionary.reset(component->Create({&schema, "translator"}));
  ASSERT_TRUE(dictionary);
  EXPECT_FALSE(dictionary->primary_table()->IsOpen());
  EXPECT_FALSE(dictionary->prism()->IsOpen());
}

TEST_F(RimeBuildDictionaryTest, RuntimeSwitchesDictionaryQualifiedPrisms) {
  WriteSchema(kDefinitions, true);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto* api = rime_get_api();
  const auto session = api->create_session();
  ASSERT_NE(0, session);
  EXPECT_TRUE(api->select_schema(session, schema_id_.c_str()));
  api->set_option(session, "pinyin", true);
  EXPECT_NE(string::npos, Candidates(session, "hao").find("好"));
  api->set_option(session, "pinyin", false);
  api->set_option(session, "zrm", true);
  EXPECT_NE(string::npos, Candidates(session, "hk").find("好"));
  api->destroy_session(session);
}

TEST_F(RimeBuildDictionaryTest, DoesNotInferBuildsFromTranslatorsOrSpeller) {
  WriteSchema(R"YAML(speller:
  dictionary: nonexistent_speller_dictionary
  aux_dictionary: nonexistent_auxiliary
  aux_algebra:
    - "aux|^(.*)$|$1|"
)YAML",
              true);
  SchemaUpdate update(schema_path_);
  ASSERT_TRUE(update.Run(&Service::instance().deployer()));
  EXPECT_FALSE(std::filesystem::exists("build_dict_test.table.bin"));
  EXPECT_FALSE(std::filesystem::exists("build_dict_test.pinyin.prism.bin"));
}

TEST_F(RimeBuildDictionaryTest,
       PreservesSourceColumnsSortingAndEncoderMetadata) {
  WriteSchema(kDefinitions);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  EXPECT_EQ("拟", Lookup("build_dict_test", "pinyin", "ni"));
  ReverseLookupDictionary reverse(
      New<ReverseDb>(path{"build_dict_test.reverse.bin"}));
  ASSERT_TRUE(reverse.Load());
  string code;
  ASSERT_TRUE(reverse.ReverseLookup("你", &code));
  EXPECT_EQ("ni", code);
  ASSERT_TRUE(reverse.LookupStems("你", &code));
  EXPECT_EQ("nr", code);
  auto settings = reverse.GetDictSettings();
  ASSERT_TRUE(settings);
  EXPECT_TRUE(settings->use_rule_based_encoder());
  ASSERT_TRUE(settings->GetString("encoder/rules/@0/formula", &code));
  EXPECT_EQ("AaBa", code);
}

TEST_F(RimeBuildDictionaryTest, RebuildsOnlyTheChangedPrism) {
  WriteSchema(kDefinitions);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  const auto table_time =
      std::filesystem::last_write_time("build_dict_test.table.bin");
  const auto pinyin_time =
      std::filesystem::last_write_time("build_dict_test.pinyin.prism.bin");
  Config schema;
  ASSERT_TRUE(schema.LoadFromFile(schema_path_));
  auto rules = schema.GetList("build/$build_dict_test/prism/$zrm");
  ASSERT_TRUE(rules);
  ASSERT_TRUE(rules->Append(New<ConfigValue>("derive/^hk$/hkx/")));
  ASSERT_TRUE(schema.SaveToFile(schema_path_));
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  EXPECT_EQ(table_time,
            std::filesystem::last_write_time("build_dict_test.table.bin"));
  EXPECT_EQ(pinyin_time, std::filesystem::last_write_time(
                             "build_dict_test.pinyin.prism.bin"));
  EXPECT_EQ("好", Lookup("build_dict_test", "zrm", "hkx"));
}

TEST_F(RimeBuildDictionaryTest, FlatAndMissingAlgebraUseDictionaryPrismName) {
  WriteSchema(R"YAML(build:
  $build_dict_test:
    type: dictionary
    prism: [xform/^hao$/hk/]
  $build_dict_other:
    type: dictionary
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  EXPECT_EQ("好", Lookup("build_dict_test", "build_dict_test", "hk"));
  EXPECT_EQ("号", Lookup("build_dict_other", "build_dict_other", "hao"));
}

TEST_F(RimeBuildDictionaryTest, DefaultsToFirstGroupInsteadOfUnqualifiedPrism) {
  WriteSchema(kDefinitions);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  EXPECT_FALSE(std::filesystem::exists("build_dict_test.prism.bin"));
  Schema schema("build_lookup", new Config);
  ASSERT_TRUE(schema.config()->LoadFromFile(schema_path_));
  ASSERT_TRUE(
      schema.config()->SetString("translator/dictionary", "build_dict_test"));
  EXPECT_EQ("好", Lookup(schema, "hao"));
  EXPECT_TRUE(Lookup(schema, "hk").empty());

  std::filesystem::copy_file("build_dict_test.zrm.prism.bin",
                             "build_dict_test.prism.bin");
  EXPECT_EQ("好", Lookup(schema, "hao"));
  EXPECT_TRUE(Lookup(schema, "hk").empty());

  ASSERT_TRUE(schema.config()->SetString("translator/prism", "zrm"));
  EXPECT_EQ("好", Lookup(schema, "hk"));
  EXPECT_TRUE(Lookup(schema, "hao").empty());
}

TEST_F(RimeBuildDictionaryTest,
       UngroupedDefaultsAndExternalDictionaryStayUsable) {
  WriteSchema(R"YAML(build:
  $build_dict_test:
    type: dictionary
    prism: [xform/^hao$/hk/]
  $build_dict_other:
    type: dictionary
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  Schema schema("build_lookup", new Config);
  ASSERT_TRUE(schema.config()->LoadFromFile(schema_path_));
  ASSERT_TRUE(
      schema.config()->SetString("translator/dictionary", "build_dict_test"));
  EXPECT_EQ("好", Lookup(schema, "hk"));
  ASSERT_TRUE(
      schema.config()->SetString("translator/dictionary", "build_dict_other"));
  EXPECT_EQ("号", Lookup(schema, "hao"));
  ASSERT_TRUE(schema.config()->SetItem("build", nullptr));
  EXPECT_EQ("号", Lookup(schema, "hao"));
}

TEST_F(RimeBuildDictionaryTest, RejectsDuplicateTargetsAndMalformedAlgebra) {
  for (const char* invalid :
       {"build:\n  $build_dict_test: invalid\n",
        "build:\n  $build_dict_test:\n    type: dictionary\n"
        "    prism: {$zrm: invalid}\n",
        "build:\n  $build_dict_test:\n    type: dictionary\n"
        "    prism: {$zrm: []}\n"
        "  $build_dict_test.zrm: {type: dictionary}\n",
        "build:\n  $build_dict_test:\n    type: dictionary\n"
        "    packs: [build_dict_test]\n",
        "build:\n  $build_dict_test:\n    type: dictionary\n"
        "    packs: [build_dict_other, build_dict_other]\n"}) {
    SCOPED_TRACE(invalid);
    WriteSchema(invalid);
    EXPECT_FALSE(DictCompiler::CompileDictionaries(schema_path_));
    EXPECT_FALSE(std::filesystem::exists("build_dict_test.table.bin"));
  }
}

TEST_F(RimeBuildDictionaryTest,
       LoadsExplicitExternalPrismWithoutBuildDefinition) {
  WriteSchema(kDefinitions);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  std::filesystem::copy_file("build_dict_test.zrm.prism.bin",
                             "build_external.prism.bin");
  EXPECT_EQ("好", Lookup("build_dict_test", "build_external", "hk"));
}

TEST_F(RimeBuildDictionaryTest,
       TableTranslatorUsesGroupedDefaultAndCompletion) {
  WriteSchema(string(kDefinitions) + R"YAML(translator:
  dictionary: build_dict_test
  user_dict_mode: off
  enable_completion: true
  enable_sentence: false
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  the<Translator> translator(Translator::Require("table_translator")
                                 ->Create(Ticket(engine.get(), "translator")));
  ASSERT_TRUE(translator);
  EXPECT_NE(string::npos, Query(translator.get(), "hao").find("好"));
  EXPECT_NE(string::npos, Query(translator.get(), "ha").find("好"));
  EXPECT_TRUE(Query(translator.get(), "hk").empty());
}

TEST_F(RimeBuildDictionaryTest,
       TableTranslatorUsesExplicitPrismForExactLookup) {
  WriteSchema(string(kDefinitions) + R"YAML(translator:
  dictionary: build_dict_test
  prism: zrm
  user_dict_mode: off
  enable_completion: false
  enable_sentence: false
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  the<Translator> translator(Translator::Require("table_translator")
                                 ->Create(Ticket(engine.get(), "translator")));
  ASSERT_TRUE(translator);
  EXPECT_NE(string::npos, Query(translator.get(), "hk").find("好"));
  EXPECT_TRUE(Query(translator.get(), "h").empty());
  EXPECT_TRUE(Query(translator.get(), "hao").empty());
}

TEST_F(RimeBuildDictionaryTest, TableEncoderLoadsStemsAndCreatesUserPhrase) {
  WriteSchema(string(kDefinitions) + R"YAML(translator:
  dictionary: build_dict_test
  prism: zrm
  user_dict: build_dict_encoder
  db_class: plain_userdb
  user_dict_mode: auto
  enable_encoder: true
  enable_completion: false
  enable_sentence: false
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  the<Translator> translator(Translator::Require("table_translator")
                                 ->Create(Ticket(engine.get(), "translator")));
  ASSERT_TRUE(translator);
  auto* table = static_cast<TableTranslator*>(translator.get());
  ASSERT_TRUE(table->encoder());
  ASSERT_TRUE(table->encoder()->loaded());
  vector<string> codes;
  ASSERT_TRUE(table->encoder()->TranslateWord("你", &codes));
  ASSERT_EQ(1u, codes.size());
  EXPECT_EQ("nr", codes.front());
  ASSERT_TRUE(table->encoder()->EncodePhrase("你好", "1"));
  Segment segment(0, 2);
  segment.tags.insert("abc");
  auto translation = translator->Query("nh", segment);
  ASSERT_TRUE(translation && !translation->exhausted());
  EXPECT_EQ("你好", translation->Peek()->text());
  EXPECT_EQ("nh", translation->Peek()->comment());

  ASSERT_TRUE(engine->schema()->config()->SetString("translator/comment_type",
                                                    "remaining"));
  translator.reset(Translator::Require("table_translator")
                       ->Create(Ticket(engine.get(), "translator")));
  translation = translator->Query("nh", segment);
  ASSERT_TRUE(translation && !translation->exhausted());
  EXPECT_TRUE(translation->Peek()->comment().empty());
}

TEST_F(RimeBuildDictionaryTest, TableCommentsUseRemainingOrOriginalCode) {
  std::ofstream("build_dict_source.dict.yaml", std::ios::app)
      << "甲乙丙\t字\t100\n";
  WriteSchema(R"YAML(build:
  $build_dict_test:
    type: dictionary
    prism: [xlit/甲乙丙/abc/]
translator:
  dictionary: build_dict_test
  user_dict_mode: off
  enable_completion: true
  enable_sentence: true
  comment_format: [xlit/甲乙丙/壹贰叁/]
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  auto create_translator = [&] {
    return the<Translator>(Translator::Require("table_translator")
                               ->Create(Ticket(engine.get(), "translator")));
  };
  auto first = [](Translator& translator, const string& code) {
    Segment segment(0, code.size());
    segment.tags.insert("abc");
    auto translation = translator.Query(code, segment);
    return translation ? translation->Peek() : nullptr;
  };

  auto translator = create_translator();
  auto candidate = first(*translator, "ab");
  ASSERT_TRUE(candidate);
  EXPECT_EQ("completion", candidate->type());
  EXPECT_EQ("字", candidate->text());
  EXPECT_EQ("壹贰叁", candidate->comment());
  candidate = first(*translator, "abchao");
  ASSERT_TRUE(candidate);
  EXPECT_EQ("sentence", candidate->type());
  EXPECT_EQ("壹贰叁 hao", candidate->comment());

  auto* config = engine->schema()->config();
  ASSERT_TRUE(config->SetString("translator/comment_type", "remaining"));
  translator = create_translator();
  candidate = first(*translator, "ha");
  ASSERT_TRUE(candidate);
  EXPECT_EQ("好", candidate->text());
  EXPECT_EQ("~o", candidate->comment());
  candidate = first(*translator, "abchao");
  ASSERT_TRUE(candidate);
  EXPECT_EQ("sentence", candidate->type());
  EXPECT_TRUE(candidate->comment().empty());

  ASSERT_TRUE(config->SetString("translator/comment_type", "original"));
  ASSERT_TRUE(config->SetBool("translator/enable_completion", false));
  translator = create_translator();
  candidate = first(*translator, "abc");
  ASSERT_TRUE(candidate);
  EXPECT_EQ("table", candidate->type());
  EXPECT_EQ("字", candidate->text());
  EXPECT_EQ("壹贰叁", candidate->comment());
}

TEST_F(RimeBuildDictionaryTest, MemoryEstimateReadsUnicodeHeaderAndImports) {
  const path unicode_source{"build_dict_用户.dict.yaml"};
  {
    std::ofstream header(
        static_cast<const std::filesystem::path&>(unicode_source));
    header << "---\nname: build_dict_用户\nversion: '1.0'\n"
              "import_tables: [build_dict_source]\n...\n";
  }
  const auto original = DictCompiler::EstimateMemory("build_dict_用户");
  {
    std::ofstream source("build_dict_source.dict.yaml", std::ios::app);
    source << "extra\t额外\t1\n";
  }
  EXPECT_GT(DictCompiler::EstimateMemory("build_dict_用户"), original);
}

TEST_F(RimeBuildDictionaryTest, PacksSourcesShareOneIndependentTable) {
  for (const char* name : {"build_dict_pack_a", "build_dict_pack_b"}) {
    std::ofstream file(string(name) + ".dict.yaml");
    file << "---\nname: " << name << "\nversion: '1.0'\n...\n";
    file << (string(name) == "build_dict_pack_a" ? "妳\tni\t50\n"
                                                 : "豪\thao\t200\n");
  }
  WriteSchema(R"YAML(build:
  $build_dict_test:
    type: dictionary
    packs: [build_dict_pack_a, build_dict_pack_b]
    prism:
      $zrm: [xform/^hao$/hk/]
translator:
  dictionary: build_dict_test
  prism: zrm
  user_dict_mode: off
  enable_completion: false
  enable_sentence: false
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  EXPECT_TRUE(std::filesystem::exists("build_dict_test.packs.table.bin"));
  EXPECT_FALSE(std::filesystem::exists("build_dict_test.packs.reverse.bin"));
  EXPECT_FALSE(std::filesystem::exists("build_dict_pack_a.table.bin"));
  EXPECT_FALSE(std::filesystem::exists("build_dict_pack_b.table.bin"));
  std::ofstream("build_dict_pack_b.dict.yaml", std::ios::app)
      << "毫\thao\t150\n";
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  Ticket ticket(engine.get(), "translator");
  auto* factory = Dictionary::Require("dictionary");
  ASSERT_TRUE(factory);
  the<Dictionary> first(factory->Create(ticket));
  the<Dictionary> second(factory->Create(ticket));
  ASSERT_TRUE(first && second);
  ASSERT_TRUE(first->Load());
  ASSERT_TRUE(second->Load());
  ASSERT_EQ(2u, first->tables().size());
  ASSERT_EQ(2u, second->tables().size());
  EXPECT_EQ(first->tables()[1], second->tables()[1]);
  the<Translator> translator(
      Translator::Require("table_translator")->Create(ticket));
  ASSERT_TRUE(translator);
  const auto candidates = Query(translator.get(), "hk");
  EXPECT_NE(string::npos, candidates.find("好"));
  EXPECT_NE(string::npos, candidates.find("豪"));
  EXPECT_NE(string::npos, candidates.find("毫"));
  EXPECT_NE(string::npos, Query(translator.get(), "ni").find("妳"));
}

TEST_F(RimeBuildDictionaryTest, ReverseTranslatorUsesDictionaryQualifiedPrism) {
  WriteSchema(string(kDefinitions) + R"YAML(translator:
  dictionary: build_dict_test
lookup:
  dictionary: build_dict_test
  prism: zrm
  prefix: "`"
  tag: reverse_lookup
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  the<Translator> translator(Translator::Require("reverse_lookup_translator")
                                 ->Create(Ticket(engine.get(), "lookup")));
  ASSERT_TRUE(translator);
  EXPECT_NE(string::npos,
            Query(translator.get(), "`hk", "reverse_lookup").find("好"));
  EXPECT_TRUE(Query(translator.get(), "`hao", "reverse_lookup").empty());
}

TEST_F(RimeBuildDictionaryTest, AllDictionaryTranslatorsSwitchPrisms) {
  for (bool completion : {false, true}) {
    WriteSchema(string(kDefinitions) + R"YAML(lookup:
  dictionary: build_dict_test
  user_dict_mode: off
  enable_sentence: false
  prefix: "`"
  tag: abc
  target: lookup
  prisms:
    - {name: pinyin, option: full_input}
    - {name: zrm, option: compact_input}
)YAML" +
                (completion ? "  enable_completion: true\n"
                            : "  enable_completion: false\n"));
    ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
    for (const char* type : {"table_translator", "script_translator",
                             "reverse_lookup_translator"}) {
      SCOPED_TRACE(type);
      SCOPED_TRACE(completion);
      auto engine = OpenEngine();
      auto* context = engine->context();
      the<Translator> translator(
          Translator::Require(type)->Create(Ticket(engine.get(), "lookup")));
      ASSERT_TRUE(translator);
      const string prefix =
          string(type) == "reverse_lookup_translator" ? "`" : "";
      auto query = [&](const string& code) {
        context->set_input(prefix + code);
        return Query(translator.get(), prefix + code);
      };
      EXPECT_EQ("好", query("hao"));
      EXPECT_TRUE(query("hk").empty());
      context->set_option("compact_input", true);
      EXPECT_EQ("好", query("hk"));
      EXPECT_TRUE(query("hao").empty());
      context->set_option("compact_input", false);
      context->set_option("full_input", true);
      EXPECT_EQ("好", query("hao"));
      EXPECT_TRUE(query("hk").empty());
    }
  }
}

TEST_F(RimeBuildDictionaryTest, TableOptionRefreshesExistingComposition) {
  WriteSchema(string(kDefinitions) + R"YAML(engine:
  processors: [speller, selector, express_editor]
  segmentors: [abc_segmentor]
  translators: [table_translator]
translator:
  dictionary: build_dict_test
  user_dict_mode: off
  enable_completion: false
  enable_sentence: false
  prisms:
    - {name: pinyin, option: full_input}
    - {name: zrm, option: compact_input}
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto* api = rime_get_api();
  auto session = api->create_session();
  ASSERT_NE(0, session);
  ASSERT_TRUE(api->select_schema(session, schema_id_.c_str()));
  EXPECT_TRUE(Candidates(session, "hk").empty());
  api->set_option(session, "compact_input", true);
  RIME_STRUCT(RimeContext, context);
  ASSERT_TRUE(api->get_context(session, &context));
  ASSERT_GT(context.menu.num_candidates, 0);
  EXPECT_STREQ("好", context.menu.candidates[0].text);
  api->free_context(&context);
  api->set_option(session, "compact_input", false);
  ASSERT_TRUE(api->get_context(session, &context));
  EXPECT_EQ(0, context.menu.num_candidates);
  api->free_context(&context);
  api->destroy_session(session);
}

TEST_F(RimeBuildDictionaryTest,
       RejectsConflictingPrismsInDeploymentAndQueries) {
  const string definitions = string(kDefinitions) + R"YAML(nested:
  lookup:
    dictionary: build_dict_test
    user_dict_mode: off
    enable_sentence: false
    tag: abc
    prism: zrm
    prisms:
      - {name: pinyin, option: full_input}
)YAML";
  WriteSchema(definitions);
  SchemaUpdate update(schema_path_);
  EXPECT_FALSE(update.Run(&Service::instance().deployer()));
  EXPECT_FALSE(std::filesystem::exists("build_dict_test.table.bin"));
  WriteSchema(kDefinitions);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  WriteSchema(definitions);
  Schema schema("conflicting_prisms", new Config);
  ASSERT_TRUE(schema.config()->LoadFromFile(schema_path_));
  the<Dictionary> dict(
      Dictionary::Require("dictionary")->Create({&schema, "nested/lookup"}));
  EXPECT_FALSE(dict);
  for (const char* type :
       {"table_translator", "script_translator", "reverse_lookup_translator"}) {
    SCOPED_TRACE(type);
    auto engine = OpenEngine();
    engine->context()->set_input("hk");
    the<Translator> translator(Translator::Require(type)->Create(
        Ticket(engine.get(), "nested/lookup")));
    ASSERT_TRUE(translator);
    EXPECT_TRUE(Query(translator.get(), "hk").empty());
  }
}

TEST_F(RimeBuildDictionaryTest, RejectsEmptyOrMalformedPrismSelections) {
  for (const char* invalid :
       {"prisms: []", "prisms: zrm", "prism: []", "prisms: [{name: zrm}]",
        "prisms: [{name: zrm, option: ''}]",
        "prism: ''\n  prisms: [{name: zrm, option: zrm}]"}) {
    SCOPED_TRACE(invalid);
    WriteSchema(string(kDefinitions) +
                "lookup:\n  dictionary: build_dict_test\n  " + invalid + "\n");
    EXPECT_FALSE(DictCompiler::CompileDictionaries(schema_path_));
    EXPECT_FALSE(std::filesystem::exists("build_dict_test.table.bin"));
  }
}

TEST_F(RimeBuildDictionaryTest,
       MissingGroupNeverLoadsUnrelatedPrismAndCanRecover) {
  WriteSchema(kDefinitions);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  std::filesystem::copy_file("build_dict_other.zrm.prism.bin", "zrm.prism.bin");
  std::filesystem::copy_file("build_dict_test.zrm.prism.bin",
                             "build_saved.prism.bin");
  for (bool dynamic : {false, true}) {
    WriteSchema(string(kDefinitions) + R"YAML(lookup:
  dictionary: build_dict_test
  user_dict_mode: off
  enable_sentence: false
  enable_completion: false
  tag: abc
  target: lookup
)YAML" +
                (dynamic ? R"YAML(  prisms:
    - {name: pinyin, option: full_input}
    - {name: zrm, option: compact_input}
)YAML"
                         : "  prism: zrm\n"));
    for (const char* type : {"table_translator", "script_translator",
                             "reverse_lookup_translator"}) {
      SCOPED_TRACE(type);
      SCOPED_TRACE(dynamic);
      std::remove("build_dict_test.zrm.prism.bin");
      auto engine = OpenEngine();
      engine->context()->set_option("compact_input", true);
      engine->context()->set_input("hx");
      the<Translator> translator(
          Translator::Require(type)->Create(Ticket(engine.get(), "lookup")));
      ASSERT_TRUE(translator);
      EXPECT_TRUE(Query(translator.get(), "hx").empty());
      EXPECT_TRUE(Query(translator.get(), "hk").empty());
      std::filesystem::copy_file("build_saved.prism.bin",
                                 "build_dict_test.zrm.prism.bin");
      engine->context()->set_input("hk");
      EXPECT_EQ("好", Query(translator.get(), "hk"));
    }
  }
}

TEST_F(RimeBuildDictionaryTest,
       ExternalPrismsSwitchWithoutLocalBuildDefinitions) {
  WriteSchema(kDefinitions);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  std::filesystem::copy_file("build_dict_test.zrm.prism.bin",
                             "build_external.prism.bin");
  std::filesystem::copy_file("build_dict_test.pinyin.prism.bin",
                             "build_external_full.prism.bin");
  WriteSchema(R"YAML(lookup:
  dictionary: build_dict_test
  user_dict_mode: off
  enable_completion: false
  enable_sentence: false
  tag: abc
  target: lookup
  prisms:
    - {name: build_external, option: compact_input}
    - {name: build_external_full, option: full_input}
)YAML");
  for (const char* type :
       {"table_translator", "script_translator", "reverse_lookup_translator"}) {
    SCOPED_TRACE(type);
    auto engine = OpenEngine();
    the<Translator> translator(
        Translator::Require(type)->Create(Ticket(engine.get(), "lookup")));
    engine->context()->set_input("hk");
    EXPECT_EQ("好", Query(translator.get(), "hk"));
    engine->context()->set_option("full_input", true);
    engine->context()->set_input("hao");
    EXPECT_EQ("好", Query(translator.get(), "hao"));
  }
}

TEST_F(RimeBuildDictionaryTest, AlgebraGroupNamesAreNotPrismReferences) {
  WriteSchema(R"YAML(build:
  $build_dict_test:
    type: dictionary
    prism:
      $dictionary: []
      $prism: [xform/^hao$/hk/]
      $prisms: []
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  EXPECT_EQ("好", Lookup("build_dict_test", "prism", "hk"));
  EXPECT_EQ("好", Lookup("build_dict_test", "prisms", "hao"));
}

TEST_F(RimeBuildDictionaryTest, CustomCanReplaceFixedPrismWithSelections) {
  WriteSchema(string(kDefinitions) + R"YAML(lookup:
  dictionary: build_dict_test
  user_dict_mode: off
  enable_completion: false
  enable_sentence: false
  prism: zrm
)YAML");
  std::ofstream(schema_id_ + ".custom.yaml") << R"YAML(patch:
  lookup/prism: null
  lookup/prisms:
    - {name: pinyin, option: full_input}
    - {name: zrm, option: compact_input}
)YAML";
  SchemaUpdate update(schema_path_);
  ASSERT_TRUE(update.Run(&Service::instance().deployer()));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema(schema_id_));
  the<Translator> translator(Translator::Require("table_translator")
                                 ->Create(Ticket(engine.get(), "lookup")));
  EXPECT_EQ("好", Query(translator.get(), "hao"));
  engine->context()->set_option("compact_input", true);
  EXPECT_EQ("好", Query(translator.get(), "hk"));
}

TEST_F(RimeBuildDictionaryTest, TableUserEntriesWorkWithoutStaticDictionary) {
  WriteSchema(R"YAML(lookup:
  dictionary: ""
  user_dict: build_dict_encoder
  db_class: plain_userdb
  user_dict_mode: auto
  enable_completion: false
  enable_sentence: false
)YAML");
  auto engine = OpenEngine();
  the<Translator> translator(Translator::Require("table_translator")
                                 ->Create(Ticket(engine.get(), "lookup")));
  ASSERT_TRUE(translator);
  auto* table = static_cast<TableTranslator*>(translator.get());
  ASSERT_FALSE(table->dict());
  ASSERT_TRUE(table->user_dict());
  DictEntry entry;
  entry.text = "好";
  entry.custom_code = "hk ";
  ASSERT_TRUE(table->user_dict()->UpdateEntry(entry, 1));
  EXPECT_EQ("好", Query(translator.get(), "hk"));
}

TEST_F(RimeBuildDictionaryTest, BuildAllPrismsIndependentlyOfTypeOptions) {
  WriteSchema(string(kDefinitions) + R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin}
lookup:
  dictionary: build_dict_test
  prism: ${input_types}
  tag: abc
  user_dict_mode: off
  enable_completion: false
  enable_sentence: false
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  EXPECT_TRUE(std::filesystem::exists("build_dict_test.pinyin.prism.bin"));
  EXPECT_TRUE(std::filesystem::exists("build_dict_test.zrm.prism.bin"));
  for (const char* name :
       {"script_translator", "table_translator", "reverse_lookup_translator"}) {
    SCOPED_TRACE(name);
    auto engine = OpenEngine();
    the<Translator> translator(
        Translator::Require(name)->Create(Ticket(engine.get(), "lookup")));
    ASSERT_TRUE(translator);
    EXPECT_NE(string::npos, Query(translator.get(), "hao").find("好"));
    EXPECT_TRUE(Query(translator.get(), "hk").empty());
  }
}

TEST_F(RimeBuildDictionaryTest, SharedInputTypesSwitchAllTranslators) {
  WriteSchema(string(kDefinitions) + R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $zrm
    values:
      - {value: $zrm}
      - {value: $pinyin}
lookup:
  dictionary: build_dict_test
  prism: ${input_types}
  tag: abc
  user_dict_mode: off
  enable_completion: false
  enable_sentence: false
independent:
  dictionary: build_dict_test
  prism: build_external
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  for (const char* name :
       {"script_translator", "table_translator", "reverse_lookup_translator"}) {
    SCOPED_TRACE(name);
    auto engine = OpenEngine();
    the<Translator> translator(
        Translator::Require(name)->Create(Ticket(engine.get(), "lookup")));
    ASSERT_TRUE(translator);
    ASSERT_TRUE(engine->SelectSetting("input_types", {"zrm"}));
    EXPECT_EQ("好", Query(translator.get(), "hk"));
    engine->context()->set_option("full", true);
    EXPECT_EQ("好", Query(translator.get(), "hk"));
    engine->context()->set_option("full", false);
    ASSERT_TRUE(engine->SelectSetting("input_types", {"pinyin"}));
    EXPECT_FALSE(engine->context()->setting_selected("input_types", "zrm"));
    EXPECT_EQ("好", Query(translator.get(), "hao"));
    EXPECT_TRUE(Query(translator.get(), "hk").empty());
    ASSERT_TRUE(engine->SelectSetting("input_types", {"zrm"}));
    EXPECT_EQ("好", Query(translator.get(), "hk"));
  }
}

TEST_F(RimeBuildDictionaryTest, FuzzyGroupsSwitchAllTranslators) {
  WriteSchema(R"YAML(runtime_settings:
  fuzzy_types:
    mode: multiple
    default: []
    values:
      - {value: initial, label: Initial}
      - {value: final, label: Final}
build:
  $build_dict_test:
    type: dictionary
    prism:
      - fuzzy/^h/f/initial
      - fuzzy/ao$/ou/final
lookup:
  dictionary: $build_dict_test
  fuzzy: ${fuzzy_types}
  tag: abc
  user_dict_mode: off
  enable_completion: false
  enable_sentence: false
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  for (const char* name :
       {"script_translator", "table_translator", "reverse_lookup_translator"}) {
    SCOPED_TRACE(name);
    auto engine = OpenEngine();
    the<Translator> translator(
        Translator::Require(name)->Create(Ticket(engine.get(), "lookup")));
    ASSERT_TRUE(translator);
    ASSERT_TRUE(engine->SelectSetting("fuzzy_types", {}));
    EXPECT_EQ("好", Query(translator.get(), "hao"));
    EXPECT_TRUE(Query(translator.get(), "fao").empty());
    EXPECT_TRUE(Query(translator.get(), "hou").empty());
    EXPECT_TRUE(Query(translator.get(), "fou").empty());
    ASSERT_TRUE(engine->SelectSetting("fuzzy_types", {"initial"}));
    EXPECT_EQ("好", Query(translator.get(), "fao"));
    EXPECT_TRUE(Query(translator.get(), "fou").empty());
    ASSERT_TRUE(engine->SelectSetting("fuzzy_types", {"final"}));
    EXPECT_EQ("好", Query(translator.get(), "hou"));
    EXPECT_TRUE(Query(translator.get(), "fao").empty());
    EXPECT_TRUE(Query(translator.get(), "fou").empty());
    ASSERT_TRUE(engine->SelectSetting("fuzzy_types", {"initial", "final"}));
    EXPECT_EQ("好", Query(translator.get(), "fou"));
    ASSERT_TRUE(engine->SelectSetting("fuzzy_types", {}));
    EXPECT_EQ("好", Query(translator.get(), "hao"));
    EXPECT_TRUE(Query(translator.get(), "fou").empty());
  }
}

TEST_F(RimeBuildDictionaryTest, RejectsInvalidTypeOptions) {
  for (const char* options : {"[{value: $zrm}, {value: $zrm}]", "[]"}) {
    WriteSchema(string(kDefinitions) +
                "runtime_settings:\n  input_types:\n"
                "    type: prism\n    mode: single\n    values: " +
                options +
                "\nlookup:\n  dictionary: build_dict_test\n"
                "  prism: ${input_types}\n");
    EXPECT_FALSE(DictCompiler::CompileDictionaries(schema_path_));
  }
}

TEST_F(RimeBuildDictionaryTest, IncludedBuildIsIndependentOfPatchedInputTypes) {
  std::ofstream("build_dict_catalog.yaml") << kDefinitions;
  WriteSchema(R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $zrm
    values:
      - {value: $zrm}
build:
  __include: build_dict_catalog:/build
lookup:
  dictionary: build_dict_test
  prism: ${input_types}
)YAML");
  std::ofstream(schema_id_ + ".custom.yaml") << R"YAML(patch:
  runtime_settings/input_types/default: $pinyin
  runtime_settings/input_types/values:
    - {value: $pinyin, label: Full}
)YAML";
  SchemaUpdate update(schema_path_);
  const bool deployed = update.Run(&Service::instance().deployer());
  std::remove("build_dict_catalog.yaml");
  ASSERT_TRUE(deployed);
  EXPECT_TRUE(std::filesystem::exists("build_dict_test.pinyin.prism.bin"));
  EXPECT_TRUE(std::filesystem::exists("build_dict_test.zrm.prism.bin"));
}

TEST_F(RimeBuildDictionaryTest, SharedPrismsLoadOnFirstSelection) {
  WriteSchema(string(kDefinitions) + R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin}
      - {value: $zrm}
translator:
  dictionary: build_dict_test
  prism: ${input_types}
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  the<Dictionary> dict(Dictionary::Require("dictionary")
                           ->Create(Ticket(engine.get(), "translator")));
  ASSERT_TRUE(dict);
  ASSERT_TRUE(dict->Load());
  ASSERT_TRUE(dict->SetPrism("zrm"));
  EXPECT_TRUE(dict->prism()->IsOpen());
  const auto selected = dict->prism();
  EXPECT_FALSE(dict->SetPrism("missing"));
  EXPECT_EQ(selected, dict->prism());
  ASSERT_TRUE(dict->SetPrism("pinyin"));
  ASSERT_TRUE(dict->SetPrism("zrm"));
  EXPECT_EQ(selected, dict->prism());
}

TEST_F(RimeBuildDictionaryTest, MissingUnselectedPrismDoesNotBlockStartup) {
  WriteSchema(string(kDefinitions) + R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin}
      - {value: $zrm}
engine:
  segmentors: [abc_segmentor]
  translators: [script_translator]
translator:
  dictionary: build_dict_test
  prism: ${input_types}
  user_dict_mode: off
  enable_completion: false
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  ASSERT_TRUE(std::filesystem::remove("build_dict_test.zrm.prism.bin"));
  auto engine = OpenEngine();
  ASSERT_TRUE(engine->context()->setting_selected("input_types", "pinyin"));
  engine->context()->set_input("hao");
  ASSERT_TRUE(engine->context()->HasMenu());
  EXPECT_FALSE(engine->SelectSetting("input_types", {"zrm"}));
  EXPECT_TRUE(engine->context()->setting_selected("input_types", "pinyin"));
  EXPECT_EQ("hao", engine->context()->input());
  EXPECT_TRUE(engine->context()->HasMenu());
  // Mapping an empty file can throw instead of returning a failed load.
  {
    std::ofstream empty("build_dict_test.zrm.prism.bin");
  }
  EXPECT_FALSE(engine->SelectSetting("input_types", {"zrm"}));
  EXPECT_TRUE(engine->context()->setting_selected("input_types", "pinyin"));
  EXPECT_TRUE(engine->context()->HasMenu());
}

TEST_F(RimeBuildDictionaryTest, RejectsPrismWithMissingSupplement) {
  const string settings = string(kDefinitions) + R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values: [{value: $pinyin}, {value: $zrm}]
translator:
  dictionary: $build_dict_test
  prism: ${input_types}
  user_dict_mode: off
reverse_lookup:
  dictionary: $build_dict_test
  prism: ${input_types}
)YAML";
  WriteSchema(settings);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  {
    Prism invalid(path("build_dict_test.zrm.prism.bin"));
    ASSERT_TRUE(invalid.Build(Syllabary{"hao", "ni"}, nullptr, 0, 0, true));
    ASSERT_TRUE(invalid.Save());
  }
  for (const char* translator :
       {"script_translator", "reverse_lookup_translator"}) {
    SCOPED_TRACE(translator);
    WriteSchema(settings + "engine:\n  translators: [" + translator + "]\n");
    auto engine = OpenEngine();
    EXPECT_FALSE(engine->SelectSetting("input_types", {"zrm"}));
    EXPECT_TRUE(engine->context()->setting_selected("input_types", "pinyin"));
  }
}

TEST_F(RimeBuildDictionaryTest, ValidatesDefaultReverseLookupNamespace) {
  WriteSchema(string(kDefinitions) + R"YAML(engine:
  translators: [reverse_lookup_translator]
reverse_lookup:
  dictionary: $build_dict_test
  prism: ${missing_group}
)YAML");
  EXPECT_FALSE(DictCompiler::CompileDictionaries(schema_path_));
}

TEST_F(RimeBuildDictionaryTest, RejectsMissingPrismDefinition) {
  WriteSchema(string(kDefinitions) + R"YAML(runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $missing
    values:
      - {value: $missing}
lookup:
  dictionary: build_dict_test
  prism: ${input_types}
)YAML");
  EXPECT_FALSE(DictCompiler::CompileDictionaries(schema_path_));
}

TEST_F(RimeBuildDictionaryTest,
       DifferentSchemasReuseIdenticalDictionaryOutputs) {
  WriteSchema(kDefinitions);
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  vector<std::pair<path, std::filesystem::file_time_type>> times;
  for (const char* suffix :
       {".table.bin", ".reverse.bin", ".pinyin.prism.bin", ".zrm.prism.bin"}) {
    path file{string("build_dict_test") + suffix};
    times.emplace_back(file, std::filesystem::last_write_time(file));
  }
  Config other;
  ASSERT_TRUE(other.LoadFromFile(schema_path_));
  other.SetString("schema/schema_id", "build_dict_reuse");
  const path second{"build_dict_reuse.schema.yaml"};
  ASSERT_TRUE(other.SaveToFile(second));
  const bool compiled = DictCompiler::CompileDictionaries(second);
  std::filesystem::remove(second);
  ASSERT_TRUE(compiled);
  for (const auto& item : times)
    EXPECT_EQ(item.second, std::filesystem::last_write_time(item.first))
        << item.first;
}

TEST_F(RimeBuildDictionaryTest, SymbolicSettingBindsEachDictionary) {
  WriteSchema(string(kDefinitions) + R"YAML(runtime_settings:
  layout:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin, label: Full}
      - {value: $zrm, label: Compact}
first:
  dictionary: $build_dict_test
  prism: ${layout}
  user_dict_mode: off
second:
  dictionary: $build_dict_other
  prism: ${layout}
  user_dict_mode: off
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  the<Translator> first(Translator::Require("script_translator")
                            ->Create(Ticket(engine.get(), "first")));
  the<Translator> second(Translator::Require("script_translator")
                             ->Create(Ticket(engine.get(), "second")));
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  ASSERT_TRUE(engine->SelectSetting("layout", {"zrm"}));
  EXPECT_EQ("好", Query(first.get(), "hk"));
  EXPECT_EQ("号", Query(second.get(), "hx"));
  EXPECT_TRUE(Query(first.get(), "hx").empty());
  EXPECT_TRUE(Query(second.get(), "hk").empty());
  ASSERT_TRUE(engine->SelectSetting("layout", {"pinyin"}));
  EXPECT_EQ("好", Query(first.get(), "hao"));
  EXPECT_EQ("号", Query(second.get(), "hao"));
}

TEST_F(RimeBuildDictionaryTest, UserDictionaryModeChangesDuringComposition) {
  WriteSchema(string(kDefinitions) + R"YAML(runtime_settings:
  learning:
    mode: single
    default: off
    values:
      - {value: off, label: Off}
      - {value: manual, label: Manual}
      - {value: auto, label: Auto}
engine:
  segmentors: [abc_segmentor]
  translators: [script_translator]
translator:
  dictionary: $build_dict_test
  prism: $pinyin
  user_dict: build_dict_encoder
  db_class: plain_userdb
  user_dict_mode: ${learning}
  enable_completion: false
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  ASSERT_TRUE(engine->SelectSetting("learning", {"off"}));
  auto* context = engine->context();
  context->set_input("hao");
  auto language = [context]() {
    auto phrase = As<Phrase>(
        Candidate::GetGenuineCandidate(context->GetSelectedCandidate()));
    return phrase && phrase->language() ? phrase->language()->name() : string();
  };
  EXPECT_EQ("build_dict_test", language());
  ASSERT_TRUE(engine->SelectSetting("learning", {"manual"}));
  EXPECT_EQ("hao", context->input());
  EXPECT_EQ("build_dict_encoder", language());
  ASSERT_TRUE(engine->SelectSetting("learning", {"auto"}));
  EXPECT_EQ("build_dict_encoder", language());
  ASSERT_TRUE(engine->SelectSetting("learning", {"off"}));
  EXPECT_EQ("build_dict_test", language());
}

TEST_F(RimeBuildDictionaryTest, ReloadKeepsAWriterInEachEngine) {
  WriteSchema(string(kDefinitions) + R"YAML(runtime_settings:
  correction:
    mode: boolean
engine:
  segmentors: [abc_segmentor]
  translators: [script_translator]
translator:
  dictionary: $build_dict_test
  prism: $pinyin
  user_dict_mode: auto
  enable_correction: ${correction}
  enable_completion: false
)YAML");
  Config config;
  ASSERT_TRUE(config.LoadFromFile(schema_path_));
  ASSERT_TRUE(config.SetString("translator/user_dict", schema_id_));
  ASSERT_TRUE(config.SaveToFile(schema_path_));
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  the<Config> user(Config::Require("user_config")->Create("user"));
  const string setting_path = "var/type_groups/" + schema_id_;
  ASSERT_TRUE(user->SetItem(setting_path, nullptr));
  BOOST_SCOPE_EXIT_ALL(&) {
    user->SetItem(setting_path, nullptr);
    user->Save();
    std::error_code error;
    std::filesystem::remove_all(path{schema_id_ + ".userdb"}, error);
  };

  auto first = OpenEngine();
  auto second = OpenEngine();
  const auto memory = [](Engine* engine) {
    auto candidate = engine->context()->GetSelectedCandidate();
    auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(candidate));
    return phrase ? Memory::FindManualSource(engine, phrase->language())
                  : nullptr;
  };
  first->context()->set_input("hao");
  second->context()->set_input("hao");
  auto* first_memory = memory(first.get());
  auto* second_memory = memory(second.get());
  ASSERT_TRUE(first_memory && second_memory);
  EXPECT_EQ(first_memory, first_memory->UserDbWriter());
  EXPECT_EQ(second_memory, second_memory->UserDbWriter());

  ASSERT_TRUE(first->SelectSetting("correction", {"true"}));
  auto* replacement = memory(first.get());
  ASSERT_TRUE(replacement);
  EXPECT_EQ(replacement, replacement->UserDbWriter());
  EXPECT_EQ(second_memory, second_memory->UserDbWriter());
}

TEST_F(RimeBuildDictionaryTest, DeploysDictionaryAndCharsetSettingChoices) {
  constexpr auto kAttributes = "build_setting_chars";
  std::ofstream(string(kAttributes) + ".tsv") << "好\ta\n号\tT\n";
  BOOST_SCOPE_EXIT_ALL(&) {
    std::remove((string(kAttributes) + ".tsv").c_str());
    std::remove((string(kAttributes) + ".rewrite.bin").c_str());
  };
  WriteSchema(string(kDefinitions) + R"YAML(  $build_setting_chars:
    type: rewrite
    files: [build_setting_chars.tsv]
runtime_settings:
  source:
    type: dictionary
    mode: single
    values: [{value: $build_dict_test}, {value: $build_dict_other}]
  policy:
    mode: single
    values: [{value: all_chars}, {value: common_chars}]
all_chars:
  data: $build_setting_chars
  rules: []
common_chars:
  data: $build_setting_chars
  rules: [{option: "true", base: a}]
engine:
  segmentors: [abc_segmentor]
  translators: [script_translator]
translator:
  dictionary: ${source}
  prism: $pinyin
  charset: ${policy}
  user_dict_mode: off
  enable_completion: false
)YAML");
  Config config;
  ASSERT_TRUE(config.LoadFromFile(schema_path_));
  ASSERT_TRUE(ValidateSchemaResources(&config));
  ASSERT_TRUE(
      config.SetItem("build/$build_dict_other/prism", New<ConfigMap>()));
  EXPECT_FALSE(ValidateSchemaResources(&config));
  ASSERT_TRUE(SchemaUpdate(schema_path_).Run(&Service::instance().deployer()));

  the<Config> user(Config::Require("user_config")->Create("user"));
  const string setting_path = "var/type_groups/" + schema_id_;
  ASSERT_TRUE(user->SetItem(setting_path, nullptr));
  BOOST_SCOPE_EXIT_ALL(&) {
    user->SetItem(setting_path, nullptr);
    user->Save();
  };
  auto engine = OpenEngine();
  auto* context = engine->context();
  const auto candidate = [context] {
    auto result = context->GetSelectedCandidate();
    return result ? result->text() : string();
  };
  context->set_input("hao");
  EXPECT_EQ("好", candidate());
  ASSERT_TRUE(engine->SelectSetting("source", {"build_dict_other"}));
  EXPECT_EQ("号", candidate());
  ASSERT_TRUE(engine->SelectSetting("policy", {"common_chars"}));
  EXPECT_NE("号", candidate());
  ASSERT_TRUE(engine->SelectSetting("policy", {"all_chars"}));
  EXPECT_EQ("号", candidate());
}

TEST_F(RimeBuildDictionaryTest, FailedUserDictionaryReloadPreservesSetting) {
  class FaultDb : public Db::Component {
   public:
    Db* Create(const string& name) override {
      if (fail)
        throw std::runtime_error("injected user dictionary failure");
      return Db::Require("plain_userdb")->Create(name);
    }
    bool fail = true;
  };
  auto* fault = new FaultDb;
  auto& registry = Registry::instance();
  registry.Register("setting_fault_userdb", fault);
  BOOST_SCOPE_EXIT_ALL(&) {
    registry.Unregister("setting_fault_userdb");
  };

  WriteSchema(string(kDefinitions) + R"YAML(
runtime_settings:
  learning:
    mode: single
    default: off
    values: [{value: off}, {value: auto}]
engine:
  segmentors: [abc_segmentor]
  translators: [script_translator]
translator:
  dictionary: $build_dict_test
  prism: $pinyin
  user_dict: setting_reload_fault
  db_class: setting_fault_userdb
  user_dict_mode: ${learning}
  enable_completion: false
)YAML");
  ASSERT_TRUE(DictCompiler::CompileDictionaries(schema_path_));
  auto engine = OpenEngine();
  ASSERT_TRUE(engine->SelectSetting("learning", {"off"}));
  auto* context = engine->context();
  context->set_input("hao");
  ASSERT_TRUE(context->HasMenu());

  EXPECT_FALSE(engine->SelectSetting("learning", {"auto"}));
  EXPECT_TRUE(context->setting_selected("learning", "off"));
  EXPECT_EQ("hao", context->input());
  EXPECT_TRUE(context->HasMenu());
  the<Config> user(Config::Require("user_config")->Create("user"));
  const string path = "var/type_groups/" + schema_id_ + "/learning";
  string persisted;
  ASSERT_TRUE(user->GetString(path, &persisted));
  EXPECT_EQ("off", persisted);

  fault->fail = false;
  ASSERT_TRUE(engine->SelectSetting("learning", {"auto"}));
  EXPECT_TRUE(context->setting_selected("learning", "auto"));
  EXPECT_EQ("hao", context->input());
  EXPECT_TRUE(context->HasMenu());
  ASSERT_TRUE(user->GetString(path, &persisted));
  EXPECT_EQ("auto", persisted);
  ASSERT_TRUE(user->SetItem(path, nullptr));
  EXPECT_TRUE(user->Save());
}
