// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_ENGLISH_TRANSLATOR_H_
#define RIME_ENGLISH_TRANSLATOR_H_

#include <chrono>
#include <cstdint>
#include <rime/gear/table_translator.h>

namespace rime {

class EnglishTranslator : public TableTranslator {
 public:
  explicit EnglishTranslator(const Ticket& ticket);
  an<Translation> Query(const string& input, const Segment& segment) override;
  bool AppliesTo(const Segment& segment) const;
  bool IsShortCode(std::string_view input) const;
  UserDictionary* UserWords(const string& input) const;

 protected:
  bool LearnFromCommit(Context* ctx, Memory* writer) override;

 private:
  enum class Spacing { kOff, kBefore, kAfter, kSmart };
  Spacing SpacingFor(size_t start) const;
  std::string_view StripTrigger(std::string_view input,
                                size_t* marker_count) const;

  string option_;
  string trigger_;
  bool compose_ = false;
  bool raw_fallback_ = false;
  size_t max_candidates_ = 0;
  the<Dictionary> literal_dictionary_;
  Spacing spacing_ = Spacing::kOff;
  double spacing_timeout_ = 0.;
  std::chrono::steady_clock::time_point last_commit_;
  uint64_t last_commit_editor_generation_ = 0;
  boost::signals2::scoped_connection spacing_commit_;
  boost::signals2::scoped_connection spacing_option_;
};

}  // namespace rime

#endif  // RIME_ENGLISH_TRANSLATOR_H_
