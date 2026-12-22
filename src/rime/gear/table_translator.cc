//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-10 GONG Chen <chen.sst@gmail.com>
//
#include <boost/algorithm/string.hpp>
#include <boost/range/adaptor/reversed.hpp>
#include <cmath>
#include <memory>
#include <string_view>
#include <utf8.h>
#include <rime/candidate.h>
#include <rime/common.h>
#include <rime/composition.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/schema.h>
#include <rime/translation.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/poet.h>
#include <rime/gear/table_translator.h>
#include <rime/gear/translator_commons.h>
#include <rime/gear/user_rank.h>
#include <rime/gear/unity_table_encoder.h>

namespace rime {

// TableTranslation

TableTranslation::TableTranslation(TableTranslator& translator,
                                   const string& input,
                                   size_t start,
                                   size_t end,
                                   const string& preedit,
                                   DictEntryIterator&& iter,
                                   UserDictEntryIterator&& uter)
    : TableTranslation(&translator,
                       translator.language(),
                       input,
                       start,
                       end,
                       preedit,
                       std::move(iter),
                       std::move(uter)) {
  table_translator_ = &translator;
}

TableTranslation::TableTranslation(TranslatorOptions* options,
                                   const Language* language,
                                   const string& input,
                                   size_t start,
                                   size_t end,
                                   const string& preedit,
                                   DictEntryIterator&& iter,
                                   UserDictEntryIterator&& uter)
    : options_(options),
      language_(language),
      input_(input),
      start_(start),
      end_(end),
      preedit_(preedit),
      iter_(std::move(iter)),
      uter_(std::move(uter)) {
  if (options_)
    options_->preedit_formatter().Apply(&preedit_);
  CheckEmpty();
}

bool TableTranslation::Next() {
  if (exhausted())
    return false;
  // Peek 和 Next 必须使用相同的候选迭代器。
  const bool consumed_user = PreferUserPhrase();
  ++emitted_position_;
  if (consumed_user) {
    uter_.Next();
    if (uter_.exhausted())
      FetchMoreUserPhrases();
  } else {
    iter_.Next();
    if (iter_.exhausted())
      FetchMoreTableEntries();
  }
  return !CheckEmpty();
}

static bool is_constructed(const DictEntry* e) {
  return UnityTableEncoder::HasPrefix(e->custom_code);
}

an<Candidate> TableTranslation::Peek() {
  if (exhausted())
    return nullptr;
  bool is_user_phrase = PreferUserPhrase();
  auto e = PreferredEntry(is_user_phrase);
  string comment =
      table_translator_ ? table_translator_->FormatCodeComment(*e) : e->comment;
  if (!table_translator_ && options_) {
    options_->comment_formatter().Apply(&comment);
  }
  bool incomplete = e->remaining_code_length != 0;
  const auto* type = incomplete       ? "completion"
                     : is_user_phrase ? "user_table"
                                      : "table";
  auto phrase = New<Phrase>(language_, type, start_, end_, e);
  if (phrase) {
    phrase->set_comment(comment);
    phrase->set_preedit(preedit_);
    phrase->set_quality(std::exp(e->weight) + options_->initial_quality() +
                        (incomplete ? -1 : 0) +
                        (is_user_phrase && e->manual_position == 0 ? 0.5 : 0));
  }
  return phrase;
}

bool TableTranslation::CheckEmpty() {
  bool is_empty = iter_.exhausted() && uter_.exhausted();
  set_exhausted(is_empty);
  return is_empty;
}

bool TableTranslation::PreferUserPhrase() {
  if (uter_.exhausted())
    return false;
  if (iter_.exhausted())
    return true;
  if (iter_.Peek()->remaining_code_length == 0 &&
      (uter_.Peek()->remaining_code_length != 0 ||
       (is_constructed(uter_.Peek().get()) &&
        uter_.Peek()->manual_position <= 0)))
    return false;
  return user_rank::PreferUser(*uter_.Peek(), *iter_.Peek(),
                               emitted_position_ + 1);
}

// LazyTableTranslation

class LazyTableTranslation : public TableTranslation {
 public:
  static const size_t kInitialSearchLimit = 10;
  static const size_t kExpandingFactor = 10;

