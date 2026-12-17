// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_PUNCTUATION_PREVIEW_H_
#define RIME_PUNCTUATION_PREVIEW_H_

#include <rime/common.h>

namespace rime {

class Engine;

// Optional processor capability. The core also builds without the gears
// library. A query must never simulate a key or notify property observers.
class PunctuationPreview {
 public:
  virtual ~PunctuationPreview() = default;
  virtual string PreviewPunctuation(char key) const = 0;
  static string Query(Engine* engine, char key);
};

}  // namespace rime

#endif  // RIME_PUNCTUATION_PREVIEW_H_
