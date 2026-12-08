//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2012-01-17 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <boost/algorithm/string.hpp>
#include <memory>
#include <utf8.h>
#include <rime/algo/calculus.h>
#include <rime/common.h>

namespace rime {

const double kAbbreviationPenalty = -0.6931471805599453;  // log(0.5)
const double kWeakSpellingPenalty = -0.6931471805599453;  // log(0.5)
const double kCorrectionPenalty = -4.605170185988091;     // log(0.01)

namespace {
constexpr char kFallbackRule[] = "weak";
constexpr char kRetainedRule[] = "abbrev";
}  // namespace

Calculus::Calculus() {
  Register("xlit", &Transliteration::Parse);
  Register("xform", &Transformation::Parse);
  Register("erase", &Erasion::Parse);
  Register("derive", &Derivation::Parse);
  Register(kRetainedRule, &WeakDerivation::Parse);
  Register("fuzzy", &FuzzyDerivation::Parse);
  Register(kFallbackRule, &Abbreviation::Parse);
  Register("reorder", &Reorder::Parse);
  Register("aux", &Auxiliary::Parse);
}

void Calculus::Register(const string& token, Calculation::Factory* factory) {
  factories_[token] = factory;
}

Calculation* Calculus::Parse(const string& definition) {
  size_t sep = definition.find_first_not_of("zyxwvutsrqponmlkjihgfedcba");
  if (sep == string::npos)
    return nullptr;
  vector<string> args;
  boost::split(args, definition,
               boost::is_from_range(definition[sep], definition[sep]));
  if (args.empty())
    return nullptr;
  auto it = factories_.find(args[0]);
  if (it == factories_.end())
    return nullptr;
  the<Calculation> result((*it->second)(args));
  if (auto* fuzzy = dynamic_cast<FuzzyDerivation*>(result.get())) {
    auto found =
        std::find(fuzzy_groups_.begin(), fuzzy_groups_.end(), fuzzy->group());
    size_t index = found - fuzzy_groups_.begin();
    if (found == fuzzy_groups_.end()) {
      if (index >= kMaxFuzzyGroups)
        return nullptr;
      fuzzy_groups_.push_back(fuzzy->group());
    }
    fuzzy->set_mask(1u << index);
  }
  return result.release();
}

// Transliteration

Calculation* Transliteration::Parse(const vector<string>& args) {
  if (args.size() < 3)
    return nullptr;
  const string& left(args[1]);
  const string& right(args[2]);
  const char* pl = left.c_str();
  const char* pr = right.c_str();
  uint32_t cl;
  uint32_t cr;
  map<uint32_t, uint32_t> char_map;
  while ((cl = utf8::unchecked::next(pl)), (cr = utf8::unchecked::next(pr)),
         cl && cr) {
    char_map[cl] = cr;
  }
  if (cl == 0 && cr == 0) {
    the<Transliteration> x = std::make_unique<Transliteration>();
    x->char_map_.swap(char_map);
    x->shared_key_ = args.size() > 3 && args[3] == "shared_key";
    if (x->shared_key_ && args.size() > 4 &&
        (args.size() != 5 || !args[4].empty()))
      return nullptr;
    return x.release();
  }
  return nullptr;
}

bool Transliteration::Apply(Spelling* spelling) {
  if (!spelling || spelling->str.empty())
    return false;

  const char* const start = spelling->str.c_str();
  const char* const end = start + spelling->str.size();

  string result;
  bool modified = false;

  const char* p = start;
  while (p < end) {
    const char* here = p;
    uint32_t c = utf8::unchecked::next(p);

    auto it = char_map_.find(c);
    if (it != char_map_.end()) {
      if (!modified) {
        // allocate space and copy unmodified prefix up to this point
        modified = true;
        result.reserve(spelling->str.size());
        result.assign(start, here - start);
      }
      c = it->second;  // replace character
    }

    if (modified) {
      utf8::unchecked::append(c, std::back_inserter(result));
    }
  }

  if (modified) {
    spelling->str = std::move(result);
    spelling->properties.shared_key |= shared_key_;
  }

  return modified;
}

// Transformation

Calculation* Transformation::Parse(const vector<string>& args) {
  if (args.size() < 3)
    return nullptr;
  const string& left(args[1]);
  const string& right(args[2]);
  if (left.empty())
    return nullptr;
  the<Transformation> x = std::make_unique<Transformation>();
  x->pattern_.assign(left);
  x->replacement_.assign(right);
  return x.release();
}

bool Transformation::Apply(Spelling* spelling) {
  if (!spelling || spelling->str.empty())
    return false;
  string result = boost::regex_replace(spelling->str, pattern_, replacement_);
  if (result == spelling->str)
    return false;
  spelling->str.swap(result);
  return true;
}

// Erasion

Calculation* Erasion::Parse(const vector<string>& args) {
  if (args.size() < 2)
    return nullptr;
  const string& pattern(args[1]);
  if (pattern.empty())
    return nullptr;
  the<Erasion> x = std::make_unique<Erasion>();
  x->pattern_.assign(pattern);
  return x.release();
}

bool Erasion::Apply(Spelling* spelling) {
  if (!spelling || spelling->str.empty())
    return false;
  if (!boost::regex_match(spelling->str, pattern_))
    return false;
  spelling->str.clear();
  return true;
}

// Derivation

namespace {
enum class SharedKeyModifier { kNone, kDiscount, kFallback };

std::optional<SharedKeyModifier> ParseSharedKeyModifier(const string& tag) {
  if (tag == "shared_key")
    return SharedKeyModifier::kNone;
  const auto comma = tag.find(',');
  if (comma == string::npos)
    return std::nullopt;
  auto first = boost::trim_copy(tag.substr(0, comma));
  auto second = boost::trim_copy(tag.substr(comma + 1));
  if (second == "shared_key")
    first.swap(second);
  if (first == "shared_key") {
    if (second == kRetainedRule)
      return SharedKeyModifier::kDiscount;
    if (second == kFallbackRule)
      return SharedKeyModifier::kFallback;
  }
  return std::nullopt;
}

template <class Rule>
class SharedKeyDerivation : public Rule {
 public:
  explicit SharedKeyDerivation(bool discounted = false)
      : discounted_(discounted) {}

