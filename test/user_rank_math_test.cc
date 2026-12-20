#include <cmath>
#include <limits>
#include <gtest/gtest.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/translator_commons.h>
#include <rime/gear/user_rank.h>
#include <rime/gear/user_rank_math.h>

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST(UserRankMathTest, OnlyFirstPlaceRaisesTheQueryLocalWeight) {
  using namespace rime;
  UserDictEntryIterator users;
  auto top = New<DictEntry>();
  top->weight = -4;
  auto pin = New<DictEntry>();
  pin->weight = -12;
  pin->manual_position = 2;
  auto weak = New<DictEntry>();
  weak->weight = -2;
  weak->manual_position = 1;
  weak->abbreviated_auxiliary = true;
  users.Add(an<DictEntry>(top));
  users.Add(an<DictEntry>(pin));
  users.Add(an<DictEntry>(weak));
  user_rank::PromoteSentenceHead(nullptr, users);
  EXPECT_EQ(-12, users.entries()[1]->weight);
  pin->manual_position = 1;
  user_rank::PromoteSentenceHead(nullptr, users);
  const auto& promoted = users.entries()[1];
  EXPECT_GT(promoted->weight, top->weight);
  EXPECT_EQ(std::nextafter(top->weight, 0.), promoted->weight);
  EXPECT_EQ(-12, pin->weight);
  EXPECT_EQ(-2, weak->weight);
}

TEST(UserRankMathTest, ManualEditsExcludeFilterOutputAndIncompleteWords) {
  using namespace rime;
  auto entry = New<DictEntry>();
  entry->text = "原词";
  auto word = New<Phrase>(nullptr, "phrase", 0, 3, entry);
  EXPECT_EQ(word, user_rank::EditableWord(word));
  EXPECT_FALSE(
      user_rank::EditableWord(New<SimpleCandidate>("abbrev", 0, 3, "能不能")));
  EXPECT_FALSE(
      user_rank::EditableWord(New<ShadowCandidate>(word, "custom_phrase")));
  EXPECT_FALSE(
      user_rank::EditableWord(New<ShadowCandidate>(word, "phrase", "改写")));
  EXPECT_FALSE(user_rank::EditableWord(New<Sentence>(nullptr)));
  entry->remaining_code_length = 1;
  EXPECT_FALSE(user_rank::EditableWord(word));
  auto latin = New<DictEntry>();
  latin->text = "way";
  auto english = New<Phrase>(nullptr, "table", 0, 3, latin);
  EXPECT_EQ(english, user_rank::EditableWord(
                         New<ShadowCandidate>(english, "english", " Way")));
  EXPECT_FALSE(user_rank::EditableWord(
      New<ShadowCandidate>(english, "english", "another")));
}

#endif

TEST(UserRankMathTest, Midpoint) {
  const auto w = rime::user_rank::WeightBetween(10.0, 8.0);
  EXPECT_GT(w, 8.0);
  EXPECT_LT(w, 10.0);
}
TEST(UserRankMathTest, EqualWeightUsesPosition) {
  using namespace rime::user_rank;
  EXPECT_EQ(WeightBetween(8.0, 8.0), 8.0);
  EXPECT_FALSE(PreferPinnedOnTie(50, 49));
  EXPECT_TRUE(PreferPinnedOnTie(50, 50));
}
TEST(UserRankMathTest, EdgeAndAdjacentFloat) {
  using namespace rime::user_rank;
  const double x = 8.0;
  const double y = std::nextafter(x, std::numeric_limits<double>::infinity());
  EXPECT_EQ(WeightBetween(y, x), x);
  EXPECT_GT(WeightBetween(std::numeric_limits<double>::infinity(), x), x);
  EXPECT_LT(WeightBetween(x, -std::numeric_limits<double>::infinity()), x);
}

TEST(UserRankMathTest, TiedPinsKeepOrdinaryEntriesInTheirStableSlots) {
  rime::UserDictEntryIterator entries;
  auto add = [&](const char* text, int position, uint64_t version) {
    auto entry = rime::New<rime::DictEntry>();
    entry->text = text;
    entry->weight = 1.0;
    entry->manual_position = position;
    entry->manual_version = version;
    entries.Add(std::move(entry));
  };
  add("later", 4, 10);
  add("ordinary first", 0, 0);
  add("older", 1, 5);
  add("ordinary second", 0, 0);
  add("newer", 1, 6);
  entries.SortAll();
  for (const char* expected :
       {"newer", "ordinary first", "older", "ordinary second", "later"}) {
    ASSERT_FALSE(entries.exhausted());
    EXPECT_EQ(expected, entries.Peek()->text);
    entries.Next();
  }
  EXPECT_TRUE(entries.exhausted());
}
