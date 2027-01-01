//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/script_syllabifier.h>
#include <algorithm>
#include <stack>
#include <string_view>
#include <utf8.h>
#include <rime/dict/prism.h>
#include <rime/gear/auxiliary_matcher.h>
#include <rime/gear/script_translator.h>

namespace rime {

namespace {

struct SyllabifyTask {
  const Code& code;
  const SyllableGraph& graph;
  size_t target_pos;
  function<void(SyllabifyTask* task,
                size_t depth,
                size_t current_pos,
                size_t next_pos)>
      push;
  function<void(SyllabifyTask* task, size_t depth)> pop;
  vector<string> characters{};
  bool require_complete_tail = false;
  size_t correction_begin = string::npos;
  size_t correction_end = 0;
  bool require_ordinary_prefix = false;
  bool full_spelling_only = false;
  bool allow_auxiliary = true;
  bool exclude_aux_tail = false;
};

bool IsOrdinarySpelling(const EdgeProperties& spelling) {
  return spelling.type == kNormalSpelling && !spelling.is_correction &&
         !spelling.fuzzy_mask && !spelling.auxiliary_chars;
}

bool HasOrdinarySyllable(const SyllableGraph& graph, size_t start, size_t end) {
  const auto from = graph.edges.find(start);
  if (from == graph.edges.end())
    return false;
  const auto to = from->second.find(end);
  return to != from->second.end() &&
         std::any_of(
             to->second.begin(), to->second.end(),
             [](const auto& item) { return IsOrdinarySpelling(item.second); });
}

vector<string> SplitCharacters(const string& text) {
  vector<string> result;
  for (auto p = text.begin(); p != text.end();) {
    const auto begin = p;
    utf8::next(p, text.end());
    result.emplace_back(begin, p);
  }
  return result;
}

bool syllabify_dfs(SyllabifyTask* task, size_t depth, size_t current_pos) {
  if (depth == task->code.size()) {
    if (task->require_ordinary_prefix)
      return HasOrdinarySyllable(task->graph, current_pos, task->target_pos);
    return current_pos == task->target_pos;
  }
  SyllableId syllable_id = task->code.at(depth);
  auto index = task->graph.indices.find(current_pos);
  if (index == task->graph.indices.end())
    return false;
  auto spellings = index->second.find(syllable_id);
  if (spellings == index->second.end())
    return false;
  // The spelling index lists longer interpretations first.
  for (const auto* props : spellings->second) {
    if (props->end_pos > task->target_pos)
      continue;
    if (task->exclude_aux_tail && props->auxiliary_chars &&
        depth + 1 == task->code.size())
      continue;
    if (task->full_spelling_only &&
        (props->type != kNormalSpelling || props->is_correction ||
         (!task->allow_auxiliary && props->auxiliary_chars)))
      continue;
    if (task->require_ordinary_prefix &&
        (props->end_pos == task->target_pos || !IsOrdinarySpelling(*props)))
      continue;
    // Earlier syllables may be abbreviated. Only the newly completed
    // syllable decides whether ordinary input should outrank word AUX.
    if (task->require_complete_tail &&
        (props->is_correction ||
         (depth + 1 == task->code.size() && props->type >= kAbbreviation)))
      continue;
    if (props->end_pos > task->correction_begin &&
        current_pos < task->correction_end &&
        (props->type >= kAbbreviation || props->is_correction ||
         props->fuzzy_mask))
      continue;
    if (props->auxiliary_chars && !task->characters.empty() &&
        (depth >= task->characters.size() ||
         !props->auxiliary_chars->count(task->characters[depth])))
      continue;
    task->push(task, depth, current_pos, props->end_pos);
    if (syllabify_dfs(task, depth + 1, props->end_pos))
      return true;
    task->pop(task, depth);
  }
  return false;
}

}  // namespace

ScriptSyllabifier::ScriptSyllabifier(
    ScriptTranslator* translator,
    Corrector* corrector,
    const string& input,
    size_t start,
    std::shared_ptr<AuxiliaryMatcher> auxiliary,
    const DictTextFilter& charset,
    size_t word_auxiliary_length)
    : translator_(translator),
      input_(input),
      start_(start),
      word_auxiliary_length_(word_auxiliary_length),
      syllabifier_(translator->delimiters(),
                   !word_auxiliary_length && translator->enable_completion(),
                   translator->strict_spelling(),
                   translator->canonicalizer()) {
  syllabifier_.SetFuzzyMask(translator->fuzzy_mask());
  if (corrector) {
    syllabifier_.EnableCorrection(corrector);
  }
  if (auxiliary) {
    syllabifier_.SetAuxiliaryLookup(
        [this, auxiliary, charset](std::string_view input,
                                   const vector<Prism::Match>& prefixes,
                                   vector<AuxGraphMatch>* out) {
          auxiliary->Lookup(input, prefixes, out,
                            charset ? DictTextFilter([&](const string& text) {
                              if (charset(text))
                                return true;
                              charset_rejected_auxiliary_ = true;
                              return false;
                            })
                                    : DictTextFilter{});
          if (auxiliary_matches_)
            auxiliary_matches_->emplace(input_.size() - input.size(), *out);
        });
  }
}

Spans ScriptSyllabifier::Syllabify(const Phrase* phrase) {
  Spans result;
  auto vertices = SyllableVertices(
      phrase->code(), phrase->start() - start_,
      phrase->end() - start_ - word_auxiliary_length_, phrase->text());
  if (!vertices.empty()) {
    if (word_auxiliary_length_) {
      // The suffix advances the phrase's end without adding a syllable.
      vertices.back() = phrase->end();
    }
    result.set_vertices(std::move(vertices));
  }
  return result;
}

string ScriptSyllabifier::SyllableReading(SyllableId id) {
  return translator_->SyllableReading(id);
}

vector<size_t> ScriptSyllabifier::SyllableVertices(
    const Code& code,
    size_t begin,
    size_t end,
    const string& text,
    size_t correction_begin,
    size_t correction_end) const {
  vector<size_t> vertices;
  vertices.reserve(code.size() + 1);
  vertices.push_back(start_ + begin);
  SyllabifyTask task{code, syllable_graph_, end,
                     [&](SyllabifyTask*, size_t, size_t, size_t next_pos) {
                       vertices.push_back(start_ + next_pos);
                     },
                     [&](SyllabifyTask*, size_t) { vertices.pop_back(); }};
  task.correction_begin = correction_begin;
  task.correction_end = correction_end;
  if (syllable_graph_.has_auxiliary)
    task.characters = SplitCharacters(text);
  if (!syllabify_dfs(&task, 0, begin))
    vertices.clear();
  return vertices;
}

bool ScriptSyllabifier::HasTwoSingleLetterSyllables(const DictEntry& entry,
                                                    size_t spelling_end) const {
  if (entry.code.size() < 2)
    return false;
  const auto vertices =
      SyllableVertices(entry.code, 0, spelling_end, entry.text);
  const auto& delimiters = translator_->delimiters();
  size_t count = 0;
  for (size_t i = 1; i < vertices.size(); ++i) {
    const auto spelling = std::string_view(input_).substr(
        vertices[i - 1] - start_, vertices[i] - vertices[i - 1]);
    const auto first = spelling.find_first_not_of(delimiters);
    if (first == std::string_view::npos ||
        spelling.find_first_not_of(delimiters, first + 1) !=
            std::string_view::npos) {
      continue;
    }
    const auto letter = spelling[first];
    if ((('a' <= letter && letter <= 'z') ||
         ('A' <= letter && letter <= 'Z')) &&
        ++count == 2) {
      return true;
    }
  }
  return false;
}

size_t ScriptSyllabifier::BuildSyllableGraph(Prism& prism,
                                             const prism::SpellingView* view) {
  if (!word_auxiliary_length_)
    return syllabifier_.BuildSyllableGraph(input_, prism, &syllable_graph_,
                                           view);
  return syllabifier_.BuildSyllableGraph(
      input_.substr(0, input_.size() - word_auxiliary_length_), prism,
      &syllable_graph_, view);
}

bool ScriptSyllabifier::CanHaveCompleteTail() const {
  if (syllable_graph_.interpreted_length != input_.size())
    return false;
  for (const auto& vertex : syllable_graph_.indices) {
    for (const auto& spelling : vertex.second) {
      for (const auto* props : spelling.second) {
        if (props->end_pos == input_.size() && props->type < kAbbreviation &&
            !props->is_correction)
          return true;
      }
    }
  }
  return false;
}

bool ScriptSyllabifier::AllowsAuxYield() const {
  return translator_->enable_aux_yield();
}

bool ScriptSyllabifier::EndsWithCharAux(const Phrase& phrase) const {
  if (!syllable_graph_.has_auxiliary || phrase.code().empty())
    return false;
  auto push = [](SyllabifyTask*, size_t, size_t, size_t) {};
  auto pop = [](SyllabifyTask*, size_t) {};
  SyllabifyTask task{phrase.code(), syllable_graph_, phrase.end() - start_,
                     push, pop};
  task.characters = SplitCharacters(phrase.text());
  // An earlier AUX edge does not make an ordinary final syllable an AUX hit.
  // Prefer an ordinary interpretation when both paths exist.
  task.exclude_aux_tail = true;
  if (syllabify_dfs(&task, 0, phrase.start() - start_))
    return false;
  task.exclude_aux_tail = false;
  return syllabify_dfs(&task, 0, phrase.start() - start_);
}

bool ScriptSyllabifier::HasCompleteTail(const Phrase& phrase) const {
  return HasCompleteTail(phrase.entry(), phrase.start() - start_,
                         phrase.end() - start_);
}

bool ScriptSyllabifier::HasCompleteTail(const DictEntry& entry,
                                        size_t begin,
                                        size_t end) const {
  auto push = [](SyllabifyTask*, size_t, size_t, size_t) {};
  auto pop = [](SyllabifyTask*, size_t) {};
  SyllabifyTask task{entry.code, syllable_graph_, end, push, pop};
  task.require_complete_tail = true;
  if (syllable_graph_.has_auxiliary)
    task.characters = SplitCharacters(entry.text);
  return syllabify_dfs(&task, 0, begin);
}

bool ScriptSyllabifier::HasUncorrectedFullSpelling(const Phrase& phrase,
                                                   bool allow_auxiliary) const {
  if (!phrase.is_exact_match() || phrase.code().empty())
    return false;
  SyllabifyTask task{phrase.code(), syllable_graph_, phrase.end() - start_,
                     [](SyllabifyTask*, size_t, size_t, size_t) {},
                     [](SyllabifyTask*, size_t) {}};
  task.full_spelling_only = true;
  task.allow_auxiliary = allow_auxiliary;
  if (allow_auxiliary && syllable_graph_.has_auxiliary)
    task.characters = SplitCharacters(phrase.text());
  return syllabify_dfs(&task, 0, phrase.start() - start_);
}

bool ScriptSyllabifier::WeakAuxiliaryShadowsOrdinaryPrefix(
    const DictEntry& entry,
    size_t end) const {
  if (!entry.abbreviated_auxiliary || !entry.IsExactMatch() ||
      entry.code.size() < 2)
    return false;
  SyllabifyTask task{entry.code, syllable_graph_, end,
                     [](SyllabifyTask*, size_t, size_t, size_t) {},
                     [](SyllabifyTask*, size_t) {}};
  task.require_ordinary_prefix = true;
  return syllabify_dfs(&task, 0, 0);
}

vector<size_t> ScriptSyllabifier::SpellingVertices(
    const Phrase& phrase,
    size_t correction_begin,
    size_t correction_end) const {
  size_t begin = phrase.start() - start_;
  if (const auto* sentence = dynamic_cast<const Sentence*>(&phrase)) {
    // Recover the syllables within each word of the selected decoding.
    // The same sentence code can also have paths across its word boundaries.
    vector<size_t> vertices{phrase.start()};
    for (size_t i = 0; i < sentence->size(); ++i) {
      const auto& word = sentence->components()[i];
      const auto end = begin + sentence->word_lengths()[i];
      const auto part = SyllableVertices(word.code, begin, end, word.text,
                                         correction_begin, correction_end);
      if (part.empty())
        return {};
      vertices.insert(vertices.end(), part.begin() + 1, part.end());
      begin = end;
    }
    return vertices;
  }
  return SyllableVertices(phrase.code(), begin, phrase.end() - start_,
                          phrase.text(), correction_begin, correction_end);
}

bool ScriptSyllabifier::IsCorrection(const Code& code,
                                     size_t code_length) const {
  vector<bool> path_attributes;
  path_attributes.reserve(8);

  SyllabifyTask task{
      code, syllable_graph_, code_length,
      // push
      [&](SyllabifyTask* task, size_t depth, size_t current_pos,
          size_t next_pos) {
        auto id = task->code[depth];

        auto start_iter = syllable_graph_.edges.find(current_pos);
        if (start_iter != syllable_graph_.edges.end()) {
          auto end_iter = start_iter->second.find(next_pos);
          if (end_iter != start_iter->second.end()) {
            auto prop_iter = end_iter->second.find(id);
            if (prop_iter != end_iter->second.end()) {
              path_attributes.push_back(prop_iter->second.is_correction);
              return;
            }
          }
        }
        // edge not found
        path_attributes.push_back(false);
      },
      // pop
      [&](SyllabifyTask*, size_t) { path_attributes.pop_back(); }};

  if (syllabify_dfs(&task, 0, 0)) {
    for (bool is_correction : path_attributes) {
      if (is_correction)
        return true;
    }
  }
  return false;
}

string ScriptSyllabifier::GetPreeditString(const Phrase& cand) const {
  return GetPreeditString(syllable_graph_, cand.matching_code(),
                          cand.start() - start_, cand.end() - start_,
                          cand.text(), word_auxiliary_length_);
}

string ScriptSyllabifier::GetPreeditString(const SyllableGraph& graph,
                                           const Code& code,
                                           size_t begin,
                                           size_t end,
                                           const string& text,
                                           size_t auxiliary_length) const {
  const auto& delimiters = translator_->delimiters();
  std::stack<size_t> lengths;
  string output;
  SyllabifyTask task{
      code, graph, end - auxiliary_length,
      [&](SyllabifyTask*, size_t depth, size_t current_pos, size_t next_pos) {
        size_t len = output.length();
        if (depth > 0 && len > 0 &&
            delimiters.find(output[len - 1]) == string::npos) {
          output += delimiters.at(0);
        }
        output.append(input_, current_pos, next_pos - current_pos);
        lengths.push(len);
      },
      [&](SyllabifyTask*, size_t) {
        output.resize(lengths.top());
        lengths.pop();
      }};
  if (graph.has_auxiliary)
    task.characters = SplitCharacters(text);
  if (syllabify_dfs(&task, 0, begin)) {
    if (auxiliary_length) {
      if (!output.empty() && delimiters.find(output.back()) == string::npos)
        output += delimiters.at(0);
      output.append(input_, task.target_pos, auxiliary_length);
    }
    return translator_->FormatPreedit(output);
  } else {
    return string();
  }
}

string ScriptSyllabifier::GetOriginalSpelling(const Phrase& cand) const {
  if (translator_ &&
      static_cast<int>(cand.code().size()) <= translator_->spelling_hints()) {
    return translator_->Spell(cand.code());
  }
  return string();
}

}  // namespace rime
