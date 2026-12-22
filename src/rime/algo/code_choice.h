// Copyright RIME Developers
// Distributed under the BSD License
#ifndef RIME_CODE_CHOICE_H_
#define RIME_CODE_CHOICE_H_

#include <string_view>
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
  bool dictionary_choice = false;
  bool abbreviated = false;
};

struct CodeChoiceRelation {
  size_t parent;
  size_t child;
  string display_code;
};

struct CodeChoiceGraph {
  vector<CodeChoiceDetail> choices;
  vector<CodeChoiceRelation> relations;
};

class Projection;
using CodeChoiceReadings = vector<vector<string>>;

void SelectFinalCodeChoices(
    CodeChoiceGraph& graph,
    std::string_view input,
    Projection* format,
    const function<const CodeChoiceReadings&(const string&)>& readings);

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

// Optional position-aware access for translators backed by a Prism.
class PrismCodeChoiceProvider : public CodeChoiceDetailsProvider {
 public:
  virtual class Dictionary* CodeChoiceDictionary() const = 0;
  virtual void GetCodeChoiceDetailsFrom(const string& input,
                                        const Segment& segment,
                                        size_t from,
                                        vector<CodeChoiceDetail>* result) = 0;
};

}  // namespace rime

#endif  // RIME_CODE_CHOICE_H_
