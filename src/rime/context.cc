//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-05-08 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <utility>
#include <utf8.h>
#include <boost/scope_exit.hpp>
#include <rime/candidate.h>
#include <rime/context.h>
#include <rime/menu.h>
#include <rime/segmentation.h>

namespace rime {

const string kSelectedBeforeEditing = "selected_before_editing";

an<ConfigItem> Context::setting_item(const string& group) const {
  auto found = settings_.find(group);
  return found == settings_.end() ? nullptr : found->second.item;
}

void Context::SetSettingValues(const string& group,
                               vector<string> values,
                               vector<string> choices) {
  auto found = setting_groups_.find(group);
  auto item = found != setting_groups_.end()
                  ? found->second.MakeConfigItem(values, true)
                  : nullptr;
  settings_[group] = {std::move(values), std::move(item), std::move(choices)};
}

void Context::SwapSettingSelection(const string& group,
                                   SettingSelection& selection) {
  std::swap(settings_.at(group), selection);
}

bool Context::Commit() {
  // A focus change must not commit the hidden conversion behind a palette.
  if (panel_.emoji_open()) {
    Clear();
    return false;
  }
  if (!IsComposing())
    return false;
  // notify the engine and interesting components
  commit_notifier_(this);
  if (editor_context_) {
    // The frontend will report what the editor actually accepted.
    editor_context_->text_before.reset();
    editor_context_->text_after.reset();
    editor_context_->has_selection.reset();
  }
  // start over
  Clear();
  return true;
}

void Context::SetEditorContext(std::optional<EditorContext> context) {
  if (editor_context_.has_value() != context.has_value() ||
      (context && editor_context_->id != context->id)) {
    ++editor_context_generation_;
    panel_.ResetInteraction();
  }
  editor_context_ = std::move(context);
}

string Context::GetCommitText() const {
  if (get_option("dumb"))
    return string();
  return composition_.GetCommitText();
}

string Context::GetScriptText() const {
  return composition_.GetScriptText();
}

static const string kCaretSymbol("\xe2\x80\xb8");  // U+2038 ‸ CARET

string Context::GetSoftCursor() const {
  return get_option("soft_cursor") ? kCaretSymbol : string();
}

Preedit Context::GetPreedit() const {
  if (panel_.emoji_open())
    return {input_, caret_pos_, 0, input_.size()};
  return composition_.GetPreedit(input_, caret_pos_,
                                 panel_.enabled() ? string() : GetSoftCursor());
}

bool Context::IsComposing() const {
  return !input_.empty() || !composition_.empty();
}

bool Context::HasMenu() const {
  if (composition_.empty())
    return false;
  const auto& menu(composition_.back().menu);
  return menu && !menu->empty();
}

an<Candidate> Context::GetSelectedCandidate() const {
  if (composition_.empty())
    return nullptr;
  return composition_.back().GetSelectedCandidate();
}

bool Context::PushInput(char ch) {
  if (caret_pos_ >= input_.length()) {
    input_.push_back(ch);
    caret_pos_ = input_.length();
  } else {
    input_.insert(caret_pos_, 1, ch);
    ++caret_pos_;
  }
  update_notifier_(this);
  return true;
}

bool Context::PushInput(const string& str) {
  if (caret_pos_ >= input_.length()) {
    input_ += str;
    caret_pos_ = input_.length();
  } else {
    input_.insert(caret_pos_, str);
    caret_pos_ += str.length();
  }
  update_notifier_(this);
  return true;
}

bool Context::PopInput(size_t len) {
  if (caret_pos_ < len)
    return false;
  caret_pos_ -= len;
  input_.erase(caret_pos_, len);
  update_notifier_(this);
  return true;
}

bool Context::DeleteInput(size_t len) {
  if (caret_pos_ + len > input_.length())
    return false;
  input_.erase(caret_pos_, len);
  update_notifier_(this);
  return true;
}

void Context::Clear() {
  panel_.Begin();
  input_.clear();
  caret_pos_ = 0;
  composition_.clear();
  update_notifier_(this);
}

void Context::AbortComposition() {
  Clear();
  abort_notifier_(this);
}

bool Context::Select(size_t index) {
  if (composition_.empty())
    return false;
  Segment& seg(composition_.back());
  if (auto cand = seg.GetCandidateAt(index)) {
    seg.selected_index = index;
    seg.status = Segment::kSelected;
    seg.RecordUserSelection(*cand, input_.size());
    DLOG(INFO) << "Selected: '" << cand->text() << "', index = " << index;
    select_notifier_(this);
    return true;
  }
  return false;
}

bool Context::Highlight(size_t index) {
  if (composition_.empty() || !composition_.back().menu)
    return false;
  Segment& seg(composition_.back());
  size_t candidate_count = seg.menu->Prepare(index + 1);
  size_t new_index =
      candidate_count > 0 ? (std::min)(candidate_count - 1, index) : 0;
  size_t previous_index = seg.selected_index;
  if (previous_index == new_index) {
    DLOG(INFO) << "selection has not changed, currently at " << new_index;
    return false;
  }
  seg.selected_index = new_index;
  panel_.HighlightChanged();
  update_notifier_(this);
  DLOG(INFO) << "selection changed from: " << previous_index
             << " to: " << new_index;
  return true;
}

bool Context::DeleteCandidate(size_t index) {
  if (composition_.empty())
    return false;
  Segment& seg(composition_.back());
  auto candidate = seg.GetCandidateAt(index);
  if (!candidate)
    return false;
  seg.selected_index = index;
  DLOG(INFO) << "Deleting candidate: " << candidate->text();
  // Keep the deleted candidate selected until all listeners have seen it.
  bool refresh = false;
  {
    auto* previous_refresh = std::exchange(deferred_refresh_, &refresh);
    BOOST_SCOPE_EXIT_ALL(&) {
      deferred_refresh_ = previous_refresh;
    };
    delete_notifier_(this);
  }
  if (refresh)
    RefreshNonConfirmedComposition();
  return true;  // CAVEAT: this doesn't mean anything is deleted for sure
}

bool Context::DeleteCurrentSelection() {
  if (composition_.empty())
    return false;
  Segment& seg(composition_.back());
  return DeleteCandidate(seg.selected_index);
}

bool Context::ConfirmCurrentSelection() {
  return ConfirmSelection(false);
}

bool Context::ConfirmSelectionByUser() {
  return ConfirmSelection(true);
}

bool Context::ConfirmSelection(bool by_user) {
  if (composition_.empty())
    return false;
  Segment& seg(composition_.back());
  seg.status = Segment::kSelected;
  if (auto cand = seg.GetSelectedCandidate()) {
    if (by_user)
      seg.RecordUserSelection(*cand, input_.size());
    else
      seg.ClearUserSelection();
    DLOG(INFO) << "Confirmed: '" << cand->text()
               << "', selected_index = " << seg.selected_index;
  } else {
    seg.ClearUserSelection();
    if (seg.end == seg.start) {
      // fluid_editor will confirm the whole sentence
      return false;
    }
    // confirm raw input
  }
  select_notifier_(this);
  return true;
}

void Context::BeginEditing() {
  for (auto it = composition_.rbegin(); it != composition_.rend(); ++it) {
    if (it->status > Segment::kSelected) {
      return;
    }
    if (it->status == Segment::kSelected) {
      it->tags.insert(kSelectedBeforeEditing);
      return;
    }
  }
}

bool Context::ConfirmPreviousSelection() {
  BeginEditing();
  return false;
}

bool Context::ReopenPreviousSegment() {
  if (composition_.Trim()) {
    if (!composition_.empty() &&
        composition_.back().status >= Segment::kSelected) {
      composition_.back().Reopen(caret_pos());
    }
    update_notifier_(this);
    return true;
  }
  return false;
}

bool Context::ClearPreviousSegment() {
  if (composition_.empty())
    return false;
  size_t where = composition_.back().start;
  if (where >= input_.length())
    return false;
  set_input(input_.substr(0, where));
  return true;
}

bool Context::ReopenPreviousSelection() {
  for (auto it = composition_.rbegin(); it != composition_.rend(); ++it) {
    if (it->status > Segment::kSelected)
      return false;
    if (it->status == Segment::kSelected) {
      // do not reopen the previous selection after editing input.
      if (it->tags.count(kSelectedBeforeEditing) != 0) {
        return false;
      }
      while (it != composition_.rbegin()) {
        composition_.pop_back();
      }
      it->Reopen(caret_pos());
      update_notifier_(this);
      return true;
    }
  }
  return false;
}

bool Context::ClearNonConfirmedComposition() {
  bool reverted = false;
  while (!composition_.empty() &&
         composition_.back().status < Segment::kSelected) {
    composition_.pop_back();
    reverted = true;
  }
  if (reverted) {
    composition_.Forward();
    DLOG(INFO) << "composition: " << composition_.GetDebugText();
  }
  return reverted;
}

bool Context::RefreshNonConfirmedComposition() {
  if (deferred_refresh_) {
    *deferred_refresh_ = true;
    return true;
  }
  if (ClearNonConfirmedComposition()) {
    update_notifier_(this);
    return true;
  }
  return false;
}

void Context::set_caret_pos(size_t caret_pos) {
  if (caret_pos > input_.length())
    caret_pos_ = input_.length();
  else
    caret_pos_ = caret_pos;
  update_notifier_(this);
}

void Context::set_composition(Composition&& comp) {
  panel_.Begin();
  composition_ = std::move(comp);
}

bool Context::ReplaceInput(size_t start,
                           size_t end,
                           const string& replacement) {
  if (start < composition_.GetConfirmedPosition() || start >= end ||
      end > caret_pos_ || end > input_.size() || replacement.empty())
    return false;
  if (input_.compare(start, end - start, replacement) == 0)
    return false;
  input_.replace(start, end - start, replacement);
  caret_pos_ = caret_pos_ - (end - start) + replacement.size();
  update_notifier_(this);
  return true;
}

void Context::set_input(const string& value) {
  input_ = value;
  caret_pos_ = input_.length();
  update_notifier_(this);
}

bool Context::SetInputWithCaret(const string& value, size_t caret) {
  const auto confirmed = composition_.GetConfirmedPosition();
  if (caret > value.size() || caret < confirmed ||
      (caret < value.size() &&
       (static_cast<unsigned char>(value[caret]) & 0xc0) == 0x80) ||
      value.compare(0, confirmed, input_, 0, confirmed) != 0 ||
      !utf8::is_valid(value.begin(), value.end()))
    return false;
  if (value != input_ || caret != caret_pos_) {
    input_ = value;
    caret_pos_ = caret;
    update_notifier_(this);
  }
  return true;
}

void Context::set_option(const string& name, bool value) {
  options_[name] = value;
  DLOG(INFO) << "Context::set_option " << name << " = " << value;
  option_update_notifier_(this, name);
}

bool Context::get_option(const string& name) const {
  auto it = options_.find(name);
  if (it != options_.end())
    return it->second;
  else
    return false;
}

void Context::set_property(const string& name, const string& value) {
  properties_[name] = value;
  property_update_notifier_(this, name);
}

string Context::get_property(const string& name) const {
  auto it = properties_.find(name);
  if (it != properties_.end())
    return it->second;
  else
    return string();
}

void Context::ClearTransientOptions() {
  DLOG(INFO) << "Context::ClearTransientOptions";
  auto opt = options_.lower_bound("_");
  while (opt != options_.end() && !opt->first.empty() && opt->first[0] == '_') {
    DLOG(INFO) << "cleared opption: " << opt->first;
    options_.erase(opt++);
  }
  auto prop = properties_.lower_bound("_");
  while (prop != properties_.end() && !prop->first.empty() &&
         prop->first[0] == '_') {
    properties_.erase(prop++);
  }
}

Composition::CandidatePreview Context::GetCandidatePreview() const {
  if (panel_.emoji_open())
    return {};
  // pass the un-truncated input_ so the preview can include chars past the
  // caret
  return composition_.GetCandidatePreview(input_);
}

}  // namespace rime
