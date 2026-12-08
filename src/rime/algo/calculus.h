//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2012-01-17 GONG Chen <chen.sst@gmail.com>
//

#ifndef RIME_CALCULUS_H_
#define RIME_CALCULUS_H_

#include <stdint.h>
#include <optional>
#include <boost/regex.hpp>
#include <rime_api.h>
#include <rime/common.h>
#include "spelling.h"

namespace rime {

class Calculation {
 public:
  using Factory = Calculation*(const vector<string>& args);

  Calculation() = default;
  virtual ~Calculation() = default;
  virtual bool Apply(Spelling* spelling) = 0;
  virtual bool addition() { return true; }
  virtual bool deletion() { return true; }
};

class Calculus {
 public:
  RIME_DLL Calculus();
  void Register(const string& token, Calculation::Factory* factory);
  RIME_DLL Calculation* Parse(const string& definition);
  const vector<string>& fuzzy_groups() const { return fuzzy_groups_; }

 private:
  map<string, Calculation::Factory*> factories_;
  vector<string> fuzzy_groups_;
};

// xlit/zyx/abc/
class Transliteration : public Calculation {
 public:
  static Factory Parse;
  bool Apply(Spelling* spelling) override;

 protected:
  map<uint32_t, uint32_t> char_map_;
  bool shared_key_ = false;
};

// xform/x/y/
class Transformation : public Calculation {
 public:
  static Factory Parse;
  bool Apply(Spelling* spelling) override;

 protected:
  boost::regex pattern_;
  string replacement_;
};

// erase/x/
class Erasion : public Calculation {
 public:
  static Factory Parse;
  bool Apply(Spelling* spelling) override;
  bool addition() override { return false; }

 protected:
  boost::regex pattern_;
};

// derive/x/X/
class Derivation : public Transformation {
 public:
  static Factory Parse;
  // Returns the discount flag for a shared-key tag.
  static std::optional<bool> ParseSharedKeyTag(const string& tag);
  bool deletion() override { return false; }
};

// abbrev/zyx/zx/ keeps a discounted spelling alongside normal paths.
class WeakDerivation : public Derivation {
 public:
  static Factory Parse;
  bool Apply(Spelling* spelling) override;
};

// fuzzy/pattern/replacement/group: conditional full-quality derivation.
class FuzzyDerivation : public Derivation {
 public:
  static Factory Parse;
  bool Apply(Spelling* spelling) override;
  const string& group() const { return group_; }
  void set_mask(uint32_t mask) { mask_ = mask; }

 private:
  string group_;
  uint32_t mask_ = 0;
};

// weak/zyx/z/ admits a fallback spelling when better paths cannot cover the
// input.
class Abbreviation : public Derivation {
 public:
  static Factory Parse;
  bool Apply(Spelling* spelling) override;
};

// derive/zyx/zxy/correction
class Correction : public Derivation {
 public:
  bool Apply(Spelling* spelling) override;
};

// reorder/zyx/dedup  ("xzxy" -> "zyx")
class Reorder : public Calculation {
 public:
  static Factory Parse;
  bool Apply(Spelling* spelling) override;

 protected:
  std::u32string order_;
  bool dedup_;
};

// aux/pattern/replacement/[abbrev,display]: derive an AUX spelling.
// Display marks the result for reverse lookup without altering its rank.
class Auxiliary : public Derivation {
 public:
  static Factory Parse;
  bool Apply(Spelling* spelling) override;

 private:
  bool abbreviation_ = false;
  bool display_ = false;
};

}  // namespace rime

#endif  // RIME_CALCULUS_H_