  LazyTableTranslation(TableTranslator* translator,
                       const string& input,
                       size_t start,
                       size_t end,
                       const string& preedit,
                       bool user_dict_available,
                       DictTextFilter charset,
                       size_t* last_manual_position);
  bool FetchUserPhrases(TableTranslator* translator);
  bool FetchMoreUserPhrases() override;
  bool FetchMoreTableEntries() override;

 private:
  Dictionary* dict_;
  const hash_set<string>* blacklist_;
  UserDictionary* user_dict_;
  size_t limit_;
  size_t user_dict_limit_;
  string user_dict_key_;
  DictTextFilter charset_;
};

LazyTableTranslation::LazyTableTranslation(TableTranslator* translator,
                                           const string& input,
                                           size_t start,
                                           size_t end,
                                           const string& preedit,
                                           bool user_dict_available,
                                           DictTextFilter charset,
                                           size_t* last_manual_position)
    : TableTranslation(*translator, input, start, end, preedit),
      dict_(translator->dict()),
      blacklist_(&translator->blacklist()),
      user_dict_(user_dict_available ? translator->user_dict() : nullptr),
      limit_(kInitialSearchLimit),
      user_dict_limit_(kInitialSearchLimit),
      charset_(std::move(charset)) {
  FetchUserPhrases(translator) || FetchMoreUserPhrases();
  FetchMoreTableEntries();
  // 手排位置按完整同码词库计算，不受初始候选数量限制。
  const size_t last = user_rank::LastManualPosition(uter_);
  if (last_manual_position)
    *last_manual_position = last;
  if (last) {
    DictEntryIterator anchors;
    if (dict_)
      dict_->LookupWords(&anchors, input_, false, 0, blacklist_);
    anchors.AddTextFilter(charset_);
    user_rank::Apply(&iter_, &uter_, false, &anchors);
  } else {
    user_rank::Apply(&iter_, &uter_);
  }
  CheckEmpty();
}

bool LazyTableTranslation::FetchUserPhrases(TableTranslator* translator) {
  if (!user_dict_)
    return false;
  // fetch all exact match entries
  user_dict_->LookupWords(&uter_, input_, false, 0, &user_dict_key_);
  auto* encoder = translator->encoder();
  if (encoder && encoder->loaded()) {
    encoder->LookupPhrases(&uter_, input_, false);
  }
  return !uter_.exhausted();
}

bool LazyTableTranslation::FetchMoreUserPhrases() {
  if (!user_dict_ || user_dict_limit_ == 0)
    return false;
  size_t count = user_dict_->LookupWords(&uter_, input_, true, user_dict_limit_,
                                         &user_dict_key_);
  if (count < user_dict_limit_) {
    DLOG(INFO) << "all user dict entries obtained.";
    user_dict_limit_ = 0;  // no more try
  } else {
    user_dict_limit_ *= kExpandingFactor;
  }
  return !uter_.exhausted();
}

bool LazyTableTranslation::FetchMoreTableEntries() {
  if (!dict_ || limit_ == 0)
    return false;
  do {
    const size_t previous = iter_.entry_count();
    DictEntryIterator more;
    if (dict_->LookupWords(&more, input_, true, limit_) < limit_)
      limit_ = 0;
    else
      limit_ *= kExpandingFactor;
    if (more.entry_count() > previous) {
      // The prefix count refers to unfiltered entries in Prism lookup order.
      more.Skip(previous);
      if (!blacklist_->empty()) {
        more.AddFilter([blacklist = blacklist_](an<DictEntry> entry) {
          return entry && !blacklist->contains(entry->text);
        });
      }
      more.AddTextFilter(charset_);
      user_rank::FilterPinnedStatic(&more, uter_);
      iter_ = std::move(more);
    }
  } while (iter_.exhausted() && limit_ != 0);
  return !iter_.exhausted();
}

// TableTranslator

TableTranslator::TableTranslator(const Ticket& ticket)
    : TableTranslator(ticket, true) {}

TableTranslator::~TableTranslator() = default;

TableTranslator::TableTranslator(const Ticket& ticket,
                                 bool allow_table_sentences)
    : Translator(ticket), Memory(ticket), TranslatorOptions(ticket) {
  if (!engine_)
    return;
  if (Config* config = engine_->schema()->config()) {
    string comment_type;
    config->GetString(name_space_ + "/comment_type", &comment_type);
    show_original_code_ = comment_type != "remaining";
    config->GetBool(name_space_ + "/enable_sentence", &enable_sentence_);
    config->GetBool(name_space_ + "/sentence_over_completion",
                    &sentence_over_completion_);
    if (!allow_table_sentences) {
      enable_sentence_ = false;
      sentence_over_completion_ = false;
    }
    config->GetBool(name_space_ + "/enable_encoder", &enable_encoder_);
    config->GetBool(name_space_ + "/encode_commit_history",
                    &encode_commit_history_);
    config->GetInt(name_space_ + "/max_phrase_length", &max_phrase_length_);
    config->GetInt(name_space_ + "/max_homographs", &max_homographs_);
    if (enable_sentence_ || sentence_over_completion_ ||
        contextual_suggestions_) {
      poet_ = std::make_unique<Poet>(language(), config,
                                     Poet::LeftAssociateCompare);
    }
  }
  if (enable_encoder_ && user_dict_) {
    encoder_ = std::make_unique<UnityTableEncoder>(user_dict_.get());
    encoder_->Load(ticket);
  }
}

string TableTranslator::OriginalCode(const DictEntry& entry) const {
  if (!entry.custom_code.empty()) {
    string code = entry.custom_code;
    UnityTableEncoder::RemovePrefix(&code);
    boost::trim_right(code);
    return code;
  }
  vector<string> codes;
  if (!dict_ || !dict_->Decode(entry.code, &codes))
    return {};
  return boost::join(codes, dict_->uses_english_codes() ? "" : " ");
}

string TableTranslator::FormatCodeComment(const DictEntry& entry) {
  string comment = show_original_code_ ? OriginalCode(entry) : entry.comment;
  comment_formatter().Apply(&comment);
  return comment;
}

string TableTranslator::FormatSentenceComment(const Sentence& sentence) {
  if (!show_original_code_)
    return {};
  vector<string> codes;
  codes.reserve(sentence.components().size());
  for (const auto& entry : sentence.components()) {
    auto code = OriginalCode(entry);
    if (code.empty())
      return {};
    codes.push_back(std::move(code));
  }
  string comment = boost::join(codes, " ");
  comment_formatter().Apply(&comment);
  return comment;
}

static bool starts_with_completion(an<Translation> translation) {
  if (!translation)
    return false;
  auto cand = translation->Peek();
  return cand && cand->type() == "completion";
}

void TableTranslator::GetCodeChoices(const string& input,
                                     const Segment& segment,
                                     vector<CodeChoice>* result) {
  vector<CodeChoiceDetail> details;
  GetCodeChoiceDetails(input, segment, &details);
  for (auto& item : details)
    result->push_back(std::move(item));
}

bool TableTranslator::AppliesToCodeChoice(const Segment& segment) {
  return segment.HasAnyTagIn(tags_) && engine_ && dict_ &&
         SelectPrism(dict_.get(), engine_->context(), user_dict_.get());
}

vector<string> TableTranslator::CodeChoiceSyllables(const string& code) {
  return dict_->CodeChoiceSyllables(code);
}

void TableTranslator::GetCodeChoiceDetailsFrom(
    const string& input,
    const Segment& segment,
    size_t from,
    vector<CodeChoiceDetail>* result) {
  if (from <= segment.start)
    GetCodeChoiceDetails(input, segment, result);
}

void TableTranslator::GetCodeChoiceDetails(const string& input,
                                           const Segment& segment,
                                           vector<CodeChoiceDetail>* result) {
  if (input.empty() || !AppliesToCodeChoice(segment))
    return;
  string code = input;
  boost::trim_right_if(code, boost::is_any_of(delimiters_));
  prism::CodeChoiceLayer unprepared;
  if (const auto* layer = dict_->QueryCodeChoiceLayer(code, &unprepared)) {
    for (const auto& item : *layer) {
      CodeChoiceDetail choice{
          {segment.start, segment.start + code.size(), item.code, item.code},
          item.display.Resolve(code),
          item.nested,
          false,
          item.confirmation};
      choice.abbreviated = item.abbreviated;
      result->push_back(std::move(choice));
    }
  }
}

void TableTranslator::PrepareCodeChoiceLayers() {
  if (engine_ && dict_ &&
      SelectPrism(dict_.get(), engine_->context(), user_dict_.get()))
    dict_->PrepareCodeChoiceLayers();
}

an<Translation> TableTranslator::Query(const string& input,
                                       const Segment& segment) {
  return QueryTable(input, segment, true);
}

an<Translation> TableTranslator::QueryTable(const string& input,
                                            const Segment& segment,
                                            bool allow_completion,
                                            size_t* last_manual_position) {
  if (!segment.HasAnyTagIn(tags_))
    return nullptr;
  if (!engine_ ||
      !SelectPrism(dict_.get(), engine_->context(), user_dict_.get()))
    return nullptr;
  DLOG(INFO) << "input = '" << input << "', [" << segment.start << ", "
             << segment.end << ")";

  FinishSession();

  bool user_dict_available =
      user_dict_ && user_dict_->loaded() && !IsUserDictDisabledFor(input);

  const string& preedit(input);
  string code = input;
  boost::trim_right_if(code, boost::is_any_of(delimiters_));

  const auto charset = MakeCharsetFilter(engine_->context(), &segment);
  an<Translation> translation;
  if (enable_completion_ && allow_completion) {
    translation = Cached<LazyTableTranslation>(
        this, code, segment.start, segment.start + input.length(), preedit,
        user_dict_available, charset, last_manual_position);
  } else {
    DictEntryIterator iter;
    if (dict_ && dict_->loaded()) {
      dict_->LookupWords(&iter, code, false, 0, &blacklist());
      iter.AddTextFilter(charset);
    }
    UserDictEntryIterator uter;
    if (user_dict_available) {
      user_dict_->LookupWords(&uter, code, false);
      if (encoder_ && encoder_->loaded()) {
        encoder_->LookupPhrases(&uter, code, false);
      }
    }
    if (last_manual_position)
      *last_manual_position = user_rank::LastManualPosition(uter);
    user_rank::Apply(&iter, &uter);
    if (!iter.exhausted() || !uter.exhausted())
      translation = Cached<TableTranslation>(
          *this, code, segment.start, segment.start + input.length(), preedit,
          std::move(iter), std::move(uter));
  }
  if (translation && translation->exhausted()) {
    translation.reset();  // discard futile translation
  }
  if (enable_sentence_ && !translation) {
    translation =
        MakeSentenceWithCharset(input, segment.start,
                                /* include_prefix_phrases = */ true, charset);
  } else if (sentence_over_completion_ && starts_with_completion(translation)) {
    if (auto sentence =
            MakeSentenceWithCharset(input, segment.start, false, charset)) {
      translation = sentence + translation;
    }
  }
  if (translation && translation->exhausted()) {
    return nullptr;
  }
  // 在翻译结果层完成去重。
  translation = New<DistinctTranslation>(translation);
  if (contextual_suggestions_) {
    return poet_->ContextualWeighted(translation, input, segment.start, this);
  }
  return translation;
}

bool TableTranslator::Memorize(const CommitEntry& commit_entry) {
  if (!user_dict_)
    return false;
  for (const DictEntry* e : commit_entry.elements) {
    if (!e)
      return false;
    bool written = false;
    if (is_constructed(e)) {
      DictEntry blessed(*e);
      UnityTableEncoder::RemovePrefix(&blessed.custom_code);
      written = user_dict_->UpdateEntry(blessed, 1);
    } else {
      written = user_dict_->UpdateEntry(*e, 1);
    }
    if (!written)
      return false;
  }
  if (encoder_ && encoder_->loaded()) {
    if (commit_entry.elements.size() > 1) {
      encoder_->EncodePhrase(commit_entry.text, "1");
    }
    if (encode_commit_history_) {
      const auto& history(engine_->context()->commit_history());
      if (!history.empty()) {
        DLOG(INFO) << "history: " << history.repr();
        auto it = history.rbegin();
        if (it->type == "punct") {  // ending with punctuation
          ++it;
        }
        string phrase;
        for (; it != history.rend(); ++it) {
          if (it->type != "table" && it->type != "user_table" &&
              it->type != "sentence" && it->type != "uniquified")
            break;
          if (phrase.empty()) {
            phrase = it->text;  // last word
            continue;
          }
          phrase = it->text + phrase;  // prepend another word
          size_t phrase_length = utf8::unchecked::distance(
              phrase.c_str(), phrase.c_str() + phrase.length());
          if (static_cast<int>(phrase_length) > max_phrase_length_)
            break;
          DLOG(INFO) << "phrase: " << phrase;
          encoder_->EncodePhrase(phrase, "0");
        }
      }
    }
  }
  return true;
}

string TableTranslator::GetPrecedingText(size_t start) const {
  return !contextual_suggestions_ ? string()
         : start > 0 ? engine_->context()->composition().GetTextBefore(start)
                     : engine_->context()->commit_history().latest_text();
}

// SentenceSyllabifier

class SentenceSyllabifier : public PhraseSyllabifier {
 public:
  Spans Syllabify(const Phrase* phrase) override;
};

Spans SentenceSyllabifier::Syllabify(const Phrase* phrase) {
  Spans result;
  if (const auto* sentence = dynamic_cast<const Sentence*>(phrase)) {
    size_t stop = sentence->start();
    result.AddVertex(stop);
    for (size_t len : sentence->word_lengths()) {
      stop += len;
      result.AddVertex(stop);
    }
  }
  return result;
}

// SentenceTranslation

class SentenceTranslation : public Translation {
 public:
  SentenceTranslation(TableTranslator* translator,
                      an<Sentence>&& sentence,
                      DictEntryCollector&& collector,
                      UserDictEntryCollector&& ucollector,
                      const string& input,
                      size_t start);
  bool Next() override;
  an<Candidate> Peek() override;

