//
// Copyright RIME Developers
// Distributed under the BSD License
//

#include <gtest/gtest.h>
#include <rime/candidate.h>
#include <rime/component.h>
#include <rime/deployer.h>
#include <rime/dict/auxiliary_key_index.h>
#include <rime/dict/level_db.h>
#include <rime/dict/prism.h>
#include <rime/dict/schema_resource_validation.h>
#include <rime/dict/user_db.h>
#include <rime/dict/userdb_tsv.h>
#include <rime/dict/rewrite_store.h>
#include <rime/context.h>
#include <rime/menu.h>
#include <rime/engine.h>
#include <rime/gear/charset_policy.h>
#include <rime/segmentation.h>
#include <rime/lever/build_compiler.h>
#include <rime/lever/deployment_tasks.h>
#include <rime/lever/user_dict_manager.h>
#include <rime/key_event.h>
#include <rime/service.h>
#include <rime_api.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include "rime/config/config_component.h"
#include "rime/registry.h"

namespace fs = std::filesystem;
using namespace rime;

class RimeDeploymentTasksTest : public ::testing::Test {
 protected:
  RimeDeploymentTasksTest() = default;

  void CleanUp() {
    std::error_code ec;
    fs::remove("installation.yaml", ec);
  }
  void SetUp() override { CleanUp(); }
  void TearDown() override { CleanUp(); }
};

TEST_F(RimeDeploymentTasksTest, InstallationUpdate) {
  Registry& r = Registry::instance();
  r.Register("installation_update", new Component<InstallationUpdate>);
  // initialization
  string sync_dir;
  {
    rime::Deployer deployer;
    deployer.distribution_code_name = "rime-test";
    deployer.distribution_name = "rime-test";
    deployer.distribution_version = "1.0.0";
    EXPECT_TRUE(
        deployer.RunTask("installation_update", rime::TaskInitializer()));
    Config config;
    EXPECT_TRUE(config.LoadFromFile(path("installation.yaml")));
    EXPECT_EQ(config["distribution_code_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_version"].ToString(), "1.0.0");
    EXPECT_TRUE(config.HasKey("backup_config_files"));
    EXPECT_TRUE(config.HasKey("install_time"));
    EXPECT_TRUE(config.HasKey("installation_id"));
    EXPECT_TRUE(config.HasKey("rime_version"));
    EXPECT_TRUE(config.HasKey("sync_dir"));
    sync_dir = config["sync_dir"].ToString();
    EXPECT_EQ(path(sync_dir), path(".") / "sync");
    EXPECT_FALSE(config.HasKey("update_time"));
  }
  // update
  string update_time;
  {
    rime::Deployer deployer;
    deployer.distribution_code_name = "rime-test";
    deployer.distribution_name = "rime-test";
    deployer.distribution_version = "2.0.0";
    EXPECT_TRUE(
        deployer.RunTask("installation_update", rime::TaskInitializer()));
    Config config;
    EXPECT_TRUE(config.LoadFromFile(path("installation.yaml")));
    EXPECT_EQ(config["distribution_code_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_version"].ToString(), "2.0.0");
    EXPECT_TRUE(config.HasKey("backup_config_files"));
    EXPECT_TRUE(config.HasKey("install_time"));
    EXPECT_TRUE(config.HasKey("installation_id"));
    EXPECT_TRUE(config.HasKey("rime_version"));
    EXPECT_TRUE(config.HasKey("sync_dir"));
    EXPECT_EQ(config["sync_dir"].ToString(), sync_dir);
    EXPECT_TRUE(config.HasKey("update_time"));
    update_time = config["update_time"].ToString();
    EXPECT_TRUE(!update_time.empty());
  }
  // no update
  {
    rime::Deployer deployer;
    deployer.distribution_code_name = "rime-test";
    deployer.distribution_name = "rime-test";
    deployer.distribution_version = "2.0.0";
    EXPECT_TRUE(
        deployer.RunTask("installation_update", rime::TaskInitializer()));
    Config config;
    EXPECT_TRUE(config.LoadFromFile(path("installation.yaml")));
    EXPECT_EQ(config["update_time"].ToString(), update_time);
    EXPECT_TRUE(config.HasKey("sync_dir"));
    EXPECT_EQ(config["sync_dir"].ToString(), sync_dir);
  }
}

TEST_F(RimeDeploymentTasksTest, InstallationUpdateRecover) {
  Registry& r = Registry::instance();
  r.Register("installation_update", new Component<InstallationUpdate>);
  // write a corrupted installation.yaml
  {
    std::ofstream fout("installation.yaml");
    fout << "|\n  abc";  // root node is a scalar
    fout.close();
    Config config;
    config.LoadFromFile(path("installation.yaml"));
    EXPECT_TRUE(config.IsValue(""));
  }
  {
    rime::Deployer deployer;
    deployer.distribution_code_name = "rime-test";
    deployer.distribution_name = "rime-test";
    deployer.distribution_version = "2.0.0";
    EXPECT_TRUE(
        deployer.RunTask("installation_update", rime::TaskInitializer()));
    Config config;
    EXPECT_TRUE(config.LoadFromFile(path("installation.yaml")));
    EXPECT_EQ(config["distribution_code_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_name"].ToString(), "rime-test");
    EXPECT_EQ(config["distribution_version"].ToString(), "2.0.0");
    EXPECT_TRUE(config.HasKey("backup_config_files"));
    EXPECT_TRUE(config.HasKey("install_time"));
    EXPECT_TRUE(config.HasKey("installation_id"));
    EXPECT_TRUE(config.HasKey("rime_version"));
    EXPECT_TRUE(config.HasKey("sync_dir"));
    EXPECT_FALSE(config.HasKey("update_time"));  // as if it is newly installed
  }
}

class RimeWorkspacePrismTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fs::remove_all(root_);
    fs::create_directories(root_);
    Initialize(root_, root_ / "build");
    std::ofstream(root_ / "default.yaml") << R"YAML(config_version: "1"
schema_list:
  - schema: workspace_prism_main
)YAML";
    std::ofstream(root_ / "workspace_prism.dict.yaml") << R"YAML(---
name: workspace_prism
version: "1"
...
你	ni	100
)YAML";
    std::ofstream(root_ / "workspace_prism_main.schema.yaml") << R"YAML(schema:
  schema_id: workspace_prism_main
  version: "1"
  dependencies: [workspace_prism_sub]
build:
  $workspace_prism:
    type: dictionary
    prism:
      $shared: [xform/^ni$/ab/]
)YAML";
  }

  void TearDown() override {
    Initialize(path{"."}, path{"."});
    fs::remove_all(root_);
  }

  static void Initialize(const path& data, const path& staging) {
    auto* api = rime_get_api();
    api->finalize();
    const auto data_dir = data.to_utf8_string();
    const auto staging_dir = staging.to_utf8_string();
    RIME_STRUCT(RimeTraits, traits);
    traits.shared_data_dir = traits.user_data_dir = traits.prebuilt_data_dir =
        data_dir.c_str();
    traits.staging_dir = staging_dir.c_str();
    api->initialize(&traits);
  }

  void WriteSecondSchema(const char* shared_spelling) {
    std::ofstream(root_ / "workspace_prism_sub.schema.yaml") << R"YAML(schema:
  schema_id: workspace_prism_sub
  version: "1"
build:
  $workspace_prism:
    type: dictionary
    prism:
      $standalone: [xform/^ni$/jt/]
      $shared: [xform/^ni$/)YAML" << shared_spelling << "/]\n";
  }

  Deployer& deployer_ = Service::instance().deployer();
  const fs::path root_ = fs::absolute("workspace_prism_test");
};

