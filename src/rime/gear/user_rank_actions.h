// Copyright RIME Developers
// Distributed under the BSD License
#ifndef RIME_GEAR_USER_RANK_ACTIONS_H_
#define RIME_GEAR_USER_RANK_ACTIONS_H_
#include <cstddef>

namespace rime {
class Context;
class Engine;
namespace user_rank {
enum class EditAction { kMoveUp, kMoveDown, kResetManual, kResetAuto };
bool CanEdit(Engine* engine, Context* ctx, size_t index, EditAction action);
bool ApplyEditAction(Engine* engine,
                     Context* ctx,
                     EditAction action,
                     size_t index = size_t(-1));
}  // namespace user_rank
}  // namespace rime
#endif  // RIME_GEAR_USER_RANK_ACTIONS_H_
