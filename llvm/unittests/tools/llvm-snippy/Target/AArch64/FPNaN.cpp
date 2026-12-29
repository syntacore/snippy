//===-- FPNaN.cpp ---------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AArch64FPNaN.h"
#include "gtest/gtest.h"

#include <random>

namespace llvm::snippy {
namespace {

TEST(AArch64FPNaNStateTest, ScalarViewsHaveIndependentSemantics) {
  // A scalar FP write affects exactly one element; the bits above the
  // accessed view are preserved and keep their previous NaN state.
  AArch64FPNaNRegisterState Reg;
  Reg.writeKnownBits(0, APInt(128, 0));
  Reg.writeFloatingResult(16, 1, {FPRNaNState::DEFINITELY_NAN}, false);
  Reg.writeFloatingResult(16, 0, {FPRNaNState::NOT_NAN}, false);
  EXPECT_EQ(Reg.get(16, 0), FPRNaNState::NOT_NAN);
  EXPECT_EQ(Reg.get(16, 1), FPRNaNState::DEFINITELY_NAN);
  // The 32-bit view overlaps the preserved 16-bit NaN, so it can only be
  // conservative.
  EXPECT_EQ(Reg.get(32, 0), FPRNaNState::POSSIBLY_NAN);
  EXPECT_EQ(Reg.get(64, 0), FPRNaNState::NOT_NAN);
  // A later scalar write must not erase the tracked upper half.
  Reg.writeFloatingResult(64, 0, {FPRNaNState::NOT_NAN}, false);
  EXPECT_EQ(Reg.get(64, 0), FPRNaNState::NOT_NAN);
  EXPECT_EQ(Reg.get(64, 1), FPRNaNState::NOT_NAN);
  EXPECT_EQ(Reg.get(16, 0), FPRNaNState::POSSIBLY_NAN);
  EXPECT_EQ(Reg.get(16, 1), FPRNaNState::POSSIBLY_NAN);
}

TEST(AArch64FPNaNStateTest, KnownPayloadIsReinterpretedForEachView) {
  AArch64FPNaNRegisterState Reg;
  Reg.writeKnownBits(0, APInt(128, 0));
  Reg.writeKnownBits(0, APInt(64, 0x7ff8000000000000ULL));
  EXPECT_EQ(Reg.get(64, 0), FPRNaNState::DEFINITELY_NAN);
  EXPECT_EQ(Reg.get(32, 0), FPRNaNState::NOT_NAN);
  EXPECT_EQ(Reg.get(32, 1), FPRNaNState::DEFINITELY_NAN);
  EXPECT_EQ(Reg.get(16, 0), FPRNaNState::NOT_NAN);
  EXPECT_EQ(Reg.get(16, 3), FPRNaNState::DEFINITELY_NAN);
  Reg.writeKnownBits(52, APInt(11, 0));
  EXPECT_EQ(Reg.get(64, 0), FPRNaNState::NOT_NAN);
}

TEST(AArch64FPNaNStateTest, NarrowingPreservesLowerPendingValues) {
  AArch64FPNaNRegisterState Reg;
  Reg.writeFloatingResult(64, 0, {FPRNaNState::DEFINITELY_NAN}, true);
  Reg.requestOverwrite(64, 0, 1);
  Reg.writeFloatingResult(
      32, 2, {FPRNaNState::POSSIBLY_NAN, FPRNaNState::NOT_NAN}, false);
  Reg.requestOverwrite(32, 2, 2);
  EXPECT_EQ(Reg.get(64, 0), FPRNaNState::DEFINITELY_NAN);
  EXPECT_EQ(Reg.getPendingMask(64), 1u);
  EXPECT_EQ(Reg.getPendingMask(32), 12u);
  Reg.writeKnownBits(64, APInt(64, 0));
  EXPECT_EQ(Reg.getPendingMask(32), 0u);
  EXPECT_TRUE(Reg.hasPending());
  Reg.writeFloatingResult(16, 0, {FPRNaNState::NOT_NAN}, true);
  EXPECT_FALSE(Reg.hasPending());
}

TEST(AArch64FPNaNStateTest, UnknownWritesInvalidateAliasedStates) {
  AArch64FPNaNRegisterState Reg;
  Reg.writeKnownBits(0, APInt(128, 0));
  Reg.invalidate(64, 64);
  EXPECT_EQ(Reg.get(64, 0), FPRNaNState::NOT_NAN);
  EXPECT_EQ(Reg.get(64, 1), FPRNaNState::POSSIBLY_NAN);
  EXPECT_EQ(Reg.get(32, 2), FPRNaNState::POSSIBLY_NAN);
  EXPECT_EQ(Reg.get(16, 4), FPRNaNState::POSSIBLY_NAN);
}

TEST(AArch64FPNaNStateTest, KnownBitPatternsMatchAPFloat) {
  std::mt19937_64 Engine(17);
  for (unsigned I = 0; I != 512; ++I) {
    APInt Value(128, Engine());
    Value.insertBits(APInt(64, Engine()), 64);
    AArch64FPNaNRegisterState Reg;
    Reg.writeKnownBits(0, Value);
    for (unsigned Bits : {16u, 32u, 64u})
      for (unsigned Lane = 0; Lane != 128 / Bits; ++Lane) {
        APFloat Float(getAArch64FPSemantics(Bits),
                      Value.extractBits(Bits, Lane * Bits));
        EXPECT_EQ(Reg.get(Bits, Lane), Float.isNaN()
                                           ? FPRNaNState::DEFINITELY_NAN
                                           : FPRNaNState::NOT_NAN);
      }
  }
}

TEST(AArch64FPNaNStateTest, UnknownBitsMatchAllPossibleCompletions) {
  for (uint16_t Initial : {0x7c00, 0x7e01, 0xffff, 0x3c00})
    for (unsigned First : {0u, 8u, 10u}) {
      AArch64FPNaNRegisterState Reg;
      Reg.writeKnownBits(0, APInt(128, Initial));
      Reg.invalidate(First, 5);
      bool AnyNaN = false, AllNaN = true;
      for (unsigned Value = 0; Value != 32; ++Value) {
        uint16_t Completed = (Initial & ~(31u << First)) | (Value << First);
        bool NaN = APFloat(APFloat::IEEEhalf(), APInt(16, Completed)).isNaN();
        AnyNaN |= NaN;
        AllNaN &= NaN;
      }
      EXPECT_EQ(Reg.get(16, 0), AllNaN   ? FPRNaNState::DEFINITELY_NAN
                                : AnyNaN ? FPRNaNState::POSSIBLY_NAN
                                         : FPRNaNState::NOT_NAN);
    }
}

} // namespace
} // namespace llvm::snippy
