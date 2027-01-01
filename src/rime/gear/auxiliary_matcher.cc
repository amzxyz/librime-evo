//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/auxiliary_matcher.h>
#include <rime/dict/auxiliary_key_index.h>
#include <rime/dict/dictionary.h>
#include <utf8.h>

namespace rime {

namespace {

bool MatchPrefix(const vector<string>& codes, std::string_view input) {
  for (const auto& code : codes) {
    if (code.compare(0, input.size(), input) == 0)
      return true;
  }
  return false;
}

}  // namespace

AuxiliaryMatcher::AuxiliaryMatcher(Dictionary* primary, AuxiliaryDb* database)
    : primary_(primary), database_(database) {}

AuxiliaryMatcher::AuxiliaryMatcher(Dictionary* primary, an<AuxiliaryDb> db)
    : primary_(primary), source_(New<AuxiliaryBinding>()), database_(db.get()) {
  source_->db = std::move(db);
}

AuxiliaryMatcher::AuxiliaryMatcher(Dictionary* primary,
                                   an<AuxiliaryBinding> source)
    : primary_(primary),
      source_(std::move(source)),
      database_(source_ ? source_->db.get() : nullptr) {}

bool AuxiliaryMatcher::HasCode(std::string_view code) const {
  if (source_ && source_->index)
    return source_->index->HasCode(code);
  return database_ && database_->HasCode(code);
}

void AuxiliaryMatcher::Lookup(const string& input,
                              vector<AuxGraphMatch>* result) {
  if (!primary_ || !primary_->loaded() || input.empty())
    return;
  vector<Prism::Match> matches;
  primary_->prism()->CommonPrefixSearch(input, &matches);
  Lookup(input, matches, result);
}

void AuxiliaryMatcher::Lookup(
    std::string_view input,
    const vector<Prism::Match>& prefixes,
    vector<AuxGraphMatch>* result,
    const function<bool(const string&)>& accepts_character) {
  if (!primary_ || !primary_->loaded() || !database_ || !result)
    return;
  const auto* index = source_ ? source_->index.get() : nullptr;
  auto& prism = *primary_->prism();
  const auto* view = primary_->spelling_view();
  struct BaseSpelling {
    SyllableId id;
    SpellingType type;
    double credibility;
    const set<string>* characters;
    bool plain;
  };
  vector<BaseSpelling> bases;
  vector<SyllableId> readings;
  vector<StringId> suffixes;
  for (const auto& match : prefixes) {
    if (!match.length || match.length >= input.size() ||
        (view && !view->HasSpelling(match.value, kWeakSpelling)))
      continue;
    auto accessor =
        prism.QuerySpelling(match.value, primary_->fuzzy_mask(), view);
    if (accessor.exhausted())
      continue;
    const string suffix(input.substr(match.length));
    if (index)
      index->PrefixCodeIds(suffix, &suffixes);
    else
      database_->PrefixCodeIds(suffix, &suffixes);
    if (suffixes.empty())
      continue;
    bases.clear();
    readings.clear();
    for (; !accessor.exhausted(); accessor.Next()) {
      const auto base = accessor.properties();
      if (base.type >= kAbbreviation || base.is_correction)
        continue;
      const auto id = accessor.syllable_id();
      auto [it, inserted] = characters_by_syllable_.try_emplace(id);
      if (inserted)
        primary_->LookupCharacters(id, &it->second);
      // An ordinary spelling can cover a phrase-only reading (e.g. shi in
      // 收拾) even when the character itself is listed only under shi2.
      const bool plain = base.type == kNormalSpelling && !base.fuzzy_mask &&
                         base.credibility == 0.0;
      if (plain || !it->second.empty()) {
        bases.push_back({id, base.type, base.credibility, &it->second, plain});
        readings.push_back(id);
      }
    }
    if (bases.empty())
      continue;
    // Decode each AUX prefix once for all current readings. Only dictionary
    // membership is cached; the caller's charset and spelling rank can change.
    auto& cached = forward_cache_[readings.front() % forward_cache_.size()];
    if (cached.readings != readings || cached.prefixes != suffixes) {
      auto accepts = [&](const string& text) {
        return std::any_of(bases.begin(), bases.end(),
                           [&](const BaseSpelling& base) {
                             return base.characters->count(text);
                           });
      };
      if (index)
        index->LookupPrefixes(*database_, suffixes, &cached.matches, accepts);
      else
        database_->LookupPrefixes(suffixes, &cached.matches, accepts);
      cached.readings = readings;
      cached.prefixes = suffixes;
    }
    bool emitted_plain = false;
    for (const auto& base : bases) {
      if (base.plain) {
        if (emitted_plain)
          continue;
        emitted_plain = true;
      }
      auto accepts = [&](const string& text) {
        if (!base.plain)
          return base.characters->count(text) != 0;
        return std::any_of(bases.begin(), bases.end(), [&](const auto& b) {
          return b.plain && b.characters->count(text);
        });
      };
      for (const auto& suffix : cached.matches) {
        // Character membership and spelling metadata belong to the same edge.
        // Combining metadata across groups would promote abbreviated AUX hits.
        map<pair<SpellingType, double>, std::set<string>> groups;
        for (const auto& item : suffix.second) {
          if ((bases.size() > 1 && !accepts(item.text)) ||
              (accepts_character && !accepts_character(item.text)))
            continue;
          const auto type = (std::max)(base.type, item.type);
          groups[{type, base.credibility + item.credibility}].insert(item.text);
        }
        for (auto& group : groups) {
          // Share the set, not the syllable ID. The dictionary checks the
          // actual character at this position on each phrase path.
          auto allowed =
              std::make_shared<const std::set<string>>(std::move(group.second));
          for (const auto& target : bases) {
            if (&target == &base || (base.plain && target.plain))
              result->push_back({match.length + suffix.first, target.id,
                                 allowed, group.first.first,
                                 group.first.second});
          }
        }
      }
    }
  }
}

bool AuxiliaryMatcher::LookupAuxiliary(const string& text,
                                       vector<string>* result) {
  if (!result || text.empty())
    return false;
  *result = CodesForCharacter(text);
  return !result->empty();
}

const vector<string>& AuxiliaryMatcher::CodesForCharacter(const string& text) {
  auto found = auxiliary_cache_.find(text);
  if (found != auxiliary_cache_.end())
    return found->second;
  static const vector<string> empty;
  if (!database_)
    return empty;
  vector<AuxiliaryCode> codes;
  database_->ReverseLookup(text, &codes);
  auto& result = auxiliary_cache_[text];
  result.reserve(codes.size());
  for (auto& code : codes) {
    if (source_ && source_->index) {
      source_->index->Fold(&code.code);
      if (std::find(result.begin(), result.end(), code.code) != result.end())
        continue;
    }
    result.push_back(std::move(code.code));
  }
  return result;
}

bool AuxiliaryMatcher::MatchWord(const string& text, std::string_view code) {
  if (text.empty() || code.empty())
    return false;
  auto begin = text.begin();
  auto end = begin;
  utf8::next(end, text.end());
  if (end == text.end())
    return false;
  for (;;) {
    const auto& codes = CodesForCharacter(string(begin, end));
    if (std::find(codes.begin(), codes.end(), code) != codes.end())
      return true;
    begin = end;
    if (begin == text.end())
      return false;
    utf8::next(end, text.end());
  }
}

bool AuxiliaryMatcher::Match(const string& text, const string& input) {
  return Find(text, input) != string::npos;
}

size_t AuxiliaryMatcher::Find(const string& text, std::string_view input) {
  if (text.empty() || input.empty())
    return string::npos;
  size_t first = string::npos;
  size_t position = 0;
  size_t matched = 0;
  for (auto begin = text.begin(); begin != text.end();) {
    auto end = begin;
    utf8::next(end, text.end());
    const auto& codes = CodesForCharacter(string(begin, end));
    if (begin == text.begin() && end == text.end())
      return MatchPrefix(codes, input) ? 0 : string::npos;
    // Later characters can skip arbitrary code bytes, so consuming a longer
    // prefix here always leaves a suffix they can match at least as easily.
    size_t best = matched;
    for (const auto& code : codes) {
      size_t next = matched;
      for (char key : code) {
        if (key == input[next]) {
          if (first == string::npos)
            first = position;
          ++next;
          if (next == input.size())
            return first;
        }
      }
      best = std::max(best, next);
    }
    matched = best;
    ++position;
    begin = end;
  }
  return string::npos;
}

}  // namespace rime
