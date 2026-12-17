// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_CONTEXTUAL_CODE_H_
#define RIME_CONTEXTUAL_CODE_H_

#include <bitset>
#include <rime/processor.h>
#include <rime/punctuation_preview.h>

namespace rime {

class Context;
class ConfigMap;

// A rule may consume a key before the speller, without changing the input
// mode. Previewing a key uses the very same matcher, without committing it.
class ContextualCode : public Processor, public PunctuationPreview {
 public:
  explicit ContextualCode(const Ticket& ticket);
  ~ContextualCode() override;
  ProcessResult ProcessKeyEvent(const KeyEvent& key_event) override;
  string PreviewPunctuation(char key) const override;

 private:
  struct Binding;
  void AddRule(const ConfigMap& rule);
  string Match(const Context& ctx, char key, string* next_tail = nullptr) const;
  string TextBeforeCaret(const Context& ctx) const;
  void TrackCommit(const Context& ctx, size_t bytes);

  map<char, vector<Binding>> bindings_;
  std::bitset<128> triggers_;
  size_t max_length_ = 0;
  uint64_t generation_ = 0;
  size_t history_bytes_ = 0;
  string matched_tail_;
  boost::signals2::scoped_connection commit_;
  boost::signals2::scoped_connection unhandled_;
};

}  // namespace rime

#endif  // RIME_CONTEXTUAL_CODE_H_