TEST_F(RimeWorkspacePrismTest, SyncsOnlyReferencedNativeUserDictionaries) {
  const auto build = root_ / "build";
  fs::create_directories(build);
  std::ofstream(build / "default.yaml") << R"YAML(schema_list:
  - schema: one
  - schema: two
)YAML";
  std::ofstream(build / "one.schema.yaml") << R"YAML(engine:
  translators:
    - script_translator
    - name: english_translator@english
      when: ascii_mode
    - script_translator@disabled
    - lua_translator@statistics
translator:
  dictionary: shared.extra
  word_sources: [mixed_words, fixed_words]
mixed_words:
  dictionary: words
  user_dict: en_mixed
fixed_words:
  dictionary: fixed
  user_dict_mode: off
english:
  dictionary: words
  user_dict: en
  user_dict_mode: manual
  literal:
    dictionary: words
    user_dict: unused
disabled:
  user_dict: disabled
  user_dict_mode: off
statistics:
  user_dict: stats
unused:
  user_dict: unused
)YAML";
  std::ofstream(build / "two.schema.yaml") << R"YAML(engine:
  translators:
    - script_translator@another
    - table_translator@missing
    - table_translator@plain
another:
  user_dict: shared
missing:
  user_dict: missing
plain:
  user_dict: plain
  db_class: plain_userdb
)YAML";

  using RankDb = UserDbWrapper<LevelDb>;
  const auto names = {"shared",   "en",     "en_mixed", "stats",
                      "disabled", "unused", "plain"};
  for (const string name : names) {
    RankDb db(root_ / (name + ".userdb"), name);
    ASSERT_TRUE(db.Open());
    if (name == "stats") {
      const string key = "statistics/day/20261126/commit_length/1 \t12345678";
      ASSERT_TRUE(db.Update(key, "c=12 d=0 t=0"));
    } else {
      ASSERT_TRUE(db.Update("ni \t你", "1,0,0,0,0"));
    }
    ASSERT_TRUE(db.Close());
  }

  Deployer sync_deployer;
  sync_deployer.user_data_dir = root_;
  sync_deployer.staging_dir = build;
  sync_deployer.prebuilt_data_dir = root_;
  sync_deployer.sync_dir = root_ / "sync";
  sync_deployer.user_id = "sync-test";
  UserDictManager manager(&sync_deployer);
  ASSERT_TRUE(manager.SynchronizeAll());
  const auto snapshots = sync_deployer.user_data_sync_dir();
  EXPECT_TRUE(fs::exists(snapshots / "shared.userdb.tsv"));
  EXPECT_TRUE(fs::exists(snapshots / "en.userdb.tsv"));
  EXPECT_TRUE(fs::exists(snapshots / "en_mixed.userdb.tsv"));
  for (const string name : {"stats", "disabled", "unused", "plain", "missing"})
    EXPECT_FALSE(fs::exists(snapshots / (name + ".userdb.tsv")));
  EXPECT_FALSE(manager.Synchronize("stats"));

  RankDb stats(root_ / "stats.userdb", "stats");
  ASSERT_TRUE(stats.OpenReadOnly());
  string value;
  ASSERT_TRUE(stats.Fetch("statistics/day/20261126/commit_length/1 \t12345678",
                          &value));
  EXPECT_EQ("c=12 d=0 t=0", value);
  ASSERT_TRUE(stats.Close());
}

TEST_F(RimeWorkspacePrismTest, SyncsDenormalWeightsAndPreservesManualOrder) {
  Deployer sync;
  sync.user_data_dir = sync.prebuilt_data_dir = root_;
  const auto build = root_ / "build";
  sync.staging_dir = build;
  sync.sync_dir = root_ / "sync";
  sync.user_id = "local";
  fs::create_directories(build);
  std::ofstream(build / "default.yaml") << "schema_list: [{schema: one}]\n";
  std::ofstream(build / "one.schema.yaml")
      << "engine: {translators: [script_translator]}\ntranslator: {user_dict: "
         "zc}\n";

  UserDbWrapper<LevelDb> db(root_ / "zc.userdb", "zc");
  ASSERT_TRUE(db.Open());
  ASSERT_TRUE(db.MetaUpdate("/tick", "8"));
  ASSERT_TRUE(db.Update("ni \t你", "3,9.88131e-324,8,0,0"));
  ASSERT_TRUE(db.Close());
  const fs::path remote = sync.sync_dir / "remote";
  fs::create_directories(remote);
  UserDictManager manager(&sync);
  const fs::path snapshot = sync.user_data_sync_dir() / "zc.userdb.tsv";
  // 同一份快照用两种换行重复同步，不依赖测试机的文本模式。
  for (const char* eol : {"\r\n", "\n"}) {
    SCOPED_TRACE(eol[0] == '\r' ? "CRLF" : "LF");
    std::ofstream(remote / "zc.userdb.tsv", std::ios::binary)
        << "#@/value_fields\tcommits,dynamic,last_tick,position,manual_stamp"
        << eol << "#@/db_name\tzc" << eol << "#@/db_type\tuserdb" << eol
        << "#@/user_id\tremote" << eol << "#@/rime_version\t1.18.0" << eol
        << "#@/userdb_format\tuserdb-v1" << eol << "#@/manual_clock\t5" << eol
        << "#@/tick\t8" << eol << "#@/record_count\t1" << eol
        << "ce shi\t测试\t-2,5.45605e-314,8,2,5" << eol;
    ASSERT_TRUE(manager.Synchronize("zc"));
    size_t count = 0;
    ASSERT_TRUE(userdb_tsv::ValidateSnapshot(snapshot, &count));
    EXPECT_EQ(2u, count);
    std::ifstream in(snapshot);
    const string content((std::istreambuf_iterator<char>(in)), {});
    EXPECT_NE(string::npos, content.find("ni\t你\t3,0,8,0,0\n"));
    EXPECT_NE(string::npos, content.find("ce shi\t测试\t-2,0,8,2,5\n"));
  }
  ASSERT_TRUE(db.OpenReadOnly());
  string value;
  ASSERT_TRUE(db.Fetch("ce shi \t测试", &value));
  EXPECT_EQ("-2,0,8,2,5", value);
  ASSERT_TRUE(db.Close());
}