 protected:
  void PrepareSentence();
  bool CheckEmpty();
  bool PreferUserPhrase() const;

  TableTranslator* translator_;
  an<Sentence> sentence_;
  DictEntryCollector collector_;
  UserDictEntryCollector user_phrase_collector_;
  string input_;
  size_t start_;
};

SentenceTranslation::SentenceTranslation(TableTranslator* translator,
                                         an<Sentence>&& sentence,
                                         DictEntryCollector&& collector,
                                         UserDictEntryCollector&& ucollector,
                                         const string& input,
                                         size_t start)
    : translator_(translator),
      sentence_(std::move(sentence)),
      collector_(std::move(collector)),
      user_phrase_collector_(std::move(ucollector)),
      input_(input),
      start_(start) {
  PrepareSentence();
  CheckEmpty();
}

bool SentenceTranslation::Next() {
  if (sentence_) {
    sentence_.reset();
    return !CheckEmpty();
  }
  if (PreferUserPhrase()) {
    auto r = user_phrase_collector_.rbegin();
    if (!r->second.Next()) {
      user_phrase_collector_.erase(r->first);
    }
  } else {
    auto r = collector_.rbegin();
    if (!r->second.Next()) {
      collector_.erase(r->first);
    }
  }
  return !CheckEmpty();
}

an<Candidate> SentenceTranslation::Peek() {
  if (exhausted())
    return nullptr;
  if (sentence_) {
    return sentence_;
  }
  size_t code_length = 0;
  an<DictEntry> entry;
  bool is_user_phrase = PreferUserPhrase();
  if (is_user_phrase) {
    auto r = user_phrase_collector_.rbegin();
    code_length = r->first;
    entry = r->second.Peek();
  } else {
    auto r = collector_.rbegin();
    code_length = r->first;
    entry = r->second.Peek();
  }
  auto result = New<Phrase>(translator_ ? translator_->language() : nullptr,
                            is_user_phrase ? "user_table" : "table", start_,
                            start_ + code_length, entry);
  if (translator_) {
    result->set_comment(translator_->FormatCodeComment(*entry));
    string preedit = input_.substr(0, code_length);
    translator_->preedit_formatter().Apply(&preedit);
    result->set_preedit(preedit);
  }
  return result;
}

void SentenceTranslation::PrepareSentence() {
  if (!sentence_)
    return;
  sentence_->Offset(start_);
  sentence_->set_syllabifier(New<SentenceSyllabifier>());

  if (!translator_)
    return;
  sentence_->set_comment(translator_->FormatSentenceComment(*sentence_));
  string preedit = input_;
  const string& delimiters(translator_->delimiters());
  // split syllables
  size_t pos = 0;
  for (int len : sentence_->word_lengths()) {
    if (pos > 0 && delimiters.find(preedit[pos - 1]) == string::npos) {
      preedit.insert(pos, 1, ' ');
      ++pos;
    }
    pos += len;
  }
  translator_->preedit_formatter().Apply(&preedit);
  sentence_->set_preedit(preedit);
}

bool SentenceTranslation::CheckEmpty() {
  set_exhausted(!sentence_ && collector_.empty() &&
                user_phrase_collector_.empty());
  return exhausted();
}

bool SentenceTranslation::PreferUserPhrase() const {
  // compare code length
  int user_phrase_code_length = 0;
  int table_code_length = 0;
  if (!user_phrase_collector_.empty()) {
    user_phrase_code_length = user_phrase_collector_.rbegin()->first;
  }
  if (!collector_.empty()) {
    table_code_length = collector_.rbegin()->first;
  }
  if (user_phrase_code_length > 0 &&
      user_phrase_code_length >= table_code_length) {
    return true;
  }
  return false;
}

inline static size_t consume_trailing_delimiters(size_t pos,
                                                 std::string_view input,
                                                 const string& delimiters) {
  while (pos < input.length() && delimiters.find(input[pos]) != string::npos) {
    ++pos;
  }
  return pos;
}

template <class Iter>
inline static void collect_entries(DictEntryList& entries,
                                   Iter& iter,
                                   size_t max_entries) {
  if (entries.size() < max_entries && !iter.exhausted()) {
    entries.push_back(iter.Peek());
    // alters iter if collecting more than 1 entries
    while (entries.size() < max_entries && iter.Next()) {
      entries.push_back(iter.Peek());
    }
  }
}

an<Translation> TableTranslator::MakeSentence(const string& input,
                                              size_t start,
                                              bool include_prefix_phrases,
                                              const Segment* segment) {
  if (!engine_ ||
      !SelectPrism(dict_.get(), engine_->context(), user_dict_.get()))
    return nullptr;
  return MakeSentenceWithCharset(
      input, start, include_prefix_phrases,
      MakeCharsetFilter(engine_->context(), segment));
}

an<Translation> TableTranslator::MakeSentenceWithCharset(
    const string& input,
    size_t start,
    bool include_prefix_phrases,
    const DictTextFilter& charset) {
  DictEntryCollector collector;
  UserDictEntryCollector user_phrase_collector;
  WordGraph graph;
  hash_set<int> vertices = {0};
  for (size_t start_pos = 0; start_pos < input.length(); ++start_pos) {
    // find next reachable vertex in word graph
    if (!vertices.contains(start_pos))
      continue;
    // A view suffices: the prefixes below are consumed synchronously by the
    // dictionary lookups, so no temporary string has to be built for them.
    std::string_view active_input(input);
    active_input.remove_prefix(start_pos);
    // The resume key comparison needs a NUL-terminated key with a trailing
    // space; reserve once so appending it cannot reallocate.
    string active_key;
    active_key.reserve(active_input.size() + 1);
    active_key.assign(active_input);
    active_key += ' ';
    auto& same_start_pos = graph[start_pos];
    // lookup dictionaries
    if (user_dict_ && user_dict_->loaded()) {
      for (size_t len = 1; len <= active_input.length(); ++len) {
        size_t consumed_length =
            consume_trailing_delimiters(len, active_input, delimiters_);
        size_t end_pos = start_pos + consumed_length;
        auto& homographs = same_start_pos[end_pos];
        if (homographs.size() >= static_cast<size_t>(max_homographs_))
          continue;
        DLOG(INFO) << "active input: " << active_input << "[0, " << len << ")";
        UserDictEntryIterator uter;
        string resume_key;
        string key(active_input.substr(0, len));
        user_dict_->LookupWords(&uter, key, false, 0, &resume_key);
        if (!uter.exhausted()) {
          vertices.insert(end_pos);
          if (start_pos == 0 && max_homographs_ > 1) {
            UserDictEntryIterator uter_copy(uter);
            collect_entries(homographs, uter_copy, max_homographs_);
          } else {
            collect_entries(homographs, uter, max_homographs_);
          }
          if (include_prefix_phrases && start_pos == 0) {
            // also provide words for manual composition
            // uter must not be consumed
            user_phrase_collector[consumed_length] = std::move(uter);
            DLOG(INFO) << "user phrase[" << consumed_length << "] cached: "
                       << user_phrase_collector[consumed_length].cache_size();
          }
        }
        if (resume_key > active_key &&
            !boost::starts_with(resume_key, active_key))
          break;
      }
    }
    if (encoder_ && encoder_->loaded()) {
      UnityTableEncoder::AddPrefix(&active_key);
      for (size_t len = 1; len <= active_input.length(); ++len) {
        size_t consumed_length =
            consume_trailing_delimiters(len, active_input, delimiters_);
        size_t end_pos = start_pos + consumed_length;
        auto& homographs = same_start_pos[end_pos];
        if (!homographs.empty())
          continue;
        DLOG(INFO) << "active input: " << active_input << "[0, " << len << ")";
        UserDictEntryIterator uter;
        string resume_key;
        string key(active_input.substr(0, len));
        encoder_->LookupPhrases(&uter, key, false, 0, &resume_key);
        if (!uter.exhausted()) {
          vertices.insert(end_pos);
          if (start_pos == 0 && max_homographs_ > 1) {
            UserDictEntryIterator uter_copy(uter);
            collect_entries(homographs, uter_copy, max_homographs_);
          } else {
            collect_entries(homographs, uter, max_homographs_);
          }
          if (include_prefix_phrases && start_pos == 0) {
            // also provide words for manual composition
            // uter must not be consumed
            user_phrase_collector[consumed_length] = std::move(uter);
            DLOG(INFO) << "unity phrase[" << consumed_length << "] cached: "
                       << user_phrase_collector[consumed_length].cache_size();
          }
        }
        if (resume_key > active_key &&
            !boost::starts_with(resume_key, active_key))
          break;
      }
    }
    if (dict_ && dict_->loaded()) {
      vector<Prism::Match> matches;
      dict_->prism()->CommonPrefixSearch(active_input, &matches);
      if (matches.empty())
        continue;
      for (const auto& m : boost::adaptors::reverse(matches)) {
        if (m.length == 0)
          continue;
        size_t consumed_length =
            consume_trailing_delimiters(m.length, active_input, delimiters_);
        size_t end_pos = start_pos + consumed_length;
        auto& homographs = same_start_pos[end_pos];
        if (homographs.size() >= static_cast<size_t>(max_homographs_))
          continue;
        DictEntryIterator iter;
        dict_->LookupWords(&iter, active_input.substr(0, m.length), false, 0,
                           &blacklist());
        iter.AddTextFilter(charset);
        if (!iter.exhausted()) {
          vertices.insert(end_pos);
          if (start_pos == 0 && max_homographs_ - homographs.size() > 1) {
            DictEntryIterator iter_copy = iter;
            collect_entries(homographs, iter_copy, max_homographs_);
          } else {
            collect_entries(homographs, iter, max_homographs_);
          }
          if (include_prefix_phrases && start_pos == 0) {
            // also provide words for manual composition
            // iter must not be consumed
            collector[consumed_length] = std::move(iter);
            DLOG(INFO) << "table[" << consumed_length
                       << "]: " << collector[consumed_length].entry_count();
          }
        }
      }
    }
  }
  if (auto sentence =
          poet_->MakeSentence(graph, input.length(), GetPrecedingText(start))) {
    return Cached<SentenceTranslation>(
        this, std::move(sentence), std::move(collector),
        std::move(user_phrase_collector), input, start);
  }
  return nullptr;
}

}  // namespace rime
