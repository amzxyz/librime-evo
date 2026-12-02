//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/script_translator.h>
#include <algorithm>
#include <string_view>
#include <rime/segmentation.h>
#include <rime/algo/syllabifier.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/prism.h>

namespace rime {

void ScriptTranslator::GetCodeChoices(const string& input,
                                      const Segment& segment,
                                      vector<CodeChoice>* result) {
  vector<CodeChoiceDetail> details;
  GetCodeChoiceDetails(input, segment, &details);
  for (auto& item : details)
    result->push_back(std::move(item));
}

bool ScriptTranslator::AppliesToCodeChoice(const Segment& segment) {
  return segment.HasAnyTagIn(tags_) && dict_ && SelectPrism() &&
         dict_->loaded();
}

vector<string> ScriptTranslator::CodeChoiceSyllables(const string& code) {
  if (canonicalizer_) {
    string normalized = code;
    canonicalizer_->Apply(&normalized);
    return dict_->CodeChoiceSyllables(normalized);
  }
  return dict_->CodeChoiceSyllables(code);
}

void ScriptTranslator::GetCodeChoiceDetails(const string& input,
                                            const Segment& segment,
                                            vector<CodeChoiceDetail>* result) {
  if (input.empty() || !AppliesToCodeChoice(segment) || canonicalizer_)
    return;
  auto& prism = *dict_->prism();
  if (!prism.HasCodeChoices())
    return;
  // Keep explicit abbreviated prefixes on viable paths for code selection.
  Syllabifier syllabifier(delimiters_, enable_completion_, strict_spelling_);
  SyllableGraph graph;
  syllabifier.SetFuzzyMask(dict_->fuzzy_mask());
  syllabifier.BuildSyllableGraph(input, prism, &graph, dict_->spelling_view(),
                                 false, kAbbreviation);
  const char delimiter =
      delimiters_.find('\'') != string::npos ? '\'' : delimiters_.front();
  for (const auto& start : graph.edges) {
    const size_t initial_count = result->size();
    bool has_refinements = false;
    size_t begin = start.first;
    while (begin < input.size() &&
           delimiters_.find(input[begin]) != string::npos)
      ++begin;
    for (auto edge = start.second.rbegin(); edge != start.second.rend();
         ++edge) {
      if (std::none_of(edge->second.begin(), edge->second.end(),
                       [](const auto& spelling) {
                         return spelling.second.type < kCompletion &&
                                !spelling.second.is_correction;
                       }))
        continue;
      size_t end = edge->first;
      while (end > begin && delimiters_.find(input[end - 1]) != string::npos)
        --end;
      if (end <= begin)
        continue;
      const bool delimited =
          end != edge->first ||
          (end < input.size() && delimiters_.find(input[end]) != string::npos);
      const auto code = std::string_view(input).substr(begin, end - begin);
      auto make_choice = [&](std::string_view label) {
        string replacement;
        if (begin && delimiters_.find(input[begin - 1]) == string::npos)
          replacement += delimiter;
        replacement += label;
        if (end == input.size() || delimiters_.find(input[end]) == string::npos)
          replacement += delimiter;
        return CodeChoice{segment.start + begin, segment.start + end,
                          string(label), std::move(replacement)};
      };
      prism::CodeChoiceLayer unprepared;
      const auto* layer = dict_->QueryCodeChoiceLayer(code, &unprepared);
      if (layer) {
        const bool additional_prefix = has_refinements;
        for (const auto& item : *layer) {
          result->push_back({make_choice(item.code), item.display.Resolve(code),
                             item.nested, additional_prefix,
                             item.confirmation});
          has_refinements |= !item.confirmation;
        }
      }
      if (delimited)
        break;
    }
    if (result->size() != initial_count)
      return;
  }
}

void ScriptTranslator::PrepareCodeChoiceLayers() {
  if (!canonicalizer_ && SelectPrism() && dict_->loaded())
    dict_->PrepareCodeChoiceLayers();
}

}  // namespace rime
