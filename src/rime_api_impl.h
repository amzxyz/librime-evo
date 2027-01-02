// intended to be included multiple times in c++ source files with different
// RIME_FLAVORED macro definitions

#include "rime_api.h"

#include <algorithm>
#include <utf8.h>

#include <rime/common.h>
#include <rime/composition.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/deployer.h>
#include <rime/dict/prism_config.h>
#include <rime/path_resolver.h>
#include <rime/engine.h>
#include <rime/gear/user_rank_actions.h>
#include <rime/key_event.h>
#include <rime/menu.h>
#include <rime/module.h>
#include <rime/punctuation_preview.h>
#include <rime/registry.h>
#include <rime/schema.h>
#include <rime/service.h>
#include <rime/setup.h>
#include <rime/signature.h>
#include <rime/switches.h>

using namespace rime;

void rime_declare_module_dependencies();

RIME_API Bool RIME_FLAVORED(RimeRegisterModule)(RimeModule* module) {
  if (!module || !module->module_name)
    return False;
  ModuleManager::instance().Register(module->module_name, module);
  return True;
}

RIME_DEPRECATED void RimeSetup(RimeTraits* traits) {
  rime_declare_module_dependencies();

  SetupDeployer(traits);
  if (RIME_PROVIDED(traits, app_name)) {
    if (RIME_STRUCT_HAS_MEMBER(*traits, traits->min_log_level) &&
        RIME_STRUCT_HAS_MEMBER(*traits, traits->log_dir)) {
      SetupLogging(traits->app_name, traits->min_log_level, traits->log_dir);
    } else {
      SetupLogging(traits->app_name);
    }
  }
}

RIME_DEPRECATED void RimeSetNotificationHandler(RimeNotificationHandler handler,
                                                void* context_object) {
  if (handler) {
    Service::instance().SetNotificationHandler(
        [context_object, handler](auto id, auto type, auto value) {
          handler(context_object, id, type, value);
        });
  } else {
    Service::instance().ClearNotificationHandler();
  }
}

RIME_DEPRECATED void RimeInitialize(RimeTraits* traits) {
  SetupDeployer(traits);
  LoadModules(RIME_PROVIDED(traits, modules) ? traits->modules
                                             : kDefaultModules);
  Service::instance().StartService();
}

RIME_DEPRECATED void RimeFinalize() {
  Service::instance().deployer().JoinMaintenanceThread();
  Service::instance().StopService();
  Registry::instance().Clear();
  ModuleManager::instance().UnloadModules();
}

RIME_DEPRECATED Bool RimeStartMaintenance(Bool full_check) {
  LoadModules(kDeployerModules);
  Deployer& deployer(Service::instance().deployer());
  deployer.ResetDeploymentResult();
  deployer.RunTask("clean_old_log_files");
  if (!deployer.RunTask("installation_update")) {
    return False;
  }
  if (!full_check) {
    TaskInitializer args{
        vector<path>{
            deployer.user_data_dir,
            deployer.shared_data_dir,
        },
    };
    if (!deployer.RunTask("detect_modifications", args)) {
      return False;
    }
    LOG(INFO) << "changes detected; starting maintenance.";
  }
  deployer.ScheduleTask("workspace_update");
  deployer.ScheduleTask("cleanup_trash");
  deployer.StartMaintenance();
  return True;
}

RIME_DEPRECATED Bool RimeStartMaintenanceOnWorkspaceChange [[maybe_unused]]() {
  return RimeStartMaintenance(False);
}

RIME_DEPRECATED Bool RimeIsMaintenancing() {
  Deployer& deployer(Service::instance().deployer());
  return Bool(deployer.IsMaintenanceMode());
}

RIME_DEPRECATED void RimeJoinMaintenanceThread() {
  Deployer& deployer(Service::instance().deployer());
  deployer.JoinMaintenanceThread();
}

// deployment

RIME_DEPRECATED void RimeDeployerInitialize(RimeTraits* traits) {
  SetupDeployer(traits);
  LoadModules(RIME_PROVIDED(traits, modules) ? traits->modules
                                             : kDeployerModules);
}

RIME_DEPRECATED Bool RimePrebuildAllSchemas() {
  Deployer& deployer(Service::instance().deployer());
  return Bool(deployer.RunTask("prebuild_all_schemas"));
}

RIME_DEPRECATED Bool RimeDeployWorkspace() {
  Deployer& deployer(Service::instance().deployer());
  deployer.ResetDeploymentResult();
  return Bool(deployer.RunTask("installation_update") &&
              deployer.RunTask("workspace_update") &&
              deployer.RunTask("cleanup_trash"));
}

RIME_DEPRECATED Bool RimeDeploySchema(const char* schema_file) {
  Deployer& deployer(Service::instance().deployer());
  return Bool(deployer.RunTask("schema_update", path(schema_file)));
}

RIME_DEPRECATED Bool RimeDeployConfigFile(const char* file_name,
                                          const char* version_key) {
  Deployer& deployer(Service::instance().deployer());
  TaskInitializer args(make_pair<string, string>(file_name, version_key));
  return Bool(deployer.RunTask("config_file_update", args));
}

RIME_DEPRECATED Bool RimeSyncUserData() {
  Service::instance().CleanupAllSessions();
  Service::instance().ReleasePrewarm();
  Deployer& deployer(Service::instance().deployer());
  const bool installation = deployer.ScheduleTask("installation_update");
  const bool configs = deployer.ScheduleTask("backup_config_files");
  const bool dictionaries = deployer.ScheduleTask("user_dict_sync");
  if (!installation || !configs || !dictionaries)
    return False;
  return Bool(deployer.StartMaintenance());
}

// session management

RIME_DEPRECATED RimeSessionId RimeCreateSession() {
  return Service::instance().CreateSession();
}

RIME_DEPRECATED Bool RimeFindSession(RimeSessionId session_id) {
  return Bool(session_id && Service::instance().GetSession(session_id));
}

RIME_DEPRECATED Bool RimeDestroySession(RimeSessionId session_id) {
  return Bool(Service::instance().DestroySession(session_id));
}

RIME_DEPRECATED void RimeCleanupStaleSessions() {
  Service::instance().CleanupStaleSessions();
}

RIME_DEPRECATED void RimeCleanupAllSessions() {
  Service::instance().CleanupAllSessions();
}

// input

RIME_DEPRECATED Bool RimeProcessKey(RimeSessionId session_id,
                                    int keycode,
                                    int mask) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  return Bool(session->ProcessKey(KeyEvent(keycode, mask)));
}

RIME_DEPRECATED Bool RimeCommitComposition(RimeSessionId session_id) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  return Bool(session->CommitComposition());
}

RIME_DEPRECATED void RimeClearComposition(RimeSessionId session_id) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return;
  session->ClearComposition();
}

// output

static void rime_candidate_copy(RimeCandidate* dest, const an<Candidate>& src) {
  dest->text = new char[src->text().length() + 1];
  std::strcpy(dest->text, src->text().c_str());
  string comment(src->comment());
  if (!comment.empty()) {
    dest->comment = new char[comment.length() + 1];
    std::strcpy(dest->comment, comment.c_str());
  } else {
    dest->comment = nullptr;
  }
  dest->reserved = nullptr;
}

