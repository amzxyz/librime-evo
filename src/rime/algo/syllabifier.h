//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-7-12 Zou xu <zouivex@gmail.com>
//

#ifndef RIME_SYLLABIFIER_H_
#define RIME_SYLLABIFIER_H_

#include <stdint.h>
#include <functional>
#include <set>
#include <boost/container/flat_map.hpp>
#include <boost/container/small_vector.hpp>
#include <rime_api.h>
#include <rime/common.h>
#include <rime/dict/prism.h>
#include "spelling.h"

namespace rime {

class Corrector;
class Prism;
class Projection;

namespace prism {
class SpellingView;
}  // namespace prism

using SyllableId = int32_t;

struct EdgeProperties : SpellingProperties {
  EdgeProperties(SpellingProperties sup) : SpellingProperties(sup) {};
  EdgeProperties() = default;
  // 切分歧義編碼段的起始位置
  set<size_t> ambiguous_source_positions;
  std::shared_ptr<const std::set<string>> auxiliary_chars;
  // The same spelling can have ordinary and conditional AUX interpretations.
  vector<EdgeProperties> alternatives;
};

// Build the edges in contiguous storage before taking pointers to them.
// Keep a lone reading inline. Shared keys reserve their whole batch at once.
using SpellingMap =
    boost::container::small_flat_map<SyllableId, EdgeProperties, 1>;
using VertexMap = boost::container::flat_map<size_t, SpellingType>;
using EndVertexMap = boost::container::flat_map<size_t, SpellingMap>;
using EdgeMap = boost::container::flat_map<size_t, EndVertexMap>;

using SpellingPropertiesList =
    boost::container::small_vector<const EdgeProperties*, 2>;
using SpellingIndex =
    boost::container::flat_map<SyllableId, SpellingPropertiesList>;
using SpellingIndices = boost::container::flat_map<size_t, SpellingIndex>;

struct AuxGraphMatch {
  size_t length = 0;
  SyllableId syllable_id = -1;
  std::shared_ptr<const std::set<string>> allowed_chars;
  SpellingType type = kNormalSpelling;
  double credibility = 0.0;
};

// Only AUX edges allocate a path node; ordinary dictionary queries share null.
struct AuxiliaryPath {
  std::shared_ptr<const AuxiliaryPath> previous;
  size_t character_index = 0;
  std::shared_ptr<const std::set<string>> allowed_chars;

  bool Matches(const string& text) const;
};

using AuxMatchProvider = std::function<void(std::string_view,
                                            const vector<Prism::Match>&,
                                            vector<AuxGraphMatch>*)>;
using WordBoundaryProvider = std::function<void(size_t, vector<size_t>*)>;

struct SyllableGraph {
  // Transpose() stores pointers into edges. Never copy them into another owner.
  SyllableGraph() = default;
  SyllableGraph(const SyllableGraph&) = delete;
  SyllableGraph& operator=(const SyllableGraph&) = delete;
  SyllableGraph(SyllableGraph&&) = default;
  SyllableGraph& operator=(SyllableGraph&&) = default;

  bool has_auxiliary = false;
  size_t input_length = 0;
  size_t interpreted_length = 0;
  VertexMap vertices;
  EdgeMap edges;
  SpellingIndices indices;
};

class Syllabifier {
 public:
  Syllabifier() = default;
  explicit Syllabifier(const string& delimiters,
                       bool enable_completion = false,
                       bool strict_spelling = false,
                       Projection* canonicalizer = nullptr)
      : delimiters_(delimiters),
        enable_completion_(enable_completion),
        strict_spelling_(strict_spelling),
        canonicalizer_(canonicalizer) {}

  RIME_DLL int BuildSyllableGraph(const string& input,
                                  Prism& prism,
                                  SyllableGraph* graph);
  RIME_DLL int BuildSyllableGraph(const string& input,
                                  Prism& prism,
                                  SyllableGraph* graph,
                                  const prism::SpellingView* view);
  int BuildSyllableGraph(const string& input,
                         Prism& prism,
                         SyllableGraph* graph,
                         const prism::SpellingView* view,
                         bool keep_sequence_paths,
                         SpellingType minimum_path_type = kWeakSpelling);
  RIME_DLL int BuildSyllableGraph(const string& input,
                                  Prism& prism,
                                  SyllableGraph* graph,
                                  const prism::SpellingView* view,
                                  bool keep_sequence_paths,
                                  SpellingType minimum_path_type,
                                  const WordBoundaryProvider& word_boundaries);
  void MatchSpellingPrefixes(std::string_view input,
                             Prism& prism,
                             vector<Prism::Match>* matches) const;
  RIME_DLL void EnableCorrection(Corrector* corrector);
  void EnableNeighborRecovery() { recover_neighbors_ = true; }
  void SetFuzzyMask(uint32_t mask) { fuzzy_mask_ = mask; }
  void SetAuxiliaryLookup(AuxMatchProvider lookup) {
    auxiliary_lookup_ = std::move(lookup);
  }

 protected:
  bool AddCompletions(const string& input,
                      size_t start,
                      Prism& prism,
                      const prism::SpellingView* view,
                      SyllableGraph* graph) const;
  void CheckOverlappedSpellings(SyllableGraph* graph, size_t start, size_t end);
  void Transpose(SyllableGraph* graph);
  void MatchNeighborSpellings(std::string_view input,
                              Prism& prism,
                              vector<Prism::Match>* matches) const;

  string delimiters_;
  bool enable_completion_ = false;
  bool strict_spelling_ = false;
  uint32_t fuzzy_mask_ = 0;
  Projection* canonicalizer_ = nullptr;
  Corrector* corrector_ = nullptr;
  bool recover_neighbors_ = false;
  AuxMatchProvider auxiliary_lookup_;
};

}  // namespace rime

#endif  // RIME_SYLLABIFIER_H_
