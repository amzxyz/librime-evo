// Copyright RIME Developers
// Distributed under the BSD License
//
#include <sstream>
#include <gtest/gtest.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/key_event.h>
#include <rime/schema.h>
#include <rime/service.h>

using namespace rime;

class ContextualCodeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::istringstream yaml(R"YAML(
engine:
  processors: [ascii_composer, recognizer, contextual_code, speller, punctuator, express_editor]
  segmentors: [matcher, abc_segmentor, punct_segmentor, fallback_segmentor]
  translators: [punct_translator, echo_translator]
ascii_composer:
  switch_key:
    Shift_L: commit_code
recognizer:
  patterns:
    email: '^[a-z]+@.*$'
punctuator:
  half_shape:
    '.': '。'
    '@': '@'
    ':': '：'
contextual_code:
  rules:
    - {accept: '.', before: '[', output: 'invalid'}
    - {accept: 'aa', before: '@', output: 'invalid'}
    - {accept: 'x', before: ['[test]'], output: 'example'}
    - {accept: '7', before: ['第'], output: '七'}
    - {accept: '.', before: ['@qq', '@gmail', '@163', '@vip.qq', '@a+b'], output: '.', direct_suffixes: [com, cn, net, org]}
    - {accept: '.', before: '@qq', output: 'second'}
    - {accept: ':', before: 'http|https', output: '://'}
)YAML");
    auto config = std::make_unique<Config>();
    ASSERT_TRUE(config->LoadFromStream(yaml));
    id_ = rime_get_api()->create_session();
    ASSERT_NE(id_, 0u);
    engine_ = Service::instance().GetSession(id_)->engine();
    engine_->ApplySchema(new Schema("contextual_code", config.release()));
    ctx_ = engine_->context();
    engine_->sink().connect(
        [this](const string& text) { commits_.push_back(text); });
  }

  void TearDown() override {
    if (id_)
      rime_get_api()->destroy_session(id_);
  }

  void Type(const string& keys) {
    for (char key : keys)
      engine_->ProcessKey(KeyEvent(key, 0));
  }

  vector<string> commits_;
  RimeSessionId id_ = 0;
  Engine* engine_ = nullptr;
  Context* ctx_ = nullptr;
};

TEST_F(ContextualCodeTest, PreviewUsesDirectEditorTextWithoutSideEffects) {
  const auto* api = rime_get_api();
  int updates = 0;
  boost::signals2::scoped_connection observer =
      ctx_->property_update_notifier().connect(
          [&](Context*, const string&) { ++updates; });
  char value[16]{};
  auto preview = [&] {
    return api->get_property(id_, "contextual_punctuation/.", value,
                             sizeof(value));
  };
  // The symbol panel sent @ straight to the editor. Rime has no commit for it.
  ctx_->SetEditorContext(Context::EditorContext{1, "name@", "", false});
  Type("q");
  EXPECT_FALSE(preview());
  Type("q");
  EXPECT_TRUE(preview());
  EXPECT_STREQ(".", value);
  EXPECT_TRUE(preview());
  EXPECT_FALSE(api->get_property(id_, "contextual_punctuation/.", value, 1));
  EXPECT_EQ(0, updates);
  EXPECT_EQ("qq", ctx_->input());
  EXPECT_TRUE(commits_.empty());
  EXPECT_TRUE(ctx_->commit_history().empty());
  engine_->ProcessKey(KeyEvent(XK_BackSpace, 0));
  EXPECT_FALSE(preview());
  Type("q.");
  EXPECT_EQ((vector<string>{"qq."}), commits_);
  EXPECT_FALSE(preview());
}

TEST_F(ContextualCodeTest, CommittedPrefixIsConsumedOnlyOnce) {
  ctx_->SetEditorContext(Context::EditorContext{1, "@qq", "", false});
  Type("..");
  EXPECT_EQ((vector<string>{".", "。"}), commits_);
}

