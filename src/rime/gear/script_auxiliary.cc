//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/script_auxiliary.h>
#include <algorithm>
#include <string_view>
#include <utf8.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/dict/auxiliary_key_index.h>
#include <rime/schema.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/auxiliary_matcher.h>
#include <rime/gear/reverse_lookup_translator.h>
#include <rime/gear/script_translation.h>
#include <rime/gear/script_translator.h>

namespace rime {

bool DirectWordAuxiliary::Matches(const DictEntry& entry) const {
  return entry.IsExactMatch() && entry.remaining_code_length == 0 &&
         matcher->MatchWord(entry.text, code);
}

namespace {

constexpr auto kToneKeys = "0123456789";

bool IsAuxiliaryLetter(char key) {
  return (key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z');
}

bool IsToneKey(char key) {
  return key >= '0' && key <= '9';
}

struct SyllableConstraint {
  size_t end;
  string shape;
  char tone;
};

// Index by consumed suffix keys. Both "r | n" and "rn" may be legal.
using SyllableConstraints = vector<vector<SyllableConstraint>>;

SyllableConstraints ParseAuxiliarySuffix(string code) {
  if (std::any_of(code.begin(), code.end(), [](char key) {
        return !IsAuxiliaryLetter(key) && !IsToneKey(key);
      }))
    return {};
  // A single short AUX accepts its tone before, between or after its keys.
  const auto tone_pos = code.find_first_of(kToneKeys);
  if (code.size() <= 3 && tone_pos != string::npos &&
      code.find_first_of(kToneKeys, tone_pos + 1) == string::npos) {
    const char tone = code[tone_pos];
    code.erase(tone_pos, 1);
    code += tone;
  }

  SyllableConstraints constraints(code.size() + 1);
  for (size_t start = 0; start < code.size(); ++start) {
    auto& edges = constraints[start];
    if (IsToneKey(code[start])) {
      edges.push_back({start + 1, {}, code[start]});
      continue;
    }
    for (size_t i = start;
         i < code.size() && i - start < 2 && IsAuxiliaryLetter(code[i]); ++i) {
      size_t end = i + 1;
      const char tone =
          end < code.size() && IsToneKey(code[end]) ? code[end] : 0;
      edges.push_back(
          {end + (tone != 0), code.substr(start, end - start), tone});
    }
  }
  return constraints;
}

// Derive the allowed dictionary readings from the current spelling view.
// No syllable names, tone numbering or pronunciation data come from AUX.
using ToneReadings = map<char, set<SyllableId>>;

ToneReadings ResolveTones(const string& code,
                          Dictionary& dictionary,
                          const ScriptTranslator& translator,
                          const ScriptSyllabifier& syllabifier) {
  ToneReadings result;
  for (char key : code) {
    if (IsToneKey(key))
      result.try_emplace(key);
  }
  for (const auto& [begin, ends] : syllabifier.syllable_graph().edges) {
    for (const auto& [end, spellings] : ends) {
      auto raw = syllabifier.input().substr(begin, end - begin);
      raw.resize(raw.find_last_not_of(translator.delimiters()) + 1);
      if (raw.empty())
        continue;
      for (auto& [key, ids] : result) {
        string toned = raw.back() == key ? raw : raw + key;
        if (auto* projection = translator.canonicalizer())
          projection->Apply(&toned);
        int id;
        if (!dictionary.prism()->GetValue(toned, &id))
          continue;
        for (auto it = dictionary.prism()->QuerySpelling(
                 id, dictionary.fuzzy_mask(), dictionary.spelling_view());
             !it.exhausted(); it.Next()) {
          auto spelling = spellings.find(it.syllable_id());
          if (spelling != spellings.end() &&
              spelling->second.type < kCompletion &&
              !spelling->second.is_correction &&
              it.properties().type < kCompletion &&
              !it.properties().is_correction)
            ids.insert(it.syllable_id());
        }
      }
    }
  }
  return result;
}

// If every tone can be attached to a complete syllable, keep that
// alignment. A longer split must not skip an unmarked syllable (qi|e vs
// qie). A partial query can still match any subsequence of the sentence.
vector<size_t> AlignTones(const SyllableGraph& graph,
                          const string& keys,
                          const ToneReadings& tones) {
  vector<size_t> progress(graph.interpreted_length + 1, string::npos);
  progress[0] = 0;
  for (const auto& [begin, ends] : graph.edges) {
    if (begin >= progress.size() || progress[begin] >= keys.size())
      continue;
    const size_t from = progress[begin];
    const auto& allowed = tones.at(keys[from]);
    for (const auto& [end, readings] : ends) {
      if (end >= progress.size() || progress[end] <= from + 1)
        continue;
      for (const auto& [id, props] : readings) {
        if (!props.is_correction && props.type < kCompletion &&
            allowed.count(id)) {
          progress[end] = from + 1;
          break;
        }
      }
    }
  }
  return progress.back() == keys.size() ? std::move(progress)
                                        : vector<size_t>{};
}

struct TonedQuery {
  SyllableConstraints constraints;
  ToneReadings tones;
  an<AuxiliaryMatcher> matcher;

  size_t Find(size_t from,
              size_t to,
              const string& text,
              const Code& reading) const {
    if (constraints.empty() || to - from > reading.size() * 3)
      return string::npos;
    // For each consumed prefix keep its first matching character. Walk
    // backwards so that a character cannot satisfy two successive parts.
    vector<size_t> first;  // Single-step matches need no scratch storage.
    auto p = text.begin();
    for (size_t pos = 0; pos < reading.size() && p != text.end(); ++pos) {
      auto begin = p;
      utf8::next(p, text.end());
      for (size_t i = first.empty() ? from + 1 : to; i-- > from;) {
        if (i != from && first[i - from] == string::npos)
          continue;
        for (const auto& part : constraints[i]) {
          if (part.end > to ||
              (part.tone && !tones.at(part.tone).count(reading[pos])) ||
              (!part.shape.empty() &&
               (!matcher || !matcher->Match(string(begin, p), part.shape))))
            continue;
          auto index = i == from ? pos : first[i - from];
          if (part.end == to)
            return index;
          if (first.empty())
            first.resize(to - from, string::npos);
          auto& saved = first[part.end - from];
          saved = std::min(saved, index);
        }
      }
    }
    return string::npos;
  }
};

class AuxiliarySourceTranslation : public CacheTranslation {
 public:
  using CacheTranslation::CacheTranslation;

  int Compare(an<Translation> other, const CandidateList&) override {
    const auto ours = Peek();
    const auto theirs = other ? other->Peek() : nullptr;
    // Across sources, keep the longest input match first. A tie goes to the
    // earlier source, whatever the two dictionaries' frequency scales are.
    return ours && (!theirs || ours->end() >= theirs->end()) ? -1 : 1;
  }
};

// Keep the normal translation lazy. Only when a matching word-AUX branch
// exists do we distinguish a complete final syllable from a weak spelling.
// Defer weak full-span candidates only if the graph has a possible complete
// tail, so a high-weight abbreviation cannot hide a complete match.
class DirectWordAuxiliaryTranslation : public Translation {
 public:
  DirectWordAuxiliaryTranslation(
      an<Translation> ordinary,
      an<Translation> auxiliary,
      size_t end,
      bool can_have_complete_tail,
      function<bool(const Phrase&)> has_complete_tail)
      : ordinary_(std::move(ordinary)),
        auxiliary_(std::move(auxiliary)),
        end_(end),
        can_have_complete_tail_(can_have_complete_tail),
        has_complete_tail_(std::move(has_complete_tail)) {}

  bool Next() override {
    switch (Select()) {
      case kOrdinary:
        ordinary_->Next();
        break;
      case kAuxiliary:
        auxiliary_->Next();
        break;
      case kDeferred:
        deferred_.pop_front();
        break;
      case kUnselected:
        return false;
    }
    source_ = kUnselected;
    set_exhausted(ordinary_->exhausted() && auxiliary_->exhausted() &&
                  deferred_.empty());
    return !exhausted();
  }

  an<Candidate> Peek() override {
    switch (Select()) {
      case kOrdinary:
        return ordinary_->Peek();
      case kAuxiliary:
        return auxiliary_->Peek();
      case kDeferred:
        return deferred_.front();
      case kUnselected:
        return nullptr;
    }
    return nullptr;
  }

 private:
  enum Source { kUnselected, kOrdinary, kAuxiliary, kDeferred };

  Source Select() {
    if (source_ != kUnselected)
      return source_;
    if (!auxiliary_->exhausted()) {
      if (can_have_complete_tail_) {
        while (!ordinary_->exhausted()) {
          auto candidate = ordinary_->Peek();
          // ScriptTranslation emits full-span buckets before shorter ones.
          // Never scan the rest of the normal candidate stream.
          if (!candidate || candidate->end() != end_)
            break;
          const auto phrase =
              As<Phrase>(Candidate::GetGenuineCandidate(candidate));
          if (phrase && phrase->is_exact_match() &&
              phrase->entry().remaining_code_length == 0 &&
              (phrase->type() == "phrase" ||
               IsUserPhraseCandidateType(phrase->type())) &&
              has_complete_tail_(*phrase)) {
            return source_ = kOrdinary;
          }
          deferred_.push_back(std::move(candidate));
          ordinary_->Next();
        }
        can_have_complete_tail_ = false;
      }
      return source_ = kAuxiliary;
    }
    if (!deferred_.empty())
      return source_ = kDeferred;
    return source_ = ordinary_->exhausted() ? kUnselected : kOrdinary;
  }

  an<Translation> ordinary_;
  an<Translation> auxiliary_;
  size_t end_;
  bool can_have_complete_tail_;
  function<bool(const Phrase&)> has_complete_tail_;
  deque<an<Candidate>> deferred_;
  Source source_ = kUnselected;
};

}  // namespace

WordQuery AuxiliarySuffixLookup::Bind(
    Dictionary& dictionary,
    const ScriptTranslator& translator,
    const ScriptSyllabifier& syllabifier) const {
  if (reverse)
    return {1, [match = reverse](size_t, size_t, const string& text,
                                 const Code&) { return match(text); }};
  if (code.find_first_of(kToneKeys) == string::npos) {
    return {code.size(),
            [aux = matcher, keys = code](size_t from, size_t to,
                                         const string& text, const Code&) {
              return aux->Find(text,
                               std::string_view(keys).substr(from, to - from));
            },
            true};
  }
  auto query = New<TonedQuery>();
  query->tones = ResolveTones(code, dictionary, translator, syllabifier);
  const bool tones_only = code.find_first_not_of(kToneKeys) == string::npos;
  if (tones_only) {
    auto alignment =
        AlignTones(syllabifier.syllable_graph(), code, query->tones);
    if (!alignment.empty()) {
      return {code.size(),
              [query, keys = code](size_t from, size_t to, const string&,
                                   const Code& reading) -> size_t {
                if (reading.size() != to - from)
                  return string::npos;
                for (size_t i = from; i < to; ++i)
                  if (!query->tones.at(keys[i]).count(reading[i - from]))
                    return string::npos;
                return 0;
              },
              false, std::move(alignment)};
    }
  }
  query->matcher = matcher;
  query->constraints = ParseAuxiliarySuffix(code);
  return {
      code.size(),
      [query](size_t from, size_t to, const string& text, const Code& reading) {
        return query->Find(from, to, text, reading);
      },
      tones_only};
}

an<Translation> MergeAuxiliarySuffixTranslations(
    const vector<an<Translation>>& translations) {
  if (translations.empty())
    return nullptr;
  if (translations.size() == 1)
    return New<DistinctTranslation>(translations.front());
  static const CandidateList empty;
  auto merged = New<MergedTranslation>(empty);
  for (const auto& translation : translations)
    *merged += New<AuxiliarySourceTranslation>(translation);
  return New<DistinctTranslation>(merged);
}

void ScriptTranslator::LoadAuxiliarySuffixSources(Config* config) {
  const auto prefix = name_space_ + "/auxiliary_suffix/";
  vector<string> sources{"aux", "db"};
  config->GetResource(prefix + "aux", &suffix_auxiliary_type_);
  if (auto list = config->GetList(prefix + "data_source")) {
    sources.clear();
    for (size_t i = 0; i < list->size(); ++i) {
      auto value = list->GetValueAt(i);
      if (value && std::find(sources.begin(), sources.end(), value->str()) ==
                       sources.end())
        sources.push_back(value->str());
    }
  }
  // Multiple reverse namespaces form one source with common priority.
  if (std::find(sources.begin(), sources.end(), "db") != sources.end()) {
    if (auto list = config->GetList(prefix + "lookup")) {
      for (size_t i = 0; i < list->size(); ++i) {
        auto value = list->GetValueAt(i);
        if (value && !value->str().empty())
          suffix_reverse_lookups_.push_back(
              std::make_unique<ReverseLookupTranslator>(
                  Ticket(engine_, value->str())));
      }
    }
  }
  for (const auto& source : sources) {
    if (source == "aux" && !auxiliary_type_.empty()) {
      suffix_sources_.push_back(SuffixSource::kAux);
    } else if (source == "db" && !suffix_reverse_lookups_.empty()) {
      suffix_sources_.push_back(SuffixSource::kReverse);
    }
  }
}

vector<an<const AuxiliarySuffixLookup>> ScriptTranslator::LookupAuxiliarySuffix(
    const string& code) {
  vector<an<const AuxiliarySuffixLookup>> sources;
  const bool tone_only = code.find_first_not_of(kToneKeys) == string::npos;
  bool tried_aux = false;
  for (auto source : suffix_sources_) {
    if (source == SuffixSource::kAux) {
      tried_aux = true;
      if (!tone_only && !suffix_auxiliary_type_.empty()) {
        if (PrepareAuxiliary(suffix_auxiliary_type_)) {
          auto matcher = std::make_shared<AuxiliaryMatcher>(
              dict_.get(), auxiliary_sources_.at(suffix_auxiliary_type_));
          sources.push_back(New<AuxiliarySuffixLookup>(
              AuxiliarySuffixLookup{code, matcher, {}}));
        }
      } else if (tone_only || LoadAuxiliaryMatcher()) {
        sources.push_back(New<AuxiliarySuffixLookup>(
            AuxiliarySuffixLookup{code, auxiliary_matcher_, {}}));
      }
      continue;
    }
    auto characters = New<hash_set<uint32_t>>();
    auto words = New<hash_set<string>>();
    for (const auto& reverse : suffix_reverse_lookups_) {
      for (auto hits = reverse->LookupCode(code); !hits.exhausted();
           hits.Next()) {
        const auto entry = hits.Peek();
        if (!entry || entry->text.empty())
          continue;
        auto it = entry->text.begin();
        const auto ch = utf8::next(it, entry->text.end());
        if (it == entry->text.end())
          characters->insert(ch);
        else
          words->insert(entry->text);
      }
    }
    if (characters->empty() && words->empty())
      continue;
    auto lookup = New<AuxiliarySuffixLookup>();
    lookup->reverse = [characters, words](const string& text) -> size_t {
      if (words->count(text))
        return 0;
      size_t position = 0;
      for (auto it = text.begin(); it != text.end(); ++position) {
        if (characters->count(utf8::next(it, text.end())))
          return position;
      }
      return string::npos;
    };
    sources.push_back(std::move(lookup));
  }
  if (tone_only && !tried_aux)
    sources.push_back(
        New<AuxiliarySuffixLookup>(AuxiliarySuffixLookup{code, nullptr, {}}));
  return sources;
}

an<Translation> MergeDirectWordAuxiliary(
    const an<Translation>& ordinary,
    const an<Translation>& auxiliary,
    size_t end,
    bool can_have_complete_tail,
    function<bool(const Phrase&)> has_complete_tail) {
  return New<DirectWordAuxiliaryTranslation>(ordinary, auxiliary, end,
                                             can_have_complete_tail,
                                             std::move(has_complete_tail));
}

an<Translation> ScriptTranslator::QueryDirectWordAuxiliary(
    const string& input,
    size_t start,
    const DictTextFilter& charset) {
  auto words = New<UnionTranslation>();
  const std::string_view raw(input);
  for (size_t length = 1; length < raw.size(); ++length) {
    const size_t split = raw.size() - length;
    const auto code = raw.substr(split);
    if (!auxiliary_matcher_->HasCode(code))
      continue;
    auto auxiliary = New<DirectWordAuxiliary>(
        DirectWordAuxiliary{string(code), auxiliary_matcher_});
    auto branch = New<ScriptTranslation>(this, nullptr, nullptr, input, start,
                                         start + raw.size(), 0, 0.0, false,
                                         nullptr, charset, auxiliary);
    auto* user_dict = user_dict_ && user_dict_->loaded() &&
                              !IsUserDictDisabledFor(input.substr(0, split))
                          ? user_dict_.get()
                          : nullptr;
    if (branch->Evaluate(dict_.get(), user_dict))
      *words += branch;
  }
  return words->exhausted() ? nullptr : words;
}

bool ScriptTranslator::PrepareAuxiliary(const string& value) {
  if (auxiliary_sources_.count(value))
    return true;
  auto database = AuxiliaryBinding::Open(engine_->schema()->config(), value);
  if (!database)
    return false;
  auxiliary_sources_.emplace(value, std::move(database));
  return true;
}

bool ScriptTranslator::LoadAuxiliaryMatcher() {
  string selected = auxiliary_type_;
  if (!auxiliary_setting_.empty()) {
    const auto& values = engine_->context()->setting_values(auxiliary_setting_);
    selected = values.empty() ? string() : values.front();
  }
  if (selected != active_auxiliary_type_) {
    auxiliary_matcher_.reset();
    auxiliary_source_.reset();
    active_auxiliary_type_ = selected;
  }
  if (auxiliary_matcher_)
    return true;
  if (selected.empty() || !PrepareAuxiliary(selected))
    return false;
  auxiliary_source_ = auxiliary_sources_.at(selected);
  auxiliary_matcher_ =
      std::make_shared<AuxiliaryMatcher>(dict_.get(), auxiliary_source_);
  return true;
}

}  // namespace rime
