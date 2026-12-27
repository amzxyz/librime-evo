//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2012-01-03 GONG Chen <chen.sst@gmail.com>
//
#include <boost/algorithm/string.hpp>
#include <memory>
#include <rime/candidate.h>
#include <rime/config/resource_config.h>
#include <rime/engine.h>
#include <rime/schema.h>
#include <rime/segmentation.h>
#include <rime/ticket.h>
#include <rime/translation.h>
#include <rime/algo/syllabifier.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/reverse_lookup_dictionary.h>
#include <rime/gear/reverse_lookup_translator.h>
#include <rime/gear/reverse_lookup_weight.h>
#include <rime/gear/translator_commons.h>
#include <rime/gear/table_translator.h>

// static const char* quote_left = "\xef\xbc\x88";
// static const char* quote_right = "\xef\xbc\x89";
// static const char* separator = "\xef\xbc\x8c";

namespace rime {

class ReverseLookupTranslation : public TableTranslation {
 public:
  ReverseLookupTranslation(ReverseLookupDictionary* dict,
                           const vector<of<Table>>& weight_tables,
                           TranslatorOptions* options,
                           const string& input,
                           size_t start,
                           size_t end,
                           const string& preedit,
                           DictEntryIterator&& iter,
                           bool quality)
      : TableTranslation(options,
                         nullptr,
                         input,
                         start,
                         end,
                         preedit,
                         std::move(iter)),
        dict_(dict),
        weight_tables_(weight_tables),
        options_(options),
        quality_(quality) {}
  an<Candidate> Peek() override;
  int Compare(an<Translation> other, const CandidateList& candidates) override;

