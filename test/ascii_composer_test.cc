//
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

namespace rime {

TEST(RimeAsciiComposerTest, AbortingCompositionDiscardsRawKeys) {
  auto config = std::make_unique<Config>();
  std::istringstream definitions(R"YAML(
engine:
  processors: [ascii_composer, speller, express_editor]
  segmentors: [abc_segmentor, fallback_segmentor]
  translators: [echo_translator]
speller:
  alphabet: abcdefghijklmnopqrstuvwxyz
ascii_composer:
  switch_key:
    Shift_L: commit_code
  bindings:
    Tab: commit_raw_input
)YAML");
  ASSERT_TRUE(config->LoadFromStream(definitions));
  the<Engine> engine(Engine::Create());
  engine->ApplySchema(new Schema("ascii_composer_test", config.release()));
  auto* context = engine->context();
  vector<string> commits;
  auto connection = engine->sink().connect(
      [&](const string& text) { commits.push_back(text); });

  for (const string action : {"{Shift_L}{Release+Shift_L}", "{Tab}"}) {
    SCOPED_TRACE(action);
    context->set_option("ascii_mode", false);
    for (const auto& key : KeySequence("nizlnali"))
      ASSERT_TRUE(engine->ProcessKey(key));
    ASSERT_EQ("nizlnali", context->input());
    context->AbortComposition();
    EXPECT_TRUE(context->input().empty());
    EXPECT_TRUE(commits.empty());

    for (const auto& key : KeySequence("linuxxits"))
      ASSERT_TRUE(engine->ProcessKey(key));
    ASSERT_EQ("linuxxits", context->input());
    for (const auto& key : KeySequence(action))
      engine->ProcessKey(key);
    EXPECT_EQ((vector<string>{"linuxxits"}), commits);
    EXPECT_TRUE(context->input().empty());
    commits.clear();
  }
  connection.disconnect();
}

}  // namespace rime
