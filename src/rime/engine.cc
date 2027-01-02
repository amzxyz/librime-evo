//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-04-24 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <cctype>
#include <chrono>
#include <optional>
#include <utility>
#include <boost/scope_exit.hpp>
#include <rime/algo/algebra.h>
#include <rime/common.h>
#include <rime/composition.h>
#include <rime/context.h>
#include <rime/config/config_types.h>
#include <rime/engine.h>
#include <rime/config/resource_config.h>
#include <rime/config/runtime_settings.h>
#include <rime/dict/auxiliary_key_index.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/mapped_file.h>
#include <rime/dict/rewrite_store.h>
#include <rime/dict/schema_resource_validation.h>
#include <rime/gear/grammar.h>
#include <rime/gear/memory.h>
#include <rime/gear/translator_commons.h>
#include <rime/filter.h>
#include <rime/formatter.h>
#include <rime/key_event.h>
#include <rime/menu.h>
#include <rime/processor.h>
#include <rime/punctuation_preview.h>
#include <rime/schema.h>
#include <rime/segmentation.h>
#include <rime/segmentor.h>
#include <rime/switcher.h>
#include <rime/switches.h>
#include <rime/ticket.h>
#include <rime/translation.h>
#include <rime/translator.h>

namespace rime {

struct Condition {
  enum Type { kOption, kAllOf, kAnyOf, kNoneOf } type = kOption;
  string option_name;
  bool expected_value = true;
  vector<Condition> children;
};

template <typename T>
struct ComponentEntry {
  an<T> component;
  string prescription;
  Condition condition;
  Config::SettingReads setting_reads;
  bool has_condition = false;
  bool enabled = true;
};

inline bool EvaluateCondition(const Condition& condition, Context* ctx) {
  if (!ctx)
    return false;
  switch (condition.type) {
    case Condition::kOption:
      return ctx->get_option(condition.option_name) == condition.expected_value;
    case Condition::kAllOf:
      for (const auto& child : condition.children) {
        if (!EvaluateCondition(child, ctx))
          return false;
      }
      return true;
    case Condition::kAnyOf:
      for (const auto& child : condition.children) {
        if (EvaluateCondition(child, ctx))
          return true;
      }
      return false;
    case Condition::kNoneOf:
      for (const auto& child : condition.children) {
        if (EvaluateCondition(child, ctx))
          return false;
      }
      return true;
  }
  return false;
}

template <typename T>
inline void UpdateComponentEnabled(ComponentEntry<T>& entry, Context* ctx) {
  if (!entry.has_condition) {
    entry.enabled = true;
    return;
  }
  entry.enabled = EvaluateCondition(entry.condition, ctx);
}

template <typename T>
inline void UpdateComponentConditions(vector<ComponentEntry<T>>& components,
                                      Context* ctx) {
  for (auto& entry : components) {
    UpdateComponentEnabled(entry, ctx);
  }
}

class ConcreteEngine : public Engine {
 public:
  friend class PunctuationPreview;
  ConcreteEngine();
  ~ConcreteEngine() override;
  bool ProcessKey(const KeyEvent& key_event) override {
    return ProcessKey(key_event, /* synthetic= */ false);
  }
  bool ProcessSyntheticKey(const KeyEvent& key_event) override {
    return ProcessKey(key_event, /* synthetic= */ true);
  }
  void ApplySchema(Schema* schema) override;
  void CommitText(string text) override;
  void Compose(Context* ctx) override;
  void GetCodeChoices(vector<CodeChoice>* result) override;
  void GetCodeChoiceDetails(vector<CodeChoiceDetail>* result);
  bool PrepareCodeChoiceLayers();
  bool HasCodeChoice(size_t start, size_t end, const string& replacement);
  const CodeChoiceGraph& CurrentCodeChoices(size_t from = 0,
                                            bool final_only = false);
  bool SelectConfiguredSwitch(const string& option, bool value);
  bool SelectConfiguredSetting(const string& group, vector<string> values);

 protected:
  bool ProcessKey(const KeyEvent& key_event, bool synthetic);
  void InitializeComponents();
  void ReadSchemaConfig(Config* config);
  void InitializeOptions();
  void RefreshOptionComponents(Context* ctx, bool recompose = false);
  void NotifyOption(Context* ctx, const string& option);
  void CalculateSegmentation(Segmentation* segments);
  void TranslateSegments(Segmentation* segments, const an<Candidate>& previous);
  void FormatText(string* text);
  void OnCommit(Context* ctx);
  void OnSelect(Context* ctx);
  void OnContextUpdate(Context* ctx);
  void OnOptionUpdate(Context* ctx, const string& option);
  void OnPropertyUpdate(Context* ctx, const string& property);
  void InitializeRuntimeSettings();
  bool RefreshCodeChoiceLayerCaches();

  class SettingDispatch {
   public:
    explicit SettingDispatch(ConcreteEngine& engine, bool flush = true)
        : engine_(engine), flush_(flush) {
      ++engine_.setting_dispatch_depth_;
    }
    ~SettingDispatch() {
      if (--engine_.setting_dispatch_depth_ == 0 && flush_ &&
          !engine_.pending_settings_.empty())
        engine_.FlushPendingSettings();
    }
    SettingDispatch(const SettingDispatch&) = delete;
    SettingDispatch& operator=(const SettingDispatch&) = delete;

   private:
    ConcreteEngine& engine_;
    bool flush_;
  };

  void FlushPendingSettings();
  size_t setting_dispatch_depth_ = 0;
  bool flushing_settings_ = false;
  vector<pair<string, vector<string>>> pending_settings_;

  bool code_choice_layers_requested_ = false;
  bool code_choices_current_ = false;
  bool composed_at_end_ = false;
  size_t code_choice_offset_ = 0;
  bool code_choices_are_final_ = false;
  CodeChoiceGraph code_choice_graph_;
  std::optional<Projection> code_choice_format_;

