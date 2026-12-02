//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_PREPARED_GRAMMAR_H_
#define RIME_PREPARED_GRAMMAR_H_

#include <rime/common.h>

namespace rime {

// Optional interface for scoring several outgoing words after the same
// context. A cursor belongs to one sentence search.
class PreparedGrammar {
 public:
  class Cursor {
   public:
    virtual ~Cursor() = default;
    virtual void SetContext(const string& context) = 0;
    virtual double Query(const string& word, bool is_rear) const = 0;
  };

  virtual ~PreparedGrammar() = default;
  virtual the<Cursor> CreateCursor() const = 0;
};

}  // namespace rime

#endif  // RIME_PREPARED_GRAMMAR_H_