TEST_F(RimeWorkspacePrismTest, SharesPrismOnlyWhenAlgebraMatches) {
  WriteSecondSchema("ab");
  WorkspaceUpdate update;
  ASSERT_TRUE(update.Run(&deployer_));

  const path shared_path =
      deployer_.staging_dir / "workspace_prism.shared.prism.bin";
  const path standalone_path =
      deployer_.staging_dir / "workspace_prism.standalone.prism.bin";
  ASSERT_TRUE(fs::exists(shared_path));
  EXPECT_FALSE(fs::exists(standalone_path));
  EXPECT_FALSE(
      fs::exists(deployer_.staging_dir / "workspace_prism_sub.schema.yaml"));

  std::ofstream(root_ / "default.custom.yaml") << R"YAML(patch:
  schema_list:
    - schema: workspace_prism_main
    - schema: workspace_prism_sub
)YAML";
  ASSERT_TRUE(update.Run(&deployer_));
  {
    Prism shared(shared_path);
    Prism standalone(standalone_path);
    ASSERT_TRUE(shared.Load());
    ASSERT_TRUE(standalone.Load());
    EXPECT_TRUE(shared.HasKey("ab"));
    EXPECT_TRUE(standalone.HasKey("jt"));
  }
  const auto last_build = fs::last_write_time(shared_path);
  std::ofstream(root_ / "workspace_prism_main.custom.yaml")
      << "patch:\n  menu/page_size: 7\n";
  ASSERT_TRUE(update.Run(&deployer_));
  EXPECT_EQ(last_build, fs::last_write_time(shared_path));

  const auto second_schema = root_ / "workspace_prism_sub.schema.yaml";
  const auto old_time = fs::last_write_time(second_schema);
  WriteSecondSchema("cd");
  fs::last_write_time(second_schema, old_time + std::chrono::seconds(2));
  EXPECT_FALSE(update.Run(&deployer_));
  EXPECT_EQ(last_build, fs::last_write_time(shared_path));
  Prism shared(shared_path);
  ASSERT_TRUE(shared.Load());
  EXPECT_TRUE(shared.HasKey("ab"));
  EXPECT_FALSE(shared.HasKey("cd"));
}

TEST_F(RimeWorkspacePrismTest, RewriteKeyValueResourceWithoutFilter) {
  std::ofstream(root_ / "charset.tsv") << "# charset\n一\tTabfghjtu\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  build/$charset:
    type: rewrite
    files: [charset.tsv]
)YAML";
  WorkspaceUpdate update;
  ASSERT_TRUE(update.Run(&deployer_));
  ASSERT_TRUE(fs::exists(deployer_.staging_dir / "charset.rewrite.bin"));
  EXPECT_FALSE(RewriteResource::Require("../charset"));
  auto resource = RewriteResource::Require("charset");
  ASSERT_TRUE(resource);
  EXPECT_EQ(resource, RewriteResource::Require("charset"));
  string value;
  ASSERT_TRUE(resource->LookupFirst("一", &value));
  EXPECT_EQ("Tabfghjtu", value);
  vector<string> values;
  ASSERT_TRUE(resource->Lookup("一", &values));
  EXPECT_EQ((vector<string>{"Tabfghjtu"}), values);
  EXPECT_FALSE(resource->LookupFirst("丁", &value));
  EXPECT_TRUE(value.empty());

  std::ofstream(root_ / "charset.tsv") << "一\tfgju\n";
  ASSERT_TRUE(update.Run(&deployer_));
  ASSERT_TRUE(resource->LookupFirst("一", &value));
  EXPECT_EQ("fgju", value);
}

TEST_F(RimeWorkspacePrismTest, CharsetPolicyRulesAndExemptions) {
  std::ofstream(root_ / "charset.tsv") << "你\ta\n妳\tT\n𰻞\tT\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  build/$charset:
    type: rewrite
    files: [charset.tsv]
)YAML";
  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  std::ofstream(root_ / "policy.yaml") << R"YAML(charset:
  data: charset
  exclude_tags: [reverse]
  rules:
    - option: small
      base: a
      addlist: ["𰻞"]
    - options: [traditional, alternate]
      base: T
      blacklist: ["𰻞"]
missing:
  data: missing_charset
  rules:
    - option: true
      base: a
)YAML";
  Config config;
  ASSERT_TRUE(config.LoadFromFile(root_ / "policy.yaml"));
  auto policy = CharsetPolicy::Load(&config, "charset");
  ASSERT_TRUE(policy);
  Context context;
  EXPECT_FALSE(policy->Bind(&context));
  context.set_option("small", true);
  auto checker = policy->Bind(&context);
  ASSERT_TRUE(checker);
  EXPECT_TRUE(checker("你"));
  EXPECT_TRUE(checker("𰻞"));
  EXPECT_FALSE(checker("妳"));
  EXPECT_FALSE(checker("丁"));
  EXPECT_TRUE(checker("妳好"));
  EXPECT_TRUE(checker("abc"));
  EXPECT_TRUE(checker("😊"));
  context.set_option("alternate", true);
  auto combined = policy->Bind(&context);
  ASSERT_TRUE(combined);
  EXPECT_TRUE(combined("你"));
  EXPECT_TRUE(combined("妳"));
  EXPECT_FALSE(combined("𰻞"));
  EXPECT_TRUE(checker("𰻞"));  // Existing queries retain their rule snapshot.
  context.set_option("alternate", false);
  std::ofstream(root_ / "charset.tsv") << "妳\ta\n丁\ta\n";
  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  auto reloaded = policy->Bind(&context);
  ASSERT_TRUE(reloaded);
  EXPECT_TRUE(reloaded("妳"));
  EXPECT_TRUE(reloaded("丁"));  // A previously absent entry is now present.
  EXPECT_FALSE(checker("妳"));
  EXPECT_FALSE(checker("丁"));
  EXPECT_TRUE(reloaded("妳"));
  Segment reverse;
  reverse.tags.insert("reverse");
  EXPECT_FALSE(policy->Bind(&context, &reverse));
  auto missing = CharsetPolicy::Load(&config, "missing");
  ASSERT_TRUE(missing);
  EXPECT_FALSE(missing->Bind(&context));
}

TEST_F(RimeWorkspacePrismTest, CharsetFiltersBeforeScriptSentenceSearch) {
  std::ofstream(root_ / "workspace_prism.dict.yaml") << R"YAML(---
name: workspace_prism
version: "1"
...
妳	ni	1000
你	ni	100
)YAML";
  std::ofstream(root_ / "charset.tsv") << "你\ta\n妳\tT\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  engine/processors: [speller, selector, express_editor]
  engine/segmentors: [abc_segmentor]
  engine/translators: [script_translator]
  translator:
    dictionary: workspace_prism
    prism: shared
    user_dict_mode: off
    charset: charset
    max_homophones: 1
    enable_completion: false
  build/$charset:
    type: rewrite
    files: [charset.tsv]
  charset:
    data: charset
    rules:
      - option: small
        base: a
)YAML";
  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  auto* api = rime_get_api();
  auto session = api->create_session();
  ASSERT_NE(0, session);
  ASSERT_TRUE(api->select_schema(session, "workspace_prism_main"));
  api->set_option(session, "small", true);
  ASSERT_TRUE(api->process_key(session, 'a', 0));
  ASSERT_TRUE(api->process_key(session, 'b', 0));
  auto* context = Service::instance().GetSession(session)->context();
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("你", context->GetSelectedCandidate()->text());
  ASSERT_TRUE(api->process_key(session, 'a', 0));
  ASSERT_TRUE(api->process_key(session, 'b', 0));
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("你你", context->GetSelectedCandidate()->text());
  api->set_option(session, "small", false);
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("妳妳", context->GetSelectedCandidate()->text());
  api->destroy_session(session);
}

