// Copyright RIME Developers
// Distributed under the BSD License
#include <algorithm>
#include <limits>
#include <string_view>
#include <tuple>
#include <rime/algo/algebra.h>
#include <rime/algo/code_choice.h>

namespace rime {
namespace {

using ReadingLookup = function<const CodeChoiceReadings&(const string&)>;
constexpr auto kNoChoice = std::numeric_limits<size_t>::max();

string FormattedLabel(const CodeChoiceReadings& readings, Projection& format) {
  string common;
  for (const auto& codes : readings) {
    for (const auto& code : codes) {
      string label = code;
      format.Apply(&label);
      if (label.empty() || (!common.empty() && common != label))
        return {};
      common = std::move(label);
    }
  }
  return common;
}

void MergeFormattedChoices(const vector<CodeChoiceDetail>& choices,
                           std::string_view input,
                           Projection& format,
                           const ReadingLookup& readings,
                           const vector<bool>& reachable,
                           vector<size_t>& selected,
                           vector<string>& labels,
                           vector<CodeChoiceDetail>& confirmations) {
  // The raw range and its surrounding delimiters both belong to the edit.
  using Key =
      std::tuple<size_t, size_t, std::string_view, std::string_view, string>;
  map<Key, vector<size_t>> groups;
  labels.resize(choices.size());
  for (size_t i = 0; i < choices.size(); ++i) {
    const auto& choice = choices[i];
    if (!reachable[i] || !choice.dictionary_choice)
      continue;
    const auto replacement = std::string_view(choice.replacement);
    const auto at = replacement.find(choice.label);
    if (at == std::string_view::npos)
      continue;
    auto& label = labels[i];
    label = FormattedLabel(readings(choice.label), format);
    if (!label.empty()) {
      groups[{choice.start, choice.end, replacement.substr(0, at),
              replacement.substr(at + choice.label.size()), label}]
          .push_back(i);
    }
  }

  for (const auto& group : groups) {
    const auto& members = group.second;
    if (members.size() < 2)
      continue;
    vector<size_t> leaves;
    for (const auto i : members) {
      if (selected[i] != kNoChoice)
        leaves.push_back(i);
    }
    if (leaves.size() < 2)
      continue;

    auto combined = readings(choices[leaves.front()].label);
    for (size_t i = 1; i < leaves.size(); ++i) {
      const auto& other = readings(choices[leaves[i]].label);
      for (size_t j = 0; j < combined.size(); ++j) {
        auto& codes = combined[j];
        codes.insert(codes.end(), other[j].begin(), other[j].end());
      }
    }
    for (auto& codes : combined) {
      std::sort(codes.begin(), codes.end());
      codes.erase(std::unique(codes.begin(), codes.end()), codes.end());
    }

    const auto equivalent = std::find_if(
        members.begin(), members.end(),
        [&](size_t i) { return readings(choices[i].label) == combined; });
    size_t representative = kNoChoice;
    if (equivalent != members.end()) {
      representative = *equivalent;
    } else {
      const auto& [start, end, prefix, suffix, label] = group.first;
      string source(input.substr(start, end - start));
      if ((!prefix.empty() || !suffix.empty()) &&
          readings(source) == combined) {
        // The original spelling is already the union. Confirm its boundary.
        string replacement(prefix);
        replacement += source;
        replacement += suffix;
        representative = choices.size() + confirmations.size();
        const auto& first = choices[leaves.front()];
        confirmations.push_back(
            {{start, end, std::move(source), std::move(replacement)},
             label,
             false,
             first.additional_prefix,
             true,
             first.preferred,
             true});
      }
    }
    if (representative == kNoChoice) {
      // Separate choices retain their individual readings when the union
      // cannot be expressed by a compiled spelling.
      for (const auto i : leaves)
        labels[i].clear();
      continue;
    }
    selected[leaves.front()] = representative;
    for (size_t i = 1; i < leaves.size(); ++i)
      selected[leaves[i]] = kNoChoice;
  }
}

void FormatFallbackLabels(vector<CodeChoiceDetail>& choices,
                          Projection& format) {
  vector<pair<size_t, string>> updates;
  for (size_t i = 0; i < choices.size(); ++i) {
    const auto& choice = choices[i];
    if (!choice.dictionary_choice ||
        (!choice.display_code.empty() && choice.display_code != choice.label))
      continue;
    string label = choice.label;
    if (format.Apply(&label) && !label.empty() && label != choice.label)
      updates.emplace_back(i, std::move(label));
  }
  if (updates.empty())
    return;

  // Fallback labels are only for display. Keep existing labels if the
  // projection would make two selectable edits look the same.
  map<string, size_t> occurrences;
  for (const auto& choice : choices)
    ++occurrences[choice.display_code.empty() ? choice.label
                                              : choice.display_code];
  for (const auto& update : updates)
    ++occurrences[update.second];
  for (auto& [index, label] : updates)
    if (occurrences.at(label) == 1)
      choices[index].display_code = std::move(label);
}

}  // namespace

void SelectFinalCodeChoices(CodeChoiceGraph& graph,
                            std::string_view input,
                            Projection* format,
                            const ReadingLookup& readings) {
  if (graph.choices.empty() || (!format && graph.relations.empty()))
    return;
  const size_t count = graph.choices.size();
  vector<vector<const CodeChoiceRelation*>> children(count);
  vector<bool> reachable(count, true);
  for (const auto& relation : graph.relations) {
    children[relation.parent].push_back(&relation);
    reachable[relation.child] = false;
  }

  vector<size_t> pending;
  pending.reserve(count);
  for (size_t i = 0; i < count; ++i)
    if (reachable[i])
      pending.push_back(i);
  vector<size_t> selected(count, kNoChoice);
  vector<std::string_view> aliases(count);
  vector<bool> ambiguous_aliases(count);
  for (size_t i = 0; i < pending.size(); ++i) {
    const size_t index = pending[i];
    // Keep explicit abbreviations as choices, without offering all the
    // syllables they can stand for.
    if (graph.choices[index].abbreviated || children[index].empty()) {
      selected[index] = index;
      continue;
    }
    for (const auto* relation : children[index]) {
      const auto child = relation->child;
      if (!reachable[child]) {
        reachable[child] = true;
        pending.push_back(child);
      }
      if (relation->display_code.empty())
        continue;
      auto& alias = aliases[child];
      if (!alias.empty() && alias != relation->display_code)
        ambiguous_aliases[child] = true;
      alias = relation->display_code;
    }
  }
  vector<string> labels;
  vector<CodeChoiceDetail> confirmations;
  if (format)
    MergeFormattedChoices(graph.choices, input, *format, readings, reachable,
                          selected, labels, confirmations);

  vector<CodeChoiceDetail> result;
  result.reserve(graph.choices.size());
  for (const auto i : selected) {
    if (i == kNoChoice)
      continue;
    if (i >= count) {
      result.push_back(std::move(confirmations[i - count]));
      continue;
    }
    auto& choice = graph.choices[i];
    if (!labels.empty() && !labels[i].empty())
      choice.display_code = std::move(labels[i]);
    else if (choice.display_code.empty() && !ambiguous_aliases[i])
      choice.display_code = aliases[i];
    choice.nested = false;
    result.push_back(std::move(choice));
  }
  if (format)
    FormatFallbackLabels(result, *format);
  std::stable_partition(result.begin(), result.end(), [](const auto& choice) {
    return choice.preferred && !choice.additional_prefix;
  });
  graph.choices = std::move(result);
  graph.relations.clear();
}

}  // namespace rime