  bool Apply(Spelling* spelling) override {
    if (!Rule::Apply(spelling))
      return false;
    spelling->properties.shared_key = true;
    if (discounted_)
      spelling->properties.credibility += kWeakSpellingPenalty;
    return true;
  }

 private:
  bool discounted_;
};
}  // namespace

std::optional<bool> Derivation::ParseSharedKeyTag(const string& tag) {
  const auto modifier = ParseSharedKeyModifier(tag);
  if (!modifier)
    return std::nullopt;
  return *modifier != SharedKeyModifier::kNone;
}

Calculation* Derivation::Parse(const vector<string>& args) {
  if (args.size() < 3)
    return nullptr;

  const string& left(args[1]);
  const string& right(args[2]);
  if (left.empty())
    return nullptr;

  if (args.size() > 3) {
    const string& tag = args[3];
    // 糾錯
    if (tag == "correction") {
      the<Correction> x = std::make_unique<Correction>();
      x->pattern_.assign(left);
      x->replacement_.assign(right);
      return x.release();
    }
    if (tag == kFallbackRule)
      return Abbreviation::Parse(args);
    if (tag == kRetainedRule)
      return WeakDerivation::Parse(args);
    if (auto modifier = ParseSharedKeyModifier(tag)) {
      if (args.size() > 4 && (args.size() != 5 || !args[4].empty()))
        return nullptr;
      the<Derivation> x;
      if (*modifier == SharedKeyModifier::kFallback)
        x = make_unique<SharedKeyDerivation<Abbreviation>>();
      else
        x = make_unique<SharedKeyDerivation<Derivation>>(
            *modifier == SharedKeyModifier::kDiscount);
      x->pattern_.assign(left);
      x->replacement_.assign(right);
      return x.release();
    }
    // A trailing separator is legal; unknown tags are not ordinary derives.
    if (!tag.empty())
      return nullptr;
  }

  the<Derivation> x = std::make_unique<Derivation>();
  x->pattern_.assign(left);
  x->replacement_.assign(right);
  return x.release();
}

// Weak derivation

Calculation* WeakDerivation::Parse(const vector<string>& args) {
  if (args.size() < 3)
    return nullptr;
  const string& left(args[1]);
  const string& right(args[2]);
  if (left.empty())
    return nullptr;
  the<WeakDerivation> x = std::make_unique<WeakDerivation>();
  x->pattern_.assign(left);
  x->replacement_.assign(right);
  return x.release();
}

bool WeakDerivation::Apply(Spelling* spelling) {
  bool result = Transformation::Apply(spelling);
  if (result) {
    spelling->properties.type = kWeakSpelling;
    spelling->properties.credibility += kWeakSpellingPenalty;
  }
  return result;
}

// Conditional fuzzy derivation

Calculation* FuzzyDerivation::Parse(const vector<string>& args) {
  if (args.size() < 4 || args[1].empty() || args[3].empty() ||
      (args.size() > 4 && (args.size() != 5 || !args[4].empty())) ||
      args[3].front() == '_' || args[3].find('/') != string::npos)
    return nullptr;
  the<FuzzyDerivation> rule = std::make_unique<FuzzyDerivation>();
  rule->pattern_.assign(args[1]);
  rule->replacement_.assign(args[2]);
  rule->group_ = args[3];
  return rule.release();
}

bool FuzzyDerivation::Apply(Spelling* spelling) {
  if (!mask_ || !Transformation::Apply(spelling))
    return false;
  spelling->properties.fuzzy_mask |= mask_;
  return true;
}

// Abbreviation

Calculation* Abbreviation::Parse(const vector<string>& args) {
  if (args.size() < 3)
    return nullptr;
  const string& left(args[1]);
  const string& right(args[2]);
  if (left.empty())
    return nullptr;
  the<Abbreviation> x = std::make_unique<Abbreviation>();
  x->pattern_.assign(left);
  x->replacement_.assign(right);
  return x.release();
}

bool Abbreviation::Apply(Spelling* spelling) {
  bool result = Transformation::Apply(spelling);
  if (result) {
    spelling->properties.type = kAbbreviation;
    spelling->properties.credibility += kAbbreviationPenalty;
  }
  return result;
}

// Correction

bool Correction::Apply(Spelling* spelling) {
  bool result = Transformation::Apply(spelling);
  if (result) {
    spelling->properties.is_correction = true;
    spelling->properties.credibility += kCorrectionPenalty;
  }
  return result;
}

// Reorder

Calculation* Reorder::Parse(const vector<string>& args) {
  if (args.size() < 2)
    return nullptr;
  const string& order = args[1];
  if (order.empty())
    return nullptr;
  bool dedup = args.size() > 2 && args[2] == "dedup";
  the<Reorder> x = std::make_unique<Reorder>();
  utf8::unchecked::utf8to32(order.begin(), order.end(),
                            std::back_inserter(x->order_));
  x->dedup_ = dedup;
  return x.release();
}

bool Reorder::Apply(Spelling* spelling) {
  if (!spelling || spelling->str.empty())
    return false;

  const char* const start = spelling->str.c_str();
  const char* const end = start + spelling->str.length();

  string result;
  bool modified = false;

  vector<int> key_count(order_.size(), 0);
  const char* group_start = nullptr;
  size_t last_key_index = 0;
  bool needs_reorder = false;

  // flush the reordered characters from the key group
  auto flush_group = [&](auto& output) {
    for (size_t k = 0; k < order_.size(); ++k) {
      if (key_count[k]) {
        const uint32_t key = order_.at(k);
        const size_t n = dedup_ ? 1 : key_count[k];
        for (size_t i = 0; i < n; ++i) {
          utf8::unchecked::append(key, output);
        }
      }
    }
  };

  // clear the key count of the current group
  auto clear_group = [&]() {
    std::fill(key_count.begin(), key_count.end(), 0);
    group_start = nullptr;
  };

  auto settle_group = [&](const char* group_end) {
    if (!group_start)
      return;

    if (needs_reorder) {
      if (!modified) {
        modified = true;
        // allocate space and copy unmodified prefix before the group
        result.reserve(spelling->str.size());
        result.assign(start, group_start - start);
      }
      auto output = std::back_inserter(result);
      flush_group(output);
    } else if (modified) {
      // copy the unmodified group to the result
      result.append(group_start, group_end - group_start);
    }
    clear_group();
  };

  const char* p = start;
  while (p < end) {
    const char* const here = p;
    uint32_t c = utf8::unchecked::next(p);

    size_t key_index = order_.find(c);
    if (key_index != std::u32string::npos) {
      // belongs to the key group to be reordered
      if (!group_start) {
        group_start = here;
        needs_reorder = false;
      } else if (key_index < last_key_index) {
        // the key is not in monotonically increasing order
        needs_reorder = true;
      }
      last_key_index = key_index;

      ++key_count[key_index];
      if (dedup_ && key_count[key_index] > 1) {
        needs_reorder = true;
      }
      continue;
    }

    // found a delimiting character; settle the previous key group
    settle_group(here);

    // append the current delimiting character
    if (modified) {
      auto output = std::back_inserter(result);
      utf8::unchecked::append(c, output);
    }
  }  // end of string traversal

  // settle the key group at the end of string
  settle_group(end);

  if (modified) {
    spelling->str = std::move(result);
  }

  return modified;
}

}  // namespace rime

