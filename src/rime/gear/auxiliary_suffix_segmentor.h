//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_AUXILIARY_SUFFIX_SEGMENTOR_H_
#define RIME_AUXILIARY_SUFFIX_SEGMENTOR_H_

#include <optional>
#include <boost/signals2/connection.hpp>
#include <rime/segmentor.h>

namespace rime {

class Context;

// Applies a trailing `AUX suffix to the ordinary spelling segment.
class AuxiliarySuffixSegmentor : public Segmentor {
 public:
  explicit AuxiliarySuffixSegmentor(const Ticket& ticket);

  bool Proceed(Segmentation* segmentation) override;

 private:
  struct PendingSelection {
    string input;
    size_t selected_end;
    size_t code_start;
    size_t code_end;
  };

  void CaptureSelection(Context* context);
  void ConsumeSelectedCode(Context* context);

  string trigger_ = "`";
  std::optional<PendingSelection> pending_selection_;
  boost::signals2::scoped_connection capture_selection_connection_;
  boost::signals2::scoped_connection consume_selection_connection_;
};

}  // namespace rime

#endif  // RIME_AUXILIARY_SUFFIX_SEGMENTOR_H_