TEST_F(RimeWorkspacePrismTest, CharsetAndReverseLookupHaveDifferentScopes) {
  std::ofstream(root_ / "workspace_prism.dict.yaml", std::ios::app)
      << "妳\tni\t1000\n好\thao\t100\n吗\tma\t100\n"
         "你好\tni hao\t10000\n妳好\tni hao\t100\n";
  std::ofstream(root_ / "strokes.dict.yaml")
      << "---\nname: strokes\nversion: '1'\n...\n妳\tx\t1\n你\ty\t1\n";
  std::ofstream(root_ / "charset.tsv") << "你\ta\n妳\tT\n好\ta\n吗\ta\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  engine/processors: [speller, selector, express_editor]
  engine/segmentors: [auxiliary_suffix_segmentor, abc_segmentor]
  engine/translators: [script_translator]
  speller/alphabet: "abcdefghijklmnopqrstuvwxyz`"
  translator:
    dictionary: workspace_prism
    prism: shared
    user_dict: scoped
    user_dict_mode: auto
    charset: charset
    max_homophones: 1
    enable_completion: false
    auxiliary_suffix:
      data_source: [db]
      lookup: [stroke]
  stroke:
    dictionary: $strokes
    prism: $stroke
    enable_completion: false
  build/$strokes:
    type: dictionary
    prism:
      $stroke: []
  build/$charset:
    type: rewrite
    files: [charset.tsv]
  charset:
    data: charset
    rules:
      - option: small
        base: a
)YAML";
  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  {
    UserDbWrapper<LevelDb> db(root_ / "scoped.userdb", "scoped");
    ASSERT_TRUE(db.Open());
    ASSERT_TRUE(db.Update("ni ma \t你吗", "0,0,0,1,1"));
    ASSERT_TRUE(db.Update("ni ma \t妳吗", "1,1,1,0,0"));
    ASSERT_TRUE(db.Close());
  }
  auto* api = rime_get_api();
  auto session = api->create_session();
  ASSERT_NE(0, session);
  ASSERT_TRUE(api->select_schema(session, "workspace_prism_main"));
  auto* ctx = Service::instance().GetSession(session)->context();
  auto first = [&](const string& input) {
    ctx->set_input(input);
    auto candidate = ctx->GetSelectedCandidate();
    return candidate ? candidate->text() : string{};
  };
  EXPECT_EQ("妳", first("ab`x"));
  api->set_option(session, "small", true);
  EXPECT_EQ("", first("ab`x"));
  EXPECT_EQ("你", first("ab`y"));
  EXPECT_EQ("你好", first("abhao"));
  EXPECT_EQ("妳好", first("abhao`x"));
  EXPECT_EQ("妳好吗", first("abhaoma`x"));
  EXPECT_EQ("妳吗", first("abma`x"));
  EXPECT_EQ("你吗", first("abma`y"));
  EXPECT_EQ("你", first("ab"));
  api->destroy_session(session);
}

TEST_F(RimeWorkspacePrismTest, CharsetRejectsAuxiliaryEdgesBeforePruning) {
  std::ofstream(root_ / "workspace_prism.dict.yaml", std::ios::app)
      << "妳\tni\t1000\n"
         "好\thao\t100\n"
         "吗\tma\t100\n"
         "张\tzhang\t100\n"
         "妳张\tni zhang\t100000\n"
         "妳安\tni an\t100\n"
         "安\tan\t100\n";
  std::ofstream(root_ / "charset.tsv")
      << "妳\tT\n你\ta\n好\ta\n吗\ta\n张\ta\n安\ta\n";
  std::ofstream(root_ / "workspace_prism_aux.yaml") << "妳\tn\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  engine/processors: [speller, selector, express_editor]
  engine/segmentors: [abc_segmentor]
  engine/translators: [script_translator]
  translator:
    dictionary: workspace_prism
    prism: shared
    user_dict_mode: off
    charset: charset
    aux: workspace_aux_codes
    direct_aux_mode: char
    enable_completion: false
  build/$workspace_prism/prism/$shared:
    - xform/^ni$/wo/
    - xform/^hao$/nz/
    - weak/^ma$/h/
    - xform/^zhang$/zh/
  build/$workspace_prism_aux:
    type: auxiliary
    aux:
      $workspace_aux_codes: ["aux|^n$|n|"]
  build/$charset:
    type: rewrite
    files: [charset.tsv]
  charset:
    data: charset
    rules:
      - option: small
        base: a
)YAML";
  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  auto* const api = rime_get_api();
  auto session = api->create_session();
  ASSERT_NE(0, session);
  ASSERT_TRUE(api->select_schema(session, "workspace_prism_main"));
  auto* context = Service::instance().GetSession(session)->context();

  context->set_input("wonzh");
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("妳张", context->GetSelectedCandidate()->text());
  api->set_option(session, "small", true);
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("你好吗", context->GetSelectedCandidate()->text());
  auto recovered = context->composition().back().menu;
  ASSERT_TRUE(recovered);
  bool has_recovered_word = false;
  for (size_t i = 0, count = recovered->Prepare(10); i < count; ++i)
    has_recovered_word |= recovered->GetCandidateAt(i)->text() == "妳张";
  EXPECT_TRUE(has_recovered_word);
  api->set_option(session, "small", false);
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("妳张", context->GetSelectedCandidate()->text());

  api->set_option(session, "small", true);
  context->set_input("wonan");
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("妳安", context->GetSelectedCandidate()->text());
  auto menu = context->composition().back().menu;
  ASSERT_TRUE(menu);
  for (size_t i = 0; i < menu->Prepare(10); ++i) {
    EXPECT_NE("妳", menu->GetCandidateAt(i)->text());
  }

  context->set_input("woan");
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("妳安", context->GetSelectedCandidate()->text());
  api->destroy_session(session);
}

TEST_F(RimeWorkspacePrismTest, DeploysAndSwitchesConditionalRewriter) {
  std::ofstream(root_ / "workspace_prism.dict.yaml", std::ios::app)
      << "Hello\tbc\t100\nHELLO\tcd\t100\n";
  std::ofstream(root_ / "rewrite.tsv") << "你\t妳\nHello\t问候\nhello\t你好\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  engine/processors: [speller, selector, express_editor]
  engine/segmentors: [abc_segmentor]
  engine/translators: [table_translator]
  engine/filters:
    - {name: rewriter@rewrite_test, when: rewrite_on}
  translator:
    dictionary: workspace_prism
    prism: shared
    user_dict_mode: off
  build/$rewrite_test:
    type: rewrite
    files: [rewrite.tsv]
  rewrite_test:
    data: rewrite_test
    option: true
    mode: replace
    ascii_lowercase_fallback: true
)YAML";
  WorkspaceUpdate update;
  ASSERT_TRUE(update.Run(&deployer_));
  const path output = deployer_.staging_dir / "rewrite_test.rewrite.bin";
  ASSERT_TRUE(fs::exists(output));
  const auto built = fs::last_write_time(output);
  ASSERT_TRUE(update.Run(&deployer_));
  EXPECT_EQ(built, fs::last_write_time(output));

  auto* api = rime_get_api();
  auto session = api->create_session();
  ASSERT_NE(0, session);
  ASSERT_TRUE(api->select_schema(session, "workspace_prism_main"));
  ASSERT_TRUE(api->process_key(session, 'a', 0));
  ASSERT_TRUE(api->process_key(session, 'b', 0));
  auto* context = Service::instance().GetSession(session)->context();
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("你", context->GetSelectedCandidate()->text());
  api->set_option(session, "rewrite_on", true);
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("妳", context->GetSelectedCandidate()->text());
  api->set_option(session, "rewrite_on", false);
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("你", context->GetSelectedCandidate()->text());
  context->set_input("bc");
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("Hello", context->GetSelectedCandidate()->text());
  api->set_option(session, "rewrite_on", true);
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("问候", context->GetSelectedCandidate()->text());
  context->set_input("cd");
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("你好", context->GetSelectedCandidate()->text());
  api->destroy_session(session);
}

