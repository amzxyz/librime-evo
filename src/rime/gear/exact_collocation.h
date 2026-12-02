#ifndef RIME_EXACT_COLLOCATION_H_
#define RIME_EXACT_COLLOCATION_H_

#include <optional>
#include <rime/gear/grammar.h>

namespace rime {

class ExactCollocationGrammar : public Grammar {
 public:
  // This lookup uses the complete key, without backing off to shorter spans.
  virtual std::optional<double> LookupExactCollocation(
      const string& context,
      const string& word) const = 0;
  virtual bool HasExactCollocationModel() const = 0;
};

}  // namespace rime

#endif  // RIME_EXACT_COLLOCATION_H_
