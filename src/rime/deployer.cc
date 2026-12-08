//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-12-01 GONG Chen <chen.sst@gmail.com>
//
#include <chrono>
#include <exception>
#include <utility>
#include <rime/common.h>
#include <rime/deployer.h>

namespace rime {

Deployer::Deployer()
    : shared_data_dir("."),
      user_data_dir("."),
      prebuilt_data_dir("build"),
      staging_dir("build"),
      sync_dir("sync"),
      user_id("unknown"),
      backup_config_files(true) {}

Deployer::~Deployer() {
  JoinWorkThread();
}

bool Deployer::RunSchemaDeployment(
    const function<bool(vector<string>*)>& select,
    const function<bool(DeploymentResult*)>& work) {
  if (deploying_schemas_.exchange(true)) {
    LOG(ERROR) << "schema deployment is already running.";
    return false;
  }
  struct Reset {
    std::atomic<bool>& running;
    ~Reset() { running = false; }
  } reset{deploying_schemas_};
  ResetDeploymentResult();
  DeploymentResult result;
  try {
    if (!select(&result.schema_ids)) {
      LOG(ERROR) << "schema deployment: selection failed.";
      return false;
    }
  } catch (const std::exception& ex) {
    LOG(ERROR) << "schema selection failed: " << ex.what();
    return false;
  } catch (...) {
    LOG(ERROR) << "schema selection failed.";
    return false;
  }
  try {
    if (!before_deploy_(this, result.schema_ids)) {
      LOG(ERROR) << "schema deployment: preparation observer failed.";
    } else {
      result.success = work(&result);
      if (!result.success)
        LOG(ERROR) << "schema deployment: build or finalization failed.";
    }
  } catch (const std::exception& ex) {
    LOG(ERROR) << "schema deployment failed: " << ex.what();
  } catch (...) {
    LOG(ERROR) << "schema deployment failed.";
  }
  for (const auto& id : result.schema_ids) {
    if (!result.successful_schemas.count(id)) {
      LOG(ERROR) << "deployment did not complete for schema '" << id << "'.";
      result.failed_schemas.insert(id);
    }
  }
  result.success = result.success && result.failed_schemas.empty();
  after_deploy_(this, result);
  {
    std::lock_guard<std::mutex> lock(deployment_result_mutex_);
    deployment_result_ = result;
    ++deployment_result_revision_;
  }
  return result.success;
}

std::optional<DeploymentResult> Deployer::LastDeploymentResult() {
  std::lock_guard<std::mutex> lock(deployment_result_mutex_);
  return deployment_result_;
}

bool Deployer::SchemaDeploymentFailed(const string& schema_id) {
  std::lock_guard<std::mutex> lock(deployment_result_mutex_);
  return deployment_result_ &&
         deployment_result_->failed_schemas.count(schema_id);
}

void Deployer::ResetDeploymentResult() {
  std::lock_guard<std::mutex> lock(deployment_result_mutex_);
  deployment_result_.reset();
  ++deployment_result_revision_;
}

bool Deployer::RunTask(const string& task_name, TaskInitializer arg) {
  auto* c = DeploymentTask::Require(task_name);
  if (!c) {
    LOG(ERROR) << "unknown deployment task: " << task_name;
    return false;
  }
  the<DeploymentTask> t(c->Create(arg));
  if (!t) {
    LOG(ERROR) << "error creating deployment task: " << task_name;
    return false;
  }
  return t->Run(this);
}

bool Deployer::ScheduleTask(const string& task_name, TaskInitializer arg) {
  auto* c = DeploymentTask::Require(task_name);
  if (!c) {
    LOG(ERROR) << "unknown deployment task: " << task_name;
    return false;
  }
  an<DeploymentTask> t(c->Create(arg));
  if (!t) {
    LOG(ERROR) << "error creating deployment task: " << task_name;
    return false;
  }
  ScheduleTask(t);
  return true;
}

void Deployer::ScheduleTask(an<DeploymentTask> task) {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_tasks_.push(task);
}

an<DeploymentTask> Deployer::NextTask() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!pending_tasks_.empty()) {
    auto result = pending_tasks_.front();
    pending_tasks_.pop();
    return result;
  }
  // there is still chance that a task is added by another thread
  // right after this call... careful.
  return nullptr;
}

bool Deployer::HasPendingTasks() {
  std::lock_guard<std::mutex> lock(mutex_);
  return !pending_tasks_.empty();
}

bool Deployer::Run() {
  LOG(INFO) << "running deployment tasks:";
  message_sink_("deploy", "start");
  int success = 0;
  int failure = 0;
  bool other_task_failed = false;
  const auto initial_revision = [this] {
    std::lock_guard<std::mutex> lock(deployment_result_mutex_);
    return deployment_result_revision_;
  }();
  do {
    while (auto task = NextTask()) {
      size_t previous_revision;
      {
        std::lock_guard<std::mutex> lock(deployment_result_mutex_);
        previous_revision = deployment_result_revision_;
      }
      bool ok = false;
      try {
        ok = task->Run(this);
      } catch (const std::exception& ex) {
        LOG(ERROR) << "Error deploying: " << ex.what();
      } catch (...) {
        LOG(ERROR) << "Error deploying.";
      }
      if (ok) {
        ++success;
      } else {
        ++failure;
        std::lock_guard<std::mutex> lock(deployment_result_mutex_);
        if (previous_revision == deployment_result_revision_ ||
            !deployment_result_ || deployment_result_->failed_schemas.empty())
          other_task_failed = true;
      }
      // boost::this_thread::interruption_point();
    }
    LOG(INFO) << success + failure << " tasks ran: " << success << " success, "
              << failure << " failure.";
    {
      std::lock_guard<std::mutex> lock(deployment_result_mutex_);
      if (deployment_result_ && initial_revision != deployment_result_revision_)
        deployment_result_->other_task_failed = other_task_failed;
    }
    message_sink_("deploy", !failure ? "success" : "failure");
    // new tasks could have been enqueued while we were sending the message.
    // before quitting, double check if there is nothing left to do.
  } while (HasPendingTasks());
  return !failure;
}

bool Deployer::StartWork(bool maintenance_mode) {
  if (IsWorking()) {
    LOG(WARNING) << "a work thread is already running.";
    return false;
  }
  maintenance_mode_ = maintenance_mode;
  if (pending_tasks_.empty()) {
    return false;
  }
#ifdef RIME_NO_THREADING
  LOG(INFO) << "running " << pending_tasks_.size() << " tasks in main thread.";
  return Run();
#else
  LOG(INFO) << "starting work thread for " << pending_tasks_.size()
            << " tasks.";
  work_ = std::async(std::launch::async, [this] { Run(); });
  return work_.valid();
#endif
}

bool Deployer::StartMaintenance() {
  return StartWork(true);
}

bool Deployer::IsWorking() {
  if (!work_.valid())
    return false;
  auto status = work_.wait_for(std::chrono::milliseconds(0));
  return status != std::future_status::ready;
}

bool Deployer::IsMaintenanceMode() {
  return maintenance_mode_ && IsWorking();
}

void Deployer::JoinWorkThread() {
  if (work_.valid())
    work_.get();
}

void Deployer::JoinMaintenanceThread() {
  JoinWorkThread();
}

path Deployer::user_data_sync_dir() const {
  return sync_dir / user_id;
}

}  // namespace rime