RIME_DEPRECATED Bool RimeGetContext(RimeSessionId session_id,
                                    RIME_FLAVORED(RimeContext) * context) {
  if (!context || context->data_size <= 0)
    return False;
  RIME_STRUCT_CLEAR(*context);
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  Context* ctx = session->context();
  if (!ctx)
    return False;
  if (ctx->IsComposing()) {
    Preedit preedit = ctx->GetPreedit();
    context->composition.length = preedit.text.length();
    context->composition.preedit = new char[preedit.text.length() + 1];
    std::strcpy(context->composition.preedit, preedit.text.c_str());
    context->composition.cursor_pos = preedit.caret_pos;
    context->composition.sel_start = preedit.sel_start;
    context->composition.sel_end = preedit.sel_end;
    if (!ctx->panel().emoji_open() &&
        RIME_STRUCT_HAS_MEMBER(*context, context->commit_text_preview)) {
      string commit_text(ctx->GetCommitText());
      if (!commit_text.empty()) {
        context->commit_text_preview = new char[commit_text.length() + 1];
        std::strcpy(context->commit_text_preview, commit_text.c_str());
      }
    }
  }
  // A client may read both the ordinary context and the panel snapshot.
  // Never advertise a second, hidden page of Chinese candidates.
  const auto& panel = ctx->panel();
  if (panel.emoji_open()) {
    if (ctx->get_option("_hide_candidate"))
      return True;
    const auto& groups = panel.emoji_groups();
    const auto& words = groups[panel.emoji_group()].symbols;
    const size_t size = panel.emoji_page_size();
    const size_t start = panel.PageStart(Panel::kEmojiColumns);
    const size_t count = std::min(size, words.size() - start);
    auto& menu = context->menu;
    menu.page_size = static_cast<int>(size);
    menu.page_no = static_cast<int>(start / size);
    menu.is_last_page = Bool(start + count == words.size() &&
                             panel.emoji_group() + 1 == groups.size());
    menu.highlighted_candidate_index =
        static_cast<int>(panel.emoji_index() - start);
    menu.num_candidates = static_cast<int>(count);
    menu.candidates = new RimeCandidate[count]{};
    for (size_t i = 0; i < count; ++i) {
      const auto& text = words[start + i];
      menu.candidates[i].text = new char[text.size() + 1];
      std::strcpy(menu.candidates[i].text, text.c_str());
    }
    return True;
  }
  if (ctx->HasMenu()) {
    Segment& seg(ctx->composition().back());
    int page_size = 5;
    Schema* schema = session->schema();
    if (schema)
      page_size = schema->page_size();
    int selected_index = seg.selected_index;
    int page_no = selected_index / page_size;
    the<Page> page(seg.menu->CreatePage(page_size, page_no));
    if (page) {
      context->menu.page_size = page_size;
      context->menu.page_no = page_no;
      context->menu.is_last_page = Bool(page->is_last_page);
      context->menu.highlighted_candidate_index = selected_index % page_size;
      int i = 0;
      context->menu.num_candidates = page->candidates.size();
      if (ctx->get_option("_hide_candidate")) {
        context->menu.num_candidates = 0;
        return True;
      }
      context->menu.candidates = new RimeCandidate[page->candidates.size()];
      for (const an<Candidate>& cand : page->candidates) {
        RimeCandidate* dest = &context->menu.candidates[i++];
        rime_candidate_copy(dest, cand);
      }
      if (schema) {
        const string& select_keys(schema->select_keys());
        if (!select_keys.empty()) {
          context->menu.select_keys = new char[select_keys.length() + 1];
          std::strcpy(context->menu.select_keys, select_keys.c_str());
        }
        const vector<string>& select_labels = schema->select_labels();
        if ((size_t)page_size <= select_labels.size()) {
          context->select_labels = new char*[page_size];
          for (size_t i = 0; i < (size_t)page_size; ++i) {
            const string& label = select_labels[i];
            context->select_labels[i] = new char[label.length() + 1];
            std::strcpy(context->select_labels[i], label.c_str());
          }
        }
      }
    }
  }
  return True;
}

RIME_DEPRECATED Bool RimeFreeContext(RIME_FLAVORED(RimeContext) * context) {
  if (!context || context->data_size <= 0)
    return False;
  delete[] context->composition.preedit;
  for (int i = 0; i < context->menu.num_candidates; ++i) {
    delete[] context->menu.candidates[i].text;
    delete[] context->menu.candidates[i].comment;
  }
  delete[] context->menu.candidates;
  delete[] context->menu.select_keys;
  if (RIME_STRUCT_HAS_MEMBER(*context, context->select_labels) &&
      context->select_labels) {
    for (int i = 0; i < context->menu.page_size; ++i) {
      delete[] context->select_labels[i];
    }
    delete[] context->select_labels;
  }
  if (RIME_STRUCT_HAS_MEMBER(*context, context->commit_text_preview)) {
    delete[] context->commit_text_preview;
  }
  RIME_STRUCT_CLEAR(*context);
  return True;
}

RIME_DEPRECATED Bool RimeGetCommit(RimeSessionId session_id,
                                   RimeCommit* commit) {
  if (!commit)
    return False;
  RIME_STRUCT_CLEAR(*commit);
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  const string& commit_text(session->commit_text());
  if (!commit_text.empty()) {
    commit->text = new char[commit_text.length() + 1];
    std::strcpy(commit->text, commit_text.c_str());
    session->ResetCommitText();
    return True;
  }
  return False;
}

RIME_DEPRECATED Bool RimeFreeCommit(RimeCommit* commit) {
  if (!commit)
    return False;
  delete[] commit->text;
  RIME_STRUCT_CLEAR(*commit);
  return True;
}

RIME_DEPRECATED Bool RimeGetStatus(RimeSessionId session_id,
                                   RIME_FLAVORED(RimeStatus) * status) {
  if (!status || status->data_size <= 0)
    return False;
  RIME_STRUCT_CLEAR(*status);
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  Schema* schema = session->schema();
  Context* ctx = session->context();
  if (!schema || !ctx)
    return False;
  status->schema_id = new char[schema->schema_id().length() + 1];
  std::strcpy(status->schema_id, schema->schema_id().c_str());
  status->schema_name = new char[schema->schema_name().length() + 1];
  std::strcpy(status->schema_name, schema->schema_name().c_str());
  status->is_disabled = Bool(Service::instance().disabled());
  status->is_composing = Bool(ctx->IsComposing());
  status->is_ascii_mode = Bool(ctx->get_option("ascii_mode"));
  status->is_full_shape = Bool(ctx->get_option("full_shape"));
  status->is_simplified = Bool(ctx->get_option("simplification"));
  status->is_traditional = Bool(ctx->get_option("traditional"));
  status->is_ascii_punct = Bool(ctx->get_option("ascii_punct"));
  return True;
}

RIME_DEPRECATED Bool RimeFreeStatus(RIME_FLAVORED(RimeStatus) * status) {
  if (!status || status->data_size <= 0)
    return False;
  delete[] status->schema_id;
  delete[] status->schema_name;
  RIME_STRUCT_CLEAR(*status);
  return True;
}

// accessing candidate list

RIME_DEPRECATED Bool
RimeCandidateListFromIndex(RimeSessionId session_id,
                           RimeCandidateListIterator* iterator,
                           int index) {
  if (!iterator)
    return False;
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  Context* ctx = session->context();
  if (!ctx || !ctx->HasMenu() || ctx->panel().emoji_open())
    return False;
  memset(iterator, 0, sizeof(RimeCandidateListIterator));
  iterator->ptr = ctx->composition().back().menu.get();
  iterator->index = index - 1;
  return True;
}

RIME_DEPRECATED Bool
RimeCandidateListBegin(RimeSessionId session_id,
                       RimeCandidateListIterator* iterator) {
  return RimeCandidateListFromIndex(session_id, iterator, 0);
}

RIME_DEPRECATED Bool
RimeCandidateListNext(RimeCandidateListIterator* iterator) {
  if (!iterator)
    return False;
  Menu* menu = reinterpret_cast<Menu*>(iterator->ptr);
  if (!menu)
    return False;
  ++iterator->index;
  if (auto cand = menu->GetCandidateAt((size_t)iterator->index)) {
    delete[] iterator->candidate.text;
    delete[] iterator->candidate.comment;
    rime_candidate_copy(&iterator->candidate, cand);
    return True;
  }
  return False;
}

RIME_DEPRECATED void RimeCandidateListEnd(RimeCandidateListIterator* iterator) {
  if (!iterator)
    return;
  delete[] iterator->candidate.text;
  delete[] iterator->candidate.comment;
  memset(iterator, 0, sizeof(RimeCandidateListIterator));
}

// runtime options

RIME_DEPRECATED void RimeSetOption(RimeSessionId session_id,
                                   const char* option,
                                   Bool value) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return;
  Context* ctx = session->context();
  if (!ctx)
    return;
  ctx->set_option(option, !!value);
}

RIME_DEPRECATED Bool RimeGetOption(RimeSessionId session_id,
                                   const char* option) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  Context* ctx = session->context();
  if (!ctx)
    return False;
  return Bool(ctx->get_option(option));
}

RIME_DEPRECATED void RimeSetProperty(RimeSessionId session_id,
                                     const char* prop,
                                     const char* value) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return;
  Context* ctx = session->context();
  if (!ctx)
    return;
  ctx->set_property(prop, value);
}

RIME_DEPRECATED Bool RimeGetProperty(RimeSessionId session_id,
                                     const char* prop,
                                     char* value,
                                     size_t buffer_size) {
  if (!prop || !value || !buffer_size)
    return False;
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  Context* ctx = session->context();
  if (!ctx)
    return False;
  constexpr std::string_view prefix = "contextual_punctuation/";
  const std::string_view name(prop);
  if (name.size() == prefix.size() + 1 &&
      name.substr(0, prefix.size()) == prefix) {
    const auto output =
        PunctuationPreview::Query(session->engine(), name.back());
    if (output.empty() || output.size() >= buffer_size)
      return False;
    memcpy(value, output.c_str(), output.size() + 1);
    return True;
  }
  string str_value(ctx->get_property(prop));
  if (str_value.empty())
    return False;
  strncpy(value, str_value.c_str(), buffer_size);
  return True;
}

