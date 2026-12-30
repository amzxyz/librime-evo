// Copyright RIME Developers
// Distributed under the BSD License
#include <algorithm>
#include <atomic>
#include <tuple>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/service.h>
#include <rime/schema.h>
#include <rime/gear/user_rank_actions.h>
#include <rime/key_event.h>
#include <rime/menu.h>
#include <rime/translation.h>

namespace rime {
namespace {
// IDs must remain distinct even if a session address is recycled.
std::atomic<uint64_t> serial{0};

int Severity(const string& level) {
  if (level == "error")
    return 2;
  if (level == "warning")
    return 1;
  return 0;
}

an<Menu> SelectionMenu(const CandidateList& items) {
  auto menu = New<Menu>();
  auto fifo = New<FifoTranslation>();
  for (const auto& candidate : items)
    fifo->Append(candidate);
  menu->AddTranslation(fifo);
  return menu;
}
}  // namespace

Panel::Panel(Context* context) : ctx_(context) {
  Begin();
}

void Panel::Change() {
  revision_ = ++serial;
}

void Panel::Configure(int flags) {
  if (flags == flags_)
    return;
  const bool rebuild = (flags ^ flags_) & RIME_PANEL_ENABLED;
  flags_ = flags;
  ResetInteraction();
  if (rebuild)
    Begin();
  if (rebuild && ctx_->IsComposing())
    ctx_->RefreshNonConfirmedComposition();
}

void Panel::Begin() {
  providers_.clear();
  sources_.clear();
  aux_.clear();
  groups_.clear();
  group_ = face_ = 0;
  tips_.clear();
  focus_ = held_ = expanded_ = emoji_ = false;
  Change();
  generation_ = revision_;
}

void Panel::ResetInteraction() {
  ReleaseFocus();
  consume_alt_ = emoji_ = expanded_ = false;
  consumed_key_ = 0;
  Change();
}

vector<Panel::Tip> Panel::Tips() const {
  if (!ctx_->IsComposing() || emoji_)
    return {};
  auto tips = tips_;
  auto legacy = ctx_->composition().GetPrompt();
  if (!legacy.empty())
    tips.push_back({"segment", legacy, "info", 0});
  std::stable_sort(tips.begin(), tips.end(), [](const Tip& a, const Tip& b) {
    return make_pair(Severity(a.level), a.priority) >
           make_pair(Severity(b.level), b.priority);
  });
  return tips;
}

bool Panel::SetTip(const string& id,
                   const string& text,
                   const string& level,
                   int priority,
                   uint64_t generation) {
  if (!enabled() || id.empty() || generation != generation_ ||
      !ctx_->IsComposing())
    return false;
  auto it = std::find_if(tips_.begin(), tips_.end(),
                         [&](const Tip& tip) { return tip.id == id; });
  if (text.empty()) {
    if (it == tips_.end())
      return true;
    tips_.erase(it);
  } else if (it == tips_.end()) {
    tips_.push_back({id, text, level, priority});
  } else {
    if (it->text == text && it->priority == priority && it->level == level)
      return true;
    *it = {id, text, level, priority};
  }
  Change();
  return true;
}

bool Panel::Publish(const string& source,
                    CandidateList items,
                    bool fallback,
                    uint64_t generation) {
  if (!enabled() || generation != generation_ || source.empty() ||
      ctx_->composition().empty())
    return false;
  const auto& seg = ctx_->composition().back();
  for (const auto& cand : items) {
    if (!cand || cand->text().empty() || cand->start() != seg.start ||
        cand->end() <= seg.start || cand->end() > seg.end)
      return false;
  }
  auto it = std::find_if(sources_.begin(), sources_.end(),
                         [&](const Source& s) { return s.id == source; });
  if (it == sources_.end()) {
    if (items.empty())
      return true;
    sources_.push_back({source, std::move(items), fallback});
  } else {
    it->items = std::move(items);
    it->fallback = fallback;
  }
  // While Alt is down the visible objects stay pinned until release.
  if (!focus_)
    Rebuild();
  return true;
}

void Panel::Rebuild() {
  vector<Item> next;
  set<std::tuple<size_t, size_t, string>> seen;
  for (const auto& producer : sources_) {
    for (const auto& word : producer.items) {
      if (!seen.emplace(word->start(), word->end(), word->text()).second)
        continue;
      auto id = std::hash<string>{}(producer.id);
      boost::hash_combine(id, word->start());
      boost::hash_combine(id, word->end());
      boost::hash_combine(id, word->text());
      next.push_back({producer.id, word, id});
    }
  }
  aux_.swap(next);
  Change();
}

void Panel::OnHighlight(Provider provider) {
  providers_.push_back(std::move(provider));
}

void Panel::Refresh() {
  if (!enabled() || ctx_->composition().empty())
    return;
  auto& seg = ctx_->composition().back();
  if (!seg.menu || seg.status >= Segment::kSelected)
    return;
  // Materialise only the selected item. A lazy translator or Lua filter can
  // publish auxiliary candidates during Peek(), including for an empty stream.
  auto candidate = seg.GetSelectedCandidate();
  if (!candidate && !sources_.empty()) {
    CandidateList fallback;
    set<std::tuple<size_t, size_t, string>> seen;
    for (auto& source : sources_) {
      if (!source.fallback)
        continue;
      for (const auto& word : source.items) {
        if (seen.emplace(word->start(), word->end(), word->text()).second)
          fallback.push_back(word);
      }
      source.items.clear();
    }
    if (!fallback.empty()) {
      seg.menu = SelectionMenu(fallback);
      candidate = seg.GetSelectedCandidate();
      Rebuild();
    }
  }
  for (const auto& provider : providers_)
    provider(*this, candidate);
}

void Panel::HighlightChanged() {
  if (!enabled())
    return;
  ReleaseFocus();
  emoji_ = false;
  Change();
  Refresh();
}

void Panel::ReleaseFocus() {
  held_ = false;
  if (focus_) {
    focus_ = false;
    Rebuild();
  }
}

bool Panel::SelectAux(size_t index) {
  return index < aux_.size() && SelectCandidate(aux_[index].candidate);
}

bool Panel::SelectCandidate(an<Candidate> candidate) {
  if (ctx_->composition().empty() || Menu::IsPreparing())
    return false;
  auto& seg = ctx_->composition().back();
  if (seg.status >= Segment::kSelected || candidate->start() != seg.start ||
      candidate->end() > seg.end || candidate->end() <= seg.start)
    return false;
  // Keep the genuine candidate, language, reading, span and selection
  // notification. No display string is ever written to the application here.
  seg.menu = SelectionMenu({candidate});
  Begin();
  return ctx_->Select(0);
}

// Retain symbols as text only while this composition is alive. The snapshot
// materialises one page, and only the chosen symbol enters the real menu.
void Panel::LoadEmojiLibrary(const an<ConfigList>& list) {
  if (!list || !groups_.empty() || emoji_)
    return;
  for (const auto& row : *list) {
    auto group = As<ConfigMap>(row);
    if (!group)
      continue;
    auto name = group->GetValue("name");
    auto symbols = As<ConfigList>(group->Get("symbols"));
    if (!name || name->empty() || !symbols)
      continue;
    EmojiGroup entry{name->str(), {}};
    set<string> seen;
    for (const auto& item : *symbols) {
      auto word = As<ConfigValue>(item);
      if (word && !word->empty() && seen.insert(word->str()).second)
        entry.symbols.push_back(word->str());
    }
    if (!entry.symbols.empty())
      groups_.push_back(std::move(entry));
  }
}

bool Panel::EmojiAction(RimePanelAction action, size_t index) {
  const auto& words = groups_[group_].symbols;
  const size_t page_size = emoji_page_size();
  const size_t first = face_ / page_size * page_size;
  switch (action) {
    case RIME_PANEL_EMOJI_GROUP:
      if (index >= groups_.size())
        return false;
      group_ = index;
      face_ = 0;
      break;
    case RIME_PANEL_PREVIOUS:
      if (first) {
        face_ = first - page_size;
      } else if (group_) {
        const auto last = groups_[--group_].symbols.size() - 1;
        face_ = last / page_size * page_size;
      } else {
        return false;
      }
      break;
    case RIME_PANEL_NEXT:
      if (first + page_size < words.size()) {
        face_ = first + page_size;
      } else if (group_ + 1 < groups_.size()) {
        ++group_;
        face_ = 0;
      } else {
        return false;
      }
      break;
    case RIME_PANEL_HIGHLIGHT:
    case RIME_PANEL_SELECT_MAIN:
      if (index < first || index >= first + page_size || index >= words.size())
        return false;
      if (action == RIME_PANEL_SELECT_MAIN) {
        // The library replaces the whole composition, including a previously
        // selected prefix and any input to the right of the caret. Keep that
        // composition untouched until the user confirms a symbol.
        const auto end = ctx_->input().size();
        auto menu = SelectionMenu(
            {New<SimpleCandidate>("emoji", 0, end, words[index])});
        Composition replacement;
        replacement.Reset(ctx_->input());
        replacement.emplace_back(0, end);
        replacement.back().menu = menu;
        ctx_->set_composition(std::move(replacement));
        if (!ctx_->Select(0))
          return false;
        // Editors without auto-commit can leave the selected segment open.
        // Never commit a new composition started by a notifier.
        if (!ctx_->composition().empty() &&
            ctx_->composition().front().menu == menu)
          ctx_->Commit();
        return true;
      }
      face_ = index;
      break;
    case RIME_PANEL_COLLAPSE:
    case RIME_PANEL_EMOJI:
      emoji_ = false;
      break;
    default:
      return false;
  }
  Change();
  return true;
}

bool Panel::EmojiKey(int code) {
  const auto count = groups_[group_].symbols.size();
  if (code >= XK_0 && code <= XK_9) {
    const size_t slot = (code - XK_0 + 9) % 10;
    if (slot < kEmojiColumns)
      EmojiAction(RIME_PANEL_SELECT_MAIN,
                  face_ / kEmojiColumns * kEmojiColumns + slot);
    return true;
  }
  switch (code) {
    case XK_space:
    case XK_Return:
      return EmojiAction(RIME_PANEL_SELECT_MAIN, face_);
    case XK_Page_Up:
    case XK_Page_Down:
      EmojiAction(code == XK_Page_Up ? RIME_PANEL_PREVIOUS : RIME_PANEL_NEXT,
                  0);
      return true;
    case XK_Tab:
      return EmojiAction(RIME_PANEL_EMOJI_GROUP, (group_ + 1) % groups_.size());
    case XK_Left:
    case XK_Right:
    case XK_Up:
    case XK_Down: {
      const size_t step =
          code == XK_Left || code == XK_Right ? 1 : kEmojiColumns;
      if (code == XK_Left || code == XK_Up) {
        if (face_ >= step) {
          face_ -= step;
        } else if (group_) {
          face_ = groups_[--group_].symbols.size() - 1;
        } else {
          return true;
        }
      } else if (face_ + step < count) {
        face_ += step;
      } else if (face_ + 1 < count && face_ / step < (count - 1) / step) {
        face_ = count - 1;
      } else if (group_ + 1 < groups_.size()) {
        ++group_;
        face_ = 0;
      } else {
        return true;
      }
      Change();
      return true;
    }
    default:
      return false;
  }
}

size_t Panel::PageStart(size_t columns) const {
  if (emoji_)
    return face_ / emoji_page_size() * emoji_page_size();
  if (!columns || ctx_->composition().empty())
    return 0;
  auto size = Capacity(columns);
  return ctx_->composition().back().selected_index / size * size;
}

bool Panel::CanExpand(size_t columns) const {
  if (!columns || !ctx_->HasMenu())
    return false;
  const auto& seg = ctx_->composition().back();
  return seg.selected_index >= columns ||
         seg.menu->Prepare(columns + 1) > columns;
}

bool Panel::Action(uint64_t revision,
                   RimePanelAction action,
                   size_t index,
                   size_t columns) {
  if (!enabled() || revision != revision_ || !columns || Menu::IsPreparing())
    return false;
  if (action == RIME_PANEL_RESET) {
    ResetInteraction();
    return true;
  }
  if (ctx_->composition().empty() || ctx_->get_option("_hide_candidate"))
    return false;
  if (emoji_)
    return EmojiAction(action, index);
  auto& seg = ctx_->composition().back();
  const size_t start = PageStart(columns);
  const size_t size = Capacity(columns);
  switch (action) {
    case RIME_PANEL_SELECT_AUX:
      return SelectAux(index);
    case RIME_PANEL_SELECT_MAIN:
    case RIME_PANEL_HIGHLIGHT:
      if (index < start || index - start >= size || !seg.GetCandidateAt(index))
        return false;
      if (action == RIME_PANEL_HIGHLIGHT)
        return ctx_->Highlight(index);
      return ctx_->Select(index);
    case RIME_PANEL_EXPAND:
      if (expanded_ || !CanExpand(columns))
        return false;
      expanded_ = true;
      break;
    case RIME_PANEL_COLLAPSE:
      if (!expanded_)
        return false;
      expanded_ = false;
      break;
    case RIME_PANEL_NEXT:
    case RIME_PANEL_PREVIOUS: {
      if (!ctx_->HasMenu() || (!start && action == RIME_PANEL_PREVIOUS))
        return false;
      const auto target =
          action == RIME_PANEL_NEXT ? start + size : start - size;
      return seg.GetCandidateAt(target) && ctx_->Highlight(target);
    }
    case RIME_PANEL_FOCUS_AUX:
      if (aux_.empty() || focus_ || emoji_)
        return false;
      focus_ = true;
      Change();
      return true;
    case RIME_PANEL_FOCUS_MAIN:
      if (!focused())
        return false;
      break;
    case RIME_PANEL_EMOJI:
      if (!ctx_->HasMenu() || groups_.empty())
        return false;
      emoji_ = true;
      Change();
      return true;
    default:
      return false;
  }
  emoji_ = false;
  ReleaseFocus();
  Change();
  return true;
}

bool Panel::InterceptKey(const KeyEvent& key) {
  if (!enabled())
    return false;
  const int code = key.keycode();
  if (code == consumed_key_ && consumed_key_) {
    if (key.release() || key.alt()) {
      if (key.release())
        consumed_key_ = 0;
      return true;
    }
    consumed_key_ = 0;
  }
  if (code == XK_Alt_L && key.release()) {
    const bool consumed = consume_alt_;
    consume_alt_ = false;
    consumed_key_ = 0;
    ReleaseFocus();
    return consumed;
  }
  if (held_ && code != XK_Alt_L &&
      (!key.alt() || code == XK_Alt_R || key.ctrl() || key.super() ||
       key.shift()))
    ReleaseFocus();
  // An explicitly opened palette owns its navigation and selection keys.
  // A schema processor could otherwise select the covered dictionary menu
  // before the event reaches the normal selector.
  if (!emoji_ || key.release())
    return false;
  if (Key(key, kEmojiColumns))
    return true;
  // Don't let editing keys mutate the suspended composition. System and
  // application shortcuts remain available.
  return !key.ctrl() && !key.alt() && !key.super() &&
         ((code >= XK_space && code <= 0x7e) || code == XK_BackSpace ||
          code == XK_Delete || code == XK_Home || code == XK_End);
}

bool Panel::Key(const KeyEvent& key, size_t columns) {
  if (!enabled() || !columns || key.ctrl() || key.super() || key.shift() ||
      ctx_->composition().empty() || ctx_->get_option("_hide_candidate"))
    return false;
  const int code = key.keycode();
  if (key.release())
    return InterceptKey(key);
  if (code == XK_Escape) {
    if (emoji_)
      return Action(revision_, RIME_PANEL_EMOJI, 0, columns);
    if (focus_)
      return Action(revision_, RIME_PANEL_FOCUS_MAIN, 0, columns);
    if (expanded_)
      return Action(revision_, RIME_PANEL_COLLAPSE, 0, columns);
    return false;
  }
  if (emoji_)
    return !key.alt() && EmojiKey(code);
  const bool digit = code >= XK_0 && code <= XK_9;
  const size_t slot = digit ? (code - XK_0 + 9) % 10 : 0;
  if (code == XK_Alt_L && (flags_ & RIME_PANEL_SHORTCUTS) && !emoji_) {
    if (held_)
      return consume_alt_;
    held_ = true;
    consume_alt_ = !aux_.empty() && ctx_->HasMenu();
    if (consume_alt_) {
      focus_ = true;
      Change();
    }
    return consume_alt_;
  }
  if (key.alt()) {
    if (!held_)
      return false;
    bool handled = false;
    if (code == XK_Up || code == XK_Down) {
      handled = Action(revision_,
                       code == XK_Up ? RIME_PANEL_COLLAPSE : RIME_PANEL_EXPAND,
                       0, columns);
    } else if (digit && focus_ && (slot < 9 || columns >= 10)) {
      handled = SelectAux(slot);
    }
    if (handled) {
      consume_alt_ = true;
      consumed_key_ = code;
    }
    return handled;
  }
  if ((!ctx_->HasMenu() || focused()) && !aux().empty() &&
      (code == XK_space || digit) && (slot < 9 || columns >= 10))
    return SelectAux(slot);
  if (!expanded_ || !ctx_->HasMenu() || (code != XK_Up && code != XK_Down))
    return false;
  auto& seg = ctx_->composition().back();
  const size_t selected = seg.selected_index;
  if (code == XK_Up) {
    if (selected >= columns)
      ctx_->Highlight(selected - columns);
  } else {
    const auto next = selected + columns;
    auto count = seg.menu->Prepare(next + 1);
    if (count > next / columns * columns)
      ctx_->Highlight(std::min(next, count - 1));
  }
  return true;
}
namespace {
struct OwnedSnapshot : RimePanelSnapshot {
  deque<string> strings;
  vector<RimePanelItem> main_items, side_items;
  vector<RimePanelTip> tip_items;
  vector<const char*> group_names;