TEST_F(ContextualCodeTest, DoesNotOverrideCaretOrSelection) {
  ctx_->SetEditorContext(Context::EditorContext{1, "@", "", false});
  Type("qq");
  char value[8]{};
  auto preview = [&] {
    return rime_get_api()->get_property(id_, "contextual_punctuation/.", value,
                                        sizeof(value));
  };
  ASSERT_TRUE(preview());
  ctx_->set_caret_pos(1);
  EXPECT_FALSE(preview());
  ctx_->set_caret_pos(2);
  ctx_->set_option("ascii_punct", true);
  EXPECT_FALSE(preview());
  ctx_->set_option("ascii_punct", false);
  ctx_->SetEditorContext(Context::EditorContext{2, "正文", "", false});
  EXPECT_FALSE(preview());
  ctx_->SetEditorContext(Context::EditorContext{3, "@", "", true});
  EXPECT_FALSE(preview());
}

TEST_F(ContextualCodeTest, MatchesAcrossCommitsWithoutRepeatingText) {
  engine_->CommitText("12345");
  engine_->CommitText("@");
  engine_->CommitText("qq");
  Type(".");
  EXPECT_EQ((vector<string>{"12345", "@", "qq", "."}), commits_);
  EXPECT_FALSE(ctx_->IsComposing());
  Type(".");
  EXPECT_EQ("。", commits_.back());
}

TEST_F(ContextualCodeTest, SendsOnlyUncommittedDomainAndPunctuation) {
  Type("@qq.");
  EXPECT_EQ((vector<string>{"@", "qq."}), commits_);
  EXPECT_FALSE(ctx_->IsComposing());
  ctx_->SetEditorContext(Context::EditorContext{1, "a@gm", "", false});
  Type("ail.");
  EXPECT_EQ((vector<string>{"@", "qq.", "ail."}), commits_);
  EXPECT_FALSE(ctx_->IsComposing());
}

TEST_F(ContextualCodeTest, ActualCaretWinsOverHistory) {
  engine_->CommitText("@qq");
  ctx_->SetEditorContext(Context::EditorContext{1, "", "", false});
  Type(".");
  EXPECT_EQ("。", commits_.back());
  ctx_->SetEditorContext(Context::EditorContext{2, "a@GMAIL", "", false});
  Type(".");
  EXPECT_EQ(".", commits_.back());
  ctx_->SetEditorContext(Context::EditorContext{3, "@qq", "", true});
  Type(".");
  EXPECT_EQ("。", commits_.back());
  ctx_->SetEditorContext(Context::EditorContext{4, "@qq\n正文", "", false});
  Type(".");
  EXPECT_EQ("。", commits_.back());
}

TEST_F(ContextualCodeTest, LiteralListIgnoresAsciiCaseButNotPunctuation) {
  for (const auto& prefix : {"@VIP.QQ", "@a+b", "user@Gmail"}) {
    ctx_->SetEditorContext(Context::EditorContext{1, prefix, "", false});
    Type(".");
    EXPECT_EQ(".", commits_.back()) << prefix;
  }
  for (const auto& prefix : {"@VIPxQQ", "@ab", "user@other"}) {
    ctx_->SetEditorContext(Context::EditorContext{1, prefix, "", false});
    Type(".");
    EXPECT_EQ("。", commits_.back()) << prefix;
  }
}

TEST_F(ContextualCodeTest, UnknownSurroundingTextStaysInSameEditor) {
  ctx_->SetEditorContext(Context::EditorContext{1, {}, {}, false});
  Type("@");
  engine_->CommitText("qq");
  Type(".");
  EXPECT_EQ(".", commits_.back());
  engine_->CommitText("@");
  ctx_->SetEditorContext(Context::EditorContext{2, {}, {}, false});
  engine_->CommitText("qq");
  Type(".");
  EXPECT_EQ("。", commits_.back());
  Type("@163.");
  EXPECT_EQ(".", commits_.back());
}

TEST_F(ContextualCodeTest, NavigationBreaksHistoryWithoutClearingIt) {
  engine_->CommitText("@qq");
  engine_->ProcessKey(KeyEvent(XK_Left, 0));
  EXPECT_EQ("@qq", ctx_->commit_history().latest_text());
  Type(".");
  EXPECT_EQ("。", commits_.back());
}