RIME_DEPRECATED Bool RimeGetSchemaList(RimeSchemaList* output) {
  if (!output)
    return False;
  output->size = 0;
  output->list = NULL;
  Schema default_schema;
  Config* config = default_schema.config();
  if (!config)
    return False;
  an<ConfigList> schema_list = config->GetList("schema_list");
  if (!schema_list || schema_list->size() == 0)
    return False;
  output->list = new RimeSchemaListItem[schema_list->size()];
  for (size_t i = 0; i < schema_list->size(); ++i) {
    an<ConfigMap> item = As<ConfigMap>(schema_list->GetAt(i));
    if (!item)
      continue;
    an<ConfigValue> schema_property = item->GetValue("schema");
    if (!schema_property)
      continue;
    const string& schema_id(schema_property->str());
    if (Service::instance().deployer().SchemaDeploymentFailed(schema_id))
      continue;
    RimeSchemaListItem& x(output->list[output->size]);
    x.schema_id = new char[schema_id.length() + 1];
    strcpy(x.schema_id, schema_id.c_str());
    Schema schema(schema_id);
    x.name = new char[schema.schema_name().length() + 1];
    strcpy(x.name, schema.schema_name().c_str());
    x.reserved = NULL;
    ++output->size;
  }
  if (output->size == 0) {
    delete[] output->list;
    output->list = NULL;
    return False;
  }
  return True;
}

RIME_DEPRECATED void RimeFreeSchemaList(RimeSchemaList* schema_list) {
  if (!schema_list)
    return;
  if (schema_list->list) {
    for (size_t i = 0; i < schema_list->size; ++i) {
      delete[] schema_list->list[i].schema_id;
      delete[] schema_list->list[i].name;
    }
    delete[] schema_list->list;
  }
  schema_list->size = 0;
  schema_list->list = NULL;
}

RIME_DEPRECATED Bool RimeGetCurrentSchema(RimeSessionId session_id,
                                          char* schema_id,
                                          size_t buffer_size) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  Schema* schema = session->schema();
  if (!schema)
    return False;
  strncpy(schema_id, schema->schema_id().c_str(), buffer_size);
  return True;
}

RIME_DEPRECATED Bool RimeSelectSchema(RimeSessionId session_id,
                                      const char* schema_id) {
  if (!schema_id ||
      Service::instance().deployer().SchemaDeploymentFailed(schema_id))
    return False;
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  session->ApplySchema(new Schema(schema_id));
  return True;
}

// config

static Bool open_config_in_component(const char* config_component,
                                     const char* config_id,
                                     RimeConfig* config) {
  if (!config_id || !config)
    return False;
  Config::Component* cc = Config::Require(config_component);
  if (!cc)
    return False;
  Config* c = cc->Create(config_id);
  if (!c)
    return False;
  config->ptr = (void*)c;
  return True;
}

RIME_DEPRECATED Bool RimeSchemaOpen(const char* schema_id, RimeConfig* config) {
  return open_config_in_component("schema", schema_id, config);
}

RIME_DEPRECATED Bool RimeConfigOpen(const char* config_id, RimeConfig* config) {
  return open_config_in_component("config", config_id, config);
}

RIME_DEPRECATED Bool RimeUserConfigOpen(const char* config_id,
                                        RimeConfig* config) {
  return open_config_in_component("user_config", config_id, config);
}

RIME_DEPRECATED Bool RimeConfigClose(RimeConfig* config) {
  if (!config || !config->ptr)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  delete c;
  config->ptr = NULL;
  return True;
}

RIME_DEPRECATED Bool RimeConfigGetBool(RimeConfig* config,
                                       const char* key,
                                       Bool* value) {
  if (!config || !key || !value)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  bool bool_value = false;
  if (c->GetBool(key, &bool_value)) {
    *value = Bool(bool_value);
    return True;
  }
  return False;
}

RIME_DEPRECATED Bool RimeConfigGetInt(RimeConfig* config,
                                      const char* key,
                                      int* value) {
  if (!config || !key || !value)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  return Bool(c->GetInt(key, value));
}

RIME_DEPRECATED Bool RimeConfigGetDouble(RimeConfig* config,
                                         const char* key,
                                         double* value) {
  if (!config || !key || !value)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  return Bool(c->GetDouble(key, value));
}

RIME_DEPRECATED Bool RimeConfigGetString(RimeConfig* config,
                                         const char* key,
                                         char* value,
                                         size_t buffer_size) {
  if (!config || !key || !value)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  string str_value;
  if (c->GetString(key, &str_value)) {
    std::strncpy(value, str_value.c_str(), buffer_size);
    return True;
  }
  return False;
}

RIME_DEPRECATED const char* RimeConfigGetCString(RimeConfig* config,
                                                 const char* key) {
  if (!config || !key)
    return NULL;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return NULL;
  if (an<ConfigValue> v = c->GetValue(key)) {
    return v->str().c_str();
  }
  return NULL;
}

RIME_DEPRECATED Bool RimeConfigUpdateSignature(RimeConfig* config,
                                               const char* signer) {
  if (!config || !signer)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  Deployer& deployer(Service::instance().deployer());
  Signature sig(signer);
  return Bool(sig.Sign(c, &deployer));
}

template <class T>
struct RimeConfigIteratorImpl {
  typename T::Iterator iter;
  typename T::Iterator end;
  string prefix;
  string key;
  string path;
  RimeConfigIteratorImpl(T& container, const string& root_path)
      : iter(container.begin()), end(container.end()) {
    if (root_path.empty() || root_path == "/") {
      // prefix is empty
    } else {
      prefix = root_path + "/";
    }
  }
};

RIME_DEPRECATED Bool RimeConfigBeginList(RimeConfigIterator* iterator,
                                         RimeConfig* config,
                                         const char* key) {
  if (!iterator || !config || !key)
    return False;
  iterator->list = NULL;
  iterator->map = NULL;
  iterator->index = -1;
  iterator->key = NULL;
  iterator->path = NULL;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  an<ConfigList> list = c->GetList(key);
  if (!list)
    return False;
  iterator->list = new RimeConfigIteratorImpl<ConfigList>(*list, key);
  return True;
}

RIME_DEPRECATED Bool RimeConfigBeginMap(RimeConfigIterator* iterator,
                                        RimeConfig* config,
                                        const char* key) {
  if (!iterator || !config || !key)
    return False;
  iterator->list = NULL;
  iterator->map = NULL;
  iterator->index = -1;
  iterator->key = NULL;
  iterator->path = NULL;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  an<ConfigMap> m = c->GetMap(key);
  if (!m)
    return False;
  iterator->map = new RimeConfigIteratorImpl<ConfigMap>(*m, key);
  return True;
}

RIME_DEPRECATED Bool RimeConfigNext(RimeConfigIterator* iterator) {
  if (!iterator->list && !iterator->map)
    return False;
  if (iterator->list) {
    RimeConfigIteratorImpl<ConfigList>* p =
        reinterpret_cast<RimeConfigIteratorImpl<ConfigList>*>(iterator->list);
    if (!p)
      return False;
    if (++iterator->index > 0)
      ++p->iter;
    if (p->iter == p->end)
      return False;
    std::ostringstream key;
    key << "@" << iterator->index;
    p->key = key.str();
    p->path = p->prefix + p->key;
    iterator->key = p->key.c_str();
    iterator->path = p->path.c_str();
    return True;
  }
  if (iterator->map) {
    RimeConfigIteratorImpl<ConfigMap>* p =
        reinterpret_cast<RimeConfigIteratorImpl<ConfigMap>*>(iterator->map);
    if (!p)
      return False;
    if (++iterator->index > 0)
      ++p->iter;
    if (p->iter == p->end)
      return False;
    p->key = p->iter->first;
    p->path = p->prefix + p->key;
    iterator->key = p->key.c_str();
    iterator->path = p->path.c_str();
    return True;
  }
  return False;
}

RIME_DEPRECATED void RimeConfigEnd(RimeConfigIterator* iterator) {
  if (!iterator)
    return;
  if (iterator->list)
    delete reinterpret_cast<RimeConfigIteratorImpl<ConfigList>*>(
        iterator->list);
  if (iterator->map)
    delete reinterpret_cast<RimeConfigIteratorImpl<ConfigMap>*>(iterator->map);
  memset(iterator, 0, sizeof(RimeConfigIterator));
}

RIME_DEPRECATED Bool RimeSimulateKeySequence(RimeSessionId session_id,
                                             const char* key_sequence) {
  LOG(INFO) << "simulate key sequence: " << key_sequence;
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  KeySequence keys;
  if (!keys.Parse(key_sequence)) {
    LOG(ERROR) << "error parsing input: '" << key_sequence << "'";
    return False;
  }
  for (const KeyEvent& key : keys) {
    session->ProcessKey(key);
  }
  return True;
}