TEST_F(RimeWorkspacePrismTest, IndependentPanelSourcesAndSelection) {
  std::ofstream(root_ / "workspace_prism.dict.yaml", std::ios::app)
      << "拟\tni\t10\n尼\tni\t1\n";
  std::ofstream(root_ / "short.tsv")
      << "ab\t我是谁\nab\t我试试\nab\t我说说\nzz\t没有主候选\n";
  std::ofstream(root_ / "faces.tsv")
      << "你\t🙂\t表情\n你\t😀\thidden\n拟\t🥳\n尼\t😊\n";
  std::ofstream(root_ / "tips.tsv") << "ab\t整句输入\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  engine/processors: [speller, selector, express_editor]
  engine/segmentors: [abc_segmentor]
  engine/translators: [table_translator]
  engine/filters: [rewriter@short, rewriter@faces, rewriter@help]
  translator:
    dictionary: workspace_prism
    prism: shared
    user_dict_mode: off
  build/$short: {type: rewrite, files: [short.tsv]}
  build/$faces: {type: rewrite, files: [faces.tsv]}
  build/$tips: {type: rewrite, files: [tips.tsv]}
  short:
    data: short
    option: true
    mode: lookup
    match_source: input
    output: aux_menu
    fallback_to_main: true
  faces: {data: faces, mode: lookup, option: true, match_source: [input, candidate], output: aux_menu, disabled_types: [hidden]}
  help: {data: tips, option: true, match_source: input, output: tips}
)YAML";
  WorkspaceUpdate update;
  ASSERT_TRUE(update.Run(&deployer_));
  auto* api = rime_get_api();
  auto id = api->create_session();
  ASSERT_TRUE(api->select_schema(id, "workspace_prism_main"));
  ASSERT_FALSE(api->get_panel_snapshot(id));
  ASSERT_TRUE(
      api->configure_panel(id, RIME_PANEL_ENABLED | RIME_PANEL_SHORTCUTS));
  auto read = [&]() {
    return std::unique_ptr<const RimePanelSnapshot,
                           decltype(api->free_panel_snapshot)>(
        api->get_panel_snapshot(id), api->free_panel_snapshot);
  };
  ASSERT_TRUE(api->set_input(id, "ab"));
  auto first = read();
  ASSERT_NE(nullptr, first);
  ASSERT_EQ(3u, first->num_candidates);
  EXPECT_STREQ("你", first->candidates[0].text);
  ASSERT_EQ(4u, first->num_aux);
  EXPECT_STREQ("我是谁", first->aux[0].text);
  EXPECT_STREQ("🙂", first->aux[3].text);
  EXPECT_STREQ("表情", first->aux[3].comment);
  EXPECT_STREQ("faces", first->aux[3].source);
  ASSERT_EQ(1u, first->num_tips);
  EXPECT_STREQ("整句输入", first->tips[0].text);
  EXPECT_STREQ("ab", first->preedit);
  ASSERT_TRUE(api->panel_action(id, first->revision, RIME_PANEL_HIGHLIGHT, 2));
  auto third = read();
  ASSERT_EQ(4u, third->num_aux);
  EXPECT_STREQ("😊", third->aux[3].text);
  EXPECT_EQ(first->aux[0].id, third->aux[0].id);
  EXPECT_EQ(first->generation, third->generation);
  EXPECT_FALSE(
      api->panel_action(id, first->revision, RIME_PANEL_SELECT_AUX, 0));
  ASSERT_TRUE(api->process_key(id, XK_Alt_L, 0));
  EXPECT_TRUE(read()->auxiliary_focus);
  ASSERT_TRUE(api->process_key(id, XK_Alt_L, kReleaseMask));
  EXPECT_EQ(2u, read()->highlighted);
  ASSERT_TRUE(api->process_key(id, XK_Alt_L, 0));
  ASSERT_TRUE(api->process_key(id, XK_1, kAltMask));
  EXPECT_TRUE(api->process_key(id, XK_1, kAltMask));
  EXPECT_TRUE(api->process_key(id, XK_Alt_L, kReleaseMask));
  RIME_STRUCT(RimeCommit, commit);
  ASSERT_TRUE(api->get_commit(id, &commit));
  EXPECT_STREQ("我是谁", commit.text);
  api->free_commit(&commit);
  EXPECT_FALSE(api->get_commit(id, &commit));
  ASSERT_TRUE(api->set_input(id, "zz"));
  auto fallback = read();
  ASSERT_EQ(1u, fallback->num_candidates);
  EXPECT_STREQ("没有主候选", fallback->candidates[0].text);
  EXPECT_EQ(RIME_PANEL_SELECTABLE, fallback->candidates[0].capabilities);
  EXPECT_EQ(0u, fallback->num_aux);
  EXPECT_EQ(0u, fallback->num_tips);
  api->destroy_session(id);
}

TEST_F(RimeWorkspacePrismTest, ExpandedSelectionUsesTheActiveRowOnce) {
  {
    std::ofstream out(root_ / "workspace_prism.dict.yaml", std::ios::app);
    int weight = 10000;
    for (const auto* text :
         {"是", "时", "事", "十", "使", "市", "式", "师", "世", "试", "室",
          "施", "诗", "石", "史", "视", "食"}) {
      out << text << "\tshi\t" << weight << '\n';
      weight -= 500;
    }
  }
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  engine/processors: [speller, selector, express_editor]
  engine/segmentors: [abc_segmentor]
  engine/translators: [table_translator]
  menu/page_size: 5
  translator:
    dictionary: workspace_prism
    prism: shared
    user_dict_mode: off
)YAML";
  WorkspaceUpdate update;
  ASSERT_TRUE(update.Run(&deployer_));
  auto* api = rime_get_api();
  auto id = api->create_session();
  ASSERT_TRUE(api->select_schema(id, "workspace_prism_main"));
  ASSERT_TRUE(
      api->configure_panel(id, RIME_PANEL_ENABLED | RIME_PANEL_SHORTCUTS));
  for (bool click : {false, true}) {
    ASSERT_TRUE(api->set_input(id, "shi"));
    api->process_key(id, XK_Alt_L, 0);
    ASSERT_TRUE(api->process_key(id, XK_Down, kAltMask));
    api->process_key(id, XK_Alt_L, kReleaseMask);
    ASSERT_TRUE(api->process_key(id, XK_Down, 0));
    const auto* p = api->get_panel_snapshot(id);
    ASSERT_NE(nullptr, p);
    EXPECT_TRUE(p->expanded);
    EXPECT_EQ(5u, p->highlighted);
    EXPECT_EQ(15u, p->num_candidates);
    EXPECT_TRUE(p->has_next);
    const auto revision = p->revision;
    api->free_panel_snapshot(p);
    ASSERT_TRUE(click
                    ? api->panel_action(id, revision, RIME_PANEL_SELECT_MAIN, 6)
                    : api->process_key(id, XK_2, 0));
    RIME_STRUCT(RimeCommit, commit);
    ASSERT_TRUE(api->get_commit(id, &commit));
    EXPECT_STREQ("式", commit.text);
    api->free_commit(&commit);
  }
  api->destroy_session(id);
}

