/*
 * SPDX-License-Identifier: MIT
 */

#include "crc32.h"

#include <array>
#include <cstddef>

#if defined(_M_X64) || defined(__x86_64__)
#define FNIRSI_CRC32_FOLDING 1
#include <immintrin.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define FNIRSI_PCLMUL_TARGET
#else
#include <cpuid.h>
#define FNIRSI_PCLMUL_TARGET __attribute__((target("pclmul,sse2")))
#endif
#endif

namespace fnirsi {

namespace {

constexpr size_t kSlices = 8;
constexpr size_t kWordBytes = 4;
using SliceTables = std::array<std::array<uint32_t, 256>, kSlices>;

constexpr SliceTables sliceTables() {
  SliceTables tables{kCrc32Table};
  for (size_t slice = 1; slice < kSlices; ++slice) {
    for (size_t byte = 0; byte < 256; ++byte) {
      const uint32_t before = tables[slice - 1][byte];
      tables[slice][byte] = (before >> 8) ^ tables[0][before & 0xFF];
    }
  }
  return tables;
}

constexpr SliceTables kSliceTables = sliceTables();

uint32_t wordAt(std::span<const uint8_t> bytes, size_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 |
         uint32_t{bytes[at + 3]} << 24;
}

uint32_t updateBySlicing(uint32_t crc, std::span<const uint8_t> bytes) {
  const SliceTables& t = kSliceTables;
  size_t at = 0;
  for (; at + kSlices <= bytes.size(); at += kSlices) {
    const uint32_t low = crc ^ wordAt(bytes, at);
    const uint32_t high = wordAt(bytes, at + kWordBytes);
    crc = t[7][low & 0xFF] ^ t[6][(low >> 8) & 0xFF] ^ t[5][(low >> 16) & 0xFF] ^ t[4][low >> 24] ^
          t[3][high & 0xFF] ^ t[2][(high >> 8) & 0xFF] ^ t[1][(high >> 16) & 0xFF] ^ t[0][high >> 24];
  }
  for (; at < bytes.size(); ++at) crc = (crc >> 8) ^ t[0][(crc ^ bytes[at]) & 0xFF];
  return crc;
}

uint32_t crc32BySlicing(std::span<const uint8_t> bytes, uint32_t before) { return ~updateBySlicing(~before, bytes); }

#ifdef FNIRSI_CRC32_FOLDING

constexpr size_t kLaneBytes = 16;
constexpr size_t kLanes = 4;
constexpr size_t kStrideBytes = kLanes * kLaneBytes;
constexpr unsigned kLaneBits = 8 * kLaneBytes;
constexpr unsigned kStrideBits = 8 * kStrideBytes;

constexpr uint64_t reflected(uint64_t value, unsigned bits) {
  uint64_t out = 0;
  for (unsigned bit = 0; bit < bits; ++bit) {
    if (((value >> bit) & 1u) != 0) out |= uint64_t{1} << (bits - 1 - bit);
  }
  return out;
}

constexpr uint64_t kPolynomial = (uint64_t{1} << 32) | reflected(kCrc32ReflectedPolynomial, 32);

constexpr uint64_t xToThePowerModPolynomial(unsigned power) {
  uint64_t remainder = 1;
  for (unsigned k = 0; k < power; ++k) {
    remainder <<= 1;
    if ((remainder >> 32) != 0) remainder ^= kPolynomial;
  }
  return remainder;
}

constexpr uint64_t foldFactor(unsigned power) { return reflected(xToThePowerModPolynomial(power), 33); }

constexpr uint64_t kStrideFoldLow = foldFactor(kStrideBits + 32);
constexpr uint64_t kStrideFoldHigh = foldFactor(kStrideBits - 32);
constexpr uint64_t kLaneFoldLow = foldFactor(kLaneBits + 32);
constexpr uint64_t kLaneFoldHigh = foldFactor(kLaneBits - 32);

bool cpuHasPclmulqdq() {
  constexpr unsigned kPclmulqdqBit = 1u << 1;
#if defined(_MSC_VER) && !defined(__clang__)
  int info[4] = {};
  __cpuid(info, 1);
  return (static_cast<unsigned>(info[2]) & kPclmulqdqBit) != 0;
#else
  unsigned eax = 0;
  unsigned ebx = 0;
  unsigned ecx = 0;
  unsigned edx = 0;
  if (__get_cpuid(1, &eax, &ebx, &ecx, &edx) == 0) return false;
  return (ecx & kPclmulqdqBit) != 0;
#endif
}

FNIRSI_PCLMUL_TARGET __m128i factors(uint64_t low, uint64_t high) {
  return _mm_set_epi64x(static_cast<long long>(high), static_cast<long long>(low));
}

FNIRSI_PCLMUL_TARGET __m128i lineAt(const uint8_t* at) {
  return _mm_loadu_si128(reinterpret_cast<const __m128i*>(at));
}

FNIRSI_PCLMUL_TARGET __m128i foldOnto(__m128i folded, __m128i by, __m128i next) {
  const __m128i low = _mm_clmulepi64_si128(folded, by, 0x00);
  const __m128i high = _mm_clmulepi64_si128(folded, by, 0x11);
  return _mm_xor_si128(_mm_xor_si128(low, high), next);
}

FNIRSI_PCLMUL_TARGET uint32_t updateByFolding(uint32_t crc, std::span<const uint8_t> bytes) {
  const uint8_t* at = bytes.data();
  size_t left = bytes.size();
  __m128i lanes[kLanes] = {};
  for (size_t lane = 0; lane < kLanes; ++lane) lanes[lane] = lineAt(at + lane * kLaneBytes);
  lanes[0] = _mm_xor_si128(lanes[0], _mm_cvtsi32_si128(static_cast<int>(crc)));
  at += kStrideBytes;
  left -= kStrideBytes;
  const __m128i byStride = factors(kStrideFoldLow, kStrideFoldHigh);
  for (; left >= kStrideBytes; at += kStrideBytes, left -= kStrideBytes) {
    for (size_t lane = 0; lane < kLanes; ++lane) lanes[lane] = foldOnto(lanes[lane], byStride, lineAt(at + lane * kLaneBytes));
  }
  const __m128i byLane = factors(kLaneFoldLow, kLaneFoldHigh);
  __m128i folded = lanes[0];
  for (size_t lane = 1; lane < kLanes; ++lane) folded = foldOnto(folded, byLane, lanes[lane]);
  for (; left >= kLaneBytes; at += kLaneBytes, left -= kLaneBytes) folded = foldOnto(folded, byLane, lineAt(at));
  std::array<uint8_t, kLaneBytes> line{};
  _mm_storeu_si128(reinterpret_cast<__m128i*>(line.data()), folded);
  return updateBySlicing(updateBySlicing(0, line), std::span<const uint8_t>(at, left));
}

uint32_t crc32ByFolding(std::span<const uint8_t> bytes, uint32_t before) {
  if (bytes.size() < kStrideBytes) return crc32BySlicing(bytes, before);
  return ~updateByFolding(~before, bytes);
}

#endif

}

Crc32Way crc32Way() {
#ifdef FNIRSI_CRC32_FOLDING
  static const Crc32Way way = cpuHasPclmulqdq() ? Crc32Way::carrylessFolding : Crc32Way::slicingBy8;
  return way;
#else
  return Crc32Way::slicingBy8;
#endif
}

uint32_t fastCrc32(std::span<const uint8_t> bytes, uint32_t before) {
#ifdef FNIRSI_CRC32_FOLDING
  if (crc32Way() == Crc32Way::carrylessFolding) return crc32ByFolding(bytes, before);
#endif
  return crc32BySlicing(bytes, before);
}

std::expected<uint32_t, std::string> crc32By(Crc32Way way, std::span<const uint8_t> bytes, uint32_t before) {
  if (way == Crc32Way::slicingBy8) return crc32BySlicing(bytes, before);
#ifdef FNIRSI_CRC32_FOLDING
  if (!cpuHasPclmulqdq()) return std::unexpected("CPU has no PCLMULQDQ for carryless folding");
  return crc32ByFolding(bytes, before);
#else
  return std::unexpected("carryless folding is built only for x86-64");
#endif
}

}