RIME_DEPRECATED Bool RimeRunTask(const char* task_name) {
  if (!task_name)
    return False;
  Deployer& deployer(Service::instance().deployer());
  return Bool(deployer.RunTask(task_name));
}

RIME_DEPRECATED const char* RimeGetSharedDataDir() {
  Deployer& deployer(Service::instance().deployer());
  static string string_path;
  string_path = deployer.shared_data_dir.string();
  return string_path.c_str();
}

RIME_DEPRECATED const char* RimeGetUserDataDir() {
  Deployer& deployer(Service::instance().deployer());
  static string string_path;
  string_path = deployer.user_data_dir.string();
  return string_path.c_str();
}

RIME_DEPRECATED const char* RimeGetPrebuiltDataDir() {
  Deployer& deployer(Service::instance().deployer());
  static string string_path;
  string_path = deployer.prebuilt_data_dir.string();
  return string_path.c_str();
}

RIME_DEPRECATED const char* RimeGetStagingDir() {
  Deployer& deployer(Service::instance().deployer());
  static string string_path;
  string_path = deployer.staging_dir.string();
  return string_path.c_str();
}

RIME_DEPRECATED const char* RimeGetSyncDir() {
  Deployer& deployer(Service::instance().deployer());
  static string string_path;
  string_path = deployer.sync_dir.string();
  return string_path.c_str();
}

RIME_DEPRECATED const char* RimeGetUserId() {
  Deployer& deployer(Service::instance().deployer());
  return deployer.user_id.c_str();
}

RIME_DEPRECATED void RimeGetUserDataSyncDir(char* dir, size_t buffer_size) {
  Deployer& deployer(Service::instance().deployer());
  string string_path = deployer.user_data_sync_dir().string();
  strncpy(dir, string_path.c_str(), buffer_size);
}

RIME_DEPRECATED Bool RimeConfigInit(RimeConfig* config) {
  if (!config || config->ptr)
    return False;
  config->ptr = (void*)new Config;
  return True;
}

RIME_DEPRECATED Bool RimeConfigLoadString(RimeConfig* config,
                                          const char* yaml) {
  if (!config || !yaml) {
    return False;
  }
  if (!config->ptr) {
    RimeConfigInit(config);
  }
  Config* c = reinterpret_cast<Config*>(config->ptr);
  std::istringstream iss(yaml);
  return Bool(c->LoadFromStream(iss));
}

RIME_DEPRECATED Bool RimeConfigGetItem(RimeConfig* config,
                                       const char* key,
                                       RimeConfig* value) {
  if (!config || !key || !value)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  if (!value->ptr) {
    RimeConfigInit(value);
  }
  Config* v = reinterpret_cast<Config*>(value->ptr);
  *v = c->GetItem(key);
  return True;
}

RIME_DEPRECATED Bool RimeConfigSetItem(RimeConfig* config,
                                       const char* key,
                                       RimeConfig* value) {
  if (!config || !key)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  an<ConfigItem> item;
  if (value) {
    if (Config* v = reinterpret_cast<Config*>(value->ptr)) {
      item = v->GetItem("");
    }
  }
  return Bool(c->SetItem(key, item));
}

RIME_DEPRECATED Bool RimeConfigSetBool(RimeConfig* config,
                                       const char* key,
                                       Bool value) {
  if (!config || !key)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  return c->SetBool(key, value != False);
}

RIME_DEPRECATED Bool RimeConfigSetInt(RimeConfig* config,
                                      const char* key,
                                      int value) {
  if (!config || !key)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  return Bool(c->SetInt(key, value));
}

RIME_DEPRECATED Bool RimeConfigSetDouble(RimeConfig* config,
                                         const char* key,
                                         double value) {
  if (!config || !key)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  return Bool(c->SetDouble(key, value));
}

RIME_DEPRECATED Bool RimeConfigSetString(RimeConfig* config,
                                         const char* key,
                                         const char* value) {
  if (!config || !key || !value)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  return Bool(c->SetString(key, value));
}

RIME_DEPRECATED Bool RimeConfigClear(RimeConfig* config, const char* key) {
  if (!config || !key)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  return Bool(c->SetItem(key, nullptr));
}

RIME_DEPRECATED Bool RimeConfigCreateList(RimeConfig* config, const char* key) {
  if (!config || !key)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  return Bool(c->SetItem(key, New<ConfigList>()));
}

RIME_DEPRECATED Bool RimeConfigCreateMap(RimeConfig* config, const char* key) {
  if (!config || !key)
    return False;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return False;
  return Bool(c->SetItem(key, New<ConfigMap>()));
}

RIME_DEPRECATED size_t RimeConfigListSize(RimeConfig* config, const char* key) {
  if (!config || !key)
    return 0;
  Config* c = reinterpret_cast<Config*>(config->ptr);
  if (!c)
    return 0;
  if (an<ConfigList> list = c->GetList(key)) {
    return list->size();
  }
  return 0;
}

static bool do_with_candidate(RimeSessionId session_id,
                              size_t index,
                              bool (Context::*verb)(size_t index)) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return false;
  Context* ctx = session->context();
  if (!ctx)
    return false;
  auto& panel = ctx->panel();
  if (panel.emoji_open()) {
    if (verb != &Context::Select && verb != &Context::Highlight)
      return false;
    const auto action = verb == &Context::Select ? RIME_PANEL_SELECT_MAIN
                                                 : RIME_PANEL_HIGHLIGHT;
    return panel.Action(panel.revision(), action, index, Panel::kEmojiColumns);
  }
  return (ctx->*verb)(index);
}

static bool do_with_candidate_on_current_page(
    RimeSessionId session_id,
    size_t index,
    bool (Context::*verb)(size_t index)) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return false;
  Context* ctx = session->context();
  if (!ctx || !ctx->HasMenu())
    return false;
  Schema* schema = session->schema();
  if (!schema)
    return false;
  const auto& panel = ctx->panel();
  if (panel.emoji_open()) {
    return index < panel.emoji_page_size() &&
           do_with_candidate(
               session_id, panel.PageStart(Panel::kEmojiColumns) + index, verb);
  }
  size_t page_size = (size_t)schema->page_size();
  if (index >= page_size)
    return false;
  const auto& seg(ctx->composition().back());
  size_t page_start = seg.selected_index / page_size * page_size;
  return (ctx->*verb)(page_start + index);
}

static Bool RimeChangePage(RimeSessionId session_id, Bool backward) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  Context* ctx = session->context();
  if (!ctx || !ctx->HasMenu())
    return False;
  Schema* schema = session->schema();
  if (!schema)
    return False;
  auto& panel = ctx->panel();
  if (panel.emoji_open())
    return Bool(panel.Action(panel.revision(),
                             backward ? RIME_PANEL_PREVIOUS : RIME_PANEL_NEXT,
                             0, Panel::kEmojiColumns));
  size_t page_size = (size_t)schema->page_size();
  auto& seg(ctx->composition().back());
  size_t current_index = seg.selected_index;
  size_t index =
      backward ? (current_index <= page_size ? 0 : current_index - page_size)
               : (current_index + page_size);
  DLOG(INFO) << "current selection: " << current_index << ", flipping "
             << (backward ? "backward" : "forward") << ", new selection "
             << index;
  seg.tags.insert("paging");
  return Bool(ctx->Highlight(index));
}

static char* dup_string(const string& s) {
  if (s.empty())
    return nullptr;
  char* p = new char[s.length() + 1];
  std::strcpy(p, s.c_str());
  return p;
}

static Bool fill_candidate_preview(const Composition::CandidatePreview& src,
                                   RimeCandidatePreview* dst) {
  if (src.selected_text.empty()) {
    return False;
  }
  dst->text_before_selection = dup_string(src.text_before_selection);
  dst->selected_text = dup_string(src.selected_text);
  dst->text_after_selection = dup_string(src.text_after_selection);
  return True;
}

static Bool RimeGetCodeChoices(RimeSessionId session_id,
                               RimeCodeChoice** choices,
                               size_t* count) {
  if (!choices || !count)
    return False;
  *choices = nullptr;
  *count = 0;
  auto session = Service::instance().GetSession(session_id);
  if (!session || !session->engine())
    return False;
  vector<CodeChoice> result;
  session->engine()->GetCodeChoices(&result);
  if (result.empty())
    return True;
  auto* items = new RimeCodeChoice[result.size()]{};
  for (size_t i = 0; i < result.size(); ++i) {
    items[i] = {result[i].start, result[i].end, dup_string(result[i].label),
                dup_string(result[i].replacement)};
  }
  *choices = items;
  *count = result.size();
  return True;
}

