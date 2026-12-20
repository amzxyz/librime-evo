// Copyright RIME Developers
// Distributed under the BSD License
//
#include <algorithm>
#include <cmath>
#include <iterator>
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

bool IsWordCharacter(char c) {
  return IsEnglishLetter(c) || (c >= '0' && c <= '9') || c == '\'';
}

bool FollowsEnglishWord(std::string_view before) {
  const auto it =
      std::find_if_not(before.rbegin(), before.rend(), IsWordCharacter);
  return CanContinueEnglish(before.substr(it.base() - before.begin()));
}

bool IsJoiner(char c) {
  return std::string_view("/\\@._-+#").find(c) != std::string_view::npos;
}

// Query parameters can continue a URL, but a question mark or a colon
// by itself should not turn ordinary prose into a path.
bool EndsInJoinedToken(std::string_view text, bool joined = false) {
  for (auto it = text.rbegin(); it != text.rend(); ++it) {
    if (IsWordCharacter(*it) ||
        std::string_view("?&=%:~").find(*it) != std::string_view::npos)
      continue;
    return IsJoiner(*it);
  }
  return !text.empty() && joined;
}

bool JoinsOnRight(std::string_view after) {
  const auto it = std::find_if_not(after.begin(), after.end(), IsWordCharacter);
  if (it == after.end() || !IsJoiner(*it))
    return false;
  // A sentence-final period is not a file extension or a domain suffix.
  if (*it == '.')
    return std::next(it) != after.end() && IsWordCharacter(*std::next(it));
  return true;
}

bool MatchesPrevious(std::string_view before, std::string_view previous) {
  const size_t overlap = (std::min)(before.size(), previous.size());
  return overlap && before.substr(before.size() - overlap) ==
                        previous.substr(previous.size() - overlap);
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
                      double initial_quality)
      : CacheTranslation(std::move(underlying)),
        input_(std::move(input)),
        code_size_(code.size()),
        end_(end),
        limit_(limit),
        initial_quality_(initial_quality) {}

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
};

bool IsEnglishOutput(const an<Candidate>& candidate) {
  return candidate && (candidate->type() == "english_sentence" ||
                       Is<EnglishCandidate>(candidate));
}

// Wrap only the displayed text. The original entries, preedit and word
// boundaries must remain available to both translators for learning.
class SpacedTranslation : public CacheTranslation {
 public:
  SpacedTranslation(an<Translation> candidates, bool before)
      : CacheTranslation(std::move(candidates)), before_(before) {}

  an<Candidate> Peek() override {
    if (exhausted() || cache_)
      return cache_;
    cache_ = translation_->Peek();
    if (IsEnglishOutput(cache_)) {
      const auto& text = cache_->text();
      if (!text.empty() && (before_ ? text.front() : text.back()) != ' ')
        cache_ = New<ShadowCandidate>(cache_, cache_->type(),
                                      before_ ? " " + text : text + " ");
    }
    return cache_;
  }

 private:
  bool before_;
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
      // The engine has already appended this commit to the history. Keep
      // only the token state when the editor clears its snapshot on commit.
      const auto& history = ctx->commit_history();
      last_commit_joined_ =
          !history.empty() &&
          EndsInJoinedToken(history.back().text, JoinedAtCaret(*ctx, true));
      last_commit_ = std::chrono::steady_clock::now();
      last_commit_editor_generation_ = ctx->editor_context_generation();
    });
    spacing_option_ = context->option_update_notifier().connect(
        [this](Context*, const string& option) {
          if (option == "ascii_mode") {
            last_commit_ = {};
            last_commit_joined_ = false;
          }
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

bool EnglishTranslator::JoinedAtCaret(const Context& ctx,
                                      bool committing) const {
  const auto& editor = ctx.editor_context();
  if (editor && editor->text_after && JoinsOnRight(*editor->text_after))
    return true;
  const auto& history = ctx.commit_history();
  auto previous = history.rbegin();
  if (committing && previous != history.rend())
    ++previous;
  const bool same_editor =
      last_commit_editor_generation_ == ctx.editor_context_generation();
  const bool continued = same_editor && last_commit_joined_;
  if (editor && editor->text_before) {
    const auto& before = *editor->text_before;
    return EndsInJoinedToken(before,
                             continued && previous != history.rend() &&
                                 MatchesPrevious(before, previous->text));
  }
  return previous != history.rend() && (!editor || same_editor) &&
         EndsInJoinedToken(previous->text, continued);
}

EnglishTranslator::Spacing EnglishTranslator::SpacingFor(size_t start) const {
  if (spacing_ != Spacing::kSmart)
    return spacing_;
  const auto* context = engine_->context();
  const auto& editor = context->editor_context();
  if (editor && editor->has_selection.value_or(false))
    return Spacing::kOff;
  const bool joined = JoinedAtCaret(*context, false);
  if (start != 0) {
    const auto previous = context->composition().GetTextBefore(start);
    if (EndsInJoinedToken(previous, joined))
      return Spacing::kJoined;
    return CanContinueEnglish(previous) ? Spacing::kBefore : Spacing::kOff;
  }
  if (joined)
    return Spacing::kJoined;
  // Inserting inside a word must not split it. After a focus or caret
  // change only the text at the new insertion point is relevant.
  if (editor && editor->text_after && !editor->text_after->empty() &&
      IsWordCharacter(editor->text_after->front()))
    return Spacing::kOff;
  if (last_commit_editor_generation_ != context->editor_context_generation()) {
    return editor && editor->text_before &&
                   FollowsEnglishWord(*editor->text_before)
               ? Spacing::kBefore
               : Spacing::kOff;
  }
  const auto& history = context->commit_history();
  if (last_commit_ == std::chrono::steady_clock::time_point{} ||
      history.empty() || history.back().type == "thru" ||
      history.back().type == "raw" || !CanContinueEnglish(history.back().text))
    return Spacing::kOff;
  if (editor && editor->text_before &&
      !MatchesPrevious(*editor->text_before, history.back().text))
    return Spacing::kOff;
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
  return ApplySpacing(QueryWords(input, segment), input, segment.start);
}

an<Translation> EnglishTranslator::ApplySpacing(an<Translation> candidates,
                                                const string& input,
                                                size_t start) const {
  if (!candidates)
    return nullptr;
  const auto spacing = SpacingFor(start);
  if (spacing == Spacing::kBefore || spacing == Spacing::kAfter)
    return New<SpacedTranslation>(std::move(candidates),
                                  spacing == Spacing::kBefore);
  if (spacing == Spacing::kJoined) {
    // In a path or address, offer the unbroken spelling first. Leave the
    // learned phrase or composed sentence intact as an explicit alternative.
    const auto first = candidates->Peek();
    if (IsEnglishOutput(first) && first->text().find(' ') != string::npos &&
        std::all_of(input.begin(), input.end(), IsEnglishLetter)) {
      auto raw = New<SimpleCandidate>("english_raw", start,
                                      start + input.size(), input, "", input);
      raw->set_quality(first->quality());
      return InsertEnglishCandidate(std::move(candidates), raw, true);
    }
  }
  return candidates;
}

an<Translation> EnglishTranslator::QueryWords(const string& input,
                                              const Segment& segment,
                                              size_t* last_manual_position) {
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
    auto matches =
        QueryTable(lower, segment, allow_completion, last_manual_position);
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
    if (auto sentence = ComposeWordSequence(input, segment.start, &lookup,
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
  return New<DistinctTranslation>(New<EnglishPresentation>(
      words, input, code, end, max_candidates_, initial_quality_));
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
        if (word.source != ComposedWord::Source::kEnglish ||
            word.end > input.size())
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
