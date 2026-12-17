// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <cmath>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/schema.h>
#include <rime/gear/english_composition.h>
#include <rime/gear/english_translator.h>

namespace rime {
namespace {

std::string_view Trim(std::string_view text, std::string_view delimiters) {
  const auto start = text.find_first_not_of(delimiters);
  if (start == std::string_view::npos)
    return {};
  return text.substr(start, text.find_last_not_of(delimiters) - start + 1);
}

bool IsEnglishText(std::string_view text) {
  static constexpr std::string_view symbols = " !',-+.0123456789";
  return std::any_of(text.begin(), text.end(), IsEnglishLetter) &&
         std::all_of(text.begin(), text.end(), [](char key) {
           return IsEnglishLetter(key) ||
                  symbols.find(key) != std::string_view::npos;
         });
}

bool CanContinueEnglish(std::string_view text) {
  if (text.empty() || !IsEnglishLetter(text.back()) || !IsEnglishText(text))
    return false;
  static const hash_set<string> address_prefixes{
      "http", "https", "www", "ftp", "ssh", "mailto", "file", "tel"};
  return !address_prefixes.contains(LowercaseEnglish(Trim(text, " ")));
}

class EnglishCandidate : public ShadowCandidate {
 public:
  EnglishCandidate(const an<Candidate>& item,
                   const string& type,
                   const string& text,
                   string preedit,
                   size_t end)
      : ShadowCandidate(item, type, text), preedit_(std::move(preedit)) {
    set_end(end);
  }
  string preedit() const override {
    return preedit_.empty() ? item()->preedit() : preedit_;
  }

 private:
  string preedit_;
};

class EnglishPrefixFilter : public CacheTranslation {
 public:
  EnglishPrefixFilter(an<Translation> translation, Dictionary& dictionary)
      : CacheTranslation(std::move(translation)), dictionary_(dictionary) {
    SkipRejected();
  }

  bool Next() override {
    CacheTranslation::Next();
    SkipRejected();
    return !exhausted();
  }

 private:
  void SkipRejected() {
    while (auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(Peek()))) {
      if (CanCompleteEnglishEntry(dictionary_, phrase->entry()))
        break;
      CacheTranslation::Next();
    }
  }

  Dictionary& dictionary_;
};

class EnglishPresentation : public CacheTranslation {
 public:
  EnglishPresentation(an<Translation> underlying,
                      string input,
                      std::string_view code,
                      size_t end,
                      size_t limit,
                      double initial_quality,
                      bool space_before,
                      bool space_after)
      : CacheTranslation(std::move(underlying)),
        input_(std::move(input)),
        code_size_(code.size()),
        end_(end),
        limit_(limit),
        initial_quality_(initial_quality),
        space_before_(space_before),
        space_after_(space_after) {}

  bool Next() override {
    if (exhausted())
      return false;
    if (limit_ && ++count_ == limit_) {
      set_exhausted(true);
      cache_.reset();
      return false;
    }
    return CacheTranslation::Next();
  }

  an<Candidate> Peek() override {
    if (exhausted() || cache_)
      return cache_;
    const auto inner = translation_->Peek();
    if (!inner)
      return nullptr;
    auto text = inner->text();
    const auto type = inner->type() == "completion" ? "english_completion"
                      : As<Phrase>(inner)           ? "english"
                                                    : inner->type();
    const auto phrase = As<Phrase>(inner);
    if (phrase)
      PreserveTypedEnglishCase(text,
                               std::string_view(input_).substr(0, code_size_));
    if (!text.empty() && space_before_ && text.front() != ' ')
      text.insert(text.begin(), ' ');
    if (!text.empty() && space_after_ && text.back() != ' ')
      text += ' ';
    cache_ = New<EnglishCandidate>(
        inner, type, text,
        phrase ? FormatEnglishPreedit(input_, inner->text()) : string(), end_);
    if (phrase)
      cache_->set_quality(initial_quality_ + std::exp(phrase->weight()) +
                          (phrase->entry().remaining_code_length ? -1. : 0.));
    return cache_;
  }

 private:
  string input_;
  size_t code_size_;
  size_t end_;
  size_t limit_;
  double initial_quality_;
  size_t count_ = 0;
  bool space_before_;
  bool space_after_;
};

an<Translation> Letters(const string& input, size_t start, double quality) {
  auto result = New<FifoTranslation>();
  const char letter = input.front();
  const char opposite = letter >= 'A' && letter <= 'Z' ? letter + ('a' - 'A')
                                                       : letter - ('a' - 'A');
  for (char key : {letter, opposite}) {
    auto candidate = New<SimpleCandidate>("english", start, start + 1,
                                          string(1, key), "", input);
    candidate->set_quality(quality);
    result->Append(candidate);
  }
  return result;
}

}  // namespace