static void RimeFreeCodeChoices(RimeCodeChoice* choices, size_t count) {
  if (!choices)
    return;
  for (size_t i = 0; i < count; ++i) {
    delete[] choices[i].label;
    delete[] choices[i].replacement;
  }
  delete[] choices;
}

static an<Session> FindSettingsSession(RimeSessionId session_id,
                                       const char* schema_id) {
  if (!session_id || !schema_id)
    return nullptr;
  auto session = Service::instance().GetSession(session_id);
  auto* engine = session ? session->engine() : nullptr;
  return engine && engine->schema()->schema_id() == schema_id ? session
                                                              : nullptr;
}

static const SettingGroupConfig* FindRuntimeSetting(
    const char* schema_id,
    const char* group,
    SettingGroupConfig* fallback,
    const an<Session>& session = nullptr) {
  if (!schema_id || !group ||
      Service::instance().deployer().SchemaDeploymentFailed(schema_id))
    return nullptr;
  if (session) {
    auto* setting = SettingGroupConfig::Find(
        nullptr, group, &session->engine()->context()->setting_groups(),
        nullptr);
    return setting && !setting->derived() ? setting : nullptr;
  }
  if (!safe_path::ValidRelativeName(schema_id) ||
      !safe_path::ValidRelativeName(group))
    return nullptr;
  Schema schema(schema_id);
  return fallback->Load(schema.config(), group) && !fallback->derived()
             ? fallback
             : nullptr;
}

static vector<string> ResolveSettingValues(const an<Session>& session,
                                           const char* schema_id,
                                           const char* group,
                                           const SettingGroupConfig& setting) {
  if (session)
    return session->engine()->context()->setting_values(group);
  auto component = Config::Require("user_config");
  the<Config> user(component ? component->Create("user") : nullptr);
  return setting.RestoreValues(user.get(), schema_id, group);
}

static string ResolveTypeOption(const an<Session>& session,
                                const char* schema_id,
                                const char* group,
                                const SettingGroupConfig& setting) {
  auto values = ResolveSettingValues(session, schema_id, group, setting);
  return values.empty() ? string() : values.front();
}

static Bool RimeGetTypeOption(RimeSessionId session_id,
                              const char* schema_id,
                              const char* group,
                              char* option,
                              size_t buffer_size) {
  if (!option || !buffer_size)
    return False;
  const auto session = FindSettingsSession(session_id, schema_id);
  SettingGroupConfig fallback;
  const auto* setting =
      FindRuntimeSetting(schema_id, group, &fallback, session);
  if (!setting || setting->mode != SettingGroupConfig::kSingle)
    return False;
  const string selected =
      ResolveTypeOption(session, schema_id, group, *setting);
  if (selected.size() >= buffer_size)
    return False;
  selected.copy(option, selected.size());
  option[selected.size()] = '\0';
  return True;
}

static Bool RimeGetTypeOptions(RimeSessionId session_id,
                               const char* schema_id,
                               const char* group,
                               RimeTypeOption** options,
                               size_t* count) {
  if (!options || !count)
    return False;
  *options = nullptr;
  *count = 0;
  const auto session = FindSettingsSession(session_id, schema_id);
  SettingGroupConfig fallback;
  const auto* setting =
      FindRuntimeSetting(schema_id, group, &fallback, session);
  if (!setting || setting->mode != SettingGroupConfig::kSingle)
    return False;
  const string selected =
      ResolveTypeOption(session, schema_id, group, *setting);
  auto* items = new RimeTypeOption[setting->options.size()]{};
  for (size_t i = 0; i < setting->options.size(); ++i) {
    const auto& item = setting->options[i];
    items[i] = {dup_string(item.value), dup_string(item.label),
                Bool(item.value == selected)};
  }
  *options = items;
  *count = setting->options.size();
  return True;
}

static void RimeFreeTypeOptions(RimeTypeOption* options, size_t count) {
  if (!options)
    return;
  for (size_t i = 0; i < count; ++i) {
    delete[] options[i].option;
    delete[] options[i].label;
  }
  delete[] options;
}

static Bool SelectRuntimeSetting(RimeSessionId session_id,
                                 const char* schema_id,
                                 const char* group,
                                 const char* const* values,
                                 size_t count,
                                 bool single_only) try {
  if (count && !values)
    return False;
  const auto session = FindSettingsSession(session_id, schema_id);
  SettingGroupConfig fallback;
  const auto* setting =
      FindRuntimeSetting(schema_id, group, &fallback, session);
  if (!setting || setting->fixed || count > setting->options.size() ||
      (single_only && setting->mode != SettingGroupConfig::kSingle))
    return False;
  vector<string> selected;
  selected.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    if (!values[i])
      return False;
    selected.emplace_back(values[i]);
  }
  if (session)
    return Bool(session->engine()->SelectSetting(group, std::move(selected)));
  auto component = Config::Require("user_config");
  the<Config> user(component ? component->Create("user") : nullptr);
  return Bool(
      setting->SaveValues(user.get(), schema_id, group, std::move(selected)));
} catch (const std::exception& e) {
  LOG(ERROR) << "cannot select runtime setting: " << e.what();
  return False;
}

static Bool RimeSelectSetting(RimeSessionId session_id,
                              const char* schema_id,
                              const char* group,
                              const char* const* values,
                              size_t count) {
  return SelectRuntimeSetting(session_id, schema_id, group, values, count,
                              false);
}

static Bool RimeSelectTypeOption(RimeSessionId session_id,
                                 const char* schema_id,
                                 const char* group,
                                 const char* option) {
  return SelectRuntimeSetting(session_id, schema_id, group, &option, 1, true);
}

static Bool RimeGetSettingInfo(const char* schema_id,
                               const char* group,
                               char* label,
                               size_t label_size,
                               Bool* fixed) {
  if (!fixed || !label || !label_size)
    return False;
  SettingGroupConfig fallback;
  const auto* setting = FindRuntimeSetting(schema_id, group, &fallback);
  if (!setting)
    return False;
  const string title = setting->label.empty() ? group : setting->label;
  if (title.size() >= label_size)
    return False;
  title.copy(label, title.size());
  label[title.size()] = '\0';
  *fixed = setting->fixed ? True : False;
  return True;
}

static Bool RimeGetSetting(RimeSessionId session_id,
                           const char* schema_id,
                           const char* group,
                           RimeSettingMode* mode,
                           RimeSettingValue** values,
                           size_t* count) {
  if (!mode || !values || !count)
    return False;
  *values = nullptr;
  *count = 0;
  const auto session = FindSettingsSession(session_id, schema_id);
  SettingGroupConfig fallback;
  const auto* setting =
      FindRuntimeSetting(schema_id, group, &fallback, session);
  if (!setting)
    return False;
  const auto selected =
      ResolveSettingValues(session, schema_id, group, *setting);
  *mode = static_cast<RimeSettingMode>(setting->mode);
  auto* items = new RimeSettingValue[setting->options.size()]{};
  for (size_t i = 0; i < setting->options.size(); ++i) {
    const auto& item = setting->options[i];
    items[i] = {dup_string(item.value), dup_string(item.label),
                Bool(std::find(selected.begin(), selected.end(), item.value) !=
                     selected.end())};
  }
  *values = items;
  *count = setting->options.size();
  return True;
}

static void RimeFreeSettingValues(RimeSettingValue* values, size_t count) {
  if (!values)
    return;
  for (size_t i = 0; i < count; ++i) {
    delete[] values[i].value;
    delete[] values[i].label;
  }
  delete[] values;
}

static Bool RimeSelectCodeChoice(RimeSessionId session_id,
                                 size_t start,
                                 size_t end,
                                 const char* replacement) {
  if (!replacement)
    return False;
  auto session = Service::instance().GetSession(session_id);
  if (!session || !session->engine() || !session->context())
    return False;
  return Bool(session->engine()->HasCodeChoice(start, end, replacement) &&
              session->context()->ReplaceInput(start, end, replacement));
}

static Bool RimePrepareCodeChoiceLayers(RimeSessionId session_id) {
  auto session = Service::instance().GetSession(session_id);
  return Bool(session && session->engine() &&
              session->engine()->PrepareCodeChoiceLayers());
}

static void CopyCodeChoiceDetail(const CodeChoiceDetail& source,
                                 RimeCodeChoiceDetail& dest) {
  dest.choice.start = source.start;
  dest.choice.end = source.end;
  dest.choice.label = dup_string(source.label);
  dest.choice.replacement = dup_string(source.replacement);
  dest.display_code =
      source.display_code.empty() ? nullptr : dup_string(source.display_code);
}