TEST_F(ContextualCodeTest, RequiresContinuousSuffix) {
  for (const auto& prefix : {"@qq ", "@qq.com", "@张三", "@someone"}) {
    SCOPED_TRACE(prefix);
    engine_->CommitText(prefix);
    Type(".");
    EXPECT_EQ("。", commits_.back());
  }
  engine_->CommitText("@qq");
  engine_->ProcessKey(KeyEvent(XK_BackSpace, 0));
  Type(".");
  EXPECT_EQ("。", commits_.back());
}

TEST_F(ContextualCodeTest, OtherKeysAndLiteralOutputsAreConfigurable) {
  engine_->CommitText("https");
  Type(":");
  EXPECT_EQ((vector<string>{"https", "://"}), commits_);
  engine_->CommitText("@");
  Type("a");
  EXPECT_EQ("a", ctx_->input());
}

TEST_F(ContextualCodeTest, RecognizerRetainsWholeEmail) {
  Type("abc@qq.com");
  EXPECT_TRUE(commits_.empty());
  EXPECT_EQ("abc@qq.com", ctx_->input());
  ASSERT_FALSE(ctx_->composition().empty());
  EXPECT_TRUE(ctx_->composition().back().HasTag("email"));
}

TEST_F(ContextualCodeTest, PrecedesOnlyMatchingDigitSeparators) {
  Type("@163.");
  EXPECT_EQ((vector<string>{"@", "."}), commits_);
  EXPECT_FALSE(ctx_->IsComposing());
  Type("3.");
  EXPECT_EQ(".", ctx_->input());
  Type("1");
  EXPECT_EQ(".1", commits_.back());
}

TEST_F(ContextualCodeTest, RespectsAsciiPunctuation) {
  ctx_->set_option("ascii_punct", true);
  engine_->CommitText("@qq");
  EXPECT_FALSE(engine_->ProcessKey(KeyEvent('.', 0)));
  EXPECT_EQ((vector<string>{"@qq"}), commits_);
}

TEST_F(ContextualCodeTest, AcceptsLettersAndDigitsBeforeSpelling) {
  ctx_->SetEditorContext(Context::EditorContext{1, "[test]", "", false});
  Type("x");
  ctx_->SetEditorContext(Context::EditorContext{1, "第", "", false});
  Type("7");
  EXPECT_EQ((vector<string>{"example", "七"}), commits_);
  EXPECT_FALSE(ctx_->IsComposing());
  Type("x");
  EXPECT_EQ("x", ctx_->input());
}

TEST_F(ContextualCodeTest, SuffixUsesRawKeysAndLeavesModeUntouched) {
  vector<string> composition_commits;
  boost::signals2::scoped_connection observer =
      ctx_->commit_notifier().connect([&](Context* ctx) {
        composition_commits.push_back(ctx->GetCommitText());
      });
  Type("@qq.");
  for (char key : string("com")) {
    EXPECT_TRUE(engine_->ProcessKey(KeyEvent(key, 0)));
    EXPECT_FALSE(ctx_->IsComposing());
    EXPECT_FALSE(ctx_->HasMenu());
    EXPECT_FALSE(ctx_->get_option("ascii_mode"));
    EXPECT_EQ(string(1, key), commits_.back());
  }
  // Only the ordinary @ punctuation went through the composition.
  EXPECT_EQ((vector<string>{"@"}), composition_commits);
  Type("nihao");
  EXPECT_EQ("nihao", ctx_->input());
  for (const auto& key : KeySequence("{Shift_L}{Release+Shift_L}"))
    engine_->ProcessKey(key);
  EXPECT_EQ((vector<string>{"@", "qq.", "c", "o", "m", "nihao"}), commits_);
}

