//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-08-08 GONG Chen <chen.sst@gmail.com>
//
#include <rime/context.h>
#include <rime/dict/auxiliary_db.h>
#include <rime/dict/mapped_file.h>
#include <rime/path_resolver.h>
#include <rime/switcher.h>
#include <rime/engine.h>
#include <rime/resource.h>
#include <rime/schema.h>
#include <rime/service.h>

#include <memory>

namespace rime {

Session::Session() {
  engine_.reset(Engine::Create());
  engine_->sink().connect([this](auto text) { OnCommit(text); });
  SessionId session_id = reinterpret_cast<SessionId>(this);
  engine_->message_sink().connect([session_id](auto type, auto value) {
    Service::instance().Notify(session_id, type, value);
  });
}

bool Session::ProcessKey(const KeyEvent& key_event) {
  return engine_->ProcessKey(key_event);
}

void Session::Activate() {
  last_active_time_ = time(nullptr);
}

void Session::ResetCommitText() {
  commit_text_.clear();
}

bool Session::CommitComposition() {
  if (!engine_)
    return false;
  if (auto* switcher = dynamic_cast<Switcher*>(engine_->active_engine())) {
    switcher->Deactivate();
    return false;
  }
  engine_->context()->Commit();
  return !commit_text_.empty();
}

void Session::ClearComposition() {
  if (!engine_)
    return;
  if (auto* switcher = dynamic_cast<Switcher*>(engine_->active_engine())) {
    switcher->Deactivate();
    return;
  }
  engine_->context()->AbortComposition();
}

void Session::ApplySchema(Schema* schema) {
  engine_->ApplySchema(schema);
}

void Session::OnCommit(const string& commit_text) {
  commit_text_ += commit_text;
}

Context* Session::context() const {
  return engine_ ? engine_->active_engine()->context() : nullptr;
}

Schema* Session::schema() const {
  return engine_ ? engine_->active_engine()->schema() : nullptr;
}

Service::Service() {
  deployer_.message_sink().connect(
      [this](auto type, auto value) { Notify(0, type, value); });
  deployer_.before_deploy().connect([this](Deployer*, const vector<string>&) {
    // No prewarm mapping may pin files that the compiler is about to replace.
    ReleasePrewarm();
    AuxiliaryDb::ReleaseShared();
  });
}

Service::~Service() {
  deployer_.JoinWorkThread();
  StopService();
}

void Service::StartService() {
  deployer_.ResetDeploymentResult();
  started_ = true;
}

void Service::StopService() {
  started_ = false;
  CleanupAllSessions();
  ReleasePrewarm();
  AuxiliaryDb::ReleaseShared();
}

string Service::InitialSchemaId() {
  if (disabled())
    return {};
  Schema defaults;
  auto* component = Config::Require("user_config");
  the<Config> user(component ? component->Create("user") : nullptr);
  return Switcher::InitialSchemaId(defaults.config(), user.get());
}

bool Service::PrewarmSchema(const string& schema_id, vector<string>* paths) {
  return PrewarmSchema(schema_id, paths, false);
}

bool Service::PrewarmSchema(const string& schema_id,
                            vector<string>* paths,
                            bool prepare_code_choice_layers) {
  return PrewarmSchema(schema_id, paths, prepare_code_choice_layers, {});
}

bool Service::PrewarmSchema(const string& schema_id,
                            vector<string>* paths,
                            bool prepare_code_choice_layers,
                            const function<bool()>& cancelled) {
  paths->clear();
  std::lock_guard<std::mutex> lock(prewarm_mutex_);
  if (disabled() || deployer_.IsDeployingSchemas() ||
      (cancelled && cancelled()))
    return false;
  const auto id = schema_id.empty() ? InitialSchemaId() : schema_id;
  if (id.empty() || !safe_path::ValidRelativeName(id) || id.front() == '.')
    return false;
  const bool same_schema =
      prewarm_schema_ && prewarm_schema_->schema_id() == id;
  if (same_schema &&
      (!prepare_code_choice_layers || prewarm_code_choice_layers_)) {
    *paths = prewarm_paths_;
    return true;
  }
  // A live session already owns its runtime resources. Do not create another
  // set of mappings in the middle of input or a schema switch.
  if (!sessions_.empty())
    return false;
  prewarm_pins_.clear();
  prewarm_schema_.reset();
  prewarm_paths_.clear();
  prewarm_code_choice_layers_ = false;
  the<Schema> schema = std::make_unique<Schema>(id);
  string compiled_id;
  if (!schema->config() ||
      !schema->config()->GetString("schema/schema_id", &compiled_id) ||
      compiled_id != id)
    return false;
  vector<an<void>> pins;
  vector<path> files;
  {
    ReadOnlyResourceCollector collector(&files);
    Engine::PrepareSchemaResources(schema.get(), &pins,
                                   prepare_code_choice_layers, cancelled);
  }
  if (cancelled && cancelled())
    return false;
  for (const auto& file : files)
    paths->push_back(file.u8string());
  prewarm_schema_ = std::move(schema);
  prewarm_pins_ = std::move(pins);
  prewarm_paths_ = *paths;
  prewarm_code_choice_layers_ = prepare_code_choice_layers;
  return true;
}

void Service::ReleasePrewarm() {
  std::lock_guard<std::mutex> lock(prewarm_mutex_);
  prewarm_pins_.clear();
  prewarm_schema_.reset();
  prewarm_paths_.clear();
  prewarm_code_choice_layers_ = false;
}

SessionId Service::CreateSession() {
  SessionId id = kInvalidSessionId;
  if (disabled())
    return id;
  try {
    auto session = New<Session>();
    session->Activate();
    id = reinterpret_cast<uintptr_t>(session.get());
    sessions_[id] = session;
    // Keep the single prepared schema pinned across editor/session changes.
    // Android can destroy the previous session before creating the next one.
  } catch (const std::exception& ex) {
    LOG(ERROR) << "Error creating session: " << ex.what();
  } catch (const string& ex) {
    LOG(ERROR) << "Error creating session: " << ex;
  } catch (const char* ex) {
    LOG(ERROR) << "Error creating session: " << ex;
  } catch (int ex) {
    LOG(ERROR) << "Error creating session: " << ex;
  } catch (...) {
    LOG(ERROR) << "Error creating session.";
  }
  return id;
}

an<Session> Service::GetSession(SessionId session_id) {
  if (disabled())
    return nullptr;
  SessionMap::iterator it = sessions_.find(session_id);
  if (it != sessions_.end()) {
    auto& session = it->second;
    session->Activate();
    return session;
  }
  return nullptr;
}

bool Service::DestroySession(SessionId session_id) {
  auto it = sessions_.find(session_id);
  if (it == sessions_.end())
    return false;
  sessions_.erase(it);
  return true;
}

void Service::CleanupStaleSessions() {
  time_t now = time(nullptr);
  int count = 0;
  for (auto it = sessions_.begin(); it != sessions_.end();) {
    if (it->second &&
        it->second->last_active_time() < now - Session::kLifeSpan) {
      sessions_.erase(it++);
      ++count;
    } else {
      ++it;
    }
  }
  if (count > 0) {
    LOG(INFO) << "Recycled " << count << " stale sessions.";
  }
}

void Service::CleanupAllSessions() {
  sessions_.clear();
}

void Service::SetNotificationHandler(const NotificationHandler& handler) {
  notification_handler_ = handler;
}

void Service::ClearNotificationHandler() {
  notification_handler_ = nullptr;
}

void Service::Notify(SessionId session_id,
                     const string& message_type,
                     const string& message_value) {
  if (notification_handler_) {
    std::lock_guard<std::mutex> lock(mutex_);
    notification_handler_(session_id, message_type.c_str(),
                          message_value.c_str());
  }
}

ResourceResolver* Service::CreateResourceResolver(const ResourceType& type) {
  the<FallbackResourceResolver> resolver =
      std::make_unique<FallbackResourceResolver>(type);
  resolver->set_root_path(deployer().user_data_dir);
  resolver->set_fallback_root_path(deployer().shared_data_dir);
  return resolver.release();
}

ResourceResolver* Service::CreateUserSpecificResourceResolver(
    const ResourceType& type) {
  the<ResourceResolver> resolver(new ResourceResolver(type));
  resolver->set_root_path(deployer().user_data_dir);
  return resolver.release();
}

ResourceResolver* Service::CreateDeployedResourceResolver(
    const ResourceType& type) {
  the<FallbackResourceResolver> resolver =
      std::make_unique<FallbackResourceResolver>(type);
  resolver->set_root_path(deployer().staging_dir);
  resolver->set_fallback_root_path(deployer().prebuilt_data_dir);
  return resolver.release();
}

ResourceResolver* Service::CreateStagingResourceResolver(
    const ResourceType& type) {
  the<ResourceResolver> resolver(new ResourceResolver(type));
  resolver->set_root_path(deployer().staging_dir);
  return resolver.release();
}

Service& Service::instance() {
  static the<Service> s_instance;
  if (!s_instance) {
    s_instance.reset(new Service);
  }
  return *s_instance;
}

}  // namespace rime