static void FreeCodeChoiceDetail(RimeCodeChoiceDetail& item) {
  delete[] item.choice.label;
  delete[] item.choice.replacement;
  delete[] item.display_code;
}

static Bool RimeGetCodeChoiceDetails(RimeSessionId session_id,
                                     RimeCodeChoiceDetail** choices,
                                     size_t* count) {
  if (!choices || !count)
    return False;
  *choices = nullptr;
  *count = 0;
  auto session = Service::instance().GetSession(session_id);
  if (!session || !session->engine())
    return False;
  vector<CodeChoiceDetail> result;
  session->engine()->GetCodeChoiceDetails(&result);
  if (result.empty())
    return True;
  auto* items = new RimeCodeChoiceDetail[result.size()]{};
  for (size_t i = 0; i < result.size(); ++i)
    CopyCodeChoiceDetail(result[i], items[i]);
  *choices = items;
  *count = result.size();
  return True;
}

static void RimeFreeCodeChoiceDetails(RimeCodeChoiceDetail* choices,
                                      size_t count) {
  if (!choices)
    return;
  for (size_t i = 0; i < count; ++i)
    FreeCodeChoiceDetail(choices[i]);
  delete[] choices;
}

static void RimeFreeCodeChoiceGraph(RimeCodeChoiceGraph* graph) {
  if (!graph)
    return;
  for (size_t i = 0; i < graph->num_nodes; ++i)
    FreeCodeChoiceDetail(graph->nodes[i].detail);
  for (size_t i = 0; i < graph->num_relations; ++i)
    delete[] graph->relations[i].display_code;
  delete[] graph->nodes;
  delete[] graph->relations;
  *graph = {};
}

static Bool RimeGetCodeChoiceGraph(RimeSessionId session_id,
                                   size_t from,
                                   RimeCodeChoiceGraph* graph) {
  if (!graph)
    return False;
  *graph = {};
  auto session = Service::instance().GetSession(session_id);
  if (!session || !session->engine() || !session->context())
    return False;
  const auto& input = session->context()->input();
  if (from > session->context()->caret_pos() || from > input.size() ||
      (from < input.size() &&
       (static_cast<unsigned char>(input[from]) & 0xc0) == 0x80))
    return False;
  try {
    graph->editable_start =
        session->context()->composition().GetConfirmedPosition();
    const auto& data = session->engine()->GetCodeChoiceGraph(from);
    if (!data.choices.empty()) {
      graph->nodes = new RimeCodeChoiceNode[data.choices.size()]{};
      graph->num_nodes = data.choices.size();
      for (size_t i = 0; i < graph->num_nodes; ++i) {
        CopyCodeChoiceDetail(data.choices[i], graph->nodes[i].detail);
        graph->nodes[i].primary = True;
      }
    }
    if (!data.relations.empty()) {
      graph->relations = new RimeCodeChoiceRelation[data.relations.size()]{};
      graph->num_relations = data.relations.size();
      for (size_t i = 0; i < graph->num_relations; ++i) {
        const auto& link = data.relations[i];
        if (data.choices[link.child].nested)
          graph->nodes[link.child].primary = False;
        graph->relations[i] = {link.parent, link.child,
                               link.display_code.empty()
                                   ? nullptr
                                   : dup_string(link.display_code)};
      }
    }
    return True;
  } catch (const std::exception& e) {
    LOG(ERROR) << "cannot read code choices: " << e.what();
    RimeFreeCodeChoiceGraph(graph);
    return False;
  }
}

static Bool RimeSetInputWithCaret(RimeSessionId session_id,
                                  const char* input,
                                  size_t caret) {
  auto session = Service::instance().GetSession(session_id);
  return Bool(input && session && session->context() &&
              session->context()->SetInputWithCaret(input, caret));
}

static Bool RimeConfigurePanel(RimeSessionId id, int flags) {
  auto session = Service::instance().GetSession(id);
  if (!session || !session->context())
    return False;
  session->context()->panel().Configure(flags);
  return True;
}

static const RimePanelSnapshot* RimeGetPanelSnapshot(RimeSessionId id) {
  auto session = Service::instance().GetSession(id);
  if (!session || !session->context() || !session->context()->panel().enabled())
    return nullptr;
  return MakePanelSnapshot(id, *session);
}

static Bool RimePanelActionForSession(RimeSessionId id,
                                      uint64_t revision,
                                      RimePanelAction action,
                                      size_t index) {
  auto session = Service::instance().GetSession(id);
  if (!session || !session->context() || !session->schema())
    return False;
  auto* ctx = session->context();
  auto& panel = ctx->panel();
  if (!panel.enabled() || revision != panel.revision() || Menu::IsPreparing())
    return False;
  // The library is a schema resource, fetched only on explicit activation.
  // Ordinary keystrokes do not allocate the palette or scan its entries.
  if (action == RIME_PANEL_EMOJI && !panel.emoji_open() && ctx->HasMenu()) {
    auto* config = session->schema()->config();
    if (config)
      panel.LoadEmojiLibrary(config->GetList("punctuator/emoji"));
  }
  return Bool(
      panel.Action(revision, action, index, session->schema()->page_size()));
}

static Bool RimeSetEditorContext(RimeSessionId session_id,
                                 const RimeEditorContext* editor) {
  auto session = Service::instance().GetSession(session_id);
  auto* context = session ? session->context() : nullptr;
  if (!context)
    return False;
  if (!editor) {
    context->SetEditorContext(std::nullopt);
    return True;
  }
  constexpr int minimum_size = offsetof(RimeEditorContext, selection) +
                               sizeof(RimeEditorSelection) - sizeof(int);
  if (editor->data_size < minimum_size ||
      editor->selection < RIME_EDITOR_SELECTION_UNKNOWN ||
      editor->selection > RIME_EDITOR_SELECTION_RANGE) {
    return False;
  }
  const auto copy = [](const RimeStringSlice& slice,
                       std::optional<string>& output) {
    if (!slice.str)
      return slice.length == 0;
    if (slice.length > RIME_EDITOR_CONTEXT_MAX_BYTES ||
        !utf8::is_valid(slice.str, slice.str + slice.length)) {
      return false;
    }
    output.emplace(slice.str, slice.length);
    return true;
  };
  Context::EditorContext value{editor->id, {}, {}, {}};
  if (!copy(editor->text_before, value.text_before) ||
      !copy(editor->text_after, value.text_after)) {
    return False;
  }
  if (editor->selection != RIME_EDITOR_SELECTION_UNKNOWN)
    value.has_selection = editor->selection == RIME_EDITOR_SELECTION_RANGE;
  context->SetEditorContext(std::move(value));
  return True;
}

static Bool RimeGetCandidatePreview(RimeSessionId session_id,
                                    RimeCandidatePreview* preview) {
  if (!preview || preview->data_size <= 0)
    return False;
  RIME_STRUCT_CLEAR(*preview);

  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  Context* ctx = session->context();
  if (!ctx)
    return False;

  return fill_candidate_preview(ctx->GetCandidatePreview(), preview);
}

static Bool RimeFreeCandidatePreview(RimeCandidatePreview* preview) {
  if (!preview)
    return False;
  delete[] preview->text_before_selection;
  delete[] preview->selected_text;
  delete[] preview->text_after_selection;
  RIME_STRUCT_CLEAR(*preview);
  return True;
}

static Bool RimeHighlightCandidate(RimeSessionId session_id, size_t index) {
  return (Bool)do_with_candidate(session_id, index, &Context::Highlight);
}

static Bool RimeHighlightCandidateOnCurrentPage(RimeSessionId session_id,
                                                size_t index) {
  return (Bool)do_with_candidate_on_current_page(session_id, index,
                                                 &Context::Highlight);
}

RIME_DEPRECATED Bool RimeSelectCandidate(RimeSessionId session_id,
                                         size_t index) {
  return (Bool)do_with_candidate(session_id, index, &Context::Select);
}

RIME_DEPRECATED Bool RimeSelectCandidateOnCurrentPage(RimeSessionId session_id,
                                                      size_t index) {
  return (Bool)do_with_candidate_on_current_page(session_id, index,
                                                 &Context::Select);
}

RIME_DEPRECATED Bool RimeDeleteCandidate(RimeSessionId session_id,
                                         size_t index) {
  return (Bool)do_with_candidate(session_id, index, &Context::DeleteCandidate);
}

RIME_DEPRECATED Bool RimeDeleteCandidateOnCurrentPage(RimeSessionId session_id,
                                                      size_t index) {
  return (Bool)do_with_candidate_on_current_page(session_id, index,
                                                 &Context::DeleteCandidate);
}

static Bool RimeSelectSwitch(RimeSessionId session_id,
                             const char* option,
                             Bool value) {
  auto session = Service::instance().GetSession(session_id);
  if (!session || !option || !session->engine() ||
      session->engine()->active_engine() != session->engine())
    return False;
  return Bool(session->engine()->SelectSwitch(option, !!value));
}

