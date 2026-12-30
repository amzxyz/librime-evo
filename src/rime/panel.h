// Copyright RIME Developers
// Distributed under the BSD License
#ifndef RIME_PANEL_H_
#define RIME_PANEL_H_

#include <rime/candidate.h>

namespace rime {
class ConfigList;
class Context;
class KeyEvent;
class Session;
const RimePanelSnapshot* MakePanelSnapshot(RimeSessionId id, Session& session);
void FreePanelSnapshot(const RimePanelSnapshot* snapshot);

// A generation owns its producers. A revision identifies one actionable view
// of that generation (including highlight, focus and viewport changes).
class RIME_DLL Panel {
 public:
  struct Tip {
    string id, text, level;
    int priority;
  };
  struct Item {
    string source;
    an<Candidate> candidate;
    uint64_t id;
  };
  using Provider = function<void(Panel&, const an<Candidate>&)>;

  explicit Panel(Context* context);
  void Configure(int flags);
  bool enabled() const { return flags_ & RIME_PANEL_ENABLED; }
  bool expanded() const { return expanded_ || emoji_; }
  bool focused() const { return focus_ && !emoji_; }
  struct EmojiGroup {
    string name;
    vector<string> symbols;
  };
  static constexpr size_t kEmojiColumns = 8;
  size_t emoji_page_size() const {
    return (flags_ & RIME_PANEL_EMOJI_SINGLE_ROW) ? kEmojiColumns
                                                  : 3 * kEmojiColumns;
  }
  void LoadEmojiLibrary(const an<ConfigList>& list);
  const vector<EmojiGroup>& emoji_groups() const { return groups_; }
  size_t emoji_group() const { return group_; }
  size_t emoji_index() const { return face_; }
  bool emoji_open() const { return emoji_; }
  uint64_t revision() const { return revision_; }
  uint64_t generation() const { return generation_; }
  void Begin();
  void ResetInteraction();
  void HighlightChanged();
  void Refresh();
  void OnHighlight(Provider provider);
  vector<Tip> Tips() const;
  bool SetTip(const string& id,
              const string& text,
              const string& level,
              int priority,
              uint64_t generation);
  bool Publish(const string& source,
               CandidateList items,
               bool fallback,
               uint64_t generation);
  const vector<Item>& aux() const { return aux_; }
  bool InterceptKey(const KeyEvent& key);
  bool Key(const KeyEvent& key, size_t columns);
  bool Action(uint64_t revision,
              RimePanelAction action,
              size_t index,
              size_t columns);
  size_t Capacity(size_t columns) const {
    return columns * (expanded_ ? 3 : 1);
  }
  size_t PageStart(size_t columns) const;
  bool CanExpand(size_t columns) const;

 private:
  struct Source {
    string id;
    CandidateList items;
    bool fallback;
  };
  void Change();
  void Rebuild();
  void ReleaseFocus();
  bool SelectAux(size_t index);
  bool SelectCandidate(an<Candidate> candidate);
  bool EmojiAction(RimePanelAction action, size_t index);
  bool EmojiKey(int code);
  Context* const ctx_;
  uint64_t generation_ = 0, revision_ = 0;
  int flags_ = 0;
  bool expanded_ = false, focus_ = false, emoji_ = false;
  bool held_ = false, consume_alt_ = false;
  int consumed_key_ = 0;
  vector<Tip> tips_;
  vector<Source> sources_;
  vector<Item> aux_;
  vector<EmojiGroup> groups_;
  size_t group_ = 0, face_ = 0;
  vector<Provider> providers_;
};
}  // namespace rime
#endif
