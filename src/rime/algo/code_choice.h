// Copyright RIME Developers
// Distributed under the BSD License
#ifndef RIME_CODE_CHOICE_H_
#define RIME_CODE_CHOICE_H_

#include <rime/common.h>

namespace rime {

struct CodeChoice {
  size_t start;
  size_t end;
  string label;
  string replacement;
};

struct CodeChoiceDetail : CodeChoice {
  string display_code;
  bool nested = false;
  bool additional_prefix = false;
  bool confirmation = false;
  bool preferred = false;
};

// Translators can opt into details while retaining the original choice API.
class CodeChoiceDetailsProvider {
 public:
  virtual ~CodeChoiceDetailsProvider() = default;
  virtual void GetCodeChoiceDetails(const string& input,
                                    const struct Segment& segment,
                                    vector<CodeChoiceDetail>* result) = 0;
  virtual void PrepareCodeChoiceLayers() = 0;
  virtual bool AppliesToCodeChoice(const Segment& segment) = 0;
  virtual vector<string> CodeChoiceSyllables(const string& code) = 0;
};

}  // namespace rime

#endif  // RIME_CODE_CHOICE_H_