static Bool RimeEditCandidate(RimeSessionId session_id,
                              size_t index,
                              Bool on_current_page,
                              const char* action) {
  if (!action)
    return False;
  std::string_view name(action);
  const bool query = name.substr(0, 4) == "can_";
  if (query)
    name.remove_prefix(4);
  auto edit = user_rank::EditAction::kResetManual;
  if (name == "manual_up") {
    edit = user_rank::EditAction::kMoveUp;
  } else if (name == "manual_down") {
    edit = user_rank::EditAction::kMoveDown;
  } else if (name == "manual_delete") {
    edit = user_rank::EditAction::kResetManual;
  } else if (name == "auto_delete") {
    edit = user_rank::EditAction::kResetAuto;
  } else {
    return False;
  }
  auto session = Service::instance().GetSession(session_id);
  if (!session || !session->engine() || !session->context())
    return False;
  auto* ctx = session->context();
  if (!ctx->IsComposing() || !ctx->HasMenu())
    return False;
  auto& seg = ctx->composition().back();
  if (on_current_page) {
    auto* schema = session->schema();
    if (!schema || schema->page_size() <= 0)
      return False;
    const size_t page_size = schema->page_size();
    if (index >= page_size)
      return False;
    index += seg.selected_index / page_size * page_size;
  }
  if (index == size_t(-1))
    return False;
  if (query)
    return Bool(user_rank::CanEdit(session->engine(), ctx, index, edit));
  return Bool(user_rank::ApplyEditAction(session->engine(), ctx, edit, index));
}

static void RimeFreeStringList(RimeStringList* list) {
  if (!list)
    return;
  for (size_t i = 0; i < list->size; ++i)
    delete[] list->list[i];
  delete[] list->list;
  *list = {};
}

template <class Container>
static void CopyStringList(const Container& values, RimeStringList* list) {
  list->list = new char*[values.size()]{};
  for (const auto& value : values) {
    list->list[list->size] = dup_string(value);
    ++list->size;
  }
}

static Bool RimeGetSettings(const char* schema_id, RimeStringList* groups) {
  if (!groups)
    return False;
  *groups = {};
  if (!schema_id || !safe_path::ValidRelativeName(schema_id) ||
      Service::instance().deployer().SchemaDeploymentFailed(schema_id))
    return False;
  Schema schema(schema_id);
  map<string, SettingGroupConfig> settings;
  if (!SettingGroupConfig::LoadGroups(schema.config(), &settings))
    return False;
  vector<string> names;
  the<Config> user;
  auto selected = [&](const string& group, const string& value) {
    if (!user) {
      if (auto* component = Config::Require("user_config"))
        user.reset(component->Create("user"));
    }
    const auto values =
        settings.at(group).RestoreValues(user.get(), schema_id, group);
    return std::find(values.begin(), values.end(), value) != values.end();
  };
  for (const auto& entry : settings) {
    if (entry.second.Visible(settings, selected))
      names.push_back(entry.first);
  }
  CopyStringList(names, groups);
  return True;
}

static void RimeFreeDeploymentResult(RimeDeploymentResult* result) {
  if (!result)
    return;
  RimeFreeStringList(&result->schema_ids);
  RimeFreeStringList(&result->successful_schemas);
  RimeFreeStringList(&result->failed_schemas);
  *result = {};
}

static Bool RimeGetDeploymentResult(RimeDeploymentResult* result) {
  if (!result)
    return False;
  *result = {};
  auto& deployer = Service::instance().deployer();
  if (deployer.IsWorking() || deployer.IsDeployingSchemas())
    return False;
  try {
    auto snapshot = deployer.LastDeploymentResult();
    if (!snapshot)
      return False;
    CopyStringList(snapshot->schema_ids, &result->schema_ids);
    CopyStringList(snapshot->successful_schemas, &result->successful_schemas);
    CopyStringList(snapshot->failed_schemas, &result->failed_schemas);
    result->success = Bool(snapshot->success);
    return True;
  } catch (...) {
    RimeFreeDeploymentResult(result);
    return False;
  }
}

static Bool RimeDeploymentHasOtherFailure() {
  try {
    auto& deployer = Service::instance().deployer();
    if (deployer.IsWorking() || deployer.IsDeployingSchemas())
      return True;
    auto snapshot = deployer.LastDeploymentResult();
    return Bool(!snapshot || snapshot->other_task_failed);
  } catch (...) {
    return True;
  }
}

static Bool RimeGetInitialSchema(char* schema_id, size_t buffer_size) {
  if (!schema_id || !buffer_size)
    return False;
  schema_id[0] = '\0';
  try {
    const auto id = Service::instance().InitialSchemaId();
    if (id.empty() || id.size() >= buffer_size)
      return False;
    id.copy(schema_id, id.size());
    schema_id[id.size()] = '\0';
    return True;
  } catch (...) {
    return False;
  }
}

static Bool RimePrewarmSchemaImpl(const char* schema_id,
                                  RimeStringList* paths,
                                  bool prepare_code_choice_layers,
                                  const function<bool()>& cancelled = {}) {
  if (!paths)
    return False;
  *paths = {};
  try {
    vector<string> files;
    if (!Service::instance().PrewarmSchema(schema_id ? schema_id : "", &files,
                                           prepare_code_choice_layers,
                                           cancelled))
      return False;
    CopyStringList(files, paths);
    return True;
  } catch (const std::exception& ex) {
    LOG(WARNING) << "schema prewarm failed: " << ex.what();
  } catch (...) {
    LOG(WARNING) << "schema prewarm failed.";
  }
  RimeFreeStringList(paths);
  return False;
}

static Bool RimePrewarmSchema(const char* schema_id, RimeStringList* paths) {
  return RimePrewarmSchemaImpl(schema_id, paths, false);
}

static Bool RimePrewarmSchemaWithCodeChoices(const char* schema_id,
                                             RimeStringList* paths) {
  return RimePrewarmSchemaImpl(schema_id, paths, true);
}

static Bool RimePrewarmSchemaInterruptible(const char* schema_id,
                                           RimeStringList* paths,
                                           Bool prepare_code_choice_layers,
                                           Bool (*cancelled)(void*),
                                           void* userdata) {
  function<bool()> should_cancel;
  if (cancelled)
    should_cancel = [cancelled, userdata] { return cancelled(userdata); };
  return RimePrewarmSchemaImpl(schema_id, paths, prepare_code_choice_layers,
                               should_cancel);
}

static void RimeReleasePrewarm() {
  Service::instance().ReleasePrewarm();
}

static const char* RimeGetInput(RimeSessionId session_id) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return NULL;
  Context* ctx = session->context();
  if (!ctx)
    return NULL;
  return ctx->input().c_str();
}

RIME_DEPRECATED Bool RimeSetInput(RimeSessionId session_id, const char* input) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return False;
  Context* ctx = session->context();
  if (!ctx)
    return False;
  ctx->set_input(input);
  return True;
}

static size_t RimeGetCaretPos(RimeSessionId session_id) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return 0;
  Context* ctx = session->context();
  if (!ctx)
    return 0;
  return ctx->caret_pos();
}

static void RimeSetCaretPos(RimeSessionId session_id, size_t caret_pos) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return;
  Context* ctx = session->context();
  if (!ctx)
    return;
  return ctx->set_caret_pos(caret_pos);
}

static RimeStringSlice RimeGetStateLabelAbbreviated(RimeSessionId session_id,
                                                    const char* option_name,
                                                    Bool state,
                                                    Bool abbreviated) {
  an<Session> session(Service::instance().GetSession(session_id));
  if (!session)
    return {nullptr, 0};
  Config* config = session->schema()->config();
  if (!config)
    return {nullptr, 0};
  Switches switches(config);
  StringSlice label = switches.GetStateLabel(option_name, state, abbreviated);
  return {label.str, label.length};
}

static const char* RimeGetStateLabel(RimeSessionId session_id,
                                     const char* option_name,
                                     Bool state) {
  return RimeGetStateLabelAbbreviated(session_id, option_name, state, False)
      .str;
}

void RimeGetSharedDataDirSecure(char* dir, size_t buffer_size);
void RimeGetUserDataDirSecure(char* dir, size_t buffer_size);
void RimeGetPrebuiltDataDirSecure(char* dir, size_t buffer_size);
void RimeGetStagingDirSecure(char* dir, size_t buffer_size);
void RimeGetSyncDirSecure(char* dir, size_t buffer_size);
const char* RimeGetVersion();

