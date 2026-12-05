//
// Copyright RIME Developers
// Distributed under the BSD License
//
// simplistic sentence-making
//
// 2011-10-06 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <utf8.h>
#include <rime/candidate.h>
#include <rime/config.h>
#include <rime/dict/vocabulary.h>
#include <rime/gear/exact_collocation.h>
#include <rime/gear/grammar.h>
#include <rime/gear/poet.h>
#include <rime/gear/prepared_grammar.h>

namespace rime {

// internal data structure used during the sentence making process.
// the output line of the algorithm is transformed to an<Sentence>.
struct Line {
  // be sure the pointer to predecessor Line object is stable. it works since
  // pointer to values stored in std::map and std::unordered_map are stable.
  const Line* predecessor;
  // as long as the word graph lives, pointers to entries are valid.
  const DictEntry* entry;
  size_t end_pos;
  double weight;
  size_t text_hash = 0;  // for dedup

  static const Line kEmpty;

  bool empty() const { return !predecessor && !entry; }

  string last_word() const { return entry ? entry->text : string(); }

  struct Components {
    vector<const Line*> lines;

    Components(const Line* line) {
      for (const Line* cursor = line; !cursor->empty();
           cursor = cursor->predecessor) {
        lines.push_back(cursor);
      }
    }

    decltype(lines.crbegin()) begin() const { return lines.crbegin(); }
    decltype(lines.crend()) end() const { return lines.crend(); }
  };

  Components components() const { return Components(this); }

  string text() const {
    string result;
    for (const auto* part : components())
      result += part->entry->text;
    return result;
  }

  an<Sentence> ToSentence(const Language* language) const {
    auto sentence = New<Sentence>(language);
    for (const auto* part : components())
      sentence->Extend(*part->entry, part->end_pos, part->weight);
    return sentence;
  }

  string context() const {
    // look back 2 words
    return empty() ? string()
           : !predecessor || predecessor->empty()
               ? last_word()
               : predecessor->last_word() + last_word();
  }

  vector<size_t> word_lengths() const {
    vector<size_t> lengths;
    size_t last_end_pos = 0;
    for (const auto* c : components()) {
      lengths.push_back(c->end_pos - last_end_pos);
      last_end_pos = c->end_pos;
    }
    return lengths;
  }
};

const Line Line::kEmpty{nullptr, nullptr, 0, 0.0, 0};

inline static Grammar* create_grammar(Config* config, bool contextual = false) {
  if (auto* grammar = Grammar::Require("grammar")) {
    return contextual ? grammar->CreateContextual(config)
                      : grammar->Create(config);
  }
  return nullptr;
}

Poet::Poet(const Language* language, Config* config, Compare compare)
    : language_(language),
      grammar_(create_grammar(config)),
      contextual_grammar_(create_grammar(config, true)),
      compare_(compare) {}

Poet::~Poet() {}

bool Poet::CompareWeight(const Line& one, const Line& other) {
  return one.weight < other.weight;
}

// returns true if one is less than other.
bool Poet::LeftAssociateCompare(const Line& one, const Line& other) {
  if (one.weight < other.weight)
    return true;
  if (one.weight == other.weight) {
    auto one_word_lens = one.word_lengths();
    auto other_word_lens = other.word_lengths();
    // less words is more favorable
    if (one_word_lens.size() > other_word_lens.size())
      return true;
    if (one_word_lens.size() == other_word_lens.size()) {
      return std::lexicographical_compare(
          one_word_lens.begin(), one_word_lens.end(), other_word_lens.begin(),
          other_word_lens.end());
    }
  }
  return false;
}

// keep the best line candidate per last phrase
using LineCandidates = hash_map<string, Line>;

template <int N>
static vector<const Line*> find_top_candidates(const LineCandidates& candidates,
                                               Poet::Compare compare) {
  vector<const Line*> top;
  top.reserve(N + 1);
  for (const auto& candidate : candidates) {
    auto pos = std::upper_bound(
        top.begin(), top.end(), &candidate.second,
        [&](const Line* a, const Line* b) { return compare(*b, *a); });  // desc
    if (pos - top.begin() >= N)
      continue;
    top.insert(pos, &candidate.second);
    if (top.size() > N)
      top.pop_back();
  }
  return top;
}

using UpdateLineCandidate = function<void(const Line& candidate)>;

struct BeamSearch {
  using State = LineCandidates;