TEST_F(ContextualCodeTest, ContinuesAcrossExternalSymbolsAndDelayedSnapshots) {
  ctx_->SetEditorContext(Context::EditorContext{1, "someone@", "", false});
  Type("gmail.com");
  EXPECT_EQ((vector<string>{"gmail.", "c", "o", "m"}), commits_);
  Type(".");
  EXPECT_EQ("。", commits_.back());
  ctx_->SetEditorContext(Context::EditorContext{1, "@qq.c", "", false});
  Type("N");
  EXPECT_EQ("N", commits_.back());
  Type("ni");
  EXPECT_EQ("ni", ctx_->input());
}

TEST_F(ContextualCodeTest, SuffixMismatchDoesNotConsumeTheNextKey) {
  ctx_->SetEditorContext(Context::EditorContext{1, "@qq.", "", false});
  Type("ca");
  EXPECT_EQ((vector<string>{"c"}), commits_);
  EXPECT_EQ("a", ctx_->input());
  Type("om");
  EXPECT_EQ("aom", ctx_->input());
}

TEST_F(ContextualCodeTest, ExplicitPositionOverridesPartialSuffix) {
  ctx_->SetEditorContext(Context::EditorContext{1, "@qq.", "", false});
  Type("c");
  ctx_->SetEditorContext(Context::EditorContext{1, "正文", "", false});
  Type("o");
  EXPECT_EQ("o", ctx_->input());
  ctx_->Clear();
  ctx_->SetEditorContext(Context::EditorContext{1, "@qq.c", "", true});
  Type("o");
  EXPECT_EQ("o", ctx_->input());
  EXPECT_EQ((vector<string>{"c"}), commits_);
}

TEST_F(ContextualCodeTest, ContinuationsRequireAnUnbrokenContext) {
  ctx_->SetEditorContext(Context::EditorContext{1, "@qq.", "", false});
  Type("c");
  ctx_->SetEditorContext(Context::EditorContext{2, {}, {}, false});
  Type("o");
  EXPECT_EQ("o", ctx_->input());
  ctx_->Clear();
  Type("@qq.");
  engine_->ProcessKey(KeyEvent(XK_Left, 0));
  Type("c");
  EXPECT_EQ("c", ctx_->input());
}

TEST_F(ContextualCodeTest, OnlyWhitelistedSuffixesAtTheCaret) {
  for (const auto& prefix : {"@someone.", "www.", "@qq.com", "@qq.", "@qq.c"}) {
    SCOPED_TRACE(prefix);
    ctx_->SetEditorContext(Context::EditorContext{1, prefix, "", false});
    Type("z");
    EXPECT_EQ("z", ctx_->input());
    ctx_->Clear();
  }
  EXPECT_TRUE(commits_.empty());
}

TEST_F(ContextualCodeTest, AtSignAloneDoesNotForceAnEmail) {
  for (const string input : {"qunzhu", "qpvu", "qq", "gmail", "qqnihao"}) {
    SCOPED_TRACE(input);
    ctx_->SetEditorContext(Context::EditorContext{1, "@", "", false});
    Type(input);
    EXPECT_EQ(input, ctx_->input());
    EXPECT_TRUE(commits_.empty());
    ctx_->Clear();
  }
  Type("qq.");
  EXPECT_EQ((vector<string>{"qq."}), commits_);
}

TEST_F(ContextualCodeTest, ShortcutsAndReleasesNeverCompleteTheSuffix) {
  ctx_->SetEditorContext(Context::EditorContext{1, "@qq.", "", false});
  for (const auto& key : KeySequence("{Control+c}{Release+c}"))
    engine_->ProcessKey(key);
  EXPECT_TRUE(commits_.empty());
  EXPECT_TRUE(ctx_->input().empty());
}

TEST_F(ContextualCodeTest, UnrelatedPrefixesDoNotStartDirectInput) {
  for (const auto& prefix : {"@other.", "www.", "file.", "@qq.com", "@qq. "}) {
    SCOPED_TRACE(prefix);
    ctx_->SetEditorContext(Context::EditorContext{1, prefix, "", false});
    Type("com");
    EXPECT_EQ("com", ctx_->input());
    ctx_->Clear();
  }
  EXPECT_TRUE(commits_.empty());
}