  OwnedSnapshot() : RimePanelSnapshot{} {
    RIME_STRUCT_INIT(RimePanelSnapshot, *this);
  }

  const char* Copy(string value) {
    if (value.empty())
      return "";
    strings.push_back(std::move(value));
    return strings.back().c_str();
  }

  RimePanelItem Item(const an<Candidate>& cand,
                     uint64_t stable_id,
                     size_t index,
                     const string& source,
                     const string& label,
                     RimePanelAction action) {
    return {stable_id,
            index,
            cand->start(),
            cand->end(),
            Copy(source),
            Copy(cand->type()),
            Copy(cand->text()),
            Copy(cand->comment()),
            Copy(label),
            RIME_PANEL_SELECTABLE,
            action};
  }
};

string Label(Schema* schema, size_t slot) {
  if (slot < schema->select_labels().size())
    return schema->select_labels()[slot];
  if (slot < schema->select_keys().size())
    return schema->select_keys().substr(slot, 1);
  return slot < 10 ? std::to_string((slot + 1) % 10) : "";
}
}  // namespace

const RimePanelSnapshot* MakePanelSnapshot(RimeSessionId id, Session& session) {
  auto* ctx = session.context();
  auto* schema = session.schema();
  if (!schema || schema->page_size() <= 0 || Menu::IsPreparing())
    return nullptr;
  const auto& panel = ctx->panel();
  auto s = make_unique<OwnedSnapshot>();
  s->session_id = id;
  s->columns = schema->page_size();
  s->input = s->Copy(ctx->input());
  const auto preedit = ctx->GetPreedit();
  s->preedit = s->Copy(preedit.text);
  s->caret = preedit.caret_pos;
  s->sel_start = preedit.sel_start;
  s->sel_end = preedit.sel_end;
  const bool hidden = ctx->get_option("_hide_candidate");
  if (!hidden && ctx->HasMenu() && panel.emoji_open()) {
    for (const auto& group : panel.emoji_groups())
      s->group_names.push_back(s->Copy(group.name));
    s->num_emoji_groups = s->group_names.size();
    s->emoji_groups = s->group_names.data();
    s->emoji_group = panel.emoji_group();
    s->emoji_open = true;
    s->columns = Panel::kEmojiColumns;
    s->highlighted = panel.emoji_index();
    const size_t page_size = panel.emoji_page_size();
    s->page_start = panel.PageStart(s->columns);
    const auto& words = panel.emoji_groups()[s->emoji_group].symbols;
    const size_t limit = s->page_start + page_size;
    s->has_next =
        words.size() > limit || s->emoji_group + 1 < s->num_emoji_groups;
    for (size_t i = s->page_start; i < std::min(limit, words.size()); ++i) {
      const uint64_t key = (uint64_t(s->emoji_group) << 32) | (i + 1);
      s->main_items.push_back({key, i, 0, ctx->input().size(), "emoji_library",
                               "emoji", s->Copy(words[i]), "", "",
                               RIME_PANEL_SELECTABLE, RIME_PANEL_SELECT_MAIN});
    }
  } else if (!hidden && ctx->HasMenu()) {
    const auto& seg = ctx->composition().back();
    s->page_start = panel.PageStart(s->columns);
    s->highlighted = seg.selected_index;
    const size_t limit = s->page_start + panel.Capacity(s->columns);
    const auto count = seg.menu->Prepare(limit + 1);
    s->has_next = count > limit;
    s->can_expand = count > s->columns;
    for (size_t i = s->page_start; i < std::min(limit, count); ++i) {
      auto cand = seg.GetCandidateAt(i);
      if (!cand)
        continue;
      auto item =
          s->Item(cand, i + 1, i, cand->type(), Label(schema, i % s->columns),
                  RIME_PANEL_SELECT_MAIN);
      if (i == s->highlighted) {
        using namespace user_rank;
        if (CanEdit(session.engine(), ctx, i, EditAction::kMoveUp))
          item.capabilities |= RIME_PANEL_CAN_MOVE_UP;
        if (CanEdit(session.engine(), ctx, i, EditAction::kMoveDown))
          item.capabilities |= RIME_PANEL_CAN_MOVE_DOWN;
        if (CanEdit(session.engine(), ctx, i, EditAction::kResetManual))
          item.capabilities |= RIME_PANEL_CAN_RESET;
      }
      s->main_items.push_back(item);
    }
  }
  if (!hidden && !s->emoji_open) {
    for (const auto& entry : panel.aux()) {
      const auto i = s->side_items.size();
      s->side_items.push_back(s->Item(
          entry.candidate, entry.id, i, entry.source,
          i < 9 || (i == 9 && s->columns >= 10) ? std::to_string((i + 1) % 10)
                                                : "",
          RIME_PANEL_SELECT_AUX));
    }
  }
  for (const auto& tip : panel.Tips()) {
    s->tip_items.push_back(
        {s->Copy(tip.id), s->Copy(tip.text), s->Copy(tip.level), tip.priority});
  }
  s->expanded = panel.expanded();
  s->auxiliary_focus =
      panel.focused() || (s->main_items.empty() && !s->side_items.empty());
  s->generation = panel.generation();
  s->revision = panel.revision();
  s->num_candidates = s->main_items.size();
  s->num_aux = s->side_items.size();
  s->num_tips = s->tip_items.size();
  s->candidates = s->main_items.data();
  s->aux = s->side_items.data();
  s->tips = s->tip_items.data();
  return s.release();
}

void FreePanelSnapshot(const RimePanelSnapshot* snapshot) {
  delete static_cast<const OwnedSnapshot*>(snapshot);
}
}  // namespace rime