EnglishTranslator::EnglishTranslator(const Ticket& ticket)
    : TableTranslator(ticket, false) {
  if (!engine_)
    return;
  auto* config = engine_->schema()->config();
  if (!config)
    return;
  config->GetString(name_space_ + "/option", &option_);
  config->GetString(name_space_ + "/trigger", &trigger_);
  config->GetBool(name_space_ + "/enable_sentence", &compose_);
  config->GetBool(name_space_ + "/raw_fallback", &raw_fallback_);
  int limit = 0;
  if (config->GetInt(name_space_ + "/max_candidates", &limit) && limit > 0)
    max_candidates_ = limit;
  const string literal = name_space_ + "/literal";
  if (config->GetItem(literal + "/dictionary")) {
    if (auto* component = Dictionary::Require("dictionary"))
      literal_dictionary_.reset(component->Create(Ticket(engine_, literal)));
  }
  string spacing;
  config->GetString(name_space_ + "/english_spacing", &spacing);
  if (spacing == "before")
    spacing_ = Spacing::kBefore;
  else if (spacing == "after")
    spacing_ = Spacing::kAfter;
  else if (spacing == "smart")
    spacing_ = Spacing::kSmart;
  if (spacing_ == Spacing::kSmart) {
    config->GetDouble(name_space_ + "/spacing_timeout", &spacing_timeout_);
    auto* context = engine_->context();
    spacing_commit_ = context->commit_notifier().connect([this](Context* ctx) {
      last_commit_ = std::chrono::steady_clock::now();
      last_commit_editor_generation_ = ctx->editor_context_generation();
    });
    spacing_option_ = context->option_update_notifier().connect(
        [this](Context*, const string& option) {
          if (option == "ascii_mode")
            last_commit_ = {};
        });
  }
}

bool EnglishTranslator::AppliesTo(const Segment& segment) const {
  if (!engine_)
    return false;
  const auto* context = engine_->context();
  return segment.HasAnyTagIn(tags_) && !segment.auxiliary_suffix &&
         !context->get_option("ascii_mode") &&
         (option_.empty() || context->get_option(option_));
}

bool EnglishTranslator::IsShortCode(std::string_view input) const {
  const auto code = Trim(input, delimiters_);
  return code.size() < kShortEnglishPrefixLength &&
         std::all_of(code.begin(), code.end(), IsEnglishLetter);
}

UserDictionary* EnglishTranslator::UserWords(const string& input) const {
  return user_dict_ && user_dict_->loaded() && !IsUserDictDisabledFor(input)
             ? user_dict_.get()
             : nullptr;
}

EnglishTranslator::Spacing EnglishTranslator::SpacingFor(size_t start) const {
  if (spacing_ != Spacing::kSmart)
    return spacing_;
  const auto* context = engine_->context();
  if (start != 0)
    return CanContinueEnglish(context->composition().GetTextBefore(start))
               ? Spacing::kBefore
               : Spacing::kOff;
  const auto& history = context->commit_history();
  if (last_commit_ == std::chrono::steady_clock::time_point{} ||
      last_commit_editor_generation_ != context->editor_context_generation() ||
      history.empty() || history.back().type == "thru" ||
      history.back().type == "raw" || !CanContinueEnglish(history.back().text))
    return Spacing::kOff;
  const auto& editor = context->editor_context();
  if (editor && editor->text_before) {
    const std::string_view before = *editor->text_before;
    const std::string_view previous = history.back().text;
    const size_t overlap = (std::min)(before.size(), previous.size());
    if (overlap == 0 || before.substr(before.size() - overlap) !=
                            previous.substr(previous.size() - overlap)) {
      return Spacing::kOff;
    }
  }
  const auto elapsed = std::chrono::steady_clock::now() - last_commit_;
  return spacing_timeout_ <= 0. ||
                 elapsed <= std::chrono::duration<double>(spacing_timeout_)
             ? Spacing::kBefore
             : Spacing::kOff;
}

std::string_view EnglishTranslator::StripTrigger(std::string_view input,
                                                 size_t* marker_count) const {
  *marker_count = 0;
  if (!trigger_.empty()) {
    while (input.size() > trigger_.size() &&
           input.substr(input.size() - trigger_.size()) == trigger_) {
      input.remove_suffix(trigger_.size());
      ++*marker_count;
    }
  }
  return input;
}