namespace rime {

Calculation* Auxiliary::Parse(const vector<string>& args) {
  if (args.size() < 3 || args[1].empty())
    return nullptr;
  the<Auxiliary> x = std::make_unique<Auxiliary>();
  x->pattern_.assign(args[1]);
  x->replacement_.assign(args[2]);
  if (args.size() > 3 && !args[3].empty()) {
    vector<string> flags;
    boost::split(flags, args[3], boost::is_any_of(","));
    for (auto& flag : flags) {
      boost::trim(flag);
      if (flag == "abbrev")
        x->abbreviation_ = true;
      else if (flag == "display")
        x->display_ = true;
      else
        return nullptr;
    }
  }
  return x.release();
}

bool Auxiliary::Apply(Spelling* spelling) {
  if (!spelling || spelling->str.empty() ||
      !boost::regex_search(spelling->str, pattern_))
    return false;
  // An AUX rule may intentionally retain the complete suffix (for example
  // `cd`), while still declaring it an AUX spelling. Transformation::Apply
  // reports an unchanged replacement as false, which would lose that
  // declaration, so apply the replacement directly after confirming a match.
  spelling->str = boost::regex_replace(spelling->str, pattern_, replacement_);
  spelling->properties.auxiliary = true;
  spelling->properties.auxiliary_display = display_;
  if (abbreviation_) {
    spelling->properties.type = kAbbreviation;
    spelling->properties.credibility += kAbbreviationPenalty;
  }
  return true;
}

}  // namespace rime
