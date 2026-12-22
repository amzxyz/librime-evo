//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/script_translator.h>
#include <algorithm>
#include <string_view>
#include <rime/context.h>
#include <rime/engine.h>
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
  GetCodeChoiceDetailsFrom(input, segment, 0, result);
}

void ScriptTranslator::GetCodeChoiceDetailsFrom(
    const string& input,
    const Segment& segment,
    size_t from,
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
  size_t first = from > segment.start ? from - segment.start : 0;
  if (first >= input.size())
    return;
  while (first < input.size() && delimiters_.find(input[first]) != string::npos)
    ++first;
  if (first == input.size())
    return;
  // A delimiter is a known graph boundary. For undelimited input retain
  // reachability from the start of the segment.
  const size_t base =
      first && delimiters_.find(input[first - 1]) != string::npos ? first : 0;
  const string suffix = base ? input.substr(base) : string();
  syllabifier.BuildSyllableGraph(base ? suffix : input, prism, &graph,
                                 dict_->spelling_view(), false, kAbbreviation);
  const char delimiter =
      delimiters_.find('\'') != string::npos ? '\'' : delimiters_.front();
  // The active segment can end at a caret immediately before a typed separator.
  const auto* ctx = engine_ ? engine_->context() : nullptr;
  const bool separator_after_segment =
      ctx && segment.end == ctx->caret_pos() &&
      segment.end < ctx->input().size() &&
      delimiters_.find(ctx->input()[segment.end]) != string::npos;
  for (auto iter = graph.edges.lower_bound(first - base);
       iter != graph.edges.end(); ++iter) {
    const auto& start = *iter;
    const size_t initial_count = result->size();
    bool has_refinements = false;
    size_t begin = base + start.first;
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
      size_t end = base + edge->first;
      while (end > begin && delimiters_.find(input[end - 1]) != string::npos)
        --end;
      if (end <= begin)
        continue;
      const bool separator_after =
          end < input.size() ? delimiters_.find(input[end]) != string::npos
                             : separator_after_segment;
      const bool delimited = end != base + edge->first || separator_after;
      const auto code = std::string_view(input).substr(begin, end - begin);
      auto make_choice = [&](std::string_view label) {
        string replacement;
        if (begin && delimiters_.find(input[begin - 1]) == string::npos)
          replacement += delimiter;
        replacement += label;
        if (!separator_after)
          replacement += delimiter;
        return CodeChoice{segment.start + begin, segment.start + end,
                          string(label), std::move(replacement)};
      };
      prism::CodeChoiceLayer unprepared;
      const auto* layer = dict_->QueryCodeChoiceLayer(code, &unprepared);
      if (layer) {
        const bool additional_prefix = has_refinements;
        for (const auto& item : *layer) {
          CodeChoiceDetail choice{make_choice(item.code),
                                  item.display.Resolve(code), item.nested,
                                  additional_prefix, item.confirmation};
          choice.abbreviated = item.abbreviated;
          result->push_back(std::move(choice));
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
