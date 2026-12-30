// Copyright RIME Developers
// Distributed under the BSD License
#include <gtest/gtest.h>
#include <rime/candidate.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/gear/translator_commons.h>
#include <rime/key_event.h>
#include <rime/menu.h>
#include <rime/service.h>
#include <rime/translation.h>

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
namespace rime {
namespace {
class PanelTest : public ::testing::Test {
 protected:
  Context ctx;
  Panel& panel = ctx.panel();

  void Start(size_t count) {
    panel.Configure(RIME_PANEL_ENABLED | RIME_PANEL_SHORTCUTS);
    ctx.set_input("wss");
    auto& comp = ctx.composition();
    comp.Reset(ctx.input());
    comp.emplace_back(0, 3);
    auto menu = New<Menu>();
    auto tr = New<FifoTranslation>();
    for (size_t i = 0; i < count; ++i)
      tr->Append(New<SimpleCandidate>("test", 0, 3, std::to_string(i)));
    if (count)
      menu->AddTranslation(tr);
    comp.back().menu = menu;
    panel.Begin();
  }
  void Library() {
    auto groups = New<ConfigList>();
    auto add = [&](string name, int count) {
      auto group = New<ConfigMap>();
      group->Set("name", New<ConfigValue>(name));
      auto symbols = New<ConfigList>();
      for (int i = 0; i < count; ++i)
        symbols->Append(New<ConfigValue>(name + std::to_string(i)));
      if (count)
        symbols->Append(symbols->GetAt(0));  // duplicate
      group->Set("symbols", symbols);
      groups->Append(group);
    };
    add("🙂", 25);
    add("空", 0);
    add("手势", 24);
    add("旗帜", 1);
    panel.LoadEmojiLibrary(groups);
  }
  an<Candidate> Word(string text = "我是谁") {
    return New<SimpleCandidate>("abbrev", 0, 3, text, "简码", "wss");
  }
};

TEST_F(PanelTest, PromptAndSuffixNeverEnterEditingText) {
  Start(0);
  auto& seg = ctx.composition().back();
  seg.prompt = "〔提示〕";
  auto tr = New<FifoTranslation>();
  tr->Append(New<SimpleCandidate>("test", 0, 3, "我是谁", "", "你a\t尾注"));
  seg.menu->AddTranslation(tr);
  auto generation = panel.generation();
  ASSERT_TRUE(panel.SetTip("date", "无效日期", "error", 100, generation));
  ASSERT_TRUE(panel.SetTip("second", "第二条", "info", 999, generation));
  auto edit = ctx.GetPreedit();
  EXPECT_EQ("你a", edit.text);
  EXPECT_EQ(4u, edit.caret_pos);
  EXPECT_EQ(4u, edit.sel_end);
  ASSERT_EQ(3u, panel.Tips().size());
  EXPECT_EQ("date", panel.Tips().front().id);
  EXPECT_TRUE(panel.SetTip("date", "", "", 0, generation));
  EXPECT_EQ(2u, panel.Tips().size());
  ctx.Clear();
  EXPECT_FALSE(panel.SetTip("date", "过期", "error", 1, generation));
  EXPECT_TRUE(panel.Tips().empty());
}

TEST_F(PanelTest, PreeditDoesNotDependOnPanelConsumer) {
  Start(1);
  ctx.composition().back().prompt = "不属于编辑区";
  panel.Configure(0);
  EXPECT_EQ("wss", ctx.GetPreedit().text);
}

TEST_F(PanelTest, AuxiliaryKeepsSelectionAndRejectsStaleClicks) {
  Start(18);
  ASSERT_TRUE(ctx.Highlight(2));
  ASSERT_TRUE(panel.Publish("short", {Word(), Word(), Word("我试试")}, false,
                            panel.generation()));
  EXPECT_EQ(2u, panel.aux().size());
  int selected = 0;
  ctx.select_notifier().connect([&](Context* context) {
    ++selected;
    EXPECT_EQ("我是谁", context->GetSelectedCandidate()->text());
    EXPECT_TRUE(context->composition().back().HasUserSelection());
  });
  const auto before = panel.revision();
  EXPECT_TRUE(panel.Key(KeyEvent(XK_Alt_L, 0), 5));
  EXPECT_TRUE(panel.focused());
  EXPECT_TRUE(panel.Key(KeyEvent(XK_Alt_L, kReleaseMask), 5));
  EXPECT_EQ(2u, ctx.composition().back().selected_index);
  EXPECT_EQ(0, selected);
  EXPECT_FALSE(panel.Action(before, RIME_PANEL_SELECT_AUX, 0, 5));
  EXPECT_TRUE(panel.Key(KeyEvent(XK_Alt_L, 0), 5));
  EXPECT_FALSE(panel.Key(KeyEvent(XK_3, kAltMask), 5));
  EXPECT_TRUE(panel.Key(KeyEvent(XK_1, kAltMask), 5));
  EXPECT_TRUE(panel.InterceptKey(KeyEvent(XK_1, kAltMask)));
  EXPECT_TRUE(panel.InterceptKey(KeyEvent(XK_1, kAltMask | kReleaseMask)));
  EXPECT_EQ(1, selected);
}

TEST_F(PanelTest, ExpandReanchorsAndClampsWithoutSelecting) {
  Start(17);
  EXPECT_TRUE(panel.Action(panel.revision(), RIME_PANEL_EXPAND, 0, 5));
  EXPECT_TRUE(panel.Key(KeyEvent(XK_Down, 0), 5));
  EXPECT_EQ(5u, ctx.composition().back().selected_index);
  EXPECT_TRUE(ctx.Highlight(12));
  EXPECT_TRUE(panel.Action(panel.revision(), RIME_PANEL_COLLAPSE, 0, 5));
  EXPECT_EQ(10u, panel.PageStart(5));
  EXPECT_EQ(12u, ctx.composition().back().selected_index);
  EXPECT_TRUE(panel.Action(panel.revision(), RIME_PANEL_EXPAND, 0, 5));
  EXPECT_EQ(0u, panel.PageStart(5));
  EXPECT_TRUE(panel.Key(KeyEvent(XK_Down, 0), 5));
  EXPECT_EQ(16u, ctx.composition().back().selected_index);
  EXPECT_FALSE(panel.Action(panel.revision(), RIME_PANEL_SELECT_MAIN, 17, 5));
  EXPECT_FALSE(panel.Key(KeyEvent(XK_Up, kControlMask), 5));
  EXPECT_FALSE(panel.Key(KeyEvent(XK_Alt_R, 0), 5));
  EXPECT_FALSE(panel.Key(KeyEvent(XK_1, kAltMask | kControlMask), 5));
  EXPECT_TRUE(panel.Key(KeyEvent(XK_Escape, 0), 5));
  EXPECT_FALSE(panel.expanded());
}

TEST_F(PanelTest, EmptyMenuAndAuxOnlyAreDistinct) {
  Start(0);
  panel.Publish("short", {Word()}, true, panel.generation());
  panel.Refresh();
  ASSERT_TRUE(ctx.HasMenu());
  EXPECT_EQ("我是谁", ctx.GetSelectedCandidate()->text());
  EXPECT_TRUE(panel.aux().empty());
  ctx.Clear();
  Start(0);
  panel.Publish("short", {Word()}, false, panel.generation());
  panel.Refresh();
  ASSERT_FALSE(ctx.HasMenu());
  ASSERT_TRUE(panel.Key(KeyEvent(XK_space, 0), 5));
  EXPECT_EQ("我是谁", ctx.GetSelectedCandidate()->text());
}

TEST_F(PanelTest, TranslatorCandidateRetainsItsReadingAtSelection) {
  Start(3);
  auto entry = New<DictEntry>();
  entry->text = "我是谁";
  entry->code.push_back(17);
  entry->code.push_back(23);
  entry->weight = -12;
  auto phrase = New<Phrase>(nullptr, "phrase", 0, 3, entry);
  ASSERT_TRUE(panel.Publish("translator", {phrase}, false, panel.generation()));
  int calls = 0;
  ctx.select_notifier().connect([&](Context* context) {
    auto selected = context->GetSelectedCandidate();
    EXPECT_EQ(phrase.get(), selected.get());
    ++calls;
  });
  ASSERT_TRUE(panel.Action(panel.revision(), RIME_PANEL_SELECT_AUX, 0, 5));
  ASSERT_EQ(1, calls);
  EXPECT_EQ(2u, phrase->code().size());
  EXPECT_EQ(-12, phrase->weight());
}

TEST_F(PanelTest, FrozenSourcesAndIndependentLibrary) {
  Start(18);
  ASSERT_TRUE(ctx.Highlight(2));
  const auto gen = panel.generation();
  ASSERT_TRUE(panel.Publish("custom", {Word("原候选")}, false, gen));
  ASSERT_TRUE(panel.Action(panel.revision(), RIME_PANEL_EXPAND, 0, 5));
  ASSERT_TRUE(panel.Key(KeyEvent(XK_Alt_L, 0), 5));
  const auto frozen = panel.revision();
  ASSERT_TRUE(panel.Publish("custom", {Word("新候选")}, false, gen));
  EXPECT_EQ(frozen, panel.revision());
  ASSERT_EQ(1u, panel.aux().size());
  EXPECT_EQ("原候选", panel.aux()[0].candidate->text());
  Library();
  ASSERT_TRUE(panel.Action(panel.revision(), RIME_PANEL_EMOJI, 0, 5));
  ASSERT_TRUE(panel.emoji_open());
  EXPECT_TRUE(panel.expanded());
  EXPECT_FALSE(panel.focused());
  EXPECT_EQ("原候选", panel.aux().front().candidate->text());
  EXPECT_FALSE(panel.Action(panel.revision(), RIME_PANEL_SELECT_AUX, 0, 5));
  ASSERT_TRUE(panel.Key(KeyEvent(XK_Escape, 0), 5));
  EXPECT_TRUE(panel.focused());
  EXPECT_FALSE(panel.emoji_open());
  EXPECT_TRUE(panel.expanded());
  EXPECT_EQ("原候选", panel.aux().front().candidate->text());
  ASSERT_TRUE(panel.Key(KeyEvent(XK_Escape, 0), 5));
  EXPECT_FALSE(panel.focused());
  EXPECT_EQ("新候选", panel.aux().front().candidate->text());
  EXPECT_EQ(2u, ctx.composition().back().selected_index);
  ASSERT_TRUE(panel.Key(KeyEvent(XK_Escape, 0), 5));
  EXPECT_FALSE(panel.Key(KeyEvent(XK_Escape, 0), 5));
  ctx.Clear();
  Start(2);
  EXPECT_FALSE(panel.Publish("custom", {Word()}, false, gen));
  EXPECT_TRUE(panel.aux().empty());
}

TEST_F(PanelTest, EmojiPagesCrossGroupsWithoutChangingTheMainSelection) {
  Start(2);
  ASSERT_TRUE(ctx.Highlight(1));
  auto act = [&](RimePanelAction action, size_t index = 0) {
    return panel.Action(panel.revision(), action, index, 5);
  };
  EXPECT_FALSE(act(RIME_PANEL_EMOJI));
  EXPECT_FALSE(panel.InterceptKey(KeyEvent(XK_2, 0)));
  Library();
  ASSERT_EQ(3u, panel.emoji_groups().size());
  ASSERT_EQ(25u, panel.emoji_groups()[0].symbols.size());
  ASSERT_TRUE(act(RIME_PANEL_EMOJI));
  EXPECT_TRUE(panel.expanded());
  EXPECT_FALSE(act(RIME_PANEL_PREVIOUS));
  const auto stale = panel.revision();
  ASSERT_TRUE(act(RIME_PANEL_NEXT));
  EXPECT_EQ(24u, panel.emoji_index());
  EXPECT_FALSE(act(RIME_PANEL_SELECT_MAIN, 25));
  EXPECT_FALSE(act(RIME_PANEL_SELECT_MAIN, 0));
  ASSERT_TRUE(act(RIME_PANEL_NEXT));
  EXPECT_EQ(1u, panel.emoji_group());
  EXPECT_EQ(0u, panel.emoji_index());
  EXPECT_FALSE(panel.Action(stale, RIME_PANEL_SELECT_MAIN, 0, 5));
  ASSERT_TRUE(act(RIME_PANEL_PREVIOUS));
  EXPECT_EQ(0u, panel.emoji_group());
  EXPECT_EQ(24u, panel.emoji_index());
  ASSERT_TRUE(act(RIME_PANEL_EMOJI_GROUP, 2));
  EXPECT_EQ(0u, panel.emoji_index());
  EXPECT_FALSE(act(RIME_PANEL_NEXT));
  EXPECT_FALSE(act(RIME_PANEL_EMOJI_GROUP, 3));
  ASSERT_TRUE(panel.Key(KeyEvent(XK_Page_Up, 0), 5));
  EXPECT_EQ(1u, panel.emoji_group());
  EXPECT_EQ(0u, panel.emoji_index());
  ASSERT_TRUE(panel.Key(KeyEvent(XK_Page_Down, 0), 5));
  EXPECT_EQ(2u, panel.emoji_group());
  ASSERT_TRUE(act(RIME_PANEL_COLLAPSE));
  EXPECT_FALSE(panel.emoji_open());
  EXPECT_FALSE(panel.expanded());
  EXPECT_EQ(1u, ctx.composition().back().selected_index);
  ASSERT_TRUE(act(RIME_PANEL_EMOJI));
  ASSERT_TRUE(act(RIME_PANEL_EMOJI_GROUP, 0));
  ASSERT_TRUE(act(RIME_PANEL_HIGHLIGHT, 16));
  string selected;
  ctx.select_notifier().connect(
      [&](Context* ctx) { selected = ctx->GetSelectedCandidate()->text(); });
  ASSERT_TRUE(panel.InterceptKey(KeyEvent(XK_2, 0)));
  EXPECT_EQ("🙂17", selected);
  EXPECT_FALSE(panel.emoji_open());
}

TEST_F(PanelTest, LibrarySuspendsAndReplacesAllSegments) {
  Start(18);
  auto& comp = ctx.composition();
  auto first = New<SimpleCandidate>("test", 0, 1, "你");
  Segment prefix(0, 1);
  prefix.status = Segment::kConfirmed;
  prefix.menu = New<Menu>();
  auto tr = New<FifoTranslation>();
  tr->Append(first);
  prefix.menu->AddTranslation(tr);
  comp.insert(comp.begin(), prefix);
  comp.back().start = 1;
  comp.back().end = 2;
  const auto menu = comp.back().menu;
  ASSERT_TRUE(ctx.Highlight(2));
  auto act = [&](RimePanelAction a) {
    return panel.Action(panel.revision(), a, 0, 5);
  };
  ASSERT_TRUE(act(RIME_PANEL_EXPAND));
  Library();
  ASSERT_TRUE(act(RIME_PANEL_EMOJI));
  EXPECT_EQ("wss", ctx.GetPreedit().text);
  EXPECT_TRUE(panel.InterceptKey(KeyEvent(XK_BackSpace, 0)));
  EXPECT_TRUE(panel.InterceptKey(KeyEvent(XK_b, 0)));
  EXPECT_TRUE(panel.emoji_open());
  ASSERT_TRUE(act(RIME_PANEL_COLLAPSE));
  ASSERT_TRUE(panel.expanded());
  ASSERT_EQ(2u, comp.size());
  EXPECT_EQ(menu, comp.back().menu);
  EXPECT_EQ(2u, comp.back().selected_index);
  ASSERT_TRUE(act(RIME_PANEL_EMOJI));
  vector<string> commits;
  ctx.commit_notifier().connect(
      [&](Context* c) { commits.push_back(c->GetCommitText()); });
  ASSERT_TRUE(act(RIME_PANEL_SELECT_MAIN));
  EXPECT_EQ(vector<string>({"🙂0"}), commits);
  EXPECT_FALSE(ctx.IsComposing());
  EXPECT_FALSE(panel.emoji_open());
  EXPECT_TRUE(ctx.input().empty());
  EXPECT_TRUE(comp.empty());
}

TEST_F(PanelTest, LosingFocusDoesNotCommitTheHiddenMenu) {
  Start(2);
  Library();
  ASSERT_TRUE(panel.Action(panel.revision(), RIME_PANEL_EMOJI, 0, 5));
  ctx.commit_notifier().connect(
      [](Context*) { FAIL() << "hidden menu committed"; });
  EXPECT_FALSE(ctx.Commit());
  EXPECT_FALSE(ctx.IsComposing());
  EXPECT_FALSE(panel.emoji_open());
}

TEST_F(PanelTest, SingleRowHostCanReachEveryEmoji) {
  Start(1);
  panel.Configure(RIME_PANEL_ENABLED | RIME_PANEL_EMOJI_SINGLE_ROW);
  Library();
  ASSERT_TRUE(panel.Action(panel.revision(), RIME_PANEL_EMOJI, 0, 5));
  EXPECT_FALSE(panel.Action(panel.revision(), RIME_PANEL_SELECT_MAIN, 8, 5));
  for (size_t index : {8u, 16u, 24u, 0u}) {
    ASSERT_TRUE(panel.Action(panel.revision(), RIME_PANEL_NEXT, 0, 5));
    EXPECT_EQ(index, panel.emoji_index());
  }
  EXPECT_EQ(1u, panel.emoji_group());
  ASSERT_TRUE(panel.Action(panel.revision(), RIME_PANEL_PREVIOUS, 0, 5));
  EXPECT_EQ(24u, panel.emoji_index());
}

TEST_F(PanelTest, OptionalShortcutsDoNotDisableMouseActions) {
  Start(18);
  panel.Configure(RIME_PANEL_ENABLED);
  ASSERT_TRUE(panel.Publish("custom", {Word()}, false, panel.generation()));
  EXPECT_FALSE(panel.Key(KeyEvent(XK_Alt_L, 0), 5));
  EXPECT_FALSE(panel.Key(KeyEvent(XK_Down, kAltMask), 5));
  EXPECT_FALSE(panel.Key(KeyEvent(XK_1, kAltMask), 5));
  EXPECT_TRUE(panel.Action(panel.revision(), RIME_PANEL_EXPAND, 0, 5));
  EXPECT_TRUE(panel.Action(panel.revision(), RIME_PANEL_SELECT_AUX, 0, 5));
}

TEST_F(PanelTest, SnapshotOwnsDataAndChecksSession) {
  auto* api = rime_get_api();
  ASSERT_TRUE(RIME_API_AVAILABLE(api, panel_action));
  auto id = api->create_session();
  auto other = api->create_session();
  ASSERT_TRUE(api->configure_panel(id, RIME_PANEL_ENABLED));
  ASSERT_TRUE(api->configure_panel(other, RIME_PANEL_ENABLED));
  auto* snap = api->get_panel_snapshot(id);
  ASSERT_NE(nullptr, snap);
  EXPECT_EQ(id, snap->session_id);
  EXPECT_FALSE(api->panel_action(other, snap->revision, RIME_PANEL_RESET, 0));
  api->destroy_session(id);
  EXPECT_STREQ("", snap->input);
  api->free_panel_snapshot(snap);
  api->destroy_session(other);
}
}  // namespace
}  // namespace rime
#endif
