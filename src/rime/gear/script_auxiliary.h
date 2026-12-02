//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_SCRIPT_AUXILIARY_H_
#define RIME_SCRIPT_AUXILIARY_H_

#include <rime/translation.h>

namespace rime {

class AuxiliaryMatcher;
class Phrase;
struct DictEntry;

struct DirectWordAuxiliary {
  string code;
  std::shared_ptr<AuxiliaryMatcher> matcher;

  bool Matches(const DictEntry& entry) const;
};

an<Translation> MergeDirectWordAuxiliary(
    const an<Translation>& ordinary,
    const an<Translation>& auxiliary,
    size_t end,
    bool can_have_complete_tail,
    function<bool(const Phrase&)> has_complete_tail);

}  // namespace rime

#endif  // RIME_SCRIPT_AUXILIARY_H_