TEST_F(RimeWorkspacePrismTest, DeploysRewriterBoundToAuxiliarySetting) {
  std::ofstream(root_ / "workspace_prism_aux.yaml") << "你\trx;re\n";
  std::ofstream(root_ / "parts_a.tsv") << "你\t亻小 rx\n";
  std::ofstream(root_ / "parts_b.tsv") << "你\t亻尔 re\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  engine/segmentors: [abc_segmentor]
  engine/translators: [script_translator]
  engine/filters: [rewriter@parts]
  runtime_settings/aux_types:
    type: auxiliary
    mode: single
    values: [{value: $parts_a}, {value: $parts_b}]
  translator:
    dictionary: $workspace_prism
    prism: $shared
    aux: ${aux_types}
    user_dict_mode: off
  parts:
    data: ${aux_types}
    option: true
    mode: comment
  build/$aux:
    type: auxiliary
    source: workspace_prism_aux.yaml
    aux:
      $parts_a: ["aux|^([a-z]+);[a-z]+$|$1|"]
      $parts_b: ["aux|^[a-z]+;([a-z]+)$|$1|"]
  build/$parts_a:
    type: rewrite
    files: [parts_a.tsv]
  build/$parts_b:
    type: rewrite
    files: [parts_b.tsv]
)YAML";
  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  EXPECT_TRUE(fs::exists(deployer_.staging_dir / "parts_a.rewrite.bin"));
  EXPECT_TRUE(fs::exists(deployer_.staging_dir / "parts_b.rewrite.bin"));

  Config compiled;
  ASSERT_TRUE(compiled.LoadFromFile(deployer_.staging_dir /
                                    "workspace_prism_main.schema.yaml"));
  ASSERT_TRUE(compiled.SetString("build/$parts_b/type", "dictionary"));
  EXPECT_FALSE(ValidateSchemaResources(&compiled));

  auto* api = rime_get_api();
  const auto session = api->create_session();
  ASSERT_NE(0, session);
  ASSERT_TRUE(api->select_schema(session, "workspace_prism_main"));
  auto* context = Service::instance().GetSession(session)->context();
  context->set_input("ab");
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("〔亻小 rx〕", context->GetSelectedCandidate()->comment());
  ASSERT_TRUE(api->select_type_option(session, "workspace_prism_main",
                                      "aux_types", "parts_b"));
  ASSERT_TRUE(context->GetSelectedCandidate());
  EXPECT_EQ("〔亻尔 re〕", context->GetSelectedCandidate()->comment());
  api->destroy_session(session);
}

namespace {

class ProbeBuildCompiler : public BuildCompiler {
 public:
  explicit ProbeBuildCompiler(Deployer* deployer) : deployer_(deployer) {}

  bool Collect(const BuildRequest& request, BuildPlan* plan) override {
    string value;
    if (!request.config->GetString("build/$probe/value", &value))
      return false;
    const path target = deployer_->staging_dir / "probe.bin";
    const path table = deployer_->staging_dir / "workspace_prism.table.bin";
    const string id = "probe:" + request.schema_id;
    CompileUnit unit(id, 1024, [target, table, value]() {
      if (!fs::exists(table))
        return false;
      std::ofstream out(static_cast<const fs::path&>(target));
      out << value;
      out.close();
      return bool(out);
    });
    unit.AddOutput("probe.bin");
    plan->AddUnit(std::move(unit), request.schema_id);
    plan->AddDependency("dictionary:workspace_prism", id);
    return true;
  }

 private:
  Deployer* deployer_;
};

}  // namespace

static void rime_deploy_probe_initialize() {
  Registry::instance().Register("build/probe",
                                new Component<ProbeBuildCompiler>);
}

static void rime_deploy_probe_finalize() {}

RIME_REGISTER_DEPLOYER_MODULE(deploy_probe)

TEST_F(RimeWorkspacePrismTest, RegisteredBuildCompilerWorksInBothDeployments) {
  EXPECT_FALSE(BuildCompiler::Require("build/probe"));
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  build/$probe:
    type: probe
    value: ready
)YAML";
  WorkspaceUpdate workspace;
  ASSERT_TRUE(workspace.Run(&deployer_));
  ASSERT_TRUE(BuildCompiler::Require("build/probe"));
  const path output = deployer_.staging_dir / "probe.bin";
  ASSERT_TRUE(fs::exists(output));
  EXPECT_TRUE(fs::remove(output));

  SchemaUpdate schema(path(root_ / "workspace_prism_main.schema.yaml"));
  ASSERT_TRUE(schema.Run(&deployer_));
  std::ifstream in(static_cast<const fs::path&>(output));
  string value;
  ASSERT_TRUE(in >> value);
  EXPECT_EQ("ready", value);
}

TEST_F(RimeWorkspacePrismTest, SharesNamedRewritesAndRejectsConflictingData) {
  WriteSecondSchema("ab");
  std::ofstream(root_ / "default.custom.yaml") << R"YAML(patch:
  schema_list:
    - schema: workspace_prism_main
    - schema: workspace_prism_sub
)YAML";
  std::ofstream(root_ / "rewrite.tsv") << "你\t妳\n";
  std::ofstream(root_ / "other.tsv") << "你\t他\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  build/$shared:
    type: rewrite
    files: [rewrite.tsv]
  build/$alias:
    type: rewrite
    files: [rewrite.tsv]
)YAML";
  const auto sub = root_ / "workspace_prism_sub.custom.yaml";
  std::ofstream(sub) << R"YAML(patch:
  build/$shared:
    type: rewrite
    files: [rewrite.tsv]
)YAML";
  WorkspaceUpdate update;
  ASSERT_TRUE(update.Run(&deployer_));
  const path shared = deployer_.staging_dir / "shared.rewrite.bin";
  const path alias = deployer_.staging_dir / "alias.rewrite.bin";
  ASSERT_TRUE(fs::exists(shared));
  ASSERT_TRUE(fs::exists(alias));
  const auto built = fs::last_write_time(shared);
  const auto alias_built = fs::last_write_time(alias);
  ASSERT_TRUE(update.Run(&deployer_));
  EXPECT_EQ(built, fs::last_write_time(shared));
  EXPECT_EQ(alias_built, fs::last_write_time(alias));

  const auto old_time = fs::last_write_time(sub);
  std::ofstream(sub) << R"YAML(patch:
  build/$shared:
    type: rewrite
    files: [other.tsv]
)YAML";
  fs::last_write_time(sub, old_time + std::chrono::seconds(2));
  EXPECT_FALSE(update.Run(&deployer_));
  EXPECT_EQ(built, fs::last_write_time(shared));
  EXPECT_EQ(alias_built, fs::last_write_time(alias));
}