RIME_API RIME_FLAVORED(RimeApi) * RIME_FLAVORED(rime_get_api)() {
  static RIME_FLAVORED(RimeApi) s_api = {};
  if (!s_api.data_size) {
    RIME_STRUCT_INIT(RIME_FLAVORED(RimeApi), s_api);
    s_api.setup = &RimeSetup;
    s_api.set_notification_handler = &RimeSetNotificationHandler;
    s_api.initialize = &RimeInitialize;
    s_api.finalize = &RimeFinalize;
    s_api.start_maintenance = &RimeStartMaintenance;
    s_api.is_maintenance_mode = &RimeIsMaintenancing;
    s_api.join_maintenance_thread = &RimeJoinMaintenanceThread;
    s_api.deployer_initialize = &RimeDeployerInitialize;
    s_api.prebuild = &RimePrebuildAllSchemas;
    s_api.deploy = &RimeDeployWorkspace;
    s_api.deploy_schema = &RimeDeploySchema;
    s_api.deploy_config_file = &RimeDeployConfigFile;
    s_api.sync_user_data = &RimeSyncUserData;
    s_api.create_session = &RimeCreateSession;
    s_api.find_session = &RimeFindSession;
    s_api.destroy_session = &RimeDestroySession;
    s_api.cleanup_stale_sessions = &RimeCleanupStaleSessions;
    s_api.cleanup_all_sessions = &RimeCleanupAllSessions;
    s_api.process_key = &RimeProcessKey;
    s_api.commit_composition = &RimeCommitComposition;
    s_api.clear_composition = &RimeClearComposition;
    s_api.get_commit = &RimeGetCommit;
    s_api.free_commit = &RimeFreeCommit;
    s_api.get_context = &RimeGetContext;
    s_api.free_context = &RimeFreeContext;
    s_api.get_status = &RimeGetStatus;
    s_api.free_status = &RimeFreeStatus;
    s_api.set_option = &RimeSetOption;
    s_api.get_option = &RimeGetOption;
    s_api.set_property = &RimeSetProperty;
    s_api.get_property = &RimeGetProperty;
    s_api.get_schema_list = &RimeGetSchemaList;
    s_api.free_schema_list = &RimeFreeSchemaList;
    s_api.get_current_schema = &RimeGetCurrentSchema;
    s_api.select_schema = &RimeSelectSchema;
    s_api.schema_open = &RimeSchemaOpen;
    s_api.config_open = &RimeConfigOpen;
    s_api.user_config_open = &RimeUserConfigOpen;
    s_api.config_close = &RimeConfigClose;
    s_api.config_get_bool = &RimeConfigGetBool;
    s_api.config_get_int = &RimeConfigGetInt;
    s_api.config_get_double = &RimeConfigGetDouble;
    s_api.config_get_string = &RimeConfigGetString;
    s_api.config_get_cstring = &RimeConfigGetCString;
    s_api.config_update_signature = &RimeConfigUpdateSignature;
    s_api.config_begin_map = &RimeConfigBeginMap;
    s_api.config_next = &RimeConfigNext;
    s_api.config_end = &RimeConfigEnd;
    s_api.simulate_key_sequence = &RimeSimulateKeySequence;
    s_api.register_module = &RIME_FLAVORED(RimeRegisterModule);
    s_api.find_module = &RimeFindModule;
    s_api.run_task = &RimeRunTask;
    s_api.get_shared_data_dir = &RimeGetSharedDataDir;
    s_api.get_user_data_dir = &RimeGetUserDataDir;
    s_api.get_sync_dir = &RimeGetSyncDir;
    s_api.get_user_id = &RimeGetUserId;
    s_api.get_user_data_sync_dir = &RimeGetUserDataSyncDir;
    s_api.config_init = &RimeConfigInit;
    s_api.config_load_string = &RimeConfigLoadString;
    s_api.config_set_bool = &RimeConfigSetBool;
    s_api.config_set_int = &RimeConfigSetInt;
    s_api.config_set_double = &RimeConfigSetDouble;
    s_api.config_set_string = &RimeConfigSetString;
    s_api.config_get_item = &RimeConfigGetItem;
    s_api.config_set_item = &RimeConfigSetItem;
    s_api.config_clear = &RimeConfigClear;
    s_api.config_create_list = &RimeConfigCreateList;
    s_api.config_create_map = &RimeConfigCreateMap;
    s_api.config_list_size = &RimeConfigListSize;
    s_api.config_begin_list = &RimeConfigBeginList;
    s_api.get_input = &RimeGetInput;
    s_api.get_caret_pos = &RimeGetCaretPos;
    s_api.select_candidate = &RimeSelectCandidate;
    s_api.get_version = &RimeGetVersion;
    s_api.set_caret_pos = &RimeSetCaretPos;
    s_api.select_candidate_on_current_page = &RimeSelectCandidateOnCurrentPage;
    s_api.candidate_list_begin = &RimeCandidateListBegin;
    s_api.candidate_list_next = &RimeCandidateListNext;
    s_api.candidate_list_end = &RimeCandidateListEnd;
    s_api.candidate_list_from_index = &RimeCandidateListFromIndex;
    s_api.get_prebuilt_data_dir = &RimeGetPrebuiltDataDir;
    s_api.get_staging_dir = &RimeGetStagingDir;
    s_api.get_state_label = &RimeGetStateLabel;
    s_api.delete_candidate = &RimeDeleteCandidate;
    s_api.delete_candidate_on_current_page = &RimeDeleteCandidateOnCurrentPage;
    s_api.get_state_label_abbreviated = &RimeGetStateLabelAbbreviated;
    s_api.set_input = &RimeSetInput;
    s_api.get_shared_data_dir_s = &RimeGetSharedDataDirSecure;
    s_api.get_user_data_dir_s = &RimeGetUserDataDirSecure;
    s_api.get_prebuilt_data_dir_s = &RimeGetPrebuiltDataDirSecure;
    s_api.get_staging_dir_s = &RimeGetStagingDirSecure;
    s_api.get_sync_dir_s = &RimeGetSyncDirSecure;
    s_api.highlight_candidate = &RimeHighlightCandidate;
    s_api.highlight_candidate_on_current_page =
        &RimeHighlightCandidateOnCurrentPage;
    s_api.change_page = &RimeChangePage;
    s_api.get_candidate_preview = &RimeGetCandidatePreview;
    s_api.free_candidate_preview = &RimeFreeCandidatePreview;
    s_api.get_code_choices = &RimeGetCodeChoices;
    s_api.free_code_choices = &RimeFreeCodeChoices;
    s_api.select_code_choice = &RimeSelectCodeChoice;
    s_api.get_type_option = &RimeGetTypeOption;
    s_api.select_type_option = &RimeSelectTypeOption;
    s_api.get_type_options = &RimeGetTypeOptions;
    s_api.free_type_options = &RimeFreeTypeOptions;
    s_api.edit_candidate = &RimeEditCandidate;
    s_api.get_deployment_result = &RimeGetDeploymentResult;
    s_api.free_deployment_result = &RimeFreeDeploymentResult;
    s_api.get_initial_schema = &RimeGetInitialSchema;
    s_api.prewarm_schema = &RimePrewarmSchema;
    s_api.free_string_list = &RimeFreeStringList;
    s_api.release_prewarm = &RimeReleasePrewarm;
    s_api.deployment_has_other_failure = &RimeDeploymentHasOtherFailure;
    s_api.select_switch = &RimeSelectSwitch;
    s_api.get_settings = &RimeGetSettings;
    s_api.get_setting = &RimeGetSetting;
    s_api.free_setting_values = &RimeFreeSettingValues;
    s_api.select_setting = &RimeSelectSetting;
    s_api.get_setting_info = &RimeGetSettingInfo;
    s_api.get_code_choice_details = &RimeGetCodeChoiceDetails;
    s_api.free_code_choice_details = &RimeFreeCodeChoiceDetails;
    s_api.prepare_code_choice_layers = &RimePrepareCodeChoiceLayers;
    s_api.prewarm_schema_with_code_choices = &RimePrewarmSchemaWithCodeChoices;
    s_api.prewarm_schema_interruptible = &RimePrewarmSchemaInterruptible;
    s_api.get_code_choice_graph = &RimeGetCodeChoiceGraph;
    s_api.free_code_choice_graph = &RimeFreeCodeChoiceGraph;
    s_api.set_input_with_caret = &RimeSetInputWithCaret;
    s_api.set_log_handler = &RimeSetLogHandler;
    s_api.set_editor_context = &RimeSetEditorContext;
    s_api.configure_panel = &RimeConfigurePanel;
    s_api.get_panel_snapshot = &RimeGetPanelSnapshot;
    s_api.free_panel_snapshot = &FreePanelSnapshot;
    s_api.panel_action = &RimePanelActionForSession;
  }
  return &s_api;
}
