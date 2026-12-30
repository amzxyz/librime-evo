// Copyright RIME Developers
// Distributed under the BSD License
#include <limits>
#include <set>
#include <rime/candidate.h>
#include <rime/composition.h>
#include <rime/context.h>
#include <rime/dict/user_dictionary.h>
#include <rime/engine.h>
#include <rime/gear/memory.h>
#include <rime/gear/script_translator.h>
#include <rime/gear/translator_commons.h>
#include <rime/gear/user_rank.h>
#include <rime/gear/user_rank_actions.h>
#include <rime/menu.h>

namespace rime {
namespace user_rank {
namespace {

struct Word {
  an<Phrase> phrase;
  Memory* memory = nullptr;
  string code;

  explicit operator bool() const { return memory != nullptr; }
  UserDictionary* db() const { return memory->user_dict(); }

  DictEntry StoredEntry() const {
    auto entry = phrase->entry();
    entry.custom_code = code;
    return entry;
  }

  bool SharesOrder(const Word& other) const {
    if (!other || phrase->start() != other.phrase->start() ||
        phrase->end() != other.phrase->end())
      return false;
    if (db()->SharesDatabaseWith(*other.db()))
      return true;
    const auto* a = dynamic_cast<ScriptTranslator*>(memory);
    const auto* b = dynamic_cast<ScriptTranslator*>(other.memory);
    return (a && a->SharesManualOrderWith(other.memory)) ||
           (b && b->SharesManualOrderWith(memory));
  }
};

Word Resolve(Engine* engine, const Segment& segment, size_t index) {
  Word word;
  word.phrase = EditableWord(segment.GetCandidateAt(index));
  if (!word.phrase)
    return {};
  word.memory = Memory::FindManualSource(engine, word.phrase->language());
  if (!word || !word.memory->UserDbWriter() ||
      !word.db()->GetEntryCode(word.phrase->entry(), &word.code))
    return {};
  return word;
}

struct Edit {
  Word from;
  Word neighbor;
  size_t target;
  int direction;

  bool Move(UserDictionary& writer,
            const DictEntry& selected,
            int position) const {
    if (from.db()->SharesDatabaseWith(*neighbor.db()))
      return writer.MoveManualOneStep(selected, neighbor.StoredEntry(),
                                      position, direction, true);

    // An ordinary neighbor needs no new record. An existing pin, however,
    // must vacate its slot or a third word could slip between the two.
    const auto other = neighbor.StoredEntry();
    if (other.manual_position != position + direction)
      return writer.MoveManualOneStep(selected, {}, position, direction, true);
    auto* owner = neighbor.memory->UserDbWriter();
    if (!owner || !Memory::FinishSharedSession(neighbor.db()))
      return false;
    auto* other_db = owner->user_dict();
    UserDbState previous;
    if (!other_db->GetUserState(other, &previous) ||
        previous.position != other.manual_position ||
        previous.manual_stamp != other.manual_version ||
        !other_db->SetManualPosition(other, position))
      return false;
    if (writer.MoveManualOneStep(selected, {}, position, direction, true))
      return true;
    // Independent user dictionaries cannot share a storage transaction.
    if (!other_db->SetManualPosition(other, previous.position))
      LOG(ERROR) << "cannot restore manual position in " << other_db->name();
    return false;
  }
};

// Both the long-press menu and the actual edit use the same eligibility check.
// Looking one item ahead may prepare the next page, but never selects a word.
bool Prepare(Engine* engine,
             Context* ctx,
             size_t index,
             EditAction action,
             Edit* edit) {
  if (!ctx || ctx->panel().focused() || ctx->panel().emoji_open() ||
      !ctx->IsComposing() || !ctx->HasMenu() || ctx->composition().empty() ||
      index == size_t(-1))
    return false;
  const auto& seg = ctx->composition().back();
  edit->from = Resolve(engine, seg, index);
  if (!edit->from)
    return false;
  edit->target = index;
  edit->direction = 0;
  if (action == EditAction::kResetManual)
    return edit->from.phrase->entry().manual_position > 0;
  if (action == EditAction::kResetAuto)
    return true;
  if (action == EditAction::kMoveUp && index == 0)
    return false;
  edit->direction = action == EditAction::kMoveUp ? -1 : 1;
  edit->target = edit->direction < 0 ? index - 1 : index + 1;
  edit->neighbor = Resolve(engine, seg, edit->target);
  return edit->from.SharesOrder(edit->neighbor) &&
         edit->from.phrase->text() != edit->neighbor.phrase->text();
}

}  // namespace

bool CanEdit(Engine* engine, Context* ctx, size_t index, EditAction action) {
  Edit edit;
  return Prepare(engine, ctx, index, action, &edit);
}

bool ApplyEditAction(Engine* engine,
                     Context* ctx,
                     EditAction action,
                     size_t index) {
  if (!ctx || ctx->composition().empty())
    return false;
  const auto& seg = ctx->composition().back();
  if (index == size_t(-1))
    index = seg.selected_index;
  Edit edit;
  if (!Prepare(engine, ctx, index, action, &edit))
    return false;
  if (action == EditAction::kResetAuto)
    return ctx->DeleteCandidate(index);

  auto& from = edit.from;
  auto* db = from.db();
  auto* writer = from.memory->UserDbWriter();
  if (!writer || !Memory::FinishSharedSession(db))
    return false;
  auto* write_db = writer->user_dict();
  const auto selected = from.StoredEntry();
  if (edit.direction == 0) {
    if (!write_db->ResetManualPosition(selected))
      return false;
  } else {
    // Positions count visible editable words, not menu indices or raw keys.
    // Recompute even for an old pin: a source can be disabled or absent.
    std::set<string> visible;
    for (size_t i = 0; i < index; ++i) {
      auto previous = Resolve(engine, seg, i);
      if (from.SharesOrder(previous))
        visible.insert(previous.phrase->text());
    }
    if (visible.size() >=
        static_cast<size_t>(std::numeric_limits<int>::max()) - 1)
      return false;
    if (!edit.Move(*write_db, selected, static_cast<int>(visible.size()) + 1))
      return false;
  }
  ctx->RefreshNonConfirmedComposition();
  if (ctx->HasMenu())
    ctx->Highlight(edit.target);
  return true;
}

}  // namespace user_rank
}  // namespace rime
