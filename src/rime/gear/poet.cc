//
// Copyright RIME Developers
// Distributed under the BSD License
//
// simplistic sentence-making
//
// 2011-10-06 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <tuple>
#include <utf8.h>
#include <rime/candidate.h>
#include <rime/config.h>
#include <rime/dict/vocabulary.h>
#include <rime/gear/exact_collocation.h>
#include <rime/gear/grammar.h>
#include <rime/gear/poet.h>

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
  size_t match_position = string::npos;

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
      compare_(compare) {
  if (config)
    config->GetInt("grammar/collocation_max_length", &collocation_span_);
}

Poet::~Poet() = default;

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
                               Poet::Compare /*compare*/,
                               UpdateLineCandidate update) {
    update(state);
  }

  static Line& BestLineToUpdate(State& state, const Line& /*new_line*/) {
    return state;
  }

  static Line BestLineInState(const State& final_state,
                              const Poet::Compare& /*compare*/) {
    return final_state;
  }
};

// Score states are independent of the suffix until their incoming words change.
// Keep the dictionary entries alive as long as a saved Line can point at them.
struct SentenceHistory {
  WordGraph graph;
  map<int, LineCandidates> states;
  int length = 0;
  string preceding;

  static bool SameWord(const an<DictEntry>& x, const an<DictEntry>& y) {
    auto key = [](const DictEntry& w) {
      return std::tie(w.text, w.code, w.weight, w.quality_len, w.comment,
                      w.preedit, w.custom_code, w.commit_count,
                      w.manual_position, w.manual_version, w.matching_code_size,
                      w.remaining_code_length, w.abbreviated_auxiliary);
    };
    return x == y || key(*x) == key(*y);
  }

  // Compare each row in destination order. Only the first changed edge
  // matters: all paths ending there or later will compete again.
  static int ReuseRow(WordGraph::mapped_type& saved,
                      WordGraph::mapped_type& incoming,
                      int first) {
    auto old = saved.begin();
    auto next = incoming.begin();
    while (old != saved.end() && next != incoming.end() && old->first < first &&
           old->first == next->first &&
           std::equal(old->second.begin(), old->second.end(),
                      next->second.begin(), next->second.end(), SameWord)) {
      // Preserve the entries referenced by the retained Lines.
      old->second.swap(next->second);
      ++old;
      ++next;
    }
    if (old != saved.end())
      first = (std::min)(first, old->first);
    if (next != incoming.end())
      first = (std::min)(first, next->first);
    return first;
  }

  int Refresh(WordGraph&& next, int end, const string& context) {
    // Appending makes the old final word an interior word. Its score and
    // the rule excluding a single word spanning the input can both change.
    int first = preceding == context ? (std::min)(length, end) : 0;
    auto old = graph.begin();
    auto incoming = next.begin();
    while ((old != graph.end() && old->first < first) ||
           (incoming != next.end() && incoming->first < first)) {
      if (incoming == next.end() ||
          (old != graph.end() && old->first < incoming->first)) {
        if (!old->second.empty())
          first = (std::min)(first, old->second.begin()->first);
        ++old;
      } else if (old == graph.end() || incoming->first < old->first) {
        if (!incoming->second.empty())
          first = (std::min)(first, incoming->second.begin()->first);
        ++incoming;
      } else {
        first = ReuseRow(old->second, incoming->second, first);
        ++old;
        ++incoming;
      }
    }
    states.erase(states.lower_bound(first), states.end());
    graph = std::move(next);
    length = end;
    preceding = context;
    return first;
  }
};

an<Sentence> Poet::ContinueSentence(WordGraph&& graph,
                                    size_t total_length,
                                    const string& preceding_text,
                                    an<SentenceHistory>& history) {
  if (!grammar_)
    return MakeSentence(graph, total_length, preceding_text);
  if (!history)
    history = New<SentenceHistory>();
  const int first =
      history->Refresh(std::move(graph), total_length, preceding_text);
  return MakeSentenceWithStrategy<BeamSearch>(
      history->graph, total_length, preceding_text, &history->states, first);
}