TEST_F(RimeWorkspacePrismTest, NotifiesOnceForWholeSchemaBatch) {
  WriteSecondSchema("ab");
  std::ofstream(root_ / "default.custom.yaml") << R"YAML(patch:
  schema_list:
    - schema: workspace_prism_main
    - schema: workspace_prism_sub
)YAML";
  int before = 0;
  int after = 0;
  const vector<string> ids{"workspace_prism_main", "workspace_prism_sub"};
  const set<string> expected(ids.begin(), ids.end());
  auto prepare = [&](Deployer* deployer, const vector<string>& schemas) {
    EXPECT_EQ(&deployer_, deployer);
    EXPECT_EQ(ids, schemas);
    ++before;
    const path table = deployer_.staging_dir / "workspace_prism.table.bin";
    EXPECT_FALSE(fs::exists(table));
    std::ofstream(root_ / "workspace_prism_main.custom.yaml")
        << "patch:\n  build/$probe:\n    type: probe\n    value: prepared\n";
  };
  auto complete = [&](Deployer* deployer, const DeploymentResult& result) {
    EXPECT_EQ(&deployer_, deployer);
    ++after;
    EXPECT_TRUE(result.success);
    EXPECT_EQ(ids, result.schema_ids);
    EXPECT_EQ(expected, result.successful_schemas);
    EXPECT_TRUE(result.failed_schemas.empty());
    EXPECT_TRUE(fs::exists(deployer_.staging_dir / "probe.bin"));
    const path prism =
        deployer_.staging_dir / "workspace_prism.standalone.prism.bin";
    EXPECT_TRUE(fs::exists(prism));
  };
  boost::signals2::scoped_connection before_connection(
      deployer_.before_deploy().connect(prepare));
  boost::signals2::scoped_connection after_connection(
      deployer_.after_deploy().connect(complete));
  EXPECT_TRUE(WorkspaceUpdate().Run(&deployer_));
  EXPECT_EQ(1, before);
  EXPECT_EQ(1, after);
}

TEST(RimeDeploymentLifecycleTest, PublicResultRetainsPartialSchemaStatus) {
  auto& deployer = Service::instance().deployer();
  EXPECT_FALSE(deployer.RunSchemaDeployment(
      [](vector<string>* ids) {
        *ids = {"good", "bad"};
        return true;
      },
      [](DeploymentResult* result) {
        result->successful_schemas.insert("good");
        return false;
      }));
  auto* api = rime_get_api();
  RimeDeploymentResult result{};
  ASSERT_TRUE(api->get_deployment_result(&result));
  EXPECT_FALSE(result.success);
  EXPECT_EQ(2u, result.schema_ids.size);
  ASSERT_EQ(1u, result.successful_schemas.size);
  ASSERT_EQ(1u, result.failed_schemas.size);
  EXPECT_STREQ("good", result.successful_schemas.list[0]);
  EXPECT_STREQ("bad", result.failed_schemas.list[0]);
  api->free_deployment_result(&result);
  auto select_failure = [](vector<string>*) { return false; };
  auto work = [](DeploymentResult*) { return true; };
  EXPECT_FALSE(deployer.RunSchemaDeployment(select_failure, work));
  EXPECT_FALSE(api->get_deployment_result(&result));
  EXPECT_EQ(0u, result.schema_ids.size);
}

TEST(RimeDeploymentLifecycleTest, PartialResultDistinguishesOtherTaskFailure) {
  class PartialTask : public DeploymentTask {
   public:
    bool Run(Deployer* deployer) override {
      auto select = [](vector<string>* ids) {
        *ids = {"good", "bad"};
        return true;
      };
      auto work = [](DeploymentResult* result) {
        result->successful_schemas.insert("good");
        return false;
      };
      return deployer->RunSchemaDeployment(select, work);
    }
  };
  class FailedTask : public DeploymentTask {
   public:
    bool Run(Deployer*) override { return false; }
  };
  Deployer deployer;
  deployer.ScheduleTask(New<PartialTask>());
  EXPECT_FALSE(deployer.Run());
  auto result = deployer.LastDeploymentResult();
  ASSERT_TRUE(result);
  EXPECT_FALSE(result->other_task_failed);

  deployer.ScheduleTask(New<PartialTask>());
  deployer.ScheduleTask(New<FailedTask>());
  EXPECT_FALSE(deployer.Run());
  result = deployer.LastDeploymentResult();
  ASSERT_TRUE(result);
  EXPECT_TRUE(result->other_task_failed);
  EXPECT_EQ(1u, result->successful_schemas.count("good"));
}

TEST(RimeDeploymentLifecycleTest, FailureAndObserverExceptionsAreReported) {
  Deployer deployer;
  const vector<string> ids{"first", "second"};
  auto select = [&](vector<string>* schemas) {
    *schemas = ids;
    return true;
  };
  int observers = 0;
  int work = 0;
  int after = 0;
  boost::signals2::scoped_connection throwing(
      deployer.before_deploy().connect([](Deployer*, const vector<string>&) {
        throw std::runtime_error("preparation failed");
      }));
  const set<string> expected(ids.begin(), ids.end());
  auto observe = [&](Deployer*, const vector<string>&) { ++observers; };
  auto finish = [&](Deployer*, const DeploymentResult& result) {
    ++after;
    EXPECT_FALSE(result.success);
    EXPECT_EQ(ids, result.schema_ids);
    EXPECT_TRUE(result.successful_schemas.empty());
    EXPECT_EQ(expected, result.failed_schemas);
  };
  boost::signals2::scoped_connection observer(
      deployer.before_deploy().connect(observe));
  boost::signals2::scoped_connection complete(
      deployer.after_deploy().connect(finish));
  EXPECT_FALSE(deployer.RunSchemaDeployment(select, [&](DeploymentResult*) {
    ++work;
    return true;
  }));
  EXPECT_EQ(0, work);
  EXPECT_EQ(1, observers);
  EXPECT_EQ(1, after);
  throwing.disconnect();
  EXPECT_FALSE(deployer.RunSchemaDeployment(select, [&](DeploymentResult*) {
    ++work;
    EXPECT_FALSE(deployer.RunSchemaDeployment(
        select, [](DeploymentResult*) { return true; }));
    return false;
  }));
  EXPECT_EQ(1, work);
  EXPECT_EQ(2, observers);
  EXPECT_EQ(2, after);
}

TEST(RimeBuildPlanTest, ResourceAliasesResolveToOneUnit) {
  Deployer deployer;
  BuildPlan plan(&deployer);
  int runs = 0;
  CompileUnit first("rewrite:emoji", 1, [&] { return ++runs == 1; });
  const auto index = plan.AddUnit(std::move(first), "first");
  ASSERT_TRUE(plan.AddAlias("rewrite:expression", index));
  plan.AddOwner(index, "second");
  plan.AddDependency("rewrite:emoji", "rewrite:expression");
  CompileUnit probe("probe", 1, [&] { return ++runs == 2; });
  plan.AddUnit(std::move(probe), "second");
  plan.AddDependency("rewrite:expression", "probe");
  set<string> failed;
  ASSERT_TRUE(plan.Run(&failed));
  EXPECT_TRUE(failed.empty());
  EXPECT_EQ(2, runs);
}

