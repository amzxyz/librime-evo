// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/fixed_word_lookup.h>
#include <algorithm>
#include <cmath>
#include <rime/context.h>
#include <rime/schema.h>
#include <rime/ticket.h>

namespace rime {

FixedWordSource::FixedWordSource(const Ticket& ticket,
                                 the<Dictionary> dictionary)
    : TranslatorOptions(ticket), dictionary_(std::move(dictionary)) {
  ticket.schema->config()->GetString(ticket.name_space + "/option", &option_);
}

bool FixedWordSource::AppliesTo(const Context* context,
                                const Segment& segment) {
  return segment.HasAnyTagIn(tags_) &&
         (option_.empty() || context->get_option(option_)) &&
         SelectPrism(dictionary_.get(), context);
}

bool FixedWordSource::PrepareSetting(const string& group,
                                     const vector<string>& values) {
  return PreparePrismSetting(dictionary_.get(), group, values);
}

FixedWordLookup::FixedWordLookup(const vector<the<FixedWordSource>>& sources,
                                 const Context* context,
                                 const Segment& segment,
                                 const string& input,
                                 const string& delimiters,
                                 size_t max_homophones)
    : input_(input), delimiters_(delimiters), max_homophones_(max_homophones) {
  for (const auto& source : sources) {
    if (source->AppliesTo(context, segment))
      sources_.push_back(
          {source.get(), source->MakeCharsetFilter(context, &segment)});
  }
  if (!empty())
    words_.resize(input.size());
}

const vector<FixedWord>& FixedWordLookup::At(size_t start) {
  static const vector<FixedWord> none;
  if (start >= words_.size())
    return none;
  auto& cached = words_[start];
  if (cached)
    return *cached;
  auto& words = cached.emplace();
  const auto begin = input_.find_first_not_of(delimiters_, start);
  if (begin == string::npos)
    return words;
  const auto rest = std::string_view(input_).substr(begin);
  for (const auto& [source, charset] : sources_) {
    auto matches = source->dictionary().LookupWordPrefixes(rest);
    for (auto& [length, entries] : matches) {
      size_t end = begin + length;
      while (end < input_.size() &&
             delimiters_.find(input_[end]) != string::npos)
        ++end;
      entries.AddTextFilter(charset);
      const bool whole = start == 0 && end == input_.size();
      size_t kept = 0;
      for (; !entries.exhausted() && (whole || kept < max_homophones_);
           entries.Next()) {
        auto entry = entries.Peek();
        if (!entry || source->blacklist().contains(entry->text))
          continue;
        words.push_back({std::move(entry), end, source->initial_quality()});
        ++kept;
      }
    }
  }
  return words;
}

namespace {

class FixedPhrases : public FifoTranslation {
 public:
  int Compare(an<Translation> other, const CandidateList& previous) override {
    // Prefer an exact dictionary entry to a composition of the same length.
    auto head = other ? other->Peek() : nullptr;
    if (head && Peek()->end() == head->end() &&
        (head->type() == "mixed_sentence" ||
         head->type() == "english_sentence" || head->type() == "completion" ||
         head->type() == "english_completion"))
      return -1;
    return Translation::Compare(other, previous);
  }
};

}  // namespace

an<Translation> FixedWordLookup::MergeWholeWords(an<Translation> candidates,
                                                 size_t start) {
  CandidateList matches;
  for (const auto& word : At(0)) {
    if (word.end != input_.size())
      continue;
    auto phrase = New<SimpleCandidate>("mixed_phrase", start, start + word.end,
                                       word.entry->text, "", input_);
    phrase->set_quality(word.initial_quality + std::exp(word.entry->weight));
    matches.push_back(std::move(phrase));
  }
  if (matches.empty())
    return candidates;
  std::stable_sort(
      matches.begin(), matches.end(),
      [](const auto& a, const auto& b) { return a->quality() > b->quality(); });
  auto phrases = New<FixedPhrases>();
  for (auto& match : matches)
    phrases->Append(std::move(match));
  static const CandidateList empty;
  auto merged = New<MergedTranslation>(empty);
  *merged += phrases;
  *merged += std::move(candidates);
  return New<DistinctTranslation>(merged);
}

}  // namespace rime
