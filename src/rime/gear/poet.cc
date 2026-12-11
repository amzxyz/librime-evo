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

template <class Strategy>
an<Sentence> Poet::MakeSentenceWithStrategy(const WordGraph& graph,
                                            size_t total_length,
                                            const string& preceding_text) {
  const string empty_context;
  Grammar* boundary_grammar =
      preceding_text.empty() ? nullptr : contextual_grammar_.get();
  const string& initial_context =
      boundary_grammar ? preceding_text : empty_context;
  map<int, typename Strategy::State> states;
  Strategy::Initiate(states[0]);
  for (const auto& sv : graph) {
    size_t start_pos = sv.first;
    if (states.find(start_pos) == states.end())
      continue;
    DLOG(INFO) << "start pos: " << start_pos;
    const auto& source_state = states[start_pos];
    const auto update = [this, &states, &sv, start_pos, total_length,
                         &initial_context,
                         boundary_grammar](const Line& candidate) {
      const bool starts_sentence = candidate.empty();
      const string& context =
          starts_sentence ? initial_context : candidate.context();
      Grammar* scorer = starts_sentence && boundary_grammar ? boundary_grammar
                                                            : grammar_.get();
      for (const auto& ev : sv.second) {
        size_t end_pos = ev.first;
        if (start_pos == 0 && end_pos == total_length)
          continue;  // exclude single word from the result
        DLOG(INFO) << "end pos: " << end_pos;
        bool is_rear = end_pos == total_length;
        auto& target_state = states[end_pos];
        // extend candidates with dict entries on a valid edge.
        const DictEntryList& entries = ev.second;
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

namespace {

using SentenceBeam = std::list<Line>;

bool CanRetain(const SentenceBeam& lines, double weight, size_t limit) {
  return lines.size() < limit || weight > lines.back().weight;
}

void RetainLine(SentenceBeam& lines, const Line& candidate, size_t limit) {
  if (!CanRetain(lines, candidate.weight, limit))
    return;
  auto duplicate =
      std::find_if(lines.begin(), lines.end(), [&](const Line& line) {
        return line.text_hash == candidate.text_hash &&
               line.text() == candidate.text();
      });
  if (duplicate != lines.end()) {
    if (duplicate->weight >= candidate.weight)
      return;
    lines.erase(duplicate);
  }
  auto position = std::find_if(
      lines.begin(), lines.end(),
      [&](const Line& line) { return line.weight < candidate.weight; });
  lines.insert(position, candidate);
  if (lines.size() > limit)
    lines.pop_back();
}

vector<size_t> TextOffsets(const string& text) {
  vector<size_t> offsets{0};
  for (auto it = text.begin(); it != text.end();) {
    utf8::next(it, text.end());
    offsets.push_back(it - text.begin());
  }
  return offsets;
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
    const size_t left = offsets[start];
    const size_t middle = offsets[start + span / 2];
    const size_t right = offsets[start + span];
    if (model.LookupExactCollocation(text.substr(left, middle - left),
                                     text.substr(middle, right - middle)))
      return true;
  }
  return false;
}

}  // namespace

bool Poet::HasWiderCorrectionContext(const Phrase& original,
                                     const Sentence& corrected) const {
  const auto* model =
      dynamic_cast<const ExactCollocationGrammar*>(grammar_.get());
  if (!model || !model->HasExactCollocationModel())
    return false;

  const auto& raw = original.text();
  const auto& text = corrected.text();
  const auto raw_offsets = TextOffsets(raw);
  const auto offsets = TextOffsets(text);
  if (offsets.size() != raw_offsets.size())
    return false;
  const size_t length = offsets.size() - 1;
  auto unchanged = [&](size_t i) {
    return raw.compare(raw_offsets[i], raw_offsets[i + 1] - raw_offsets[i],
                       text, offsets[i], offsets[i + 1] - offsets[i]) == 0;
  };
  size_t first_change = 0;
  while (first_change < length && unchanged(first_change))
    ++first_change;
  size_t end_change = length;
  while (end_change > first_change && unchanged(end_change - 1))
    --end_change;
  const size_t changed_length = end_change - first_change;
  const size_t max_span =
      std::min(length, static_cast<size_t>(std::max(0, collocation_span_)));
  if (!changed_length || changed_length >= max_span)
    return false;

  const double fallback = grammar_->Query({}, {}, false);
  for (size_t span = max_span; span > changed_length; --span) {
    // Compare exact windows at the same positions. Each covers all changes
    // and at least one unchanged character beside them.
    const size_t first_start = end_change > span ? end_change - span : 0;
    const size_t last_start = std::min(first_change, length - span);
    auto has_match = [&](const string& value, const vector<size_t>& positions) {
      for (size_t start = first_start; start <= last_start; ++start) {
        const size_t left = positions[start];
        const size_t middle = positions[start + span / 2];
        const size_t right = positions[start + span];
        const auto score =
            model->LookupExactCollocation(value.substr(left, middle - left),
                                          value.substr(middle, right - middle));
        if (score && *score > fallback)
          return true;
      }
      return false;
    };
    if (has_match(text, offsets))
      return false;
    if (has_match(raw, raw_offsets))
      return true;
  }
  return false;
}

bool Poet::PrefersCorrectionInContext(const Phrase& corrected,
                                      const Phrase& original,
                                      const DictEntry& original_word,
                                      const string& preceding_text,
                                      double minimum_gain) const {
  const auto* model =
      dynamic_cast<const ExactCollocationGrammar*>(grammar_.get());
  if (!model || !model->HasExactCollocationModel())
    return false;

  size_t begin = 0;
  string left = preceding_text;
  string right;
  if (const auto* sentence = dynamic_cast<const Sentence*>(&original)) {
    const auto& words = sentence->components();
    auto it = words.begin();
    for (; it != words.end() && &*it != &original_word; ++it)
      begin += it->text.size();
    if (it == words.end())
      return false;
    if (it != words.begin())
      left = std::prev(it)->text;
    if (std::next(it) != words.end())
      right = std::next(it)->text;
  }
  if (left.empty() && right.empty())
    return false;

  const auto& raw = original.text();
  const auto& text = corrected.text();
  const size_t end = begin + original_word.text.size();
  const size_t suffix_size = raw.size() - end;
  if (text.size() <= begin + suffix_size ||
      text.compare(0, begin, raw, 0, begin) != 0 ||
      text.compare(text.size() - suffix_size, suffix_size, raw, end,
                   suffix_size) != 0)
    return false;

  const string replacement =
      text.substr(begin, text.size() - suffix_size - begin);
  const double fallback = grammar_->Query({}, {}, false);
  auto score = [&](const string& word) {
    double best = fallback;
    auto consider = [&](const string& context, const string& next) {
      const auto match = model->LookupExactCollocation(context, next);
      if (match)
        best = std::max(best, *match);
    };
    if (!left.empty())
      consider(left, word);
    if (!right.empty())
      consider(word, right);
    if (!left.empty() && !right.empty())
      consider(left + word, right);
    return best;
  };
  const double corrected_score = score(replacement);
  return corrected_score > fallback + minimum_gain &&
         corrected_score > score(original_word.text) + minimum_gain;
}

Poet::CorrectionRank Poet::RankCorrection(const Phrase& corrected,
                                          const Phrase& original,
                                          double minimum_gain,
                                          bool original_is_weak_pair) const {
  if (!grammar_)
    return CorrectionRank::kUnsupported;

  const auto& text = corrected.text();
  const auto& raw = original.text();
  const auto offsets = TextOffsets(text);
  const auto raw_offsets = TextOffsets(raw);
  const size_t length = offsets.size() - 1;
  if (length < 2 || offsets.size() != raw_offsets.size())
    return CorrectionRank::kUnsupported;
  const double fallback = grammar_->Query({}, {}, false);
  const double minimum_score =
      fallback + (original_is_weak_pair && length == 2 ? 0.0 : minimum_gain);
  const size_t side = std::max(2, collocation_span_) - 1;
  auto query = [&](const string& value, const vector<size_t>& positions,
                   size_t split) {
    if (!split || split == length)
      return fallback;
    const size_t left = positions[split > side ? split - side : 0];
    const size_t middle = positions[split];
    const size_t right = positions[std::min(length, split + side)];
    return grammar_->Query(value.substr(left, middle - left),
                           value.substr(middle, right - middle), false);
  };

  bool changed = false;
  bool preferred = true;
  for (size_t i = 0; i < length; ++i) {
    if (text.compare(offsets[i], offsets[i + 1] - offsets[i], raw,
                     raw_offsets[i], raw_offsets[i + 1] - raw_offsets[i]) == 0)
      continue;
    // A match can back off to a suffix on the left or a prefix on the right.
    // Place the join beside the changed character so either match covers it.
    const double score =
        std::max(query(text, offsets, i), query(text, offsets, i + 1));
    if (score <= minimum_score)
      return CorrectionRank::kUnsupported;
    if (preferred) {
      const double baseline =
          std::max(query(raw, raw_offsets, i), query(raw, raw_offsets, i + 1));
      preferred = baseline <= fallback || score > baseline + minimum_gain;
    }
    changed = true;
  }
  if (!changed)
    return CorrectionRank::kUnsupported;
  return preferred ? CorrectionRank::kPreferred : CorrectionRank::kSupported;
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

deque<an<Sentence>> Poet::SearchSentences(const WordGraph& graph,
                                          size_t total_length,
                                          const string& preceding_text,
                                          size_t max_sentences,
                                          double cutoff_threshold,
                                          bool allow_model,
                                          bool supplement_only) {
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
  const size_t beam_width = max_sentences * 3;
  map<int, SentenceBeam> states;
  states[0].push_back(Line::kEmpty);
  SentenceBeam supported;

  for (const auto& sv : graph) {
    const size_t start_pos = sv.first;
    auto found = states.find(start_pos);
    if (found == states.end())
      continue;
    const auto& source_state = found->second;
    for (const auto& ev : sv.second) {
      const size_t end_pos = ev.first;
      if (end_pos <= start_pos || (start_pos == 0 && end_pos == total_length))
        continue;
      const auto& entries = ev.second;
      const bool is_rear = end_pos == total_length;
      const bool require_exact = supplement_only && is_rear;
      const bool check_model = model && is_rear;
      const bool reuse_scores = model && source_state.size() > 1;
      auto& target_state = states[end_pos];
      // Reuse link scores, not search paths, when histories share a context.
      map<string, vector<std::optional<double>>> scores;
      for (const auto& source_line : source_state) {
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
          const auto exact =
              require_exact ? model->LookupExactCollocation(prefix, entry->text)
                            : std::nullopt;
          if (require_exact && !exact)
            continue;
          if (reuse_scores && !steps)
            steps = &scores.try_emplace(context, entries.size()).first->second;
          std::optional<double> uncached_step;
          auto& step = steps ? (*steps)[i] : uncached_step;
          if (!step)
            step = Grammar::Evaluate(context, entry->text, entry->weight,
                                     is_rear, scorer);
          const double weight =
              source_line.weight +
              (exact ? std::max(*step, entry->weight + *exact) : *step);
          const bool retain =
              !require_exact && CanRetain(target_state, weight, beam_width);
          const bool check_exact =
              check_model && CanRetain(supported, weight, max_sentences);
          if (!retain && !check_exact)
            continue;
          size_t hash = source_line.text_hash;
          for (char c : entry->text)
            hash = hash * 31 + c;
          Line line{&source_line, entry.get(), end_pos, weight, hash};
          if (retain)
            RetainLine(target_state, line, beam_width);
          if (check_exact &&
              (exact || model->LookupExactCollocation(prefix, entry->text)))
            RetainLine(supported, line, max_sentences);
        }
      }
    }
  }

  SentenceBeam accepted;
  if (supplement_only) {
    accepted.swap(supported);
  } else {
    auto found = states.find(total_length);
    if (found == states.end() || found->second.empty())
      return {};
    const auto& ordinary = found->second;
    if (model) {
      // Preserve the highest-scoring ordinary sentence, but a close score
      // alone must not authorize another sentence when a model is available.
      accepted.push_back(ordinary.front());
      for (const auto& line : supported)
        RetainLine(accepted, line, max_sentences);
      const string primary = ordinary.front().text();
      const size_t span = std::max(2, collocation_span_);
      for (auto it = std::next(ordinary.begin()); it != ordinary.end(); ++it) {
        if (!CanRetain(accepted, it->weight, max_sentences))
          break;
        if (HasChangedWindow(primary, it->text(), *model, span))
          RetainLine(accepted, *it, max_sentences);
      }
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
  deque<an<Sentence>> results;
  for (const auto& line : accepted)
    results.push_back(line.ToSentence(language_));
  return results;
}

}  // namespace rime
