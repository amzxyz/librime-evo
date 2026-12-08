//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2013-04-16 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_USER_DB_H_
#define RIME_USER_DB_H_

#include <stdint.h>
#include <map>
#include <rime/component.h>
#include <rime/dict/db.h>
#include <rime/dict/db_utils.h>

namespace rime {

inline constexpr char kUserDbFormat[] = "userdb-v1";

using TickCount = uint64_t;

/// Properties of a user db entry value.
struct RIME_DLL UserDbValue {
  int commits = 0;
  double dynamic = 0.0;
  TickCount last_tick = 0;

  UserDbValue() = default;
  UserDbValue(const string& value);

  string Pack() const;
  bool Unpack(const string& value);
};

// 五字段：commits,dynamic,last_tick,position,manual_stamp。
struct RIME_DLL UserDbState {
  int commits = 0;
  double dynamic = 0.0;
  TickCount last_tick = 0;
  int position = 0;
  uint64_t manual_stamp = 0;

  bool Unpack(const string& value);
  string Pack() const;
  // 自动学习按双方各自 /tick 衰减合并。
  void MergeAutomatic(const UserDbState& other,
                      TickCount local_tick,
                      TickCount remote_tick);
  // 手排按最新版本覆盖，清除操作同样有效。
  void MergeManual(const UserDbState& other);
  void Merge(const UserDbState& other,
             TickCount local_tick,
             TickCount remote_tick);
  bool Learn(int selection_count, TickCount present_tick);
  bool MarkDeleted(TickCount present_tick);
  double Score(TickCount present_tick) const;
  bool has_learning() const {
    return commits >= 0 && (commits > 0 || dynamic > 0.0);
  }
  bool is_auto_deleted() const { return commits < 0; }
  bool has_manual_position() const { return manual_stamp != 0 && position > 0; }
  void SetManualVersion(int new_position, uint64_t version);
};

/**
 * A placeholder class for user db.
 *
 * Note: do not directly use this class to instantiate a user db.
 * Instead, use the rime::UserDbWrapper<T> template, which creates
 * wrapper classes for underlying implementations of rime::Db.
 */
class UserDb {
 public:
  static string snapshot_extension();

  /// Abstract class for a user db component.
  class Component : public Db::Component {
   public:
    virtual string extension() const = 0;
  };

  /// Requires a registered component for a user db class.
  static Component* Require(const string& name) {
    return dynamic_cast<Component*>(Db::Require(name));
  }

  UserDb() = delete;
};

/// A helper class to provide extra functionalities related to user db.
class UserDbHelper {
 public:
  UserDbHelper(Db* db) : db_(db) {}
  UserDbHelper(const the<Db>& db) : db_(db.get()) {}
  UserDbHelper(const an<Db>& db) : db_(db.get()) {}

  RIME_DLL bool UpdateUserInfo();
  RIME_DLL static bool IsUniformFormat(const path& file_path);
  RIME_DLL bool UniformBackup(const path& snapshot_file);
  RIME_DLL bool UniformRestore(const path& snapshot_file);

  bool IsUserDb();
  string GetDbName();
  string GetUserId();
  string GetRimeVersion();

 protected:
  Db* db_;
};

/// A template to define a user db class based on an implementation of rime::Db.
template <class BaseDb>
class UserDbWrapper : public BaseDb {
 public:
  RIME_DLL UserDbWrapper(const path& file_path, const string& db_name);

  bool CreateMetadata() override {
    return BaseDb::CreateMetadata() && UserDbHelper(this).UpdateUserInfo();
  }
  bool Backup(const path& snapshot_file) override {
    return UserDbHelper::IsUniformFormat(snapshot_file)
               ? UserDbHelper(this).UniformBackup(snapshot_file)
               : BaseDb::Backup(snapshot_file);
  }
  bool Restore(const path& snapshot_file) override {
    return UserDbHelper::IsUniformFormat(snapshot_file)
               ? UserDbHelper(this).UniformRestore(snapshot_file)
               : BaseDb::Restore(snapshot_file);
  }
};

/// Implements a component that serves as a factory for a user db class.
template <class BaseDb>
class UserDbComponent : public UserDb::Component, protected DbComponentBase {
 public:
  using UserDbImpl = UserDbWrapper<BaseDb>;
  Db* Create(const string& name) override {
    return new UserDbImpl(DbFilePath(name, extension()), name);
  }

  string extension() const override;
};

class UserDbMerger : public Sink {
 public:
  explicit UserDbMerger(Db* db);
  ~UserDbMerger() override;

  bool MetaPut(const string& key, const string& value) override;
  bool Put(const string& key, const string& value) override;

  void CloseMerge();
  // 保留远端数据库的全局计数。
  void ObserveClock(uint64_t clock);
  void ObserveTick(uint64_t tick);
  bool failed() const { return failed_; }

 protected:
  Db* db_;
  bool failed_ = false;
  bool closed_ = false;
  uint64_t observed_manual_stamp_ = 0;
  TickCount local_tick_ = 0;
  TickCount remote_tick_ = 0;
  TickCount max_tick_ = 0;
  bool remote_tick_ready_ = false;
};

class UserDbImporter : public Sink {
 public:
  explicit UserDbImporter(Db* db);

  bool MetaPut(const string& key, const string& value) override;
  bool Put(const string& key, const string& value) override;

 protected:
  Db* db_;
};

}  // namespace rime

#endif  // RIME_USER_DB_H_