 protected:
  ReverseLookupDictionary* dict_;
  const vector<of<Table>>& weight_tables_;
  TranslatorOptions* options_;
  bool quality_;
};

an<Candidate> ReverseLookupTranslation::Peek() {
  if (exhausted())
    return nullptr;
  const auto& entry(iter_.Peek());
  string tips;
  if (dict_) {
    if (dict_->ReverseLookup(entry->text, &tips)) {
      SortReverseLookupCodesByWeight(entry->text, &tips, weight_tables_);
    }
    if (options_) {
      options_->comment_formatter().Apply(&tips);
    }
    // if (!tips.empty()) {
    //   boost::algorithm::replace_all(tips, " ", separator);
    // }
  }
  an<Candidate> cand =
      New<SimpleCandidate>("reverse_lookup", start_, end_, entry->text,
                           !tips.empty() ? tips : entry->comment, preedit_);
  return cand;
}

int ReverseLookupTranslation::Compare(an<Translation> other,
                                      const CandidateList& /*candidates*/) {
  if (!other || other->exhausted())
    return -1;
  if (exhausted())
    return 1;
  auto theirs = other->Peek();
  if (!theirs)
    return -1;
  if (quality_ && theirs->type() == "completion")
    return -1;
  if (theirs->type() == "sentence")
    return -1;
  return 1;
}

ReverseLookupTranslator::ReverseLookupTranslator(const Ticket& ticket)
    : Translator(ticket), tag_("reverse_lookup") {
  if (ticket.name_space == "translator") {
    name_space_ = "reverse_lookup";
  }
  if (!ticket.schema)
    return;
  Config* config = ticket.schema->config();
  setting_reads_ = config->setting_reads();
  config->GetString(name_space_ + "/tag", &tag_);
}

ReverseLookupTranslator::~ReverseLookupTranslator() = default;

bool ReverseLookupTranslator::PrepareSetting(const string& group,
                                             const vector<string>& values) {
  if (!options_ && engine_) {
    auto* config = engine_->schema()->config();
    string reference;
    string dependency;
    if (config && config->GetRawString(name_space_ + "/prism", &reference) &&
        ParseSettingReference(reference, &dependency) && dependency == group) {
      InitializeDictionary();
    }
  }
  return !options_ || options_->PreparePrismSetting(dict_.get(), group, values);
}

void ReverseLookupTranslator::InitializeDictionary() {
  Ticket ticket(engine_, name_space_);
  auto* config = ticket.schema ? ticket.schema->config() : nullptr;
  Config::SettingReadScope read_scope(config, setting_reads_);
  options_ = std::make_unique<TranslatorOptions>(ticket);
  if (auto* component = Dictionary::Require("dictionary"))
    dict_.reset(component->Create(ticket));
  if (config) {
    config->GetBool(name_space_ + "/syllable_lookup", &syllable_lookup_);
    bool enabled;
    if (!config->GetBool(name_space_ + "/enable_completion", &enabled))
      options_->set_enable_completion(false);
  }
}

void ReverseLookupTranslator::Initialize() {
  initialized_ = true;  // no retry
  if (!engine_)
    return;
  if (!options_)
    InitializeDictionary();
  Config* config = engine_->schema()->config();
  if (!config || !dict_)
    return;
  Config::SettingReadScope read_scope(config, setting_reads_);
  config->GetString(name_space_ + "/prefix", &prefix_);
  config->GetString(name_space_ + "/suffix", &suffix_);
  config->GetString(name_space_ + "/tips", &tips_);

  auto* rev_component =
      ReverseLookupDictionary::Require("reverse_lookup_dictionary");
  if (!rev_component)
    return;
  // lookup target defaults to "translator/dictionary"
  string rev_target("translator");
  config->GetString(name_space_ + "/target", &rev_target);
  Ticket rev_ticket(engine_, rev_target);
  rev_dict_.reset(rev_component->Create(rev_ticket));
  if (rev_dict_ && rev_dict_->Load())
    rev_weight_tables_ = LoadReverseLookupWeightTables(rev_ticket);
}

an<Translation> ReverseLookupTranslator::Query(const string& input,
                                               const Segment& segment) {
  if (!segment.HasTag(tag_))
    return nullptr;
  if (!initialized_)
    Initialize();  // load reverse dict at first use
  DLOG(INFO) << "input = '" << input << "', [" << segment.start << ", "
             << segment.end << ")";

  const string& preedit(input);

  size_t start = 0;
  if (!prefix_.empty() && boost::starts_with(input, prefix_)) {
    start = prefix_.length();
  }
  string code = input.substr(start);
  if (!suffix_.empty() && boost::ends_with(code, suffix_)) {
    code.resize(code.length() - suffix_.length());
  }

  if (start > 0) {
    // usually translators do not modify the segment directly;
    // prompt text is best set by a processor or a segmentor.
    const_cast<Segment*>(&segment)->prompt = tips_;
  }

  bool quality = false;
  auto iter = LookupCode(code, &quality);
  if (iter.exhausted())
    return nullptr;
  return Cached<ReverseLookupTranslation>(
      rev_dict_.get(), rev_weight_tables_, options_.get(), code, segment.start,
      segment.end, preedit, std::move(iter), quality);
}

DictEntryIterator ReverseLookupTranslator::LookupCode(const string& code,
                                                      bool* exact) {
  if (exact)
    *exact = false;
  if (code.empty() || !engine_)
    return {};
  if (!options_)
    InitializeDictionary();
  DictEntryIterator iter;
  if (!dict_ || !options_->SelectPrism(dict_.get(), engine_->context()))
    return iter;
  const bool completion = options_->enable_completion();
  bool quality = false;
  if (completion && !syllable_lookup_) {
    dict_->LookupWords(&iter, code, true, 100, nullptr);
    quality = !iter.exhausted() && !iter.Peek()->remaining_code_length;
  } else {
    SyllableGraph graph;
    Syllabifier syllabifier(options_->delimiters(),
                            !syllable_lookup_ || completion,
                            options_->strict_spelling());
    syllabifier.SetFuzzyMask(dict_->fuzzy_mask());
    const size_t consumed = syllabifier.BuildSyllableGraph(
        code, *dict_->prism(), &graph, dict_->spelling_view(),
        syllable_lookup_);
    if (consumed != code.length())
      return iter;
    if (syllable_lookup_) {
      iter = DictEntryIterator(
          dict_->LookupReverseSequences(graph, completion, 100));
      quality = !iter.exhausted() && !iter.Peek()->remaining_code_length;
    } else {
      // 2012-04-08 gongchen: fetch multi-syllable words from rev-lookup table
      auto collector = dict_->Lookup(graph, 0);
      if (collector && !collector->empty() &&
          collector->rbegin()->first == consumed) {
        iter = std::move(collector->rbegin()->second);
        quality = !graph.vertices.empty() &&
                  graph.vertices.rbegin()->second == kNormalSpelling;
      }
    }
  }
  if (exact)
    *exact = quality;
  return iter;
}

}  // namespace rime