  vector<ComponentEntry<Processor>> processors_;
  vector<ComponentEntry<Segmentor>> segmentors_;
  vector<ComponentEntry<Translator>> translators_;
  vector<ComponentEntry<Filter>> filters_;
  vector<of<Formatter>> formatters_;
  vector<of<Processor>> post_processors_;
  an<Switcher> switcher_;
  bool applying_switch_ = false;
  set<string> schema_switches_;
  Config::SettingReads schema_setting_reads_;
  map<string, Config::SettingReads> component_list_setting_reads_;
};

// implementations

Engine* Engine::Create() {
  return new ConcreteEngine;
}

string PunctuationPreview::Query(Engine* engine, char key) {
  auto* active = dynamic_cast<ConcreteEngine*>(engine->active_engine());
  if (!active)
    return {};
  for (const auto& entry : active->processors_) {
    if (!entry.enabled)
      continue;
    if (auto* preview =
            dynamic_cast<const PunctuationPreview*>(entry.component.get()))
      return preview->PreviewPunctuation(key);
  }
  return {};
}

void Engine::GetCodeChoiceDetails(vector<CodeChoiceDetail>* result) {
  if (auto* engine = dynamic_cast<ConcreteEngine*>(this))
    engine->GetCodeChoiceDetails(result);
}

const CodeChoiceGraph& Engine::GetCodeChoiceGraph(size_t from) {
  static const CodeChoiceGraph empty;
  auto* engine = dynamic_cast<ConcreteEngine*>(this);
  return engine ? engine->CurrentCodeChoices(from, true) : empty;
}

bool Engine::HasCodeChoice(size_t start,
                           size_t end,
                           const string& replacement) {
  if (auto* engine = dynamic_cast<ConcreteEngine*>(this))
    return engine->HasCodeChoice(start, end, replacement);
  vector<CodeChoice> choices;
  GetCodeChoices(&choices);
  return std::any_of(choices.begin(), choices.end(), [&](const auto& choice) {
    return choice.start == start && choice.end == end &&
           choice.replacement == replacement;
  });
}

bool Engine::PrepareCodeChoiceLayers() {
  auto* engine = dynamic_cast<ConcreteEngine*>(this);
  return engine && engine->PrepareCodeChoiceLayers();
}

bool ConcreteEngine::PrepareCodeChoiceLayers() {
  code_choice_layers_requested_ = true;
  return RefreshCodeChoiceLayerCaches();
}

bool ConcreteEngine::RefreshCodeChoiceLayerCaches() {
  bool prepared = true;
  for (auto& entry : translators_) {
    if (!entry.enabled)
      continue;
    auto* provider =
        dynamic_cast<CodeChoiceDetailsProvider*>(entry.component.get());
    if (!provider)
      continue;
    try {
      provider->PrepareCodeChoiceLayers();
    } catch (const std::exception& e) {
      prepared = false;
      LOG(ERROR) << "cannot prepare code choice layers: " << e.what();
    }
  }
  return prepared;
}

bool Engine::SelectSwitch(const string& option, bool value) {
  auto* engine = dynamic_cast<ConcreteEngine*>(this);
  return engine && engine->SelectConfiguredSwitch(option, value);
}

bool Engine::SelectSetting(const string& group, vector<string> values) {
  auto* engine = dynamic_cast<ConcreteEngine*>(this);
  return engine && engine->SelectConfiguredSetting(group, std::move(values));
}

Engine::Engine() : schema_(new Schema), context_(new Context) {}

Engine::~Engine() {
  context_.reset();
  schema_.reset();
}

ConcreteEngine::ConcreteEngine() {
  LOG(INFO) << "starting engine.";
  // receive context notifications
  context_->commit_notifier().connect([this](Context* ctx) { OnCommit(ctx); });
  context_->select_notifier().connect([this](Context* ctx) { OnSelect(ctx); });
  context_->update_notifier().connect(
      [this](Context* ctx) { OnContextUpdate(ctx); });
  context_->option_update_notifier().connect(
      [this](Context* ctx, const string& option) {
        OnOptionUpdate(ctx, option);
      });
  context_->property_update_notifier().connect(
      [this](Context* ctx, const string& property) {
        OnPropertyUpdate(ctx, property);
      });

  switcher_ = New<Switcher>(this);
  InitializeComponents();
}

ConcreteEngine::~ConcreteEngine() {
  context_->composition().clear();
  LOG(INFO) << "engine disposed.";
}

bool ConcreteEngine::ProcessKey(const KeyEvent& key_event, bool synthetic) {
  DLOG(INFO) << "process key: " << key_event << ", synthetic: " << synthetic;
  if (!pending_settings_.empty())
    FlushPendingSettings();
  if (!synthetic && context_->panel().InterceptKey(key_event))
    return true;
  // The engine-owned switcher can apply settings synchronously and show
  // failures in its own menu. It runs before iterating schema components.
  ProcessResult ret = switcher_ ? switcher_->ProcessKeyEvent(key_event) : kNoop;
  SettingDispatch dispatch(*this);
  if (ret == kAccepted)
    return true;
  if (ret != kRejected) {
    for (auto& entry : processors_) {
      if (!entry.enabled)
        continue;
      ret = entry.component->ProcessKeyEvent(key_event);
      if (ret == kRejected)
        break;
      if (ret == kAccepted)
        return true;
    }
  }
  // record unhandled keys, eg. spaces, numbers, bksp's.
  // skip internal synthetic key events which won't reach the client app.
  if (!synthetic) {
    context_->commit_history().Push(key_event);
  }
  // post-processing
  for (auto& processor : post_processors_) {
    ret = processor->ProcessKeyEvent(key_event);
    if (ret == kRejected)
      break;
    if (ret == kAccepted)
      return true;
  }
  // notify interested parties
  context_->unhandled_key_notifier()(context_.get(), key_event);
  return false;
}

void ConcreteEngine::OnContextUpdate(Context* ctx) {
  if (!ctx)
    return;
  Compose(ctx);
}

void ConcreteEngine::RefreshOptionComponents(Context* ctx, bool recompose) {
  code_choices_current_ = false;
  UpdateComponentConditions(processors_, ctx);
  UpdateComponentConditions(segmentors_, ctx);
  UpdateComponentConditions(translators_, ctx);
  UpdateComponentConditions(filters_, ctx);
  if (code_choice_layers_requested_)
    RefreshCodeChoiceLayerCaches();
  if (ctx->IsComposing() && !ctx->RefreshNonConfirmedComposition() && recompose)
    ctx->update_notifier()(ctx);
}

void ConcreteEngine::NotifyOption(Context* ctx, const string& option) {
  const bool on = ctx->get_option(option);
  message_sink_("option", on ? option : "!" + option);
}

void ConcreteEngine::OnOptionUpdate(Context* ctx, const string& option) {
  if (!ctx || applying_switch_)
    return;
  LOG(INFO) << "updated option: " << option;
  RefreshOptionComponents(ctx);
  NotifyOption(ctx, option);
}

static void RestoreRuntimeSettings(Config* config,
                                   Config* user,
                                   const string& schema_id,
                                   Context* context) {
  map<string, SettingGroupConfig> groups;
  if (!SettingGroupConfig::LoadGroups(config, &groups))
    return;
  context->SetSettingGroups(std::move(groups));
  const auto& settings = context->setting_groups();
  for (const auto& [group, setting] : settings) {
    if (!setting.linked())
      context->SetSettingValues(group,
                                setting.RestoreValues(user, schema_id, group));
  }
  auto read = [&](const string& id) {
    return context->setting_choices(id).front();
  };
  for (const auto& [group, setting] : settings) {
    if (!setting.expressions.empty()) {
      auto result = SettingGroupConfig::Resolve(settings, group, read);
      context->SetSettingValues(group, {result},
                                context->setting_choices(group));
    }
  }
}

void ConcreteEngine::InitializeRuntimeSettings() {
  RestoreRuntimeSettings(schema_->config(),
                         switcher_ ? switcher_->user_config() : nullptr,
                         schema_->schema_id(), context_.get());
}

void ConcreteEngine::OnPropertyUpdate(Context* ctx, const string& property) {
  if (!ctx)
    return;
  LOG(INFO) << "updated property: " << property;
  // notification
  string value = ctx->get_property(property);
  string msg(property + "=" + value);
  message_sink_("property", msg);
}

void ConcreteEngine::Compose(Context* ctx) {
  if (!ctx)
    return;
  SettingDispatch dispatch(*this);
  code_choices_current_ = false;
  Composition& comp = ctx->composition();
  const string active_input = ctx->input().substr(0, ctx->caret_pos());
  DLOG(INFO) << "active input: " << active_input;
  // Keep only the visible head of the immediately preceding unselected input.
  an<Candidate> previous;
  const bool was_at_end = composed_at_end_;
  composed_at_end_ = ctx->caret_pos() == ctx->input().size();
  if (was_at_end && composed_at_end_ && comp.size() == 1 &&
      comp.front().status == Segment::kGuess && comp.front().menu &&
      comp.front().menu->candidate_count() && !comp.front().menu->retired() &&
      !comp.front().auxiliary_suffix &&
      active_input.size() == comp.input().size() + 1 &&
      active_input.compare(0, comp.input().size(), comp.input()) == 0 &&
      std::isalpha(static_cast<unsigned char>(active_input.back()))) {
    previous = comp.front().GetCandidateAt(0);
  }
  comp.Reset(active_input);
  if (ctx->caret_pos() < ctx->input().length() &&
      ctx->caret_pos() == comp.GetConfirmedPosition()) {
    // translate one segment past caret pos.
    comp.Reset(ctx->input());
  }
  CalculateSegmentation(&comp);
  if (comp.empty() && ctx->panel().enabled())
    ctx->panel().Begin();
  TranslateSegments(&comp, previous);
  DLOG(INFO) << "composition: [" << comp.GetDebugText() << "]";
}

void ConcreteEngine::GetCodeChoices(vector<CodeChoice>* result) {
  if (!result)
    return;
  const auto& choices = CurrentCodeChoices().choices;
  result->assign(choices.begin(), choices.end());
}

void ConcreteEngine::GetCodeChoiceDetails(vector<CodeChoiceDetail>* result) {
  if (!result)
    return;
  result->clear();
  const auto& choices = CurrentCodeChoices().choices;
  for (const auto& choice : choices) {
    if (!choice.nested)
      result->push_back(choice);
  }
}

bool ConcreteEngine::HasCodeChoice(size_t start,
                                   size_t end,
                                   const string& replacement) {
  const auto& choices = CurrentCodeChoices().choices;
  return std::any_of(choices.begin(), choices.end(), [&](const auto& choice) {
    return choice.start == start && choice.end == end &&
           choice.replacement == replacement;
  });
}

namespace {
struct PreferredChoice {
  size_t start = 0;
  size_t end = 0;
  string reading;
};

PreferredChoice GetPreferredChoice(const Segment& segment, size_t start) {
  auto phrase = As<Phrase>(
      Candidate::GetGenuineCandidate(segment.GetSelectedCandidate()));
  if (phrase) {
    const auto spans = phrase->spans();
    const auto& vertices = spans.vertices();
    // The graph consumes leading delimiters as part of the next edge.
    const auto end = std::upper_bound(vertices.begin(), vertices.end(), start);
    if (end != vertices.begin() && end != vertices.end()) {
      return {*std::prev(end), *end,
              phrase->SyllableReading(std::prev(end) - vertices.begin())};
    }
  }
  return {};
}

bool IsRefinement(const CodeChoiceReadings& broad,
                  const CodeChoiceReadings& narrow,
                  bool allow_equivalent = false) {
  bool strict = false;
  bool has_target = false;
  for (size_t i = 0; i < broad.size(); ++i) {
    has_target |= !narrow[i].empty();
    strict |= narrow[i].size() < broad[i].size();
    if (!std::includes(broad[i].begin(), broad[i].end(), narrow[i].begin(),
                       narrow[i].end()))
      return false;
  }
  return has_target && (strict || allow_equivalent);
}

class ChoiceReadings {
 public:
  explicit ChoiceReadings(const vector<CodeChoiceDetailsProvider*>& providers)
      : providers_(providers) {}

