//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_REWRITE_INTERNAL_H_
#define RIME_REWRITE_INTERNAL_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <ostream>

#include <boost/align/align_up.hpp>
#include <boost/endian/conversion.hpp>

namespace rime {
namespace rewrite_internal {

inline uint32_t ReadU32(const char* p) {
  return boost::endian::endian_load<uint32_t, sizeof(uint32_t),
                                    boost::endian::order::little>(
      reinterpret_cast<const unsigned char*>(p));
}

inline uint64_t ReadU64(const char* p) {
  return boost::endian::endian_load<uint64_t, sizeof(uint64_t),
                                    boost::endian::order::little>(
      reinterpret_cast<const unsigned char*>(p));
}

inline void StoreU32(char* p, uint32_t value) {
  boost::endian::endian_store<uint32_t, sizeof(uint32_t),
                              boost::endian::order::little>(
      reinterpret_cast<unsigned char*>(p), value);
}

inline void StoreU64(char* p, uint64_t value) {
  boost::endian::endian_store<uint64_t, sizeof(uint64_t),
                              boost::endian::order::little>(
      reinterpret_cast<unsigned char*>(p), value);
}

inline void WriteU32(std::ostream* out, uint32_t value) {
  std::array<char, sizeof(uint32_t)> bytes{};
  StoreU32(bytes.data(), value);
  out->write(bytes.data(), bytes.size());
}

inline void WriteU64(std::ostream* out, uint64_t value) {
  std::array<char, sizeof(uint64_t)> bytes{};
  StoreU64(bytes.data(), value);
  out->write(bytes.data(), bytes.size());
}

inline void WriteZeros(std::ostream* out, size_t count) {
  static constexpr std::array<char, 64> kZeros{};
  while (count > 0) {
    const size_t chunk = std::min(count, kZeros.size());
    out->write(kZeros.data(), chunk);
    count -= chunk;
  }
}

inline bool InRange(uint64_t offset, uint64_t size, uint64_t file_size) {
  return offset <= file_size && size <= file_size - offset;
}

inline bool FitsU32(size_t value) {
  return value <= std::numeric_limits<uint32_t>::max();
}

inline uint64_t AlignValue(uint64_t value, uint64_t alignment) {
  return boost::alignment::align_up(value, alignment);
}

}  // namespace rewrite_internal
}  // namespace rime

#endif  // RIME_REWRITE_INTERNAL_H_