TEST_F(RimeWorkspacePrismTest, ForcedCompilationRebuildsAuxiliaryGroups) {
  std::ofstream(root_ / "workspace_prism_aux.yaml") << "你\trx\n";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  build/$aux:
    type: auxiliary
    source: workspace_prism_aux.yaml
    aux:
      $direct: ["aux|^([a-z]+)$|$1|"]
      $suffix: ["aux|^([a-z]+)$|$1/|"]
)YAML";
  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  const path direct = deployer_.staging_dir / "direct.aux.bin";
  const path suffix = deployer_.staging_dir / "suffix.aux.bin";
  ASSERT_TRUE(fs::exists(direct));
  ASSERT_TRUE(fs::exists(suffix));

  const auto past = fs::last_write_time(direct) - std::chrono::hours(24);
  fs::last_write_time(direct, past);
  fs::last_write_time(suffix, past);
  const auto direct_time = fs::last_write_time(direct);
  const auto suffix_time = fs::last_write_time(suffix);

  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  EXPECT_EQ(direct_time, fs::last_write_time(direct));
  EXPECT_EQ(suffix_time, fs::last_write_time(suffix));

  SchemaUpdate update(path(root_ / "workspace_prism_main.schema.yaml"));
  update.set_verbose(true);
  ASSERT_TRUE(update.Run(&deployer_));
  EXPECT_GT(fs::last_write_time(direct), direct_time);
  EXPECT_GT(fs::last_write_time(suffix), suffix_time);
}

TEST_F(RimeWorkspacePrismTest, AuxiliaryGroupSupportsSeveralKeyboardLayouts) {
  WriteSecondSchema("ab");
  std::ofstream(root_ / "default.custom.yaml") << R"YAML(patch:
  schema_list:
    - schema: workspace_prism_main
    - schema: workspace_prism_sub
)YAML";
  std::ofstream(root_ / "workspace_prism_aux.yaml") << "你\trx\n";
  auto layout = [&](const string& name, const string& xlit) {
    std::ofstream(root_ / ("workspace_prism_" + name + ".custom.yaml"))
        << "patch:\n  build/$aux:\n    type: auxiliary\n"
        << "    source: workspace_prism_aux.yaml\n    key_xlit: " << xlit
        << "\n    aux:\n      $direct: [\"aux|^([a-z]+)$|$1|\"]\n";
  };
  layout("main", "rx>ez");
  layout("sub", "rx>rz");
  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  auto index = [&](const string& xlit) {
    return deployer_.staging_dir / (AuxiliaryKeyIndex::Name("direct", xlit) +
                                    AuxiliaryKeyIndex::kSuffix);
  };
  const auto base = deployer_.staging_dir / "direct.aux.bin";
  ASSERT_TRUE(fs::exists(base));
  ASSERT_TRUE(fs::exists(index("rx>ez")));
  ASSERT_TRUE(fs::exists(index("rx>rz")));
  const auto past = fs::last_write_time(base) - std::chrono::hours(24);
  fs::last_write_time(base, past);
  fs::last_write_time(index("rx>ez"), past);
  fs::remove(index("rx>rz"));
  ASSERT_TRUE(WorkspaceUpdate().Run(&deployer_));
  EXPECT_TRUE(fs::exists(index("rx>rz")));
  EXPECT_EQ(past, fs::last_write_time(base));
  EXPECT_EQ(past, fs::last_write_time(index("rx>ez")));
}

TEST_F(RimeWorkspacePrismTest, RejectsConflictingAuxiliaryGroups) {
  WriteSecondSchema("ab");
  std::ofstream(root_ / "default.custom.yaml") << R"YAML(patch:
  schema_list:
    - schema: workspace_prism_main
    - schema: workspace_prism_sub
)YAML";
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  build/$aux:
    type: auxiliary
    aux:
      $test: [xform/a/b/]
)YAML";
  std::ofstream(root_ / "workspace_prism_sub.custom.yaml") << R"YAML(patch:
  build/$aux:
    type: auxiliary
    aux:
      $test: [xform/a/c/]
)YAML";
  EXPECT_FALSE(WorkspaceUpdate().Run(&deployer_));
  EXPECT_FALSE(fs::exists(deployer_.staging_dir / "test.aux.bin"));
}

TEST_F(RimeWorkspacePrismTest, InvalidPrismBindingDoesNotBlockOtherSchemas) {
  WriteSecondSchema("ab");
  std::ofstream(root_ / "default.custom.yaml") << R"YAML(patch:
  schema_list:
    - schema: workspace_prism_sub
    - schema: workspace_prism_main
)YAML";
  std::ofstream(root_ / "workspace_prism_sub.custom.yaml") << R"YAML(patch:
  runtime_settings/input_types:
    type: prism
    mode: single
    values: [{value: $missing}]
  translator:
    dictionary: $workspace_prism
    prism: ${input_types}
)YAML";
  EXPECT_FALSE(WorkspaceUpdate().Run(&deployer_));
  auto result = deployer_.LastDeploymentResult();
  ASSERT_TRUE(result);
  EXPECT_EQ((set<string>{"workspace_prism_main"}), result->successful_schemas);
  EXPECT_EQ((set<string>{"workspace_prism_sub"}), result->failed_schemas);
  EXPECT_TRUE(
      fs::exists(deployer_.staging_dir / "workspace_prism.shared.prism.bin"));
  auto* api = rime_get_api();
  RimeSchemaList list{};
  ASSERT_TRUE(api->get_schema_list(&list));
  ASSERT_EQ(1u, list.size);
  EXPECT_STREQ("workspace_prism_main", list.list[0].schema_id);
  api->free_schema_list(&list);
}

TEST_F(RimeWorkspacePrismTest, FailedConfigBuildIsReported) {
  std::ofstream(root_ / "workspace_prism_main.custom.yaml") << R"YAML(patch:
  build/$workspace_prism:
    __include: missing_config:/missing
)YAML";
  int notifications = 0;
  auto complete = [&](Deployer*, const DeploymentResult& result) {
    ++notifications;
    EXPECT_FALSE(result.success);
    EXPECT_TRUE(result.successful_schemas.empty());
    EXPECT_EQ((set<string>{"workspace_prism_main"}), result.failed_schemas);
  };
  boost::signals2::scoped_connection connection(
      deployer_.after_deploy().connect(complete));
  EXPECT_FALSE(WorkspaceUpdate().Run(&deployer_));
  EXPECT_EQ(1, notifications);
  EXPECT_FALSE(fs::exists(deployer_.staging_dir / "workspace_prism.table.bin"));
}

TEST_F(RimeWorkspacePrismTest, ReentryCannotModifyWorkspace) {
  auto prepare = [&](Deployer*, const vector<string>&) {
    const path compiled = deployer_.staging_dir / "default.yaml";
    ASSERT_TRUE(fs::remove(compiled));
    EXPECT_FALSE(WorkspaceUpdate().Run(&deployer_));
    EXPECT_FALSE(fs::exists(compiled));
  };
  boost::signals2::scoped_connection connection(
      deployer_.before_deploy().connect(prepare));
  EXPECT_TRUE(WorkspaceUpdate().Run(&deployer_));
}

TEST(RimeBuildPlanTest, SkippedResourcesFailTheirOwningSchemas) {
  Deployer deployer;
  BuildPlan plan(&deployer);
  plan.AddUnit(CompileUnit("broken", 1, [] { return false; }), "first");
  bool ran = false;
  plan.AddUnit(CompileUnit("dependent", 1,
                           [&] {
                             ran = true;
                             return true;
                           }),
               "second");
  plan.AddDependency("broken", "dependent");
  set<string> failed;
  ASSERT_TRUE(plan.Run(&failed));
  EXPECT_FALSE(ran);
  EXPECT_EQ((set<string>{"first", "second"}), failed);
}