  static constexpr int kMaxLineCandidates = 7;

  static void Initiate(State& initial_state) {
    initial_state.emplace("", Line::kEmpty);
  }

  static void ForEachCandidate(const State& state,
                               Poet::Compare compare,
                               UpdateLineCandidate update) {
    auto top_candidates =
        find_top_candidates<kMaxLineCandidates>(state, compare);
    for (const auto* candidate : top_candidates) {
      update(*candidate);
    }
  }

  static Line& BestLineToUpdate(State& state, const Line& new_line) {
    return state[new_line.entry->text];
  }

  static const Line& BestLineInState(const State& final_state,
                                     const Poet::Compare& compare) {
    const Line* best = nullptr;
    for (const auto& candidate : final_state) {
      if (!best || compare(*best, candidate.second)) {
        best = &candidate.second;
      }
    }
    return best ? *best : Line::kEmpty;
  }
};

struct DynamicProgramming {
  using State = Line;

  static void Initiate(State& initial_state) { initial_state = Line::kEmpty; }

  static void ForEachCandidate(const State& state,
                               Poet::Compare,
                               UpdateLineCandidate update) {
    update(state);
  }

  static Line& BestLineToUpdate(State& state, const Line&) { return state; }

  static const Line& BestLineInState(const State& final_state,
                                     const Poet::Compare&) {
    return final_state;
  }
};

static void AppendSentenceAlternatives(const Language* language,
                                       const WordGraph& graph,
                                       const Line& best,
                                       const Line::Components& parts,
                                       Grammar* grammar,
                                       Grammar* boundary_grammar,
                                       const string& initial_context,
                                       size_t limit,
                                       deque<an<Sentence>>& alternatives) {
  const auto* exact_grammar = dynamic_cast<ExactCollocationGrammar*>(grammar);
  const auto& lines = parts.lines;  // last word first
  if (!exact_grammar || lines.size() < 2)
    return;
  constexpr size_t kMaxWords = 5;
  constexpr size_t kMaxTrialsPerWord = BeamSearch::kMaxLineCandidates;
  constexpr size_t kRecomputedWords = 3;
  struct Alternative {
    const DictEntry* entry;
    size_t position;
    double weight;
    double rank;
    std::array<double, kRecomputedWords> affected_weights{};
  };
  vector<Alternative> ranked;
  const double fallback = grammar->Query({}, {}, false);
  for (size_t pos = 0; pos < std::min(kMaxWords, lines.size()); ++pos) {
    const auto* original = lines[pos];
    const auto* before = original->predecessor;
    const auto& entries = graph.at(before->end_pos).at(original->end_pos);
    const size_t affected = std::min(pos + 1, kRecomputedWords);
    // A homophone-heavy suffix must not use up the earlier words' trials.
    size_t tried = 0;
    for (const auto& entry : entries) {
      if (tried == kMaxTrialsPerWord)
        break;
      if (entry->text == original->entry->text)
        continue;
      ++tried;
      const bool first_word = before->empty();
      const auto joined = first_word
                              ? exact_grammar->LookupExactCollocation(
                                    entry->text, lines[pos - 1]->entry->text)
                              : exact_grammar->LookupExactCollocation(
                                    before->entry->text, entry->text);
      if (!joined)
        continue;
      // The replaced word can only change its own score and the next two.
      std::array<Line, kRecomputedWords> rescored{};
      const Line* previous = before;
      for (size_t i = 0; i < affected; ++i) {
        const auto* part = lines[pos - i];
        const auto* word = i == 0 ? entry.get() : part->entry;
        const bool rear = pos == i;
        const auto context =
            previous->empty() ? initial_context : previous->context();
        auto* scorer =
            previous->empty() && boundary_grammar ? boundary_grammar : grammar;
        const double link = scorer->Query(context, word->text, rear);
        rescored[i] = {previous, word, part->end_pos,
                       previous->weight + (word->weight + link)};
        previous = &rescored[i];
      }
      const double weight =
          best.weight + (previous->weight - lines[pos + 1 - affected]->weight);
      double rank = weight;
      if (!first_word && !before->predecessor->empty()) {
        const auto longer = exact_grammar->LookupExactCollocation(
            before->context(), entry->text);
        if (longer) {
          // Ordinary scoring already takes the strongest context. Add only
          // the support of a second, distinct model entry when comparing
          // alternatives.
          rank += std::max(0.0, std::min(*joined, *longer) - fallback);
        }
      }
      Alternative alternative{entry.get(), pos, weight, rank};
      for (size_t i = 0; i < affected; ++i)
        alternative.affected_weights[i] = rescored[i].weight;
      ranked.push_back(alternative);
    }
  }
  std::stable_sort(ranked.begin(), ranked.end(),
                   [](const Alternative& a, const Alternative& b) {
                     return a.rank != b.rank ? a.rank > b.rank
                                             : a.weight > b.weight;
                   });
  for (const auto& alternative : ranked) {
    if (alternatives.size() == limit)
      break;
    auto sentence = New<Sentence>(language);
    const double delta = alternative.weight - best.weight;
    for (size_t pos = lines.size(); pos-- > 0;) {
      const auto* part = lines[pos];
      double weight = part->weight;
      if (pos <= alternative.position) {
        const size_t i = alternative.position - pos;
        weight = i < kRecomputedWords ? alternative.affected_weights[i]
                                      : weight + delta;
      }
      sentence->Extend(
          pos == alternative.position ? *alternative.entry : *part->entry,
          part->end_pos, weight);
    }
    if (std::none_of(alternatives.begin(), alternatives.end(),
                     [&](const auto& other) {
                       return other->text() == sentence->text();
                     })) {
      alternatives.push_back(std::move(sentence));
    }
  }
}

template <class Strategy>
an<Sentence> Poet::MakeSentenceWithStrategy(
    const WordGraph& graph,
    size_t total_length,
    const string& preceding_text,
    deque<an<Sentence>>* alternatives,
    size_t alternative_limit,
    const ExactCollocationGrammar* supplement_model) {
  const string empty_context;
  Grammar* boundary_grammar =
      preceding_text.empty() ? nullptr : contextual_grammar_.get();
  const string& initial_context =
      boundary_grammar ? preceding_text : empty_context;
  auto* prepared = dynamic_cast<PreparedGrammar*>(grammar_.get());
  auto cursor =
      prepared && !supplement_model ? prepared->CreateCursor() : nullptr;
  map<int, typename Strategy::State> states;
  LineCandidates supplements;
  Strategy::Initiate(states[0]);
  for (const auto& sv : graph) {
    size_t start_pos = sv.first;
    if (states.find(start_pos) == states.end())
      continue;
    DLOG(INFO) << "start pos: " << start_pos;
    const auto& source_state = states[start_pos];
    auto* outgoing_cursor = cursor.get();
    if (sv.second.empty() ||
        (sv.second.size() == 1 && sv.second.begin()->second.size() <= 1))
      outgoing_cursor = nullptr;
    const auto update = [this, &states, &sv, start_pos, total_length,
                         &initial_context, supplement_model, &supplements,
                         boundary_grammar,
                         outgoing_cursor](const Line& candidate) {
      const bool starts_sentence = candidate.empty();
      const string& context =
          starts_sentence ? initial_context : candidate.context();
      Grammar* scorer = starts_sentence && boundary_grammar ? boundary_grammar
                                                            : grammar_.get();
      auto* word_cursor = !context.empty() && scorer == grammar_.get()
                              ? outgoing_cursor
                              : nullptr;
      if (word_cursor)
        word_cursor->SetContext(context);
      for (const auto& ev : sv.second) {
        size_t end_pos = ev.first;
        if (start_pos == 0 && end_pos == total_length)
          continue;  // exclude single word from the result
        DLOG(INFO) << "end pos: " << end_pos;
        bool is_rear = end_pos == total_length;
        const bool check_model = supplement_model && is_rear;
        const string prefix = check_model ? candidate.text() : string{};
        auto& target_state = states[end_pos];
        // extend candidates with dict entries on a valid edge.
        const DictEntryList& entries = ev.second;
        for (const auto& entry : entries) {
          if (check_model) {
            const auto exact =
                supplement_model->LookupExactCollocation(prefix, entry->text);
            if (!exact)
              continue;
            const double link =
                std::max(*exact, scorer->Query(context, entry->text, true));
            Line line{&candidate, entry.get(), end_pos,
                      candidate.weight + (entry->weight + link)};
            // Distinct whole texts may share the same last word.
            auto& best = supplements[prefix + entry->text];
            if (best.empty() || compare_(best, line))
              best = line;
            continue;
          }
          const double step =
              word_cursor
                  ? entry->weight + word_cursor->Query(entry->text, is_rear)
                  : Grammar::Evaluate(context, entry->text, entry->weight,
                                      is_rear, scorer);
          double weight = candidate.weight + step;
          Line new_line{&candidate, entry.get(), end_pos, weight, 0};
          Line& best = Strategy::BestLineToUpdate(target_state, new_line);
          if (best.empty() || compare_(best, new_line)) {
            DLOG(INFO) << "updated line ending at " << end_pos
                       << " with text: ..." << new_line.last_word()
                       << " weight: " << new_line.weight;
            best = new_line;
          }
        }
      }
    };
    Strategy::ForEachCandidate(source_state, compare_, update);
  }
  if (supplement_model) {
    for (const auto* line : find_top_candidates<BeamSearch::kMaxLineCandidates>(
             supplements, compare_)) {
      alternatives->push_back(line->ToSentence(language_));
    }
    return nullptr;
  }
  auto found = states.find(total_length);
  if (found == states.end() || found->second.empty())
    return nullptr;
  const Line best = Strategy::BestLineInState(found->second, compare_);
  if (alternatives) {
    AppendSentenceAlternatives(
        language_, graph, best, best.components(), grammar_.get(),
        boundary_grammar, initial_context, alternative_limit, *alternatives);
  }
  return best.ToSentence(language_);
}

an<Sentence> Poet::MakeSentence(const WordGraph& graph,
                                size_t total_length,
                                const string& preceding_text) {
  return grammar_ ? MakeSentenceWithStrategy<BeamSearch>(graph, total_length,
                                                         preceding_text)
                  : MakeSentenceWithStrategy<DynamicProgramming>(
                        graph, total_length, preceding_text);
}

bool Poet::HasExactCollocationModel() const {
  const auto* model = dynamic_cast<ExactCollocationGrammar*>(grammar_.get());
  return model && model->HasExactCollocationModel();
}

bool Poet::SupportsCorrectedWord(const Phrase& word,
                                 const Sentence& original,
                                 double minimum_gain) const {
  const auto* model =
      dynamic_cast<const ExactCollocationGrammar*>(grammar_.get());
  const auto& text = word.text();
  if (!model || !model->HasExactCollocationModel() || original.size() != 2 ||
      word.code().size() != 2 || utf8::distance(text.begin(), text.end()) != 2)
    return false;
  auto middle = text.begin();
  utf8::next(middle, text.end());
  const auto corrected = model->LookupExactCollocation(
      string(text.begin(), middle), string(middle, text.end()));
  if (!corrected)
    return false;
  const auto& parts = original.components();
  const auto baseline =
      model->LookupExactCollocation(parts[0].text, parts[1].text);
  const auto fallback = grammar_->Query({}, {}, false);
  return *corrected >
         std::max(fallback, baseline.value_or(fallback)) + minimum_gain;
}

bool Poet::SupportsCorrection(const Sentence& sentence,
                              const string& preceding_text,
                              std::pair<size_t, size_t> correction) const {
  const auto* model =
      dynamic_cast<const ExactCollocationGrammar*>(grammar_.get());
  if (!model || !model->HasExactCollocationModel())
    return false;
  const auto& words = sentence.components();
  const auto& lengths = sentence.word_lengths();
  const double fallback = grammar_->Query({}, {}, false);
  auto hits = [&](const string& left, const string& right) {
    const auto exact = model->LookupExactCollocation(left, right);
    return exact && *exact > fallback;
  };
  size_t begin = sentence.start();
  bool previous_touched = false;
  bool earlier_touched = false;
  for (size_t i = 0; i < words.size(); ++i) {
    const auto end = begin + lengths[i];
    const bool touched = begin < correction.second && correction.first < end;
    if (touched || previous_touched || earlier_touched) {
      const auto context = i == 0   ? preceding_text
                           : i == 1 ? words[i - 1].text
                                    : words[i - 2].text + words[i - 1].text;
      if (hits(context, words[i].text) ||
          (i >= 2 && (touched || previous_touched) &&
           hits(words[i - 1].text, words[i].text)))
        return true;
    } else if (begin >= correction.second) {
      break;
    }
    earlier_touched = previous_touched;
    previous_touched = touched;
    begin = end;
  }
  return false;
}

std::optional<Poet::PhraseScore> Poet::ScorePhrase(
    const Phrase& phrase,
    const string& preceding_text,
    std::optional<std::pair<size_t, size_t>> correction) const {
  const auto* sentence = dynamic_cast<const Sentence*>(&phrase);
  if (correction && (!sentence || !SupportsCorrection(*sentence, preceding_text,
                                                      *correction)))
    return std::nullopt;
  if (!sentence) {
    const auto context = Grammar::Evaluate(preceding_text, phrase.text(), 0.0,
                                           true, grammar_.get());
    return PhraseScore{phrase.weight() + context, context};
  }
  const auto& words = sentence->components();
  PhraseScore score;
  for (size_t i = 0; i < words.size(); ++i) {
    const auto& word = words[i];
    const auto context = i == 0   ? preceding_text
                         : i == 1 ? words[i - 1].text
                                  : words[i - 2].text + words[i - 1].text;
    const auto link = Grammar::Evaluate(context, word.text, 0.0,
                                        i + 1 == words.size(), grammar_.get());
    score.weight += word.weight + link;
    score.context += link;
  }
  return score;
}

deque<an<Sentence>> Poet::MakeModelSupplements(const WordGraph& graph,
                                               size_t total_length,
                                               const string& preceding_text) {
  deque<an<Sentence>> sentences;
  const auto* model = dynamic_cast<ExactCollocationGrammar*>(grammar_.get());
  if (model && model->HasExactCollocationModel()) {
    MakeSentenceWithStrategy<BeamSearch>(graph, total_length, preceding_text,
                                         &sentences, 0, model);
  }
  return sentences;
}

deque<an<Sentence>> Poet::MakeSentences(const WordGraph& graph,
                                        size_t total_length,
                                        const string& preceding_text,
                                        size_t max_sentences,
                                        double cutoff_threshold,
                                        bool allow_model) {
  if (!max_sentences)
    return {};
  if (max_sentences == 1) {
    if (auto first = MakeSentence(graph, total_length, preceding_text))
      return {std::move(first)};
    return {};
  }
  if (allow_model && HasExactCollocationModel()) {
    deque<an<Sentence>> sentences;
    if (auto first = MakeSentenceWithStrategy<BeamSearch>(
            graph, total_length, preceding_text, &sentences,
            max_sentences - 1)) {
      sentences.push_front(std::move(first));
    }
    return sentences;
  }

  // Keep the existing multi-sentence search when exact scoring is unavailable.
  const string empty_context;
  Grammar* boundary_grammar =
      preceding_text.empty() ? nullptr : contextual_grammar_.get();
  const string& initial_context =
      boundary_grammar ? preceding_text : empty_context;
  size_t beam_width =
      max_sentences * 3;  // allow more possibilities during search
  using State = std::list<Line>;
  map<int, State> states;
  states[0].push_back(Line::kEmpty);
  for (const auto& sv : graph) {
    size_t start_pos = sv.first;
    if (states.find(start_pos) == states.end())
      continue;

    const auto& source_state = states[start_pos];
    for (const auto& ev : sv.second) {
      size_t end_pos = ev.first;
      if (start_pos == 0 && end_pos == total_length)
        continue;
      const DictEntryList& entries = ev.second;
      bool is_rear = end_pos == total_length;
      auto& target_state = states[end_pos];

      for (const auto& source_line : source_state) {
        const bool starts_sentence = source_line.empty();
        const string& context =
            starts_sentence ? initial_context : source_line.context();
        Grammar* scorer = starts_sentence && boundary_grammar ? boundary_grammar
                                                              : grammar_.get();
        for (const auto& entry : entries) {
          double weight = source_line.weight +
                          Grammar::Evaluate(context, entry->text, entry->weight,
                                            is_rear, scorer);
          // A full beam keeps earlier ties. A line below this cutoff also
          // cannot improve any duplicate already in the beam.
          if (!target_state.empty() && target_state.size() == beam_width &&
              weight <= target_state.back().weight) {
            continue;
          }
          size_t new_hash = source_line.text_hash;
          for (char c : entry->text) {
            new_hash = new_hash * 31 + c;
          }
          Line new_line{&source_line, entry.get(), end_pos, weight, new_hash};

          // dedup by text hash
          auto dup = std::find_if(
              target_state.begin(), target_state.end(),
              [&](const Line& l) { return l.text_hash == new_line.text_hash; });
          if (dup != target_state.end()) {
            if (new_line.weight > dup->weight) {
              target_state.erase(dup);
            } else {
              continue;
            }
          }

          // insert in descending order of weight
          auto it = std::find_if(
              target_state.begin(), target_state.end(),
              [&](const Line& l) { return l.weight < new_line.weight; });
          target_state.insert(it, new_line);
          if (target_state.size() > beam_width)
            target_state.pop_back();
        }
      }
    }
  }

  auto found = states.find(total_length);
  if (found == states.end() || found->second.empty())
    return {};

  deque<an<Sentence>> results;
  double last_weight;
  double acceleration = 1.0 - 1.0 / (double)max_sentences;
  auto iter = found->second.begin();
  for (size_t i = 0; iter != found->second.end() && i < max_sentences;
       ++i, ++iter) {
    const auto& candidate = *iter;
    double cur_weight = candidate.weight;
    if (i > 0) {
      // idea: if the current sentence is, on average, not too rare when
      // compared to last sentence, we should consider it too
      if (fabs(cur_weight - last_weight) / fabs(last_weight) >
          cutoff_threshold) {
        break;
      }
      // but don't deviate too far from the first weight by accelerating
      // the cutoff threshold. cutoff_threshold becomes
      // ~0.36*cutoff_threshold after N candidates are added.
      cutoff_threshold *= acceleration;
    }
    last_weight = cur_weight;
    auto sentence = New<Sentence>(language_);
    for (const auto* c : candidate.components()) {
      if (!c->entry)
        continue;
      sentence->Extend(*c->entry, c->end_pos, c->weight);
    }
    results.emplace_back(sentence);
  }
  return results;
}

}  // namespace rime