an<Translation> EnglishTranslator::Query(const string& input,
                                         const Segment& segment) {
  if (input.empty() || !AppliesTo(segment))
    return nullptr;
  size_t marker_count = 0;
  const auto code = StripTrigger(input, &marker_count);
  const size_t end = segment.start + input.size();
  if (marker_count >= 2 && IsEnglishText(code) && UserWords(input)) {
    auto entry = New<DictEntry>();
    entry->text = string(code);
    entry->preedit = input;
    entry->custom_code = LowercaseEnglish(code) + ' ';
    auto literal =
        New<Phrase>(language(), "english_literal", segment.start, end, entry);
    return New<UniqueTranslation>(literal);
  }

  const string lower = LowercaseEnglish(code);
  auto lookup = [&](bool allow_completion) -> an<Translation> {
    auto matches = QueryTable(lower, segment, allow_completion);
    if (matches && allow_completion && dict_)
      matches = New<EnglishPrefixFilter>(std::move(matches), *dict_);
    return matches && !matches->exhausted() ? matches : nullptr;
  };
  auto words = lookup(CanCompleteEnglishWord(code));
  DictEntryIterator literal_entries;
  if (literal_dictionary_ &&
      (literal_dictionary_->loaded() || literal_dictionary_->Load()) &&
      (!dict_ || literal_dictionary_->prism() != dict_->prism())) {
    literal_dictionary_->LookupWords(&literal_entries, lower, false, 0,
                                     &blacklist());
  }
  UserDictEntryIterator legacy_case;
  if (lower != code) {
    if (auto* user = UserWords(input))
      user->LookupWords(&legacy_case, string(code), false);
  }
  if (!literal_entries.exhausted() || !legacy_case.exhausted()) {
    static const CandidateList empty;
    auto merged = New<MergedTranslation>(empty);
    *merged += words;
    *merged += Cached<TableTranslation>(
        *this, lower, segment.start, segment.start + code.size(), string(code),
        std::move(literal_entries), std::move(legacy_case));
    words = merged;
  }
  // Three plain letters may complete a word when nothing matches exactly.
  const bool short_completion =
      !words && !marker_count && enable_completion_ &&
      code.size() == kShortEnglishPrefixLength &&
      std::all_of(code.begin(), code.end(), IsEnglishLetter);
  if (short_completion)
    words = lookup(true);
  if (compose_ && !marker_count && input.size() > 1 && dict_ &&
      dict_->loaded()) {
    const size_t limit = std::max(1, max_homographs_);
    EnglishWordLookup lookup(*dict_, input, delimiters_, limit, false,
                             blacklist(), UserWords(input));
    if (auto sentence = ComposeEnglishSentence(input, segment.start, lookup,
                                               nullptr, nullptr, limit)) {
      const auto head = words ? words->Peek() : nullptr;
      const auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(head));
      const bool exact = phrase && !phrase->entry().remaining_code_length;
      const bool promote =
          exact ? head->text() != code && sentence->weight() > phrase->weight()
                : !short_completion;
      sentence->set_languages(language());
      sentence->set_quality(head ? head->quality() : initial_quality_);
      words = InsertEnglishCandidate(std::move(words), sentence, promote);
    }
  }

  if (!marker_count && input.size() == 1 && IsEnglishLetter(input.front()))
    words = Letters(input, segment.start, initial_quality_ - 1.) + words;
  if (!words && raw_fallback_ && IsEnglishText(code)) {
    auto raw = New<SimpleCandidate>("english_raw", segment.start, end,
                                    string(code), "", input);
    words = New<UniqueTranslation>(raw);
  }
  if (!words)
    return nullptr;
  const auto spacing = SpacingFor(segment.start);
  return New<DistinctTranslation>(New<EnglishPresentation>(
      words, input, code, end, max_candidates_, initial_quality_,
      spacing == Spacing::kBefore, spacing == Spacing::kAfter));
}

bool EnglishTranslator::LearnFromCommit(Context* ctx, Memory* writer) {
  if (ctx->get_option("dumb") || !UserWords(ctx->input()))
    return true;
  auto* dictionary = writer->user_dict();
  const bool automatic = user_dict_->automatic_learning_enabled() &&
                         dictionary->automatic_learning_enabled();
  auto record = [&](std::string_view code, const string& text,
                    bool explicit_word) {
    code = Trim(code, delimiters_);
    if (code.empty() || text.empty() || (!automatic && !explicit_word))
      return true;
    DictEntry entry;
    entry.text = text;
    entry.custom_code = LowercaseEnglish(code) + ' ';
    if (!automatic)
      return Memory::FinishSharedSession(dictionary) &&
             dictionary->RecordPhrase(entry, false);
    return writer->StartSession() && dictionary->RecordPhrase(entry, true) &&
           (!explicit_word || writer->FinishSession());
  };
  auto record_dictionary_word = [&](const DictEntry& entry) {
    string full_code;
    return !user_dict_->GetEntryCode(entry, &full_code) ||
           record(full_code, entry.text, false);
  };
  const std::string_view input = ctx->input();
  for (const auto& seg : ctx->composition()) {
    const auto selected = seg.GetSelectedCandidate();
    if (!selected || selected->end() > input.size())
      continue;
    auto candidate = Candidate::GetGenuineCandidate(selected);
    const auto raw = input.substr(seg.start, selected->end() - seg.start);
    size_t marker_count = 0;
    const auto code = StripTrigger(raw, &marker_count);
    if (candidate->type() == "english_literal") {
      if (OwnsPhrase(As<Phrase>(candidate)) && marker_count >= 2 &&
          !record(code, candidate->text(), true))
        return false;
    } else if (auto phrase = As<Phrase>(candidate); OwnsPhrase(phrase)) {
      if (marker_count ? !record(code, phrase->text(), true)
                       : !record_dictionary_word(phrase->entry())) {
        return false;
      }
    } else if (auto sentence = As<ComposedSentence>(candidate);
               automatic && sentence &&
               OwnsLanguage(sentence->english_language())) {
      for (const auto& word : sentence->words()) {
        if (!word.english || word.end > input.size())
          continue;
        if (!record_dictionary_word(*word.entry)) {
          return false;
        }
      }
    }
  }
  return true;
}

}  // namespace rime
