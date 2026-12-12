//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2013-01-02 GONG Chen <chen.sst@gmail.com>
//
#include <rime/candidate.h>
#include <rime/context.h>
#include <rime/composition.h>
#include <rime/engine.h>
#include <rime/key_event.h>
#include <rime/language.h>
#include <rime/schema.h>
#include <rime/ticket.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/db.h>
#include <rime/dict/user_dictionary.h>
#include <algorithm>
#include <map>
#include <mutex>
#include <rime/gear/memory.h>
#include <rime/gear/table_translator.h>
#include <rime/gear/translator_commons.h>

namespace rime {

void CommitEntry::Clear() {
  text.clear();
  code.clear();
  elements.clear();
}

void CommitEntry::AppendPhrase(const an<Phrase>& phrase) {
  text += phrase->text();
  code.insert(code.end(), phrase->code().begin(), phrase->code().end());
  if (auto sentence = As<Sentence>(phrase)) {
    for (const DictEntry& e : sentence->components()) {
      elements.push_back(&e);
    }
  } else {
    elements.push_back(&phrase->entry());
  }
}

bool CommitEntry::Save() const {
  if (memory && !empty()) {
    if (!memory->StartSession())
      return false;
    DLOG(INFO) << "memorize commit entry: " << text;
    return memory->Memorize(*this);
  }
  return false;
}

namespace {
struct MemoryRegistry {
  std::mutex mutex;
  std::map<Engine*, std::vector<Memory*>> by_engine;
  // Windows share the database, but only the current undo batch has an owner.
  std::map<const Db*, Memory*> session_owner;
};
MemoryRegistry& MemoryRegistryInstance() {
  static MemoryRegistry sources;
  return sources;
}

Memory* FirstWritableSource(const std::vector<Memory*>& memories,
                            const UserDictionary& db) {
  const auto it =
      std::find_if(memories.begin(), memories.end(), [&](Memory* m) {
        auto* candidate = m->user_dict();
        return candidate->SharesDatabaseWith(db) && candidate->loaded() &&
               !candidate->readonly();
      });
  return it == memories.end() ? nullptr : *it;
}
}  // namespace

Memory::Memory(const Ticket& ticket) : manual_engine_(ticket.engine) {
  if (!ticket.engine)
    return;

  if (auto* dictionary = Dictionary::Require("dictionary")) {
    dict_.reset(dictionary->Create(ticket));
    if (dict_)
      dict_->Load();
  }

  if (auto* user_dictionary = UserDictionary::Require("user_dictionary")) {
    user_dict_.reset(user_dictionary->Create(ticket));
    if (user_dict_) {
      user_dict_->Load();
      if (dict_)
        user_dict_->Attach(dict_->primary_table(), dict_->prism());
    }
  }

  // 用户词库名称优先，词典名称只取语言部分。
  language_.reset(
      user_dict_ ? new Language{user_dict_->name()}
      : dict_    ? new Language{Language::get_language_component(dict_->name())}
                 : nullptr);

  if (user_dict_ && user_dict_->loaded()) {
    auto& sources = MemoryRegistryInstance();
    std::lock_guard<std::mutex> lock(sources.mutex);
    auto& memories = sources.by_engine[ticket.engine];
    memories.push_back(this);
    user_db_writer_ = FirstWritableSource(memories, *user_dict_) == this;
    user_dict_->SetWriteOwner(user_db_writer_);
  }

  Context* ctx = ticket.engine->context();
  commit_connection_ =
      ctx->commit_notifier().connect([this](Context* ctx) { OnCommit(ctx); });
  delete_connection_ = ctx->delete_notifier().connect(
      [this](Context* ctx) { OnDeleteEntry(ctx); });
  unhandled_key_connection_ = ctx->unhandled_key_notifier().connect(
      [this](Context* ctx, const KeyEvent& key) { OnUnhandledKey(ctx, key); });
}

Memory::~Memory() {
  Disconnect();
}

void Memory::InheritSelectedPhrases(const Memory& previous) {
  // Syllable IDs in an existing phrase are usable only with the same table.
  if (!dict_ || !previous.dict_ || !dict_->primary_table() ||
      dict_->primary_table() != previous.dict_->primary_table())
    return;
  for (const auto& language : previous.previous_languages_)
    if (!language.expired())
      previous_languages_.push_back(language);
  if (previous.language_)
    previous_languages_.push_back(previous.language_);
}

void Memory::Retire(Memory* replacement) {
  commit_connection_.disconnect();
  delete_connection_.disconnect();
  unhandled_key_connection_.disconnect();
  if (!user_dict_ || !manual_engine_)
    return;

  auto& sources = MemoryRegistryInstance();
  std::lock_guard<std::mutex> lock(sources.mutex);
  const Db* storage = user_dict_->storage_identity();

  // Closing a window finishes its last selection just like starting another
  // composition. An obsolete handle cannot finish another window's undo.
  if (user_dict_->HasPendingTransaction() &&
      !user_dict_->CommitPendingTransaction())
    LOG(ERROR) << "failed to finish UserDB learning on disconnect: "
               << user_dict_->name();
  session_active_ = false;
  auto session = sources.session_owner.find(storage);
  if (session != sources.session_owner.end() && session->second == this)
    sources.session_owner.erase(session);

  auto engine = sources.by_engine.find(manual_engine_);
  if (engine != sources.by_engine.end()) {
    auto& memories = engine->second;
    // A hot-reloaded translator keeps its place among this engine's sources.
    if (replacement && replacement->user_dict_ &&
        user_dict_->SharesDatabaseWith(*replacement->user_dict_)) {
      auto old = std::find(memories.begin(), memories.end(), this);
      auto next = std::find(memories.begin(), memories.end(), replacement);
      if (old != memories.end() && next != memories.end())
        std::iter_swap(old, next);
    }
    memories.erase(std::remove(memories.begin(), memories.end(), this),
                   memories.end());
    if (user_db_writer_) {
      if (auto* next = FirstWritableSource(memories, *user_dict_)) {
        next->user_db_writer_ = true;
        next->user_dict_->SetWriteOwner(true);
      }
    }
    if (memories.empty())
      sources.by_engine.erase(engine);
  }
  manual_engine_ = nullptr;
  user_db_writer_ = false;
  user_dict_->SetWriteOwner(false);
}

void Memory::Disconnect() {
  Retire(nullptr);
}

Memory* Memory::FindManualSource(Engine* engine, const Language* source) {
  if (!engine || !source)
    return nullptr;
  auto& sources = MemoryRegistryInstance();
  std::lock_guard<std::mutex> lock(sources.mutex);
  auto it = sources.by_engine.find(engine);
  if (it == sources.by_engine.end())
    return nullptr;
  for (Memory* memory : it->second) {
    if (memory->OwnsLanguage(source) && memory->user_dict() &&
        memory->user_dict()->loaded() && !memory->user_dict()->readonly())
      return memory;
  }
  return nullptr;
}

bool Memory::OwnsLanguage(const Language* source) const {
  return source &&
         (source == language() ||
          std::any_of(previous_languages_.begin(), previous_languages_.end(),
                      [source](const auto& language) {
                        return language.lock().get() == source;
                      }));
}

bool Memory::OwnsPhrase(const an<Phrase>& phrase) const {
  return phrase && OwnsLanguage(phrase->language());
}

Memory* Memory::UserDbWriter() {
  if (!user_dict_ || !user_dict_->loaded() || user_dict_->readonly())
    return nullptr;
  if (user_db_writer_)
    return this;
  auto& sources = MemoryRegistryInstance();
  std::lock_guard<std::mutex> lock(sources.mutex);
  auto engine = sources.by_engine.find(manual_engine_);
  return engine == sources.by_engine.end()
             ? nullptr
             : FirstWritableSource(engine->second, *user_dict_);
}

bool Memory::StartSession() {
  if (!user_dict_ || !user_db_writer_ || !user_dict_->write_owner() ||
      !user_dict_->loaded())
    return false;
  auto& sources = MemoryRegistryInstance();
  std::lock_guard<std::mutex> lock(sources.mutex);
  const Db* storage = user_dict_->storage_identity();
  if (session_active_ && user_dict_->HasPendingTransaction())
    return true;
  if (!FinishSharedSessionLocked(user_dict_.get()) ||
      !user_dict_->NewTransaction())
    return false;
  sources.session_owner[storage] = this;
  session_active_ = true;
  return true;
}

bool Memory::FinishSession() {
  if (!user_dict_ || !user_db_writer_ || !session_active_)
    return true;
  if (!user_dict_->loaded())
    return false;
  auto& sources = MemoryRegistryInstance();
  std::lock_guard<std::mutex> lock(sources.mutex);
  const Db* storage = user_dict_->storage_identity();
  auto it = sources.session_owner.find(storage);
  const auto* tx = dynamic_cast<const Transactional*>(storage);
  if (!tx)
    return false;
  if (it == sources.session_owner.end() || it->second != this) {
    if (!tx->in_transaction())
      session_active_ = false;
    return false;
  }
  if (!tx->in_transaction()) {
    user_dict_->AbortPendingTransaction();
    sources.session_owner.erase(it);
    session_active_ = false;
    return true;
  }
  if (!user_dict_->CommitPendingTransaction())
    return false;
  sources.session_owner.erase(it);
  session_active_ = false;
  return true;
}

bool Memory::DiscardSession() {
  if (!user_dict_ || !user_db_writer_ || !session_active_ ||
      !user_dict_->loaded())
    return false;
  auto& sources = MemoryRegistryInstance();
  std::lock_guard<std::mutex> lock(sources.mutex);
  const Db* storage = user_dict_->storage_identity();
  auto it = sources.session_owner.find(storage);
  const auto* tx = dynamic_cast<const Transactional*>(storage);
  if (!tx)
    return false;
  if (it == sources.session_owner.end()) {
    if (!tx->in_transaction())
      session_active_ = false;
    return !tx->in_transaction();
  }
  if (it->second != this)
    return false;
  if (!tx->in_transaction()) {
    user_dict_->AbortPendingTransaction();
    sources.session_owner.erase(it);
    session_active_ = false;
    return true;
  }
  if (!user_dict_->RevertRecentTransaction())
    return false;
  sources.session_owner.erase(it);
  session_active_ = false;
  return true;
}

bool Memory::AbortSession() {
  if (!user_dict_ || !user_db_writer_ || !session_active_ ||
      !user_dict_->loaded())
    return false;
  auto& sources = MemoryRegistryInstance();
  std::lock_guard<std::mutex> lock(sources.mutex);
  const Db* storage = user_dict_->storage_identity();
  auto it = sources.session_owner.find(storage);
  const auto* tx = dynamic_cast<const Transactional*>(storage);
  if (!tx)
    return false;
  if (it == sources.session_owner.end()) {
    if (!tx->in_transaction())
      session_active_ = false;
    return !tx->in_transaction();
  }
  if (it->second != this)
    return false;
  if (!user_dict_->AbortPendingTransaction() && tx->in_transaction())
    return false;
  sources.session_owner.erase(it);
  session_active_ = false;
  return true;
}

bool Memory::FinishSharedSession(UserDictionary* user_dict) {
  if (!user_dict)
    return false;
  auto& sources = MemoryRegistryInstance();
  std::lock_guard<std::mutex> lock(sources.mutex);
  return FinishSharedSessionLocked(user_dict);
}

bool Memory::FinishSharedSessionLocked(UserDictionary* user_dict) {
  if (!user_dict->loaded())
    return false;
  auto& sources = MemoryRegistryInstance();
  const Db* storage = user_dict->storage_identity();
  const auto* tx = dynamic_cast<const Transactional*>(storage);
  auto session = sources.session_owner.find(storage);
  if (tx && tx->in_transaction()) {
    // Only hand off a registered learning batch, never a pending external
    // write.
    if (session == sources.session_owner.end() ||
        !session->second->user_dict_->HasPendingTransaction())
      return false;
    if (!session->second->user_dict_->CommitPendingTransaction())
      return false;
  }
  if (session != sources.session_owner.end()) {
    session->second->session_active_ = false;
    sources.session_owner.erase(session);
  }
  return true;
}

bool Memory::ProcessSegmentOnCommit(CommitEntry& commit_entry,
                                    const Segment& seg) {
  auto phrase =
      As<Phrase>(Candidate::GetGenuineCandidate(seg.GetSelectedCandidate()));
  const bool recognized = OwnsPhrase(phrase);
  if (recognized)
    commit_entry.AppendPhrase(phrase);
  if (!recognized || seg.status >= Segment::kConfirmed) {
    if (!commit_entry.empty() && !commit_entry.Save())
      return false;
    commit_entry.Clear();
  }
  return true;
}

bool Memory::FlushPendingCommit(CommitEntry& commit_entry) {
  if (commit_entry.empty())
    return true;
  const bool saved = commit_entry.Save();
  commit_entry.Clear();
  return saved;
}

bool Memory::LearnFromCommit(Context* ctx, Memory* writer) {
  if (writer != this || !user_dict_->automatic_learning_enabled())
    return true;
  // Start lazily in CommitEntry::Save(): process the composition once and
  // avoid opening an empty transaction for foreign or non-learning entries.
  CommitEntry commit_entry(this);
  for (const auto& seg : ctx->composition()) {
    if (!ProcessSegmentOnCommit(commit_entry, seg))
      return false;
  }
  return FlushPendingCommit(commit_entry);
}

void Memory::OnCommit(Context* ctx) {
  if (!ctx || ctx->get_option("private_mode"))
    return;
  auto* writer = UserDbWriter();
  if (writer && !LearnFromCommit(ctx, writer)) {
    LOG(ERROR) << "failed to record UserDB commit: " << user_dict_->name();
    if (!writer->AbortSession())
      LOG(ERROR) << "failed to abort UserDB learning transaction";
  }
}

void Memory::OnDeleteEntry(Context* ctx) {
  auto phrase =
      As<Phrase>(Candidate::GetGenuineCandidate(ctx->GetSelectedCandidate()));
  if (!OwnsPhrase(phrase) || !user_dict_ || !user_dict_->loaded() ||
      user_dict_->readonly())
    return;
  auto* writer = UserDbWriter();
  if (!writer)
    return;
  bool removed;
  {
    auto& sources = MemoryRegistryInstance();
    std::lock_guard<std::mutex> lock(sources.mutex);
    // An explicit deletion is durable, including from another input session.
    if (!FinishSharedSessionLocked(user_dict_.get()))
      return;
    DictEntry entry = phrase->entry();
    if (writer != this && !user_dict_->GetEntryCode(entry, &entry.custom_code))
      return;
    removed = writer->user_dict()->ResetAutoLearning(entry);
  }
  if (removed)
    ctx->RefreshNonConfirmedComposition();
}

void Memory::OnUnhandledKey(Context* /*ctx*/, const KeyEvent& key) {
  if (!user_dict_ || !user_db_writer_ || user_dict_->readonly())
    return;
  if (session_active_ && (key.modifier() & ~kShiftMask) == 0) {
    if (key.keycode() == XK_BackSpace && DiscardSession())
      return;
    FinishSession();
  }
}

}  // namespace rime
