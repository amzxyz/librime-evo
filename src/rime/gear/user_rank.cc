// Copyright RIME Developers
// Distributed under the BSD License
#include <rime/gear/user_rank.h>
#include <rime/gear/user_rank_math.h>
#include <rime/gear/english_composition.h>
#include <rime/gear/translator_commons.h>
#include <rime/gear/script_translation.h>
#include <rime/translation.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <vector>

namespace rime {
namespace user_rank {
namespace {
struct Pin {
  an<DictEntry> entry;
  int position;
};
using PinnedTexts = std::map<Code, std::set<string>>;

bool IsVisiblePin(const UserDictEntryIterator& users, const an<DictEntry>& e) {
  return e && e->manual_position > 0 && e->IsExactMatch() &&
         e->remaining_code_length == 0 && users.Allows(e);
}

// 不同读音分别处理手排，避免互相影响。
void RankReading(const DictEntryIterator* system,
                 UserDictEntryIterator* users,
                 const Code& reading,
                 bool isolate_code,
                 std::vector<Pin>& pins) {
  std::sort(pins.begin(), pins.end(), [](const Pin& a, const Pin& b) {
    if (a.position != b.position)
      return a.position < b.position;
    if (a.entry->manual_version != b.entry->manual_version)
      return a.entry->manual_version > b.entry->manual_version;
    return a.entry->text < b.entry->text;
  });
  DictEntryIterator scan;
  if (system)
    scan = system->Fork();
  std::vector<an<DictEntry>> ordinary;
  ordinary.reserve(users->cache_size());
  for (auto& e : users->entries()) {
    if (e && e->manual_position == 0 && e->remaining_code_length == 0 &&
        (!isolate_code || e->code == reading) && users->Allows(e))
      ordinary.push_back(e);
  }
  std::stable_sort(ordinary.begin(), ordinary.end(),
                   [](const an<DictEntry>& a, const an<DictEntry>& b) {
                     return a->weight > b->weight;
                   });
  size_t user_index = 0;
  std::set<string> seen_text;
  auto next_weight = [&]() -> double {
    while (true) {
      if (isolate_code) {
        while (!scan.exhausted() && scan.Peek()->code != reading)
          scan.Next();
      }
      const double sys = scan.exhausted()
                             ? -std::numeric_limits<double>::infinity()
                             : scan.Peek()->weight;
      const double usr = user_index == ordinary.size()
                             ? -std::numeric_limits<double>::infinity()
                             : ordinary[user_index]->weight;
      if (!std::isfinite(sys) && !std::isfinite(usr))
        return -std::numeric_limits<double>::infinity();
      string text;
      double weight;
      if (usr >= sys && user_index < ordinary.size()) {
        text = ordinary[user_index]->text;
        weight = usr;
        ++user_index;
      } else {
        text = scan.Peek()->text;
        weight = sys;
        scan.Next();
      }
      // 先按最终去重结果确定位置，避免重复词条挤占序号。
      if (seen_text.insert(text).second)
        return weight;
    }
  };
  // 只为有效手排遍历候选，不创建候选窗口。
  size_t base_consumed = 0;
  size_t pins_placed = 0;
  double previous = std::numeric_limits<double>::infinity();
  double upcoming = next_weight();
  for (const auto& pin : pins) {
    const size_t wanted = static_cast<size_t>(pin.position);
    while (base_consumed + pins_placed + 1 < wanted &&
           std::isfinite(upcoming)) {
      previous = upcoming;
      ++base_consumed;
      upcoming = next_weight();
    }
    const double anchor = WeightBetween(previous, upcoming);
    pin.entry->weight = anchor;
    previous = anchor;
    ++pins_placed;
  }
}
}  // namespace

an<Phrase> EditableWord(const an<Candidate>& candidate) {
  auto item = candidate;
  if (auto unique = As<UniquifiedCandidate>(item))
    item = unique->items().front();
  if (!item)
    return nullptr;
  auto word = As<Phrase>(Candidate::GetGenuineCandidate(item));
  if (!word || As<CorrectedPhrase>(word) || !word->is_exact_match() ||
      word->entry().remaining_code_length ||
      word->entry().abbreviated_auxiliary)
    return nullptr;
  const auto& type = word->type();
  if (type == "table" || type == "user_table") {
    // Native English presentation can change case and add spacing.
    if (item->type() == "english") {
      std::string_view visible(item->text());
      if (!visible.empty() && visible.front() == ' ')
        visible.remove_prefix(1);
      if (!visible.empty() && visible.back() == ' ')
        visible.remove_suffix(1);
      if (visible == word->text() ||
          LowercaseEnglish(visible) == LowercaseEnglish(word->text()))
        return word;
      return nullptr;
    }
  } else if (type != "phrase" && !IsUserPhraseCandidateType(type)) {
    return nullptr;
  }
  return item->type() == type && item->text() == word->text() ? word : nullptr;
}

void SharedOrder::Extract(an<Translation>& source, size_t last, size_t end) {
  if (!last || !source)
    return;
  auto plain = New<FifoTranslation>();
  // Each source is already ranked. Its last requested slot bounds the
  // prefix needed to recover its pins, even when the other source wins.
  while (last && !source->exhausted()) {
    auto candidate = source->Peek();
    if (!candidate || candidate->end() != end)
      break;
    auto word = EditableWord(candidate);
    if (word) {
      --last;
      const auto& entry = word->entry();
      if (entry.manual_position > 0) {
        slots_.push_back(
            {candidate, entry.manual_position, entry.manual_version});
        source->Next();
        continue;
      }
    } else if (candidate->type() == "completion" ||
               candidate->type() == "english_completion") {
      break;
    }
    plain->Append(candidate);
    source->Next();
  }
  source = plain + source;
}

an<Translation> SharedOrder::Place(an<Translation> ordinary) {
  if (slots_.empty())
    return ordinary;
  std::sort(slots_.begin(), slots_.end(), [](const Slot& a, const Slot& b) {
    if (a.position != b.position)
      return a.position < b.position;
    if (a.version != b.version)
      return a.version > b.version;
    return a.candidate->text() < b.candidate->text();
  });
  auto prefix = New<FifoTranslation>();
  int position = 1;
  for (const auto& slot : slots_) {
    while (ordinary && !ordinary->exhausted()) {
      const auto next = ordinary->Peek();
      if (!next || next->end() != slot.candidate->end() ||
          next->type() == "completion" || next->type() == "english_completion")
        break;
      if (EditableWord(next)) {
        if (position >= slot.position)
          break;
        ++position;
      }
      prefix->Append(next);
      ordinary->Next();
    }
    prefix->Append(slot.candidate);
    ++position;
  }
  return prefix + ordinary;
}

bool PreferUser(const DictEntry& user,
                const DictEntry& system,
                size_t observed_position) {
  if (user.weight != system.weight)
    return user.weight > system.weight;
  if (user.manual_position > 0)
    return PreferPinnedOnTie(user.manual_position, observed_position);
  return true;
}

size_t LastManualPosition(const UserDictEntryIterator& users) {
  int last = 0;
  for (const auto& e : users.entries())
    if (e && e->manual_position > last && IsVisiblePin(users, e))
      last = e->manual_position;
  return static_cast<size_t>(last);
}

void PromoteSentenceHead(DictEntryIterator* system,
                         UserDictEntryIterator& users) {
  an<DictEntry>* head = nullptr;
  for (auto& entry : users.entries()) {
    if (!entry || entry->manual_position != 1 || entry->abbreviated_auxiliary ||
        !IsVisiblePin(users, entry))
      continue;
    if (!head || entry->manual_version > (*head)->manual_version ||
        (entry->manual_version == (*head)->manual_version &&
         entry->text < (*head)->text))
      head = &entry;
  }
  if (!head)
    return;
  double best = -std::numeric_limits<double>::infinity();
  if (auto fixed = system ? system->Peek() : nullptr;
      fixed && !fixed->abbreviated_auxiliary && fixed->IsExactMatch() &&
      !fixed->remaining_code_length)
    best = fixed->weight;
  for (const auto& entry : users.entries()) {
    if (entry && entry != *head && !entry->abbreviated_auxiliary &&
        entry->IsExactMatch() && !entry->remaining_code_length &&
        users.Allows(entry))
      best = (std::max)(best, entry->weight);
  }
  if (!std::isfinite(best) || (*head)->weight > best)
    return;
  // Query entries may be shared with another lookup. Keep the adjustment
  // local to this word graph, including when it is used for mixed input.
  *head = New<DictEntry>(**head);
  (*head)->weight =
      WeightBetween(std::numeric_limits<double>::infinity(), best);
  users.SortAll();
}

void FilterPinnedStatic(DictEntryIterator* system,
                        const UserDictEntryIterator& users,
                        bool isolate_code) {
  if (!system)
    return;
  PinnedTexts texts;
  for (const auto& e : users.entries()) {
    if (!IsVisiblePin(users, e))
      continue;
    texts[isolate_code ? e->code : Code{}].insert(e->text);
  }
  if (texts.empty())
    return;
  system->AddFilter([texts = std::move(texts), isolate_code](an<DictEntry> e) {
    if (!e)
      return false;
    auto match = isolate_code ? texts.find(e->code) : texts.begin();
    return match == texts.end() || match->second.count(e->text) == 0;
  });
}

// 存在手排时不执行等长自动置顶；否则仅已学习词参与。
void ApplyEqualLengthPriority(DictEntryIterator* system,
                              UserDictEntryIterator* users,
                              bool isolate_code) {
  if (!system)
    return;
  std::set<Code> manually_ranked;
  bool has_learned_user = false;
  for (const auto& entry : users->entries()) {
    if (!entry || !entry->IsExactMatch() || entry->remaining_code_length != 0 ||
        (entry->manual_position <= 0 && entry->commit_count <= 0) ||
        !users->Allows(entry))
      continue;
    if (entry->manual_position > 0) {
      manually_ranked.insert(isolate_code ? entry->code : Code{});
    } else if (entry->commit_count > 0) {
      has_learned_user = true;
    }
  }
  if (!has_learned_user || (!isolate_code && !manually_ranked.empty()))
    return;
  const auto top = system->TopWeightsByCode(isolate_code);
  for (auto& entry : users->entries()) {
    if (!entry || entry->manual_position > 0 || entry->commit_count <= 0 ||
        !entry->IsExactMatch() || entry->remaining_code_length != 0 ||
        !users->Allows(entry))
      continue;
    const Code code = isolate_code ? entry->code : Code{};
    if (manually_ranked.count(code))
      continue;
    const auto found = top.find(code);
    if (found == top.end())
      continue;
    const double offset = 0.02 + 0.001 * std::atan(entry->weight);
    entry->weight = (std::max)(entry->weight, found->second + offset);
  }
}

void Apply(DictEntryIterator* system,
           UserDictEntryIterator* users,
           bool isolate_code,
           const DictEntryIterator* full_anchor) {
  if (!users)
    return;
  ApplyEqualLengthPriority(system, users, isolate_code);
  std::map<Code, std::vector<Pin>> readings;
  for (auto& e : users->entries()) {
    if (IsVisiblePin(*users, e)) {
      Code reading = isolate_code ? e->code : Code{};
      readings[reading].push_back({e, e->manual_position});
    }
  }
  if (readings.empty()) {
    users->SortAll();
    return;
  }
  FilterPinnedStatic(system, *users, isolate_code);
  DictEntryIterator anchor_copy;
  if (full_anchor) {
    anchor_copy = full_anchor->Fork();
    FilterPinnedStatic(&anchor_copy, *users, isolate_code);
  }
  for (auto& [reading, pins] : readings)
    RankReading(full_anchor ? &anchor_copy : system, users, reading,
                isolate_code, pins);
  users->SortAll();
}
}  // namespace user_rank
}  // namespace rime