  void Clear() { cache_.clear(); }

  const CodeChoiceReadings& operator()(const string& code) {
    auto [it, inserted] = cache_.try_emplace(code);
    if (inserted) {
      it->second.reserve(providers_.size());
      for (auto* provider : providers_)
        it->second.push_back(provider->CodeChoiceSyllables(code));
    }
    return it->second;
  }

 private:
  const vector<CodeChoiceDetailsProvider*>& providers_;
  map<string, CodeChoiceReadings> cache_;
};

void ReconcileCodeChoices(const string& input,
                          ChoiceReadings& lookup,
                          vector<CodeChoiceDetail>* choices) {
  choices->erase(
      std::remove_if(choices->begin(), choices->end(),
                     [&](CodeChoiceDetail& choice) {
                       const auto source_code = input.substr(
                           choice.start, choice.end - choice.start);
                       const auto& source = lookup(source_code);
                       const auto& target = lookup(choice.label);
                       if (!IsRefinement(source, target, choice.confirmation))
                         return true;
                       set<string> display;
                       for (const auto& syllables : target)
                         display.insert(syllables.begin(), syllables.end());
                       if (display.size() == 1) {
                         choice.display_code = *display.begin();
                       } else if (display.size() == 2) {
                         choice.display_code =
                             prism::CodeChoiceDisplay{*display.begin(),
                                                      *display.rbegin()}
                                 .Resolve(source_code);
                       } else {
                         choice.display_code.clear();
                       }
                       return false;
                     }),
      choices->end());
  for (auto& choice : *choices) {
    const auto& target = lookup(choice.label);
    if (choice.confirmation)
      continue;
    choice.nested =
        std::any_of(choices->begin(), choices->end(), [&](const auto& parent) {
          return choice.start == parent.start && choice.end == parent.end &&
                 (choice.additional_prefix || !parent.additional_prefix) &&
                 IsRefinement(lookup(parent.label), target);
        });
  }
}
void PreferCandidateReading(const string& input,
                            const Segment& segment,
                            const vector<CodeChoiceDetailsProvider*>& providers,
                            ChoiceReadings& lookup,
                            vector<CodeChoiceDetail>* choices) {
  if (choices->empty())
    return;
  const auto first = std::min_element(
      choices->begin(), choices->end(),
      [](const auto& a, const auto& b) { return a.start < b.start; });
  const auto preferred = GetPreferredChoice(segment, first->start);
  if (preferred.reading.empty() || preferred.end > input.size())
    return;
  for (size_t i = 0; i < providers.size(); ++i) {
    size_t begin = preferred.start;
    size_t end = preferred.end;
    if (const auto* options =
            dynamic_cast<const TranslatorOptions*>(providers[i])) {
      const auto& delimiters = options->delimiters();
      while (begin < end && delimiters.find(input[begin]) != string::npos)
        ++begin;
      while (end > begin && delimiters.find(input[end - 1]) != string::npos)
        --end;
    }
    if (first->start != begin)
      continue;
    for (auto& choice : *choices) {
      if (choice.start != begin || choice.end != end)
        continue;
      const auto& readings = lookup(choice.label)[i];
      choice.preferred |= std::binary_search(readings.begin(), readings.end(),
                                             preferred.reading);
    }
  }
}

// Edges refer to choices from the same original byte range. The child has
// its own replacement; its display alias is resolved against the parent code.
void LinkCodeChoices(const vector<CodeChoiceDetailsProvider*>& providers,
                     ChoiceReadings& readings,
                     CodeChoiceGraph* graph) {
  if (providers.empty() || graph->choices.size() < 2 ||
      std::none_of(graph->choices.begin(), graph->choices.end(),
                   [](const auto& choice) { return choice.nested; }))
    return;
  vector<Dictionary*> dictionaries;
  for (auto* provider : providers) {
    if (auto* prism = dynamic_cast<PrismCodeChoiceProvider*>(provider)) {
      if (auto* dict = prism->CodeChoiceDictionary())
        dictionaries.push_back(dict);
    }
  }
  // A script and a table translator can offer the same spelling with
  // different delimiters. Children must preserve their parent's framing.
  using Key = std::tuple<size_t, size_t, std::string_view, std::string_view,
                         std::string_view>;
  map<Key, size_t> indices;
  for (size_t i = 0; i < graph->choices.size(); ++i) {
    const auto& c = graph->choices[i];
    if (!c.dictionary_choice)
      continue;
    const std::string_view replacement(c.replacement);
    const auto at = replacement.find(c.label);
    if (at != std::string_view::npos)
      indices.emplace(Key{c.start, c.end, replacement.substr(0, at), c.label,
                          replacement.substr(at + c.label.size())},
                      i);
  }
  for (const auto& [key, parent_index] : indices) {
    const auto& parent = graph->choices[parent_index];
    auto child_key = [&](std::string_view label) {
      auto result = key;
      std::get<3>(result) = label;
      return result;
    };
    vector<CodeChoiceDetail> combined;
    for (auto* dict : dictionaries) {
      prism::CodeChoiceLayer scratch;
      const auto* layer = dict->QueryCodeChoiceLayer(parent.label, &scratch);
      if (!layer)
        continue;
      for (const auto& item : *layer) {
        const auto child = indices.find(child_key(item.code));
        if (item.code == parent.label || child == indices.end())
          continue;
        if (providers.size() == 1) {
          if (!item.nested)
            graph->relations.push_back({parent_index, child->second,
                                        item.display.Resolve(parent.label)});
        } else {
          combined.push_back({{0, parent.label.size(), item.code, {}},
                              {},
                              item.nested,
                              false,
                              item.confirmation});
        }
      }
    }
    if (!combined.empty()) {
      ReconcileCodeChoices(parent.label, readings, &combined);
      set<string> linked;
      for (const auto& item : combined) {
        if (!item.nested && linked.insert(item.label).second)
          graph->relations.push_back({parent_index,
                                      indices.at(child_key(item.label)),
                                      item.display_code});
      }
    }
  }
}
}  // namespace

const CodeChoiceGraph& ConcreteEngine::CurrentCodeChoices(size_t from,
                                                          bool final_only) {
  static const CodeChoiceGraph empty;
  const auto& input = context_->input();
  const size_t caret = context_->caret_pos();
  if (context_->get_option("ascii_mode") || active_engine() != this ||
      from >= caret)
    return empty;
  if (code_choices_current_ && from == code_choice_offset_ &&
      final_only == code_choices_are_final_)
    return code_choice_graph_;
  // This method returns a reference to the engine's graph.
  SettingDispatch dispatch(*this, false);
  code_choices_current_ = false;
  auto& choices = code_choice_graph_.choices;
  choices.clear();
  code_choice_graph_.relations.clear();
  vector<CodeChoiceDetailsProvider*> providers;
  ChoiceReadings readings(providers);
  for (const auto& segment : context_->composition()) {
    if (segment.status >= Segment::kSelected || segment.start >= caret ||
        segment.end > caret || segment.end <= from || segment.auxiliary_suffix)
      continue;
    const auto code = input.substr(segment.start, segment.end - segment.start);
    providers.clear();
    vector<CodeChoiceDetail> dictionary_choices;
    for (auto& entry : translators_) {
      if (!entry.enabled || !entry.component)
        continue;
      if (auto* const provider =
              dynamic_cast<CodeChoiceDetailsProvider*>(entry.component.get())) {
        if (!provider->AppliesToCodeChoice(segment))
          continue;
        auto* prism = dynamic_cast<PrismCodeChoiceProvider*>(provider);
        const auto before = dictionary_choices.size();
        if (prism && from > segment.start)
          prism->GetCodeChoiceDetailsFrom(code, segment, from,
                                          &dictionary_choices);
        else
          provider->GetCodeChoiceDetails(code, segment, &dictionary_choices);
        providers.push_back(provider);
        if (final_only && prism) {
          for (size_t i = before; i < dictionary_choices.size(); ++i)
            dictionary_choices[i].dictionary_choice = true;
        }
      } else {
        vector<CodeChoice> extra;
        entry.component->GetCodeChoices(code, segment, &extra);
        for (auto& choice : extra) {
          if (choice.start >= from)
            choices.push_back({std::move(choice), {}});
        }
      }
    }
    dictionary_choices.erase(
        std::remove_if(
            dictionary_choices.begin(), dictionary_choices.end(),
            [from](const auto& choice) { return choice.start < from; }),
        dictionary_choices.end());
    if (providers.size() > 1)
      ReconcileCodeChoices(input, readings, &dictionary_choices);
    if (providers.size() > 1 || from)
      PreferCandidateReading(input, segment, providers, readings,
                             &dictionary_choices);
    std::move(dictionary_choices.begin(), dictionary_choices.end(),
              std::back_inserter(choices));
    if (!choices.empty())
      break;
    // The next segment may use entirely different dictionaries.
    readings.Clear();
  }
  auto key = [](const CodeChoice& choice) {
    return std::tie(choice.start, choice.end, choice.label, choice.replacement);
  };
  std::sort(choices.begin(), choices.end(),
            [&](const CodeChoice& a, const CodeChoice& b) {
              if (a.start == b.start && a.end != b.end)
                return a.end > b.end;
              return key(a) < key(b);
            });
  if (!choices.empty()) {
    const size_t first = choices.front().start;
    auto last = std::find_if(
        choices.begin(), choices.end(),
        [first](const auto& choice) { return choice.start != first; });
    auto unique_end = choices.begin();
    for (auto it = choices.begin(); it != last; ++it) {
      if (unique_end != choices.begin() &&
          key(*std::prev(unique_end)) == key(*it)) {
        auto& previous = *std::prev(unique_end);
        if (previous.display_code != it->display_code)
          previous.display_code.clear();
        previous.nested &= it->nested;
        previous.additional_prefix &= it->additional_prefix;
        previous.confirmation |= it->confirmation;
        previous.preferred |= it->preferred;
        previous.dictionary_choice |= it->dictionary_choice;
        previous.abbreviated |= it->abbreviated;
      } else {
        if (unique_end != it)
          *unique_end = std::move(*it);
        ++unique_end;
      }
    }
    choices.erase(unique_end, choices.end());
    std::stable_partition(
        choices.begin(), choices.end(),
        [](const auto& choice) { return !choice.additional_prefix; });
    std::stable_partition(
        choices.begin(), choices.end(), [](const auto& choice) {
          return choice.confirmation && !choice.additional_prefix;
        });
    std::stable_partition(
        choices.begin(), choices.end(),
        [](const auto& choice) { return choice.preferred && !choice.nested; });
  }
  if (final_only) {
    LinkCodeChoices(providers, readings, &code_choice_graph_);
    SelectFinalCodeChoices(
        code_choice_graph_, input,
        code_choice_format_ ? &*code_choice_format_ : nullptr,
        std::ref(readings));
  }
  code_choice_offset_ = from;
  code_choices_are_final_ = final_only;
  code_choices_current_ = true;
  return code_choice_graph_;
}

void ConcreteEngine::CalculateSegmentation(Segmentation* segments) {
  DLOG(INFO) << "CalculateSegmentation, segments: " << segments->size()
             << ", finished? " << segments->HasFinishedSegmentation();
  while (!segments->HasFinishedSegmentation()) {
    size_t start_pos = segments->GetCurrentStartPosition();
    size_t end_pos = segments->GetCurrentEndPosition();
    DLOG(INFO) << "start pos: " << start_pos;
    DLOG(INFO) << "end pos: " << end_pos;
    // recognize a segment by calling the segmentors in turn
    for (auto& entry : segmentors_) {
      if (!entry.enabled)
        continue;
      if (!entry.component->Proceed(segments))
        break;
    }
    DLOG(INFO) << "segmentation: " << *segments;
    // no advancement
    if (start_pos == segments->GetCurrentEndPosition())
      break;
    // only one segment is allowed past caret pos, which is the segment
    // immediately after the caret.
    if (start_pos >= context_->caret_pos())
      break;
    // move onto the next segment...
    if (!segments->HasFinishedSegmentation())
      segments->Forward();
  }
  // start an empty segment only at the end of a confirmed composition.
  if (!segments->empty() && !segments->back().HasTag("placeholder"))
    segments->Trim();
  if (!segments->empty() && segments->back().status >= Segment::kSelected)
    segments->Forward();
}

void ConcreteEngine::TranslateSegments(Segmentation* segments,
                                       const an<Candidate>& previous) {
  DLOG(INFO) << "TranslateSegments: " << *segments;
  for (Segment& segment : *segments) {
    DLOG(INFO) << "segment [" << segment.start << ", " << segment.end
               << "), status: " << segment.status;
    if (segment.status >= Segment::kGuess)
      continue;
    size_t len = segment.end - segment.start;
    string input = segments->input().substr(segment.start, len);
    DLOG(INFO) << "translating segment: [" << input << "]";
    if (&segment == &segments->back())
      context_->panel().Begin();
    auto menu = New<Menu>();
    for (auto& entry : translators_) {
      if (!entry.enabled || (segment.auxiliary_suffix &&
                             !entry.component->SupportsAuxiliarySuffix()))
        continue;
      auto translation = entry.component->Query(input, segment);
      if (!translation)
        continue;
      if (translation->exhausted()) {
        DLOG(INFO) << entry.component->name_space()
                   << " made a futile translation.";
        continue;
      }
      menu->AddTranslation(translation);
    }
    for (auto& entry : filters_) {
      if (entry.enabled && entry.component->AppliesToSegment(&segment)) {
        menu->AddFilter(entry.component.get());
      }
    }
    segment.status = Segment::kGuess;
    segment.menu = menu;
    segment.selected_index = 0;
    if (previous && segments->size() == 1 && !segment.auxiliary_suffix &&
        segment.end == segments->input().size())
      menu->YieldRepeatedAuxHead(previous, segment.end);
    if (&segment == &segments->back())
      context_->panel().Refresh();
  }
}

void ConcreteEngine::FormatText(string* text) {
  if (formatters_.empty())
    return;
  DLOG(INFO) << "applying formatters.";
  for (auto& formatter : formatters_) {
    formatter->Format(text);
  }
}

void ConcreteEngine::CommitText(string text) {
  context_->commit_history().Push(CommitRecord{"raw", text});
  FormatText(&text);
  DLOG(INFO) << "committing text: " << text;
  sink_(text);
}

void ConcreteEngine::OnCommit(Context* ctx) {
  code_choices_current_ = false;
  context_->commit_history().Push(ctx->composition(), ctx->input());
  string text = ctx->GetCommitText();
  FormatText(&text);
  DLOG(INFO) << "committing composition: " << text;
  sink_(text);
}

void ConcreteEngine::OnSelect(Context* ctx) {
  code_choices_current_ = false;
  Segment& seg(ctx->composition().back());
  ctx->panel().Begin();
  seg.Close();
  if (seg.end == ctx->input().length()) {
    // composition has finished
    seg.status = Segment::kConfirmed;
    // strategy one: commit directly;
    // strategy two: continue composing with another empty segment.
    if (ctx->get_option("_auto_commit"))
      ctx->Commit();
    else
      ctx->composition().Forward();
  } else {
    bool reached_caret_pos = (seg.end >= ctx->caret_pos());
    ctx->composition().Forward();
    if (reached_caret_pos) {
      // finished converting current segment
      // move caret to the end of input
      ctx->set_caret_pos(ctx->input().length());
    } else {
      Compose(ctx);
    }
  }
}

void ConcreteEngine::ApplySchema(Schema* schema) {
  if (!schema)
    return;
  SettingDispatch dispatch(*this);
  pending_settings_.clear();
  if (switcher_ && switcher_->active())
    switcher_->Deactivate();
  code_choices_current_ = false;
  context_->composition().clear();
  // 支持 this->schema() 原位重新加載
  if (schema != schema_.get()) {
    schema_.reset(schema);
  }
  context_->Clear();
  context_->ClearTransientOptions();
  InitializeComponents();
  if (code_choice_layers_requested_)
    RefreshCodeChoiceLayerCaches();
  switcher_->SetActiveSchema(schema_->schema_id());
  message_sink_("schema", schema_->schema_id() + "/" + schema_->schema_name());
}

// Helper template function to create components
inline bool HasOnlyKeys(ConfigMap* map, const set<string>& allowed_keys) {
  if (!map)
    return false;
  for (auto& it : *map) {
    if (allowed_keys.find(it.first) == allowed_keys.end())
      return false;
  }
  return true;
}

inline bool HasExactKeys(ConfigMap* map, const set<string>& expected_keys) {
  if (!map)
    return false;
  size_t key_count = 0;
  for (auto it = map->begin(); it != map->end(); ++it)
    ++key_count;
  if (key_count != expected_keys.size())
    return false;
  return HasOnlyKeys(map, expected_keys);
}

constexpr int kMaxConditionDepth = 32;

inline bool ParseCondition(const an<ConfigItem>& item,
                           Condition* condition,
                           int depth = 0) {
  if (!condition || depth > kMaxConditionDepth)
    return false;

  if (auto value = As<ConfigValue>(item)) {
    string option = value->str();
    if (option.empty())
      return false;
    condition->type = Condition::kOption;
    condition->expected_value = true;
    if (option[0] == '!') {
      condition->expected_value = false;
      option.erase(0, 1);
    }
    if (option.empty())
      return false;
    condition->option_name = option;
    condition->children.clear();
    return true;
  }

  auto map = As<ConfigMap>(item);
  if (!map)
    return false;

  // Explicit option conditions are useful when a boolean value is needed.
  if (map->HasKey("option")) {
    if (!HasExactKeys(map.get(), {"option", "value"}))
      return false;
    auto option = map->GetValue("option");
    auto value = map->GetValue("value");
    if (!option || option->str().empty() || !value ||
        !value->GetBool(&condition->expected_value))
      return false;
    condition->type = Condition::kOption;
    condition->option_name = option->str();
    condition->children.clear();
    return true;
  }

  string operation;
  Condition::Type type = Condition::kOption;
  if (map->HasKey("all_of")) {
    operation = "all_of";
    type = Condition::kAllOf;
  } else if (map->HasKey("any_of")) {
    operation = "any_of";
    type = Condition::kAnyOf;
  } else if (map->HasKey("none_of")) {
    operation = "none_of";
    type = Condition::kNoneOf;
  } else {
    return false;
  }
  if (!HasExactKeys(map.get(), {operation}))
    return false;

  auto list = As<ConfigList>(map->Get(operation));
  if (!list || list->empty())
    return false;
  condition->type = type;
  condition->option_name.clear();
  condition->children.clear();
  for (size_t i = 0; i < list->size(); ++i) {
    Condition child;
    if (!ParseCondition(list->GetAt(i), &child, depth + 1))
      return false;
    condition->children.push_back(child);
  }
  return true;
}

template <typename T>
inline bool ParseComponentSpec(const an<ConfigItem>& item,
                               string* prescription,
                               ComponentEntry<T>* entry) {
  if (auto value = As<ConfigValue>(item)) {
    *prescription = value->str();
    return true;
  }

  auto map = As<ConfigMap>(item);
  if (!map || !HasOnlyKeys(map.get(), {"name", "when"}))
    return false;

  auto name = map->GetValue("name");
  if (!name || name->str().empty())
    return false;
  *prescription = name->str();

  auto when_node = map->Get("when");
  if (!when_node)
    return true;
  if (!ParseCondition(when_node, &entry->condition))
    return false;
  entry->has_condition = true;
  return true;
}

void Engine::PrepareSchemaResources(Schema* schema,
                                    vector<an<void>>* pins,
                                    bool prepare_code_choice_layers,
                                    const function<bool()>& cancelled) {
  Config* config = schema ? schema->config() : nullptr;
  if (!config)
    return;
  auto* user_component = Config::Require("user_config");
  the<Config> user(user_component ? user_component->Create("user") : nullptr);
  Context preview;
  const bool bind_preview = !config->has_runtime_settings();
  if (bind_preview) {
    RestoreRuntimeSettings(config, user.get(), schema->schema_id(), &preview);
    config->BindRuntimeSettings(&preview);
  }
  BOOST_SCOPE_EXIT_ALL(&) {
    if (bind_preview)
      config->BindRuntimeSettings(nullptr);
  };
  set<string> dictionaries;
  set<string> auxiliary;
  set<string> rewrites;
  bool grammar = false;
  // Isolate optional resource failures. Collect only mappings associated
  // with a successfully retained object; keep actual load order.
  auto prepare = [&](const string& label, auto loader) {
    if (cancelled && cancelled())
      return;
    try {
      vector<path> files;
      an<void> pin;
      {
        ReadOnlyResourceCollector collector(&files);
        pin = loader();
      }
      if (!pin)
        return;
      for (const auto& file : files)
        ReadOnlyResourceCollector::Record(file);
      pins->push_back(std::move(pin));
    } catch (const std::exception& ex) {
      LOG(WARNING) << "prewarm '" << label << "' failed: " << ex.what();
    } catch (...) {
      LOG(WARNING) << "prewarm '" << label << "' failed.";
    }
  };
  auto add_rewrite = [&](const string& name_space) {
    string data;
    if (config->GetString(name_space + "/data", &data) &&
        ResolveResourceReference(config, "rewrite", &data) && !data.empty())
      rewrites.insert(data);
  };
  auto prepare_dictionary = [&](const string& ns, bool choices) {
    if (!dictionaries.insert(ns).second)
      return;
    string name;
    auto* factory = Dictionary::Require("dictionary");
    if (factory && config->GetString(ns + "/dictionary", &name) &&
        ResolveResourceReference(config, "dictionary", &name) &&
        !name.empty()) {
      prepare(name, [&]() -> an<void> {
        an<Dictionary> dict(factory->Create(Ticket(schema, ns)));
        if (!dict || !dict->Load())
          return nullptr;
        if (choices && dict->prism()->HasCodeChoices()) {
          try {
            vector<string> fuzzy;
            if (auto list = config->GetList(ns + "/fuzzy")) {
              for (const auto& item : *list)
                if (auto value = As<ConfigValue>(item))
                  fuzzy.push_back(value->str());
            }
            dict->SetFuzzyTypes(fuzzy);
            dict->PrepareCodeChoiceLayers(cancelled);
          } catch (const std::exception& ex) {
            LOG(WARNING) << "code choice prewarm '" << ns
                         << "' failed: " << ex.what();
          }
        }
        return dict;
      });
    }
    string charset;
    if (config->GetString(ns + "/charset", &charset))
      add_rewrite(charset);
  };
  if (auto list = config->GetList("engine/translators")) {
    for (const auto& item : *list) {
      string prescription;
      ComponentEntry<Translator> entry;
      if (!ParseComponentSpec(item, &prescription, &entry))
        continue;
      Ticket ticket(nullptr, "translator", prescription);
      // Reverse lookup is intentionally lazy, and plugin translators may have
      // side effects. Never construct a translator or open a UserDB here.
      const bool scripted = ticket.klass == "script_translator";
      if (!scripted && ticket.klass != "english_translator" &&
          ticket.klass != "table_translator")
        continue;
      const auto& ns = ticket.name_space;
      prepare_dictionary(
          ns, prepare_code_choice_layers &&
                  (!scripted || !config->GetList(ns + "/canonicalize")));
      if (scripted) {
        vector<WordSourceConfig> sources;
        if (LoadWordSources(config, ns, &sources)) {
          for (const auto& source : sources)
            prepare_dictionary(source.name_space, false);
        }
        grammar = true;
        string aux;
        if (config->GetString(ns + "/aux", &aux) &&
            ResolveResourceReference(config, "auxiliary", &aux) && !aux.empty())
          auxiliary.insert(aux);
      } else {
        bool sentence = true;
        bool completion = false;
        bool contextual = false;
        config->GetBool(ns + "/enable_sentence", &sentence);
        config->GetBool(ns + "/sentence_over_completion", &completion);
        config->GetBool(ns + "/contextual_suggestions", &contextual);
        grammar = grammar || sentence || completion || contextual;
      }
    }
  }
  if (auto list = config->GetList("engine/filters")) {
    for (const auto& item : *list) {
      string prescription;
      ComponentEntry<Filter> entry;
      if (!ParseComponentSpec(item, &prescription, &entry))
        continue;
      Ticket ticket(nullptr, "filter", prescription);
      if (ticket.klass == "rewriter") {
        const string ns =
            ticket.name_space == "filter" ? "rewriter" : ticket.name_space;
        add_rewrite(ns);
      }
    }
  }
  string language;
  if (grammar && config->GetString("grammar/language", &language) &&
      !language.empty()) {
    if (auto* factory = Grammar::Require("grammar")) {
      // The grammar plugin itself resolves its model (.dlm, .gram, etc.).
      prepare(language, [&]() -> an<void> {
        return an<Grammar>(factory->Create(config));
      });
    }
  }
  for (const auto& name : auxiliary) {
    prepare(name,
            [&]() -> an<void> { return AuxiliaryBinding::Open(config, name); });
  }
  for (const auto& name : rewrites) {
    prepare(name, [&]() -> an<void> {
      auto resource = RewriteResource::Require(name);
      return resource && resource->Acquire() ? resource : nullptr;
    });
  }
}

template <typename T>
bool CreateComponent(Engine* engine,
                     Config* config,
                     const string& component_type,
                     ComponentEntry<T>& entry) {
  Ticket ticket{engine, component_type, entry.prescription};
  auto* factory = T::Require(ticket.klass);
  if (!factory) {
    LOG(ERROR) << "error creating " << component_type << ": '" << ticket.klass
               << "'";
    return false;
  }
  const auto start = std::chrono::steady_clock::now();
  an<T> instance;
  auto reads = config->TrackSettingReads(
      [&] { instance.reset(factory->Create(ticket)); });
  const auto cost_us = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
  LOG(INFO) << "[ComponentTiming] type=" << component_type << " prescription='"
            << entry.prescription << "'"
            << " class='" << ticket.klass << "'"
            << " namespace='" << ticket.name_space << "'"
            << " cost_us=" << cost_us << " cost_ms=" << cost_us / 1000.0
            << " success=" << (instance != nullptr);
  if (!instance) {
    LOG(ERROR) << "error creating " << component_type << " from ticket: '"
               << ticket.klass << "'";
    return false;
  }
  entry.component = std::move(instance);
  entry.setting_reads = std::move(reads);
  UpdateComponentEnabled(entry, engine->context());
  return true;
}

template <typename T>
bool CreateComponentsFromList(Engine* engine,
                              Config* config,
                              const string& component_type,
                              vector<ComponentEntry<T>>& target,
                              Config::SettingReads& setting_reads,
                              bool strict = false) {
  const string path = "engine/" + component_type + "s";
  an<ConfigList> list;
  setting_reads =
      config->TrackSettingReads([&] { list = config->GetList(path); });
  if (!list)
    return !strict || config->IsNull(path);
  for (size_t i = 0; i < list->size(); ++i) {
    ComponentEntry<T> entry;
    if (!ParseComponentSpec<T>(list->GetAt(i), &entry.prescription, &entry)) {
      LOG(ERROR) << "invalid " << component_type << " prescription at index "
                 << i << " in '" << path << "'";
      if (strict)
        return false;
      continue;
    }
    if (CreateComponent(engine, config, component_type, entry))
      target.push_back(std::move(entry));
    else if (strict)
      return false;
  }
  return true;
}

static bool PrepareMemoryReplacements(
    const vector<ComponentEntry<Translator>>& previous,
    const vector<ComponentEntry<Translator>>& next,
    vector<pair<Memory*, Memory*>>& retired) {
  set<Translator*> used;
  for (const auto& entry : previous)
    used.insert(entry.component.get());

  for (const auto& entry : previous) {
    auto* memory = dynamic_cast<Memory*>(entry.component.get());
    if (!memory || std::any_of(next.begin(), next.end(), [&](const auto& item) {
          return item.component == entry.component;
        }))
      continue;
    auto replacement =
        std::find_if(next.begin(), next.end(), [&](const auto& item) {
          return item.prescription == entry.prescription &&
                 !used.count(item.component.get());
        });
    Memory* successor = nullptr;
    if (replacement != next.end()) {
      used.insert(replacement->component.get());
      successor = dynamic_cast<Memory*>(replacement->component.get());
      if (successor) {
        if (memory->dict() && memory->dict()->loaded() &&
            (!successor->dict() || !successor->dict()->loaded()))
          return false;
        successor->InheritSelectedPhrases(*memory);
      }
    }
    retired.emplace_back(memory, successor);
  }
  return true;
}

void ConcreteEngine::FlushPendingSettings() {
  if (setting_dispatch_depth_ || flushing_settings_ || Menu::IsPreparing())
    return;
  flushing_settings_ = true;
  BOOST_SCOPE_EXIT_ALL(&) {
    flushing_settings_ = false;
  };
  auto pending = std::exchange(pending_settings_, {});
  auto* schema = schema_.get();
  for (auto& [group, values] : pending) {
    if (schema_.get() != schema)
      break;
    try {
      if (!SelectConfiguredSetting(group, std::move(values)))
        LOG(WARNING) << "could not apply deferred setting '" << group << "'";
    } catch (const std::exception& e) {
      LOG(ERROR) << "cannot apply deferred setting '" << group
                 << "': " << e.what();
    }
  }
}

bool ConcreteEngine::SelectConfiguredSetting(const string& group,
                                             vector<string> values) {
  if (!pending_settings_.empty())
    FlushPendingSettings();
  const auto& groups = context_->setting_groups();
  auto found = groups.find(group);
  if (found == groups.end() || found->second.fixed ||
      !found->second.Normalize(&values))
    return false;
  if (setting_dispatch_depth_ || Menu::IsPreparing()) {
    pending_settings_.emplace_back(group, std::move(values));
    return true;
  }
  SettingDispatch dispatch(*this);
  auto* user = switcher_ ? switcher_->user_config() : nullptr;
  auto save = [&] {
    return found->second.SaveValues(user, schema_->schema_id(), group, values);
  };

  auto* config = schema_->config();
  map<string, Context::SettingSelection> proposed;
  auto swap_selections = [&] {
    for (auto& [id, selection] : proposed)
      context_->SwapSettingSelection(id, selection);
  };
  auto depends = [&](const Config::SettingReads& reads) {
    for (const auto& entry : proposed) {
      if (reads && reads->count(entry.first))
        return true;
    }
    return false;
  };
  std::optional<decltype(processors_)> processors;
  std::optional<decltype(segmentors_)> segmentors;
  std::optional<decltype(translators_)> translators;
  std::optional<decltype(filters_)> filters;
  vector<pair<Memory*, Memory*>> retired_memories;
  an<Translation> retained_providers;
  bool recompose = false;
  map<string, Config::SettingReads> list_reads;
  auto stage = [&](const string& type, const auto& current, auto& next) {
    if (depends(component_list_setting_reads_.at(type))) {
      next.emplace();
      return CreateComponentsFromList(this, config, type, *next,
                                      list_reads[type], true);
    }
    for (size_t i = 0; i < current.size(); ++i) {
      if (!depends(current[i].setting_reads))
        continue;
      if (!next)
        next = current;
      if (!CreateComponent(this, config, type, (*next)[i]))
        return false;
    }
    return true;
  };
  try {
    if (context_->setting_choices(group) == values)
      return save();
    auto read = [&](const string& id) {
      return id == group ? values.front()
                         : context_->setting_choices(id).front();
    };
    for (const auto& [id, setting] : groups) {
      if (setting.expressions.empty()) {
        if (id == group)
          proposed[id] = {values, setting.MakeConfigItem(values, true), {}};
        continue;
      }
      vector<string> result{SettingGroupConfig::Resolve(groups, id, read)};
      if (id != group && result == context_->setting_values(id))
        continue;
      auto& selection = proposed[id];
      selection.values = result;
      selection.item = setting.MakeConfigItem(result, true);
      if (!setting.linked())
        selection.choices =
            id == group ? values : context_->setting_choices(id);
    }
    for (const auto& entry : translators_) {
      for (const auto& [id, selection] : proposed) {
        if (!entry.component->PrepareSetting(id, selection.values))
          return false;
      }
    }
    const bool replace_translators =
        depends(component_list_setting_reads_.at("translator"));
    for (const auto& entry : translators_) {
      if ((replace_translators || depends(entry.setting_reads)) &&
          !entry.component->PrepareForReload())
        return false;
    }
    {
      // Let new components read the proposed selection while the old
      // components and persisted settings still belong to the session.
      swap_selections();
      BOOST_SCOPE_EXIT_ALL(&) {
        swap_selections();
      };
      if (!stage("processor", processors_, processors) ||
          !stage("segmentor", segmentors_, segmentors) ||
          !stage("translator", translators_, translators) ||
          !stage("filter", filters_, filters))
        return false;
    }
    if (translators && !PrepareMemoryReplacements(translators_, *translators,
                                                  retired_memories))
      return false;
    recompose =
        (segmentors || translators || filters) && context_->IsComposing();
    if (recompose &&
        std::any_of(context_->composition().begin(),
                    context_->composition().end(), [](const Segment& segment) {
                      return segment.status >= Segment::kSelected &&
                             segment.menu && !segment.menu->retired();
                    })) {
      vector<an<void>> providers;
      providers.reserve(translators_.size() + filters_.size());
      for (const auto& entry : translators_)
        providers.push_back(entry.component);
      for (const auto& entry : filters_)
        providers.push_back(entry.component);
      retained_providers = Menu::RetainProviders(std::move(providers));
    }
    if (!save())
      return false;
  } catch (const std::exception& e) {
    LOG(ERROR) << "cannot apply setting '" << group << "': " << e.what();
    return false;
  }

  // Discard only the unconfirmed candidates. Selected candidates can still
  // use the old providers for their language and syllable information.
  if (recompose)
    context_->ClearNonConfirmedComposition();
  if (retained_providers) {
    for (const auto& segment : context_->composition()) {
      if (segment.status >= Segment::kSelected && segment.menu)
        segment.menu->Retire(retained_providers);
    }
  }
  for (auto [previous, replacement] : retired_memories)
    previous->Retire(replacement);
  swap_selections();
  if (processors)
    processors_ = std::move(*processors);
  if (segmentors)
    segmentors_ = std::move(*segmentors);
  if (translators)
    translators_ = std::move(*translators);
  if (filters)
    filters_ = std::move(*filters);
  for (auto& [type, reads] : list_reads)
    component_list_setting_reads_.at(type) = std::move(reads);
  try {
    if (depends(schema_setting_reads_))
      ReadSchemaConfig(config);
    RefreshOptionComponents(context_.get(), recompose);
  } catch (const std::exception& e) {
    context_->ClearNonConfirmedComposition();
    LOG(ERROR) << "setting '" << group
               << "' saved, but refreshing composition failed: " << e.what();
  }
  message_sink_("setting", group);
  return true;
}

void ConcreteEngine::ReadSchemaConfig(Config* config) {
  schema_setting_reads_ = config->TrackSettingReads([&] {
    schema_->FetchUsefulConfigItems();
    code_choice_format_.reset();
    if (auto rules = config->GetList("speller/code_choice_format");
        rules && rules->size()) {
      Projection format;
      if (format.Load(rules))
        code_choice_format_ = std::move(format);
    }
  });
}

void ConcreteEngine::InitializeComponents() {
  SettingDispatch dispatch(*this);
  processors_.clear();
  segmentors_.clear();
  translators_.clear();
  filters_.clear();
  formatters_.clear();
  post_processors_.clear();
  component_list_setting_reads_.clear();
  schema_setting_reads_.reset();
  code_choice_format_.reset();
  context_->ClearSettings();
  context_->ClearSchemaOptions(schema_switches_);
  schema_switches_.clear();

  if (switcher_ && schema_->schema_id() == ".default") {
    if (Schema* schema = switcher_->CreateSchema()) {
      schema_.reset(schema);
    }
  }

  Config* config = schema_->config();
  if (!config)
    return;

  InitializeRuntimeSettings();
  config->BindRuntimeSettings(context_.get());
  ReadSchemaConfig(config);
  InitializeOptions();

  CreateComponentsFromList(this, config, "processor", processors_,
                           component_list_setting_reads_["processor"]);
  CreateComponentsFromList(this, config, "segmentor", segmentors_,
                           component_list_setting_reads_["segmentor"]);
  CreateComponentsFromList(this, config, "translator", translators_,
                           component_list_setting_reads_["translator"]);
  CreateComponentsFromList(this, config, "filter", filters_,
                           component_list_setting_reads_["filter"]);
  // create formatters
  auto* c_formatter = Formatter::Require("shape_formatter");
  if (c_formatter) {
    an<Formatter> f(c_formatter->Create(Ticket(this)));
    if (f) {
      formatters_.push_back(f);
    } else {
      LOG(WARNING) << "failed to create shape_formatter.";
    }
  } else {
    LOG(WARNING) << "shape_formatter not available.";
  }
  // create post-processors
  auto* c_processor = Processor::Require("shape_processor");
  if (c_processor) {
    an<Processor> p(c_processor->Create(Ticket(this)));
    if (p) {
      post_processors_.push_back(p);
    } else {
      LOG(WARNING) << "failed to create shape_processor.";
    }
  } else {
    LOG(WARNING) << "shape_processor not available.";
  }
}

namespace {

using SwitchOption = Switches::SwitchOption;

vector<SwitchOption> GetMembers(Switches& switches, const SwitchOption& first) {
  vector<SwitchOption> members;
  switches.FindOption([&](SwitchOption option) {
    if (option.switch_index == first.switch_index)
      members.push_back(std::move(option));
    return Switches::kContinue;
  });
  return members;
}

bool PublicSwitchName(const string& name) {
  return !name.empty() && name.front() != '_' && name.find('/') == string::npos;
}

string SwitchPath(const string& schema, const string& option) {
  return "var/schema_options/" + schema + "/" + option;
}

bool SaveSwitchValues(Config* user,
                      const string& schema,
                      const vector<SwitchOption>& members,
                      const vector<bool>& values) {
  if (!user)
    return false;
  bool changed = false;
  for (size_t i = 0; i < members.size(); ++i) {
    const string path = SwitchPath(schema, members[i].option_name);
    bool old = false;
    if (user->GetBool(path, &old) && old == values[i])
      continue;
    if (!user->SetBool(path, values[i]))
      LOG(ERROR) << "cannot save switch: " << path;
    else
      changed = true;
  }
  return changed;
}

}  // namespace

void ConcreteEngine::InitializeOptions() {
  Config* config = schema_->config();
  if (!config)
    return;
  auto* user = switcher_ ? switcher_->user_config() : nullptr;
  const auto& schema_id = schema_->schema_id();
  Switches switches(config);
  bool changed = false;
  vector<vector<SwitchOption>> groups;
  switches.FindOption([&](SwitchOption option) {
    if (groups.empty() ||
        groups.back().front().switch_index != option.switch_index)
      groups.emplace_back();
    groups.back().push_back(std::move(option));
    return Switches::kContinue;
  });
  for (const auto& members : groups) {
    const auto& first = members.front();
    bool public_names = true;
    for (const auto& member : members) {
      public_names &= PublicSwitchName(member.option_name);
      if (!member.option_name.empty())
        schema_switches_.insert(member.option_name);
    }
    const bool radio = first.type == Switches::kRadioGroup;
    const bool remember = first.reset_value < 0 && public_names &&
                          !schema_id.empty() &&
                          schema_id.find('/') == string::npos;
    vector<bool> values(members.size(), false);
    bool has_saved_value = false;
    if (remember && user) {
      for (size_t i = 0; i < members.size(); ++i) {
        bool saved = false;
        if (user->GetBool(SwitchPath(schema_id, members[i].option_name),
                          &saved)) {
          values[i] = saved;
          has_saved_value = true;
        }
      }
    }
    if (radio) {
      size_t selected = 0;
      if (first.reset_value >= 0) {
        if (static_cast<size_t>(first.reset_value) < members.size())
          selected = first.reset_value;
      } else {
        const auto found = std::find(values.begin(), values.end(), true);
        if (found != values.end())
          selected = found - values.begin();
      }
      for (size_t i = 0; i < members.size(); ++i)
        values[i] = i == selected;
    } else if (first.reset_value >= 0) {
      values[0] = first.reset_value != 0;
    }
    for (size_t i = 0; i < members.size(); ++i) {
      if (!members[i].option_name.empty())
        context_->set_option(members[i].option_name, values[i]);
    }
    // Normalize a previously saved radio group to exactly one selection.
    if (remember && radio && has_saved_value)
      changed |= SaveSwitchValues(user, schema_id, members, values);
  }
  if (changed && user && !user->Save())
    LOG(ERROR) << "cannot normalize saved switches";
}

bool ConcreteEngine::SelectConfiguredSwitch(const string& option, bool value) {
  if (!schema_->config() || !PublicSwitchName(option))
    return false;
  Switches switches(schema_->config());
  auto selected = switches.OptionByName(option);
  if (!selected.found())
    return false;
  const auto members = GetMembers(switches, selected);
  for (const auto& member : members) {
    if (!PublicSwitchName(member.option_name))
      return false;
  }
  const bool radio = selected.type == Switches::kRadioGroup;
  // A radio selection selects one member, never deselects the whole group.
  if (radio && !value)
    return true;
  vector<bool> values;
  vector<string> changed;
  applying_switch_ = true;
  for (const auto& member : members) {
    const bool selected_member = member.option_index == selected.option_index;
    const bool next = radio ? selected_member : value;
    values.push_back(next);
    if (context_->get_option(member.option_name) != next) {
      context_->set_option(member.option_name, next);
      changed.push_back(member.option_name);
    }
  }
  applying_switch_ = false;
  if (!changed.empty()) {
    RefreshOptionComponents(context_.get());
    for (const auto& name : changed)
      NotifyOption(context_.get(), name);
  }
  const auto& schema_id = schema_->schema_id();
  if (selected.reset_value < 0 && switcher_ && !schema_id.empty() &&
      schema_id.find('/') == string::npos) {
    auto* user = switcher_->user_config();
    if (SaveSwitchValues(user, schema_id, members, values) && !user->Save())
      LOG(ERROR) << "cannot save switches";
  }
  return true;
}

}  // namespace rime
