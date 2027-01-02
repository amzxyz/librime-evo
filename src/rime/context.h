//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-04-24 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_CONTEXT_H_
#define RIME_CONTEXT_H_

#include <cstdint>
#include <optional>
#include <rime/common.h>
#include <rime/commit_history.h>
#include <rime/composition.h>
#include <rime/panel.h>
#include <rime/config/runtime_settings.h>

namespace rime {

class Candidate;
class KeyEvent;

class RIME_DLL Context {
 public:
  using Notifier = signal<void(Context* ctx)>;
  using OptionUpdateNotifier = signal<void(Context* ctx, const string& option)>;
  using PropertyUpdateNotifier =
      signal<void(Context* ctx, const string& property)>;
  using KeyEventNotifier =
      signal<void(Context* ctx, const KeyEvent& key_event)>;

  Panel& panel() { return panel_; }
  const Panel& panel() const { return panel_; }
  Context() = default;
  ~Context() = default;

  bool Commit();
  string GetCommitText() const;
  string GetScriptText() const;
  Preedit GetPreedit() const;
  bool IsComposing() const;
  bool HasMenu() const;
  an<Candidate> GetSelectedCandidate() const;

  Composition::CandidatePreview GetCandidatePreview() const;

  bool PushInput(char ch);
  bool PushInput(const string& str);
  bool PopInput(size_t len = 1);
  bool DeleteInput(size_t len = 1);
  void Clear();
  // Clear and notify abort
  void AbortComposition();

  // return false if there is no candidate at index
  bool Select(size_t index);
  // return false if the selected index has not changed
  bool Highlight(size_t index);
  bool DeleteCandidate(size_t index);
  // return false if there's no candidate for current segment
  bool ConfirmCurrentSelection();
  bool ConfirmSelectionByUser();
  bool DeleteCurrentSelection();
  void BeginEditing();
  bool ConfirmPreviousSelection();  // deprecated
  bool ReopenPreviousSegment();
  bool ClearPreviousSegment();
  bool ReopenPreviousSelection();
  bool ClearNonConfirmedComposition();
  bool RefreshNonConfirmedComposition();

  bool ReplaceInput(size_t start, size_t end, const string& replacement);
  void set_input(const string& value);
  bool SetInputWithCaret(const string& value, size_t caret);
  const string& input() const { return input_; }

  void set_caret_pos(size_t caret_pos);
  size_t caret_pos() const { return caret_pos_; }

  void set_composition(Composition&& comp);
  Composition& composition() { return composition_; }
  const Composition& composition() const { return composition_; }
  CommitHistory& commit_history() { return commit_history_; }
  const CommitHistory& commit_history() const { return commit_history_; }

  struct EditorContext {
    uint64_t id;
    std::optional<string> text_before;
    std::optional<string> text_after;
    std::optional<bool> has_selection;
  };
  void SetEditorContext(std::optional<EditorContext> context);
  const std::optional<EditorContext>& editor_context() const {
    return editor_context_;
  }
  uint64_t editor_context_generation() const {
    return editor_context_generation_;
  }

  void set_option(const string& name, bool value);
  bool get_option(const string& name) const;
  void set_property(const string& name, const string& value);
  string get_property(const string& name) const;
  // Schema-owned settings are values, not synthetic boolean options.
  struct SettingSelection {
    vector<string> values;
    an<ConfigItem> item;
    // Present only when the selected option itself references another setting.
    vector<string> choices;
  };
  const vector<string>& setting_values(const string& group) const {
    static const vector<string> empty;
    auto found = settings_.find(group);
    return found == settings_.end() ? empty : found->second.values;
  }
  const vector<string>& setting_choices(const string& group) const {
    auto found = settings_.find(group);
    if (found != settings_.end() && !found->second.choices.empty())
      return found->second.choices;
    return setting_values(group);
  }
  an<ConfigItem> setting_item(const string& group) const;
  bool setting_selected(const string& group, const string& value) const {
    for (const auto& selected : setting_choices(group)) {
      if (selected == value)
        return true;
    }
    return false;
  }
  void SetSettingValues(const string& group,
                        vector<string> values,
                        vector<string> choices = {});
  void SwapSettingSelection(const string& group, SettingSelection& selection);
  void ClearSettings() {
    settings_.clear();
    setting_groups_.clear();
  }
  const map<string, SettingGroupConfig>& setting_groups() const {
    return setting_groups_;
  }
  void SetSettingGroups(map<string, SettingGroupConfig> groups) {
    setting_groups_ = std::move(groups);
  }

  const map<string, bool>& options() const { return options_; }
  const map<string, string>& properties() const { return properties_; }
  // options and properties starting with '_' are local to schema;
  // others are session scoped.
  void ClearTransientOptions();
  // Drop the previous schema's declared switch state without notifications.
  void ClearSchemaOptions(const set<string>& names) {
    for (const auto& name : names)
      options_.erase(name);
  }

  Notifier& commit_notifier() { return commit_notifier_; }
  Notifier& select_notifier() { return select_notifier_; }
  Notifier& update_notifier() { return update_notifier_; }
  Notifier& delete_notifier() { return delete_notifier_; }
  Notifier& abort_notifier() { return abort_notifier_; }
  OptionUpdateNotifier& option_update_notifier() {
    return option_update_notifier_;
  }
  PropertyUpdateNotifier& property_update_notifier() {
    return property_update_notifier_;
  }
  KeyEventNotifier& unhandled_key_notifier() { return unhandled_key_notifier_; }

 private:
  bool ConfirmSelection(bool by_user);
  string GetSoftCursor() const;

  string input_;
  size_t caret_pos_ = 0;
  Composition composition_;
  CommitHistory commit_history_;
  std::optional<EditorContext> editor_context_;
  uint64_t editor_context_generation_ = 0;
  map<string, bool> options_;
  map<string, SettingSelection> settings_;
  map<string, SettingGroupConfig> setting_groups_;
  map<string, string> properties_;

  Notifier commit_notifier_;
  Notifier select_notifier_;
  Notifier update_notifier_;
  Notifier delete_notifier_;
  Notifier abort_notifier_;
  OptionUpdateNotifier option_update_notifier_;
  PropertyUpdateNotifier property_update_notifier_;
  KeyEventNotifier unhandled_key_notifier_;
  bool* deferred_refresh_ = nullptr;
  Panel panel_{this};
};

}  // namespace rime

#endif  // RIME_CONTEXT_H_
