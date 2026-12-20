//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/script_translation.h>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>
#include <utf8.h>
#include <rime/gear/auxiliary_matcher.h>
#include <rime/gear/script_translator.h>
#include <rime/gear/user_rank.h>

namespace rime {

ScriptTranslation::ScriptTranslation(
    ScriptTranslator* translator,
    Corrector* corrector,
    Poet* poet,
    const string& input,
    size_t start,
    size_t end_of_input,
    int max_sentences,
    double sentence_cutoff_threshold,
    bool use_direct_char_aux,
    string auxiliary_suffix,
    DictTextFilter charset,
    an<const DirectWordAuxiliary> word_auxiliary,
    bool auxiliary_words_only)
    : translator_(translator),
      poet_(poet),
      start_(start),
      end_of_input_(end_of_input),
      syllabifier_(New<ScriptSyllabifier>(
          translator,
          corrector,
          input,
          start,
          use_direct_char_aux ? translator->auxiliary_matcher() : nullptr,
          auxiliary_words_only ? DictTextFilter{} : charset,
          word_auxiliary ? word_auxiliary->code.size() : 0)),
      max_sentences_(max_sentences),
      sentence_cutoff_threshold_(sentence_cutoff_threshold),
      enable_correction_(corrector),
      auxiliary_suffix_(std::move(auxiliary_suffix)),
      word_auxiliary_(std::move(word_auxiliary)),
      auxiliary_words_only_(auxiliary_words_only),
      charset_(std::move(charset)) {
  set_exhausted(true);
}

template <class Ptr, class Iter>
static bool has_exact_match_phrase(Ptr ptr, Iter iter, size_t consumed) {
  // AUX 过滤后候选可能为空，不能直接取 rbegin()。
  if (!ptr || iter == ptr->rend())
    return false;
  if (iter->first != consumed || iter->second.exhausted())
    return false;
  const auto entry = iter->second.Peek();
  return entry && entry->IsExactMatch();
}

static bool HasSingleLetterCompletion(const SyllableGraph& graph,
                                      std::string_view input) {
  const size_t end = graph.input_length;
  if (end < 2 || graph.interpreted_length != end || input.back() < 'a' ||
      input.back() > 'z')
    return false;
  const auto from = graph.edges.find(end - 1);
  if (from == graph.edges.end())
    return false;
  const auto to = from->second.find(end);
  return to != from->second.end() &&
         std::any_of(to->second.begin(), to->second.end(),
                     [](const auto& spelling) {
                       return spelling.second.type == kCompletion;
                     });
}

bool ScriptTranslation::HasCompleteDictionaryTail(size_t end) const {
  auto has_exact_tail = [&](const auto& collector) {
    if (!collector)
      return false;
    const auto bucket = collector->find(end);
    if (bucket == collector->end())
      return false;
    auto entries = bucket->second;
    for (; !entries.exhausted(); entries.Next()) {
      const auto entry = entries.Peek();
      if (!entry || !entry->IsExactMatch())
        break;
      if (!entry->abbreviated_auxiliary &&
          syllabifier_->HasCompleteTail(*entry, 0, end))
        return true;
    }
    return false;
  };
  return has_exact_tail(phrase_) || has_exact_tail(user_phrase_);
}

an<Translation> ScriptTranslation::RecoverTailCompletion(
    Dictionary& dict,
    UserDictionary* user_dict) {
  const auto& input = syllabifier_->input();
  const auto& graph = syllabifier_->syllable_graph();
  const auto end = graph.interpreted_length;
  if (!max_sentences_ || !translator_->enable_completion() ||
      !graph.has_auxiliary || input.size() < 2 || end != input.size() ||
      start_ + end != end_of_input_ || input.back() < 'a' ||
      input.back() > 'z' || !poet_->HasExactCollocationModel())
    return nullptr;
  auto sentence = As<Sentence>(Peek());
  if (!sentence || sentence->end() != end_of_input_ ||
      HasUncorrectedFullSpelling(*sentence) ||
      !HasUncorrectedFullSpelling(*sentence, true) ||
      HasCompleteDictionaryTail(end))
    return nullptr;

  // Only this alternative ignores AUX. Keep the ordinary graph and the
  // dictionary candidates it produced intact.
  auto literal = New<ScriptTranslation>(
      translator_, nullptr, poet_, input, start_, end_of_input_, max_sentences_,
      sentence_cutoff_threshold_, false, string{}, charset_);
  literal->syllabifier_->BuildSyllableGraph(*dict.prism(),
                                            dict.spelling_view());
  const auto& syllables = literal->syllable_graph();
  if (!HasSingleLetterCompletion(syllables, input))
    return nullptr;

  literal->phrase_ =
      dict.Lookup(syllables, 0, &translator_->blacklist(), false, 0., end - 1);
  literal->user_phrase_ = user_dict ? user_dict->Lookup(syllables, 0) : nullptr;
  literal->sentences_ = literal->CompleteFromDictionaryPrefix(dict, user_dict);
  literal->phrase_.reset();
  literal->user_phrase_.reset();
  return literal->CheckEmpty() ? nullptr : literal;
}

template <class Collector>
static void FilterAuxiliarySuffixEntries(
    const an<Collector>& collector,
    const std::shared_ptr<AuxiliaryMatcher>& matcher,
    const string& suffix) {
  if (!collector || !matcher || suffix.empty())
    return;
  for (auto it = collector->begin(); it != collector->end();) {
    it->second.AddFilter([matcher, suffix](an<DictEntry> entry) {
      const bool keep = entry && matcher->Match(entry->text, suffix);
      return keep;
    });
    if (it->second.exhausted())
      it = collector->erase(it);
    else
      ++it;
  }
}

template <class Collector>
static void FilterDirectWordAuxiliaryEntries(
    const an<Collector>& collector,
    size_t spelling_end,
    const an<const DirectWordAuxiliary>& auxiliary,
    const an<ScriptSyllabifier>& syllabifier) {
  if (!collector)
    return;
  auto exact = collector->find(spelling_end);
  collector->erase(collector->begin(), exact);
  if (exact != collector->end()) {
    collector->erase(std::next(exact), collector->end());
    exact->second.AddFilter([auxiliary, syllabifier,
                             spelling_end](an<DictEntry> entry) {
      return entry && auxiliary->Matches(*entry) &&
             !syllabifier->HasTwoSingleLetterSyllables(*entry, spelling_end);
    });
  }
}

template <class Collector>
static void RemoveExhaustedBuckets(const an<Collector>& collector) {
  if (!collector)
    return;
  for (auto it = collector->begin(); it != collector->end();) {
    if (it->second.exhausted())
      it = collector->erase(it);
    else
      ++it;
  }
}

template <class Collector>
static void PreferOrdinaryPrefixToWeakAuxiliary(
    const an<Collector>& collector,
    const an<ScriptSyllabifier>& syllabifier) {
  if (!collector || collector->size() < 2)
    return;
  for (auto it = std::next(collector->begin()); it != collector->end(); ++it) {
    it->second.AddFilter([syllabifier, end = it->first](an<DictEntry> entry) {
      return entry &&
             !syllabifier->WeakAuxiliaryShadowsOrdinaryPrefix(*entry, end);
    });
  }
}

size_t ScriptTranslation::LastManualPosition(size_t length) const {
  if (!user_phrase_)
    return 0;
  auto found = user_phrase_->find(length);
  return found == user_phrase_->end()
             ? 0
             : user_rank::LastManualPosition(found->second);
}

void ScriptTranslation::RankUserPhrases(Dictionary& dictionary,
                                        const an<DictEntryCollector>& system,
                                        const an<UserDictEntryCollector>& users,
                                        bool use_automatic,
                                        bool isolate_code) {
  if (!users)
    return;
  for (auto& [end, entries] : *users) {
    if (!use_automatic) {
      // Keep a fixed word's original ranking when the user copy has no pin.
      auto& words = entries.entries();
      words.erase(std::remove_if(words.begin(), words.end(),
                                 [&](const an<DictEntry>& word) {
                                   return word->manual_position == 0 &&
                                          dictionary.Contains(word->code,
                                                              word->text);
                                 }),
                  words.end());
    }
    DictEntryIterator* fixed = nullptr;
    if (system) {
      if (auto found = system->find(end); found != system->end())
        fixed = &found->second;
    }
    user_rank::Apply(fixed, &entries, isolate_code);
  }
}

bool ScriptTranslation::Evaluate(Dictionary* dict,
                                 UserDictionary* user_dict,
                                 SentenceWindow* window) {
  return Evaluate(dict, user_dict, window, LookupPurpose::kOrdinary);
}

bool ScriptTranslation::Evaluate(Dictionary* dict,
                                 UserDictionary* user_dict,
                                 SentenceWindow* window,
                                 LookupPurpose purpose) {
  const bool full_words_only = purpose == LookupPurpose::kFullWord;
  const bool recover_neighbors = purpose == LookupPurpose::kNeighborRecovery;
  if (recover_neighbors)
    syllabifier_->EnableNeighborRecovery();
  size_t consumed =
      syllabifier_->BuildSyllableGraph(*dict->prism(), dict->spelling_view());
  const auto& syllable_graph = syllabifier_->syllable_graph();
  if (word_auxiliary_ &&
      start_ + consumed + word_auxiliary_length() != end_of_input_) {
    return false;
  }
  auto ambiguous_runs =
      word_auxiliary_ || !auxiliary_suffix_.empty() || auxiliary_words_only_
          ? vector<AmbiguousInitialRun>{}
          : FindAmbiguousInitialRuns(syllable_graph);
  const bool allow_prediction = ambiguous_runs.empty();
  const auto lookup_end = WordLookupEnd(syllable_graph, 0, ambiguous_runs);
  if (purpose != LookupPurpose::kOrdinary &&
      (start_ + consumed != end_of_input_ || lookup_end))
    return false;
  if (!lookup_end)
    ambiguous_runs.clear();
  const auto prefix = lookup_end
                          ? PrefixForLookup(syllable_graph, 0, lookup_end)
                          : SyllableGraph{};
  const auto& lookup_graph = lookup_end ? prefix : syllable_graph;
  bool predict_word = !recover_neighbors && !word_auxiliary_ &&
                      allow_prediction &&
                      translator_->enable_word_completion() &&
                      start_ + consumed == end_of_input_;

  const bool has_at_least_two_syllables = syllable_graph.edges.size() >= 2;
  if (window && syllable_graph.has_auxiliary)
    window = nullptr;
  if (window)
    window->Refresh(syllabifier_->input(), syllable_graph);

  std::optional<Dictionary::LookupCache> first_lookup;
  auto* lookup = window && !lookup_end ? &window->cache : nullptr;
  if (!lookup && max_sentences_ && has_at_least_two_syllables &&
      !word_auxiliary_ && !auxiliary_words_only_) {
    lookup = &first_lookup.emplace(*dict, lookup_graph, 0);
  }
  const auto* blacklist = &translator_->blacklist();
  phrase_ = lookup ? lookup->Lookup(blacklist, predict_word)
                   : dict->Lookup(lookup_graph, 0, blacklist, predict_word, 0.0,
                                  full_words_only ? consumed : 0);
  if (user_dict) {
    const size_t kUnlimitedDepth = 0;
    const size_t kNumSyllablesToPredictWord = 4;
    user_phrase_ =
        user_dict->Lookup(lookup_graph, 0, kUnlimitedDepth,
                          predict_word ? kNumSyllablesToPredictWord : 0);
    if (full_words_only && user_phrase_)
      user_phrase_->erase(user_phrase_->begin(),
                          user_phrase_->lower_bound(consumed));
  }
  if (auxiliary_words_only_) {
    // All retained words are exempt from the single-character charset policy.
    auto multi_character = [](const string& text) {
      auto p = text.begin();
      if (p == text.end())
        return false;
      utf8::next(p, text.end());
      return p != text.end();
    };
    if (phrase_) {
      for (auto& [end, entries] : *phrase_)
        entries.AddTextFilter(multi_character);
    }
    if (user_phrase_) {
      for (auto& [end, entries] : *user_phrase_)
        entries.AddFilter([multi_character](an<DictEntry> entry) {
          return entry && multi_character(entry->text);
        });
    }
  } else if (phrase_ && charset_) {
    for (auto& [end, entries] : *phrase_)
      entries.AddTextFilter(charset_);
  }
  if (word_auxiliary_) {
    FilterDirectWordAuxiliaryEntries(phrase_, consumed, word_auxiliary_,
                                     syllabifier_);
    FilterDirectWordAuxiliaryEntries(user_phrase_, consumed, word_auxiliary_,
                                     syllabifier_);
  } else if (!auxiliary_suffix_.empty()) {
    FilterAuxiliarySuffixEntries(phrase_, translator_->auxiliary_matcher(),
                                 auxiliary_suffix_);
    FilterAuxiliarySuffixEntries(user_phrase_, translator_->auxiliary_matcher(),
                                 auxiliary_suffix_);
  } else if (purpose == LookupPurpose::kOrdinary &&
             syllable_graph.has_auxiliary) {
    // A weak AUX spelling must not hide the same word's ordinary prefix when
    // the extra keys form a complete syllable of their own.
    PreferOrdinaryPrefixToWeakAuxiliary(phrase_, syllabifier_);
    PreferOrdinaryPrefixToWeakAuxiliary(user_phrase_, syllabifier_);
  }
  // Only full matches and buckets used for user ranking need display order
  // now. Shorter fixed-word buckets can wait until the menu reaches them.
  if (phrase_ && syllable_graph.has_auxiliary) {
    for (auto& [end, entries] : *phrase_) {
      if (static_cast<size_t>(end) == consumed ||
          (user_phrase_ && user_phrase_->count(end)))
        entries.ApplyAuxiliaryOrdering();
    }
  }
  // AUX 过滤后再计算手排位置。
  if (user_dict)
    RankUserPhrases(*dict, phrase_, user_phrase_,
                    user_dict->automatic_learning_enabled());
  // 手排过滤只会耗尽桶内迭代器，不会删除外层编码桶；这里统一清理。
  RemoveExhaustedBuckets(phrase_);
  RemoveExhaustedBuckets(user_phrase_);
  if ((!phrase_ || phrase_->empty()) &&
      (!user_phrase_ || user_phrase_->empty()))
    return false;

  if (phrase_)
    phrase_iter_ = phrase_->rbegin();
  if (user_phrase_)
    user_phrase_iter_ = user_phrase_->rbegin();

  if (word_auxiliary_ || auxiliary_words_only_ || (!max_sentences_ && !window))
    return !CheckEmpty();

  auto is_reliable_match = [&](const auto& collector, auto iter) {
    if (!has_exact_match_phrase(collector, iter, consumed))
      return false;
    auto& entries = iter->second;
    const auto head = entries.Peek();
    if (!head->abbreviated_auxiliary)
      return !syllabifier_->IsCorrection(head->code, consumed);
    // AUX display order can put a weak match before a reliable exact word.
    // Inspect the remaining exact matches without advancing the live cursor.
    auto scan = entries;
    while (scan.Next()) {
      const auto entry = scan.Peek();
      if (!entry->IsExactMatch())
        break;
      if (!entry->abbreviated_auxiliary &&
          !syllabifier_->IsCorrection(entry->code, consumed))
        return true;
    }
    return false;
  };

  bool has_reliable_phrase = is_reliable_match(phrase_, phrase_iter_);
  bool has_reliable_user_phrase =
      is_reliable_match(user_phrase_, user_phrase_iter_);

  DLOG(INFO) << "consumed: " << consumed
             << ", has_reliable_phrase: " << has_reliable_phrase
             << ", has_reliable_user_phrase: " << has_reliable_user_phrase
             << ", has_at_least_two_syllables: " << has_at_least_two_syllables;
  const bool has_reliable_match =
      has_reliable_phrase || has_reliable_user_phrase;
  const bool supplement_dictionary =
      has_reliable_match && max_sentences_ > 1 &&
      start_ + consumed == end_of_input_ && auxiliary_suffix_.empty() &&
      !syllable_graph.has_auxiliary && poet_->HasExactCollocationModel();
  const bool try_tail_completion =
      purpose == LookupPurpose::kOrdinary && max_sentences_ &&
      auxiliary_suffix_.empty() && start_ + consumed == end_of_input_ &&
      HasSingleLetterCompletion(syllable_graph, syllabifier_->input()) &&
      poet_->HasExactCollocationModel();
  if (try_tail_completion && !HasCompleteDictionaryTail(consumed)) {
    sentences_ = CompleteFromDictionaryPrefix(*dict, user_dict);
  }
  if (sentences_.empty() && max_sentences_ && has_at_least_two_syllables &&
      (!has_reliable_match || supplement_dictionary)) {
    sentences_ = MakeSentences(dict, user_dict, ambiguous_runs, lookup, window,
                               supplement_dictionary);
    if (supplement_dictionary && !sentences_.empty())
      supplements_remaining_ = max_sentences_ - 1;
  }
  if (!auxiliary_suffix_.empty() && translator_->auxiliary_matcher()) {
    for (auto it = sentences_.begin(); it != sentences_.end();) {
      if (!translator_->auxiliary_matcher()->Match((*it)->text(),
                                                   auxiliary_suffix_))
        it = sentences_.erase(it);
      else
        ++it;
    }
  }

  if (CheckEmpty())
    return false;
  return true;
}

bool ScriptTranslation::Next() {
  do {
    if (exhausted())
      return false;
    if (candidate_source_ == kUninitialized) {
      PrepareCandidate();  // to determine candidate_source_
    }
    if (supplements_remaining_ && !sentences_.empty() && candidate_ &&
        candidate_source_ != kSentence && candidate_->end() == end_of_input_) {
      // A generated duplicate must not take up a supplement slot.
      sentences_.erase(std::remove_if(sentences_.begin(), sentences_.end(),
                                      [this](const auto& sentence) {
                                        return sentence->text() ==
                                               candidate_->text();
                                      }),
                       sentences_.end());
    }
    switch (candidate_source_) {
      case kUninitialized:
        break;
      case kSentence:
        if (!sentences_.empty())
          sentences_.pop_front();
        if (supplements_remaining_) {
          --supplements_remaining_;
          if (supplements_remaining_ == 0)
            sentences_.clear();
        }
        break;
      case kUserPhrase: {
        UserDictEntryIterator& uter(user_phrase_iter_->second);
        if (!uter.Next()) {
          ++user_phrase_iter_;
        }
      } break;
      case kSysPhrase: {
        DictEntryIterator& iter(phrase_iter_->second);
        if (!iter.Next()) {
          ++phrase_iter_;
        }
      } break;
    }
    candidate_.reset();
    candidate_source_ = kUninitialized;
    if (enable_correction_) {
      // populate next candidate and skip it if it's a correction beyond max
      // numbers.
      if (!PrepareCandidate()) {
        break;
      }
    }
  } while (enable_correction_ &&
           (candidate_source_ == kSentence
                ? syllabifier_->IsCorrection(candidate_->code(),
                                             candidate_->end() - start_)
                : Is<CorrectedPhrase>(candidate_)) &&
           // limit the number of correction candidates
           ++correction_count_ > max_corrections_);
  if (!CheckEmpty()) {
    ++candidate_index_;
    return true;
  }
  return false;
}

an<Candidate> ScriptTranslation::Peek() {
  if (candidate_source_ == kUninitialized && !PrepareCandidate()) {
    return nullptr;
  }
  if (candidate_->preedit().empty()) {
    candidate_->set_preedit(syllabifier_->GetPreeditString(*candidate_));
  }
  if (candidate_->comment().empty()) {
    auto spelling = syllabifier_->GetOriginalSpelling(*candidate_);
    if (!spelling.empty() && (translator_->always_show_comments() ||
                              spelling != candidate_->preedit())) {
      candidate_->set_comment(spelling);
    }
  }
  candidate_->set_syllabifier(syllabifier_);
  return candidate_;
}

template <typename T>
inline static bool prefer_user_phrase(T user_phrase_weight,
                                      T sys_phrase_weight,
                                      function<bool()> compare_on_tie) {
  return user_phrase_weight > sys_phrase_weight ||
         (user_phrase_weight == sys_phrase_weight && compare_on_tie());
}

bool ScriptTranslation::PrepareCandidate() {
iter_incremented:
  if (exhausted()) {
    candidate_source_ = kUninitialized;
    candidate_ = nullptr;
    return false;
  }
  const size_t full_code_length = end_of_input_ - start_;
  if (!sentences_.empty() &&
      (!supplements_remaining_ ||
       (!has_exact_match_phrase(phrase_, phrase_iter_, full_code_length) &&
        !has_exact_match_phrase(user_phrase_, user_phrase_iter_,
                                full_code_length)))) {
    candidate_source_ = kSentence;
    candidate_ = sentences_[0];
    return true;
  }
  if (CheckEmpty()) {
    candidate_source_ = kUninitialized;
    candidate_ = nullptr;
    return false;
  }
  size_t user_phrase_code_length = 0;
  if (user_phrase_ && user_phrase_iter_ != user_phrase_->rend()) {
    user_phrase_code_length = user_phrase_iter_->first;
  }
  size_t phrase_code_length = 0;
  if (phrase_ && phrase_iter_ != phrase_->rend()) {
    phrase_code_length = phrase_iter_->first;
    if (syllabifier_->syllable_graph().has_auxiliary &&
        phrase_code_length >= user_phrase_code_length)
      phrase_iter_->second.ApplyAuxiliaryOrdering();
  }
  // Identify repairs once. Peeking and asking for menu actions must not
  // repeatedly retrace the spelling path.
  auto make_word = [&](const char* type, size_t length,
                       const an<DictEntry>& entry) -> an<Phrase> {
    length += word_auxiliary_length();
    if (enable_correction_ && syllabifier_->IsCorrection(entry->code, length))
      return New<CorrectedPhrase>(translator_->language(), type, start_,
                                  start_ + length, entry);
    return New<Phrase>(translator_->language(), type, start_, start_ + length,
                       entry);
  };
  if (user_phrase_code_length > 0 &&
      prefer_user_phrase(
          user_phrase_code_length, phrase_code_length,
          // 編碼長度相同時, 用戶詞優先
          [this, full_code_length, phrase_code_length]() {
            UserDictEntryIterator& uter = user_phrase_iter_->second;
            DictEntryIterator& iter = phrase_iter_->second;
            const auto user_entry = uter.Peek();
            const auto system_entry = iter.Peek();
            if (!user_entry)
              return false;
            if (!system_entry)
              return true;
            // 但若用戶詞爲糾錯結果, 則免去優先權, 回歸權重比較
            bool user_is_correction = syllabifier_->IsCorrection(
                user_entry->code, phrase_code_length);
            if (user_is_correction) {
              // 因對糾錯候選施加了較大懲罰, 通常結果爲 系統原文 > 用戶糾錯
              // 兩者皆糾錯時, 用戶詞的動態權重有助達成 用戶糾錯 > 系統糾錯
              return user_rank::PreferUser(*user_entry, *system_entry,
                                           candidate_index_ + 1);
            }
            // 長詞聯想之前須至少出一個嚴格匹配的候選
            // 故確定首選之際, 系統嚴格匹配 > 用戶長詞聯想
            const int kNumExactMatchOnTop = 1;
            if (candidate_index_ < kNumExactMatchOnTop &&
                !has_exact_match_phrase(user_phrase_, user_phrase_iter_,
                                        full_code_length) &&
                has_exact_match_phrase(phrase_, phrase_iter_, full_code_length))
              return false;
            return user_rank::PreferUser(*user_entry, *system_entry,
                                         candidate_index_ + 1);
          })) {
    UserDictEntryIterator& uter = user_phrase_iter_->second;
    const auto entry = uter.Peek();
    if (!entry) {
      ++user_phrase_iter_;
      goto iter_incremented;
    }
    DLOG(INFO) << "user phrase '" << entry->text
               << "', code length: " << user_phrase_code_length;
    candidate_source_ = kUserPhrase;
    const char* candidate_type = GetUserPhraseCandidateType(*entry);
    if (entry->IsPredictiveMatch())
      candidate_type = "completion";
    candidate_ = make_word(candidate_type, user_phrase_code_length, entry);
    candidate_->set_quality(std::exp(entry->weight) +
                            translator_->initial_quality() +
                            (entry->quality_len / full_code_length));
    return true;
  } else if (phrase_code_length > 0) {
    DictEntryIterator& iter = phrase_iter_->second;
    const auto entry = iter.Peek();
    if (!entry) {
      ++phrase_iter_;
      goto iter_incremented;
    }
    DLOG(INFO) << "phrase '" << entry->text
               << "', code length: " << phrase_code_length;
    candidate_source_ = kSysPhrase;
    candidate_ = make_word(entry->IsPredictiveMatch() ? "completion" : "phrase",
                           phrase_code_length, entry);
    candidate_->set_quality(std::exp(entry->weight) +
                            translator_->initial_quality() +
                            (entry->quality_len / full_code_length));
    return true;
  } else {
    candidate_source_ = kUninitialized;
    candidate_ = nullptr;
    return false;
  }
}

bool ScriptTranslation::CheckEmpty() {
  set_exhausted(sentences_.empty() &&
                (!phrase_ || phrase_iter_ == phrase_->rend()) &&
                (!user_phrase_ || user_phrase_iter_ == user_phrase_->rend()));
  return exhausted();
}

}  // namespace rime
