//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2012-04-22 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <boost/range/adaptor/reversed.hpp>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/schema.h>
#include <rime/ticket.h>
#include <rime/gear/charset_policy.h>
#include <rime/gear/grammar.h>
#include <rime/gear/translator_commons.h>

namespace rime {

// Patterns

bool Patterns::Load(an<ConfigList> patterns) {
  clear();
  if (!patterns)
    return false;
  for (auto it = patterns->begin(); it != patterns->end(); ++it) {
    if (auto value = As<ConfigValue>(*it)) {
      push_back(boost::regex(value->str()));
    }
  }
  return true;
}

// Spans

void Spans::AddVertex(size_t vertex) {
  if (vertices_.empty() || vertices_.back() < vertex) {
    vertices_.push_back(vertex);
    return;
  }
  auto lb = std::lower_bound(vertices_.begin(), vertices_.end(), vertex);
  if (*lb != vertex) {
    vertices_.insert(lb, vertex);
  }
}

void Spans::AddSpan(size_t start, size_t end) {
  AddVertex(start);
  AddVertex(end);
}

void Spans::AddSpans(const Spans& spans) {
  for (auto vertex : spans.vertices_) {
    AddVertex(vertex);
  }
}

void Spans::Clear() {
  vertices_.clear();
}

size_t Spans::PreviousStop(size_t caret_pos) const {
  for (auto x : boost::adaptors::reverse(vertices_)) {
    if (x < caret_pos)
      return x;
  }
  return caret_pos;
}

size_t Spans::NextStop(size_t caret_pos) const {
  for (auto x : vertices_) {
    if (x > caret_pos)
      return x;
  }
  return caret_pos;
}

size_t Spans::Count(size_t start_pos, size_t end_pos) const {
  size_t count = 0;
  for (auto v : vertices_) {
    if (v <= start_pos)
      continue;
    else if (v > end_pos)
      break;
    else
      ++count;
  }
  return count;
}

bool Spans::HasVertex(size_t vertex) const {
  return std::binary_search(vertices_.begin(), vertices_.end(), vertex);
}

// Sentence

void Sentence::Extend(const DictEntry& another,
                      size_t end_pos,
                      double new_weight) {
  entry_->weight = new_weight;
  entry_->text.append(another.text);
  entry_->code.insert(entry_->code.end(), another.code.begin(),
                      another.code.end());
  components_.push_back(another);
  word_lengths_.push_back(end_pos - end());
  set_end(end_pos);
  DLOG(INFO) << "extend sentence " << end_pos << ") " << text()
             << " weight: " << weight();
}

void Sentence::Offset(size_t offset) {
  set_start(start() + offset);
  set_end(end() + offset);
}

// TranslatorOptions

TranslatorOptions::TranslatorOptions(const Ticket& ticket) {
  if (!ticket.schema)
    return;
  if (Config* config = ticket.schema->config()) {
    const auto* context = ticket.engine ? ticket.engine->context() : nullptr;
    prism_config_valid_ =
        prism_config_.Load(config, ticket.name_space,
                           context ? &context->setting_groups() : nullptr);
    const string fuzzy_path = ticket.name_space + "/fuzzy";
    string fuzzy;
    if (config->GetRawString(fuzzy_path, &fuzzy)) {
      if (!ParseSettingReference(fuzzy, &fuzzy_setting_))
        prism_config_valid_ = false;
    } else if (auto list = config->GetList(fuzzy_path)) {
      for (const auto& item : *list)
        if (auto value = As<ConfigValue>(item))
          fuzzy_types_.push_back(value->str());
    }
    config->GetString(ticket.name_space + "/delimiter", &delimiters_) ||
        config->GetString("speller/delimiter", &delimiters_);
    config->GetBool(ticket.name_space + "/contextual_suggestions",
                    &contextual_suggestions_);
    config->GetBool(ticket.name_space + "/enable_completion",
                    &enable_completion_);
    config->GetBool(ticket.name_space + "/strict_spelling", &strict_spelling_);
    config->GetDouble(ticket.name_space + "/initial_quality",
                      &initial_quality_);
    config->GetInt(ticket.name_space + "/max_sentences", &max_sentences_);
    max_sentences_ = std::min(std::max(1, max_sentences_), 100);
    config->GetDouble(ticket.name_space + "/sentence_cutoff_threshold",
                      &sentence_cutoff_threshold_);

    preedit_formatter_.Load(
        config->GetList(ticket.name_space + "/preedit_format"));
    comment_formatter_.Load(
        config->GetList(ticket.name_space + "/comment_format"));
    user_dict_disabling_patterns_.Load(
        config->GetList(ticket.name_space + "/disable_user_dict_for_patterns"));

    string tag;
    if (config->GetString(ticket.name_space + "/tag", &tag)) {
      // replace the first tag, and understand /tags as extra tags
      tags_[0] = tag;
    } else {
      // replace all of the default tags
      tags_.clear();
    }
    if (auto list = config->GetList(ticket.name_space + "/tags"))
      for (size_t i = 0; i < list->size(); ++i)
        if (auto value = As<ConfigValue>(list->GetAt(i)))
          tags_.push_back(value->str());
    if (tags_.empty())
      tags_.push_back("abc");

    string charset;
    if (config->GetString(ticket.name_space + "/charset", &charset))
      charset_policy_ = CharsetPolicy::Load(config, charset);

    // blacklist
    if (auto blacklist =
            config->GetList(ticket.name_space + "/dictionary_exclude")) {
      for (auto it = blacklist->begin(); it != blacklist->end(); ++it) {
        if (auto blackword = As<ConfigValue>(*it)) {
          blacklist_.insert(blackword->str());
        }
      }
    }
  }
  if (delimiters_.empty()) {
    delimiters_ = " ";
  }
}

bool TranslatorOptions::PreparePrismSetting(Dictionary* dictionary,
                                            const string& group,
                                            const vector<string>& values) {
  if (prism_config_.setting != group)
    return true;
  if (!dictionary || values.size() != 1)
    return false;
  for (const auto& selection : prism_config_.selections) {
    if (selection.option == values.front())
      return dictionary->PreparePrism(selection.name);
  }
  return false;
}

bool TranslatorOptions::SelectPrism(Dictionary* dictionary,
                                    const Context* context,
                                    UserDictionary* user_dictionary,
                                    bool* changed) {
  if (changed)
    *changed = false;
  if (!prism_config_valid_)
    return false;
  if (!dictionary)
    return prism_config_.selections.empty();
  if (!prism_config_.selections.empty()) {
    if (!context)
      return false;
    const PrismConfig::Selection* selected =
        !prism_config_.setting.empty() ? nullptr
                                       : &prism_config_.selections.front();
    for (const auto& selection : prism_config_.selections) {
      const auto& group = prism_config_.setting;
      if (!prism_config_.setting.empty()
              ? context->setting_selected(group, selection.option)
              : context->get_option(selection.option)) {
        selected = &selection;
        break;
      }
    }
    if (!selected)
      return false;
    if (!dictionary->SetPrism(selected->name)) {
      LOG(ERROR) << "cannot select prism '" << selected->name
                 << "' for dictionary '" << dictionary->name() << "'";
      return false;
    }
  } else if (!dictionary->loaded() && !dictionary->Load()) {
    return false;
  }
  dictionary->SetFuzzyTypes(context && !fuzzy_setting_.empty()
                                ? context->setting_values(fuzzy_setting_)
                                : fuzzy_types_);
  if (active_prism_ != dictionary->prism()) {
    if (user_dictionary)
      user_dictionary->Attach(dictionary->primary_table(), dictionary->prism());
    active_prism_ = dictionary->prism();
    if (changed)
      *changed = true;
  }
  return true;
}

DictTextFilter TranslatorOptions::MakeCharsetFilter(
    const Context* context,
    const Segment* segment) const {
  return charset_policy_ ? charset_policy_->Bind(context, segment)
                         : DictTextFilter{};
}

bool TranslatorOptions::IsUserDictDisabledFor(const string& input) const {
  if (user_dict_disabling_patterns_.empty())
    return false;
  for (const auto& pattern : user_dict_disabling_patterns_) {
    if (boost::regex_match(input, pattern))
      return true;
  }
  return false;
}

}  // namespace rime
