//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-03-14 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_ENGINE_H_
#define RIME_ENGINE_H_

#include <rime_api.h>
#include <rime/common.h>
#include <rime/messenger.h>
#include <rime/algo/code_choice.h>

namespace rime {

class KeyEvent;
class Schema;
class Context;

class Engine : public Messenger {
 public:
  using CommitSink = signal<void(const string& commit_text)>;

  virtual ~Engine();
  virtual bool ProcessKey(const KeyEvent& /*key_event*/) { return false; }
  virtual bool ProcessSyntheticKey(const KeyEvent& /*key_event*/) {
    return false;
  }
  virtual void ApplySchema(Schema* /*schema*/) {}
  virtual void CommitText(string text) { sink_(text); }
  virtual void Compose(Context* /*ctx*/) {}
  virtual void GetCodeChoices(vector<CodeChoice>*) {}
  void GetCodeChoiceDetails(vector<CodeChoiceDetail>* result);
  const CodeChoiceGraph& GetCodeChoiceGraph(size_t from);
  bool PrepareCodeChoiceLayers();
  bool HasCodeChoice(size_t start, size_t end, const string& replacement);

  Schema* schema() const { return schema_.get(); }
  Context* context() const { return context_.get(); }
  CommitSink& sink() { return sink_; }

  Engine* active_engine() { return active_engine_ ? active_engine_ : this; }
  void set_active_engine(Engine* engine = nullptr) { active_engine_ = engine; }

  RIME_DLL static Engine* Create();
  // Explicit user selection; ordinary set_option remains session-local.
  RIME_DLL bool SelectSwitch(const string& option, bool value);
  // Replace an entire declared setting atomically and persist the choice.
  RIME_DLL bool SelectSetting(const string& group, vector<string> values);
  // Open only immutable resources for the built-in translators/filters.
  // Pins are temporary and must be dropped before deployment or module unload.
  static void PrepareSchemaResources(Schema* schema,
                                     vector<an<void>>* pins,
                                     bool prepare_code_choice_layers,
                                     const function<bool()>& cancelled = {});

 protected:
  Engine();

  the<Schema> schema_;
  the<Context> context_;
  CommitSink sink_;
  Engine* active_engine_ = nullptr;
};

}  // namespace rime

#endif  // RIME_ENGINE_H_
