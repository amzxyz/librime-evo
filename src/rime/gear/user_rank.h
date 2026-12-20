// Copyright RIME Developers
// Distributed under the BSD License
#ifndef RIME_GEAR_USER_RANK_H_
#define RIME_GEAR_USER_RANK_H_
#include <cstddef>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
namespace rime {
class Candidate;
class Phrase;
class Translation;
namespace user_rank {
// A zero result keeps the normal merge lazy and requires no extra lookup.
size_t LastManualPosition(const UserDictEntryIterator& users);
an<Phrase> EditableWord(const an<Candidate>& candidate);

// Exact words in a script translator and its English source share slots.
// Fixed bindings, sentences, predictions and externally inserted items do not.
class SharedOrder {
 public:
  void Extract(an<Translation>& source, size_t last, size_t end);
  an<Translation> Place(an<Translation> ordinary);

 private:
  struct Slot {
    an<Candidate> candidate;
    int position;
    uint64_t version;
  };
  vector<Slot> slots_;
};
// Give an explicitly promoted word the next representable lexical weight
// above its competitors in this span, before the decoder limits homophones.
void PromoteSentenceHead(DictEntryIterator* system,
                         UserDictEntryIterator& users);
void FilterPinnedStatic(DictEntryIterator* system,
                        const UserDictEntryIterator& users,
                        bool isolate_code = false);
void Apply(DictEntryIterator* system,
           UserDictEntryIterator* users,
           bool isolate_code = false,
           const DictEntryIterator* full_anchor = nullptr);
// Called only when both candidates have otherwise equal eligibility/span.
// observed_position is 1-based; ties are resolved without artificial
// unbounded weight bonuses or a fixed candidate buffer.
bool PreferUser(const DictEntry& user,
                const DictEntry& system,
                size_t observed_position);
}  // namespace user_rank
}  // namespace rime
#endif
