// 统一使用带元数据的 TSV 快照。
#ifndef RIME_LEVER_USERDB_TSV_H_
#define RIME_LEVER_USERDB_TSV_H_

#include <string>
#include <rime/common.h>

namespace rime {
struct UserDbState;
namespace userdb_tsv {

// 解析五字段值。校验快照时可取归零前的规范文本。
bool DecodeValue(const std::string& raw,
                 UserDbState* state,
                 std::string* canonical);

// 每行三列：编码、词条、五字段值。
bool FormatUserEntry(const std::string& key,
                     const std::string& value,
                     std::string* line);

// 导入前校验整份快照，有错即拒绝。
bool ValidateSnapshot(const path& snapshot,
                      size_t* records,
                      std::string* error = nullptr);

}  // namespace userdb_tsv
}  // namespace rime
#endif  // RIME_LEVER_USERDB_TSV_H_