template <class Strategy>
an<Sentence> Poet::MakeSentenceWithStrategy(
    const WordGraph& graph,
    size_t total_length,
    const string& preceding_text,
    map<int, typename Strategy::State>* previous,
    int first_end) {
  const string empty_context;
  Grammar* boundary_grammar =
      preceding_text.empty() ? nullptr : contextual_grammar_.get();
  const string& initial_context =
      boundary_grammar ? preceding_text : empty_context;
  map<int, typename Strategy::State> fresh;
  auto& states = previous ? *previous : fresh;
  if (states.empty())
    Strategy::Initiate(states[0]);
  for (const auto& sv : graph) {
    size_t start_pos = sv.first;
    if (sv.second.empty() || sv.second.rbegin()->first < first_end)
      continue;
    const auto source = states.find(start_pos);
    if (source == states.end())
      continue;
    DLOG(INFO) << "start pos: " << start_pos;
    const auto& source_state = source->second;
    // An edge may begin in the retained prefix and end in the changed suffix.
    const auto begin =
        first_end ? sv.second.lower_bound(first_end) : sv.second.begin();
    const auto update = [&](const Line& candidate) {
      const bool starts_sentence = candidate.empty();
      const string& context =
          starts_sentence ? initial_context : candidate.context();
      Grammar* scorer = starts_sentence && boundary_grammar ? boundary_grammar
                                                            : grammar_.get();
      for (auto edge = begin; edge != sv.second.end(); ++edge) {
        size_t end_pos = edge->first;
        if (start_pos == 0 && end_pos == total_length)
          continue;  // exclude single word from the result
        DLOG(INFO) << "end pos: " << end_pos;
        bool is_rear = end_pos == total_length;
        auto& target_state = states[end_pos];
        // extend candidates with dict entries on a valid edge.
        const DictEntryList& entries = edge->second;
        for (const auto& entry : entries) {
          const double step = Grammar::Evaluate(context, entry->text,
                                                entry->weight, is_rear, scorer);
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
  auto found = states.find(total_length);
  if (found == states.end() || found->second.empty())
    return nullptr;
  const Line best = Strategy::BestLineInState(found->second, compare_);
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

double Poet::ScoreWord(const string& context,
                       const string& word,
                       double weight,
                       bool is_rear) const {
  return Grammar::Evaluate(context, word, weight, is_rear, grammar_.get());
}

namespace {

using SentenceBeam = std::list<Line>;

bool CanRetain(const SentenceBeam& lines, double weight, size_t limit) {
  return lines.size() < limit || weight > lines.back().weight;
}

Line RetainLine(SentenceBeam& lines,
                const Line& candidate,
                size_t limit,
                bool distinct_positions = false) {
  if (!CanRetain(lines, candidate.weight, limit))
    return candidate;
  Line discarded = Line::kEmpty;
  auto duplicate =
      std::find_if(lines.begin(), lines.end(), [&](const Line& line) {
        if (distinct_positions && candidate.match_position != string::npos &&
            line.match_position == candidate.match_position)
          return true;
        return line.text_hash == candidate.text_hash &&
               line.text() == candidate.text();
      });
  if (duplicate != lines.end()) {
    if (duplicate->weight >= candidate.weight)
      return candidate;
    discarded = *duplicate;
    lines.erase(duplicate);
  }
  auto position = std::find_if(
      lines.begin(), lines.end(),
      [&](const Line& line) { return line.weight < candidate.weight; });
  lines.insert(position, candidate);
  if (lines.size() > limit) {
    discarded = lines.back();
    lines.pop_back();
  }
  return discarded;
}

Line ExtendLine(const Line& source,
                const DictEntry& word,
                size_t end,
                double weight) {
  size_t hash = source.text_hash;
  for (char c : word.text)
    hash = hash * 31 + c;
  return Line{&source, &word, end, weight, hash};
}

vector<size_t> TextOffsets(const string& text) {
  vector<size_t> offsets{0};
  for (auto it = text.begin(); it != text.end();) {
    utf8::next(it, text.end());
    offsets.push_back(it - text.begin());
  }
  return offsets;
}

bool HasExactWindow(const ExactCollocationGrammar& model,
                    const string& text,
                    const vector<size_t>& offsets,
                    size_t first,
                    size_t length) {
  const size_t begin = offsets[first];
  const size_t split = offsets[first + length / 2];
  return model
      .LookupExactCollocation(
          text.substr(begin, split - begin),
          text.substr(split, offsets[first + length] - split))
      .has_value();
}

// A long sentence need not exist verbatim in the model. A complete model
// window must cover the entire changed span and its neighboring context.
// Short sentences are handled exclusively by the full-key matches.
bool HasChangedWindow(const string& primary,
                      const string& text,
                      const ExactCollocationGrammar& model,
                      size_t span) {
  const auto offsets = TextOffsets(text);
  const size_t length = offsets.size() - 1;
  if (span < 2 || length <= span)
    return false;

  size_t begin = 0;
  while (begin < length &&
         primary.compare(offsets[begin], offsets[begin + 1] - offsets[begin],
                         text, offsets[begin],
                         offsets[begin + 1] - offsets[begin]) == 0)
    ++begin;
  size_t end = length;
  size_t primary_end = primary.size();
  while (end > begin) {
    const size_t bytes = offsets[end] - offsets[end - 1];
    if (primary_end < offsets[begin] + bytes ||
        primary.compare(primary_end - bytes, bytes, text, offsets[end - 1],
                        bytes) != 0)
      break;
    --end;
    primary_end -= bytes;
  }
  if (begin == end || end - begin >= span)
    return false;

  // Include unchanged context on both sides whenever present, rather than
  // accepting a model key for just the substituted word.
  const size_t required_end = end + (end < length ? 1 : 0);
  const size_t first = required_end > span ? required_end - span : 0;
  const size_t last = std::min(length - span, begin ? begin - 1 : 0);
  for (size_t start = first; start <= last; ++start) {
    if (HasExactWindow(model, text, offsets, start, span))
      return true;
  }
  return false;
}

}  // namespace

bool Poet::HasExactSentence(const string& text) const {
  const auto* model =
      dynamic_cast<const ExactCollocationGrammar*>(grammar_.get());
  if (!model || !model->HasExactCollocationModel())
    return false;
  const auto offsets = TextOffsets(text);
  const auto length = offsets.size() - 1;
  return length >= 2 && HasExactWindow(*model, text, offsets, 0, length);
}

double Poet::CorrectionGain(const string& left,
                            const string& raw_word,
                            const string& corrected_word,
                            const string& right) const {
  if (!grammar_)
    return 0.0;
  const double fallback = grammar_->Query({}, {}, false);
  auto score = [&](const string& word) {
    double best = fallback;
    if (!left.empty())
      best = std::max(best, grammar_->Query(left, word, false));
    if (!right.empty()) {
      best = std::max(best, grammar_->Query(word, right, false));
      if (!left.empty())
        best = std::max(best, grammar_->Query(left + word, right, false));
    }
    // An internal split lets the model include the change even where its
    // backoff would omit it at a word boundary.
    const auto offsets = TextOffsets(word);
    for (size_t i = 1; i + 1 < offsets.size(); ++i) {
      const size_t split = offsets[i];
      best = std::max(best, grammar_->Query(left + word.substr(0, split),
                                            word.substr(split) + right, false));
    }
    return best;
  };
  return score(corrected_word) - score(raw_word);
}

bool Poet::PreferAttestedInput(const string& left,
                               const string& raw_word,
                               const string& corrected_word,
                               const string& right) const {
  const auto* model =
      dynamic_cast<const ExactCollocationGrammar*>(grammar_.get());
  if (!model || !model->HasExactCollocationModel() || collocation_span_ < 2)
    return false;
  const auto raw_length = utf8::distance(raw_word.begin(), raw_word.end());
  if (raw_length < 1 || raw_length > collocation_span_ ||
      raw_length !=
          utf8::distance(corrected_word.begin(), corrected_word.end()))
    return false;
  const size_t width = raw_length;
  const size_t span = collocation_span_;

  // Only context that fits in a model key can distinguish the readings.
  auto begin = left.end();
  size_t before = 0;
  while (before < span - width && begin != left.begin()) {
    utf8::prior(begin, left.begin());
    ++before;
  }
  auto end = right.begin();
  size_t after = 0;
  while (after < span - width && end != right.end()) {
    utf8::next(end, right.end());
    ++after;
  }
  const string prefix(begin, left.end()), suffix(right.begin(), end);
  const string raw = prefix + raw_word + suffix;
  const string corrected = prefix + corrected_word + suffix;
  const auto raw_offsets = TextOffsets(raw);
  const auto corrected_offsets = TextOffsets(corrected);
  // Compare equal-length windows covering the repair. A tie at the longest
  // attested length preserves the literal keys, independently of frequency.
  const size_t shortest = std::max<size_t>(2, width);
  const size_t total = before + width + after;
  for (size_t length = std::min(span, total); length >= shortest; --length) {
    bool correction_hit = false;
    const size_t first_start =
        before + width > length ? before + width - length : 0;
    const size_t last_start = std::min(before, total - length);
    for (size_t first = first_start; first <= last_start; ++first) {
      if (HasExactWindow(*model, raw, raw_offsets, first, length))
        return true;
      if (length > shortest && !correction_hit)
        correction_hit =
            HasExactWindow(*model, corrected, corrected_offsets, first, length);
    }
    if (correction_hit)
      return false;
  }
  return false;
}

deque<an<Sentence>> Poet::MakeModelSupplements(const WordGraph& graph,
                                               size_t total_length,
                                               const string& preceding_text) {
  // Keep spare candidates for deduplication against full dictionary words.
  return SearchSentences(graph, total_length, preceding_text,
                         BeamSearch::kMaxLineCandidates, 0.0, true, true);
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
  return SearchSentences(graph, total_length, preceding_text, max_sentences,
                         cutoff_threshold, allow_model, false);
}

deque<an<Sentence>> Poet::MakeFilteredSentences(const WordGraph& graph,
                                                size_t total_length,
                                                const string& preceding_text,
                                                size_t count,
                                                double cutoff_threshold,
                                                const WordQuery& query) {
  if (!count || !query.length)
    return {};
  return SearchSentences(graph, query.Vertex(total_length, query.length),
                         preceding_text, count, cutoff_threshold, false, false,
                         query);
}

deque<an<Sentence>> Poet::SearchSentences(const WordGraph& graph,
                                          size_t total_length,
                                          const string& preceding_text,
                                          size_t max_sentences,
                                          double cutoff_threshold,
                                          bool allow_model,
                                          bool supplement_only,
                                          const WordQuery& query) {
  const auto* model =
      allow_model ? dynamic_cast<ExactCollocationGrammar*>(grammar_.get())
                  : nullptr;
  if (model && !model->HasExactCollocationModel())
    model = nullptr;
  if (supplement_only && !model)
    return {};
  Grammar* boundary_grammar =
      preceding_text.empty() ? nullptr : contextual_grammar_.get();
  const string initial_context = boundary_grammar ? preceding_text : string();
  // Keep competing histories until the last word has been scored. Only
  // the final menu groups alternatives by the first matching character.
  const bool distinct_positions =
      query.length && query.alignment.empty() && max_sentences == 1;
  const size_t beam_width =
      distinct_positions ? BeamSearch::kMaxLineCandidates : max_sentences * 3;
  map<int, SentenceBeam> states;
  states[0].push_back(Line::kEmpty);
  SentenceBeam supported;
  // Give a bounded number of cut prefixes one more dictionary edge. Their
  // model-scored continuations can supply alternatives to the ordinary result.
  struct Alternatives {
    SentenceBeam pending;
    SentenceBeam scored;
  };
  enum class Path { kOrdinary, kPending, kScored };
  map<int, Alternatives> alternatives;
  const Alternatives empty;

  for (const auto& sv : graph) {
    const size_t start_pos = sv.first;
    auto found = states.find(start_pos);
    if (found == states.end())
      continue;
    const auto& source_state = found->second;
    auto alternate = alternatives.find(start_pos);
    const auto& extra =
        alternate == alternatives.end() ? empty : alternate->second;
    for (const auto& ev : sv.second) {
      const size_t end_pos = ev.first;
      if (end_pos <= start_pos || (start_pos == 0 && end_pos == total_length))
        continue;
      const auto& entries = ev.second;
      const bool is_rear = end_pos == total_length;
      const bool group_by_position = distinct_positions && is_rear;
      const size_t limit = group_by_position ? 2 : beam_width;
      const bool require_exact = supplement_only && is_rear;
      const bool check_model = model && is_rear;
      const bool reuse_scores =
          model &&
          source_state.size() + extra.pending.size() + extra.scored.size() > 1;
      auto& target_state = states[end_pos];
      // Reuse link scores, not search paths, when histories share a context.
      map<string, vector<std::optional<double>>> scores;
      const auto extend = [&](const Line& source_line, Path path) {
        const bool ordinary = path == Path::kOrdinary;
        const bool defer = ordinary && model && !is_rear;
        const bool starts_sentence = source_line.empty();
        const string context =
            starts_sentence ? initial_context : source_line.context();
        Grammar* scorer = starts_sentence && boundary_grammar ? boundary_grammar
                                                              : grammar_.get();
        vector<std::optional<double>>* steps = nullptr;
        const string prefix = check_model ? source_line.text() : string();
        for (size_t i = 0; i < entries.size(); ++i) {
          const auto& entry = entries[i];
          // An unsupported final word cannot be a supplement. Skip ordinary
          // scoring for it even when another history shares this context.
          auto exact = require_exact
                           ? model->LookupExactCollocation(prefix, entry->text)
                           : std::nullopt;
          if (require_exact && !exact)
            continue;
          if (path == Path::kPending && !exact) {
            const auto contextual =
                model->LookupExactCollocation(context, entry->text);
            if (contextual) {
              if (check_model && prefix == context)
                exact = contextual;
            } else {
              const auto& last_word = source_line.entry->text;
              if (context == last_word ||
                  !model->LookupExactCollocation(last_word, entry->text))
                continue;
            }
          }
          if (reuse_scores && !steps)
            steps = &scores.try_emplace(context, entries.size()).first->second;
          std::optional<double> uncached_step;
          auto& step = steps ? (*steps)[i] : uncached_step;
          if (!step)
            step = Grammar::Evaluate(context, entry->text, entry->weight,
                                     is_rear, scorer);
          const double weight =
              source_line.weight +
              (require_exact ? std::max(*step, entry->weight + *exact) : *step);
          const bool retain = ordinary && !require_exact &&
                              CanRetain(target_state, weight, limit);
          const bool check_exact =
              check_model && CanRetain(supported, weight, max_sentences);
          const bool retain_alternative =
              !ordinary && !require_exact &&
              CanRetain(alternatives[end_pos].scored, weight, max_sentences);
          if (!retain && !check_exact && !defer && !retain_alternative)
            continue;
          Line line =
              ExtendLine(source_line, *entry, query.Position(end_pos), weight);
          if (distinct_positions) {
            line.match_position = source_line.match_position;
            const size_t matched = end_pos % (query.length + 1);
            if (line.match_position == string::npos && matched) {
              // The same character may come from a phrase or a single word.
              // Group by its position in the text, independent of word cuts.
              line.match_position =
                  query.find(0, matched, entry->text, entry->code);
              for (auto part = &source_line; !part->empty();
                   part = part->predecessor)
                line.match_position += utf8::distance(part->entry->text.begin(),
                                                      part->entry->text.end());
            }
          }
          if (ordinary) {
            const Line discarded = retain ? RetainLine(target_state, line,
                                                       limit, group_by_position)
                                          : line;
            if (defer && !discarded.empty())
              RetainLine(alternatives[end_pos].pending, discarded,
                         max_sentences);
          } else if (retain_alternative) {
            RetainLine(alternatives[end_pos].scored, line, max_sentences);
          }
          if (check_exact &&
              (exact || model->LookupExactCollocation(prefix, entry->text)))
            RetainLine(supported, line, max_sentences);
        }
      };
      for (const auto& line : source_state)
        extend(line, Path::kOrdinary);
      for (const auto& line : extra.pending)
        extend(line, Path::kPending);
      for (const auto& line : extra.scored)
        extend(line, Path::kScored);
    }
  }

  deque<an<Sentence>> results;
  SentenceBeam accepted;
  if (supplement_only) {
    accepted.swap(supported);
  } else {
    auto found = states.find(total_length);
    if (found == states.end() || found->second.empty())
      return {};
    const auto& ordinary = found->second;
    if (distinct_positions) {
      accepted = ordinary;
    } else if (model) {
      results.push_back(ordinary.front().ToSentence(language_));
      const string& primary = results.front()->text();
      const size_t limit = max_sentences - 1;
      for (const auto& line : supported) {
        if (line.text() != primary)
          RetainLine(accepted, line, limit);
      }
      const size_t span = std::max(2, collocation_span_);
      const auto retain_local_matches = [&](const SentenceBeam& lines) {
        for (const auto& line : lines) {
          if (!CanRetain(accepted, line.weight, limit))
            break;
          if (HasChangedWindow(primary, line.text(), *model, span))
            RetainLine(accepted, line, limit);
        }
      };
      retain_local_matches(ordinary);
      if (auto alternate = alternatives.find(total_length);
          alternate != alternatives.end())
        retain_local_matches(alternate->second.scored);
    } else {
      // Without exact model support, retain the original relative cutoff.
      double last_weight = ordinary.front().weight;
      const double acceleration = 1.0 - 1.0 / (double)max_sentences;
      for (const auto& line : ordinary) {
        if (accepted.size() == max_sentences)
          break;
        if (!accepted.empty()) {
          if (fabs(line.weight - last_weight) / fabs(last_weight) >
              cutoff_threshold)
            break;
          cutoff_threshold *= acceleration;
        }
        accepted.push_back(line);
        last_weight = line.weight;
      }
    }
  }
  for (const auto& line : accepted)
    results.push_back(line.ToSentence(language_));
  return results;
}

}  // namespace rime
