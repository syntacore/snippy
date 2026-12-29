//===-- Target.cpp --------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AArch64FPNaN.h"
#include "AArch64Generated.h"
#include "AArch64InstrInfo.h"
#include "AArch64RegisterInfo.h"
#include "snippy/Simulator/Targets/AArch64.h"
#include "snippy/unittests/SnippyState.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FileSystem.h"
#include "gtest/gtest.h"

namespace llvm::snippy {
namespace {

struct AArch64FPTest : testing::SnippyState {
  AArch64FPTest() : SnippyState("aarch64", "", "", "+fullfp16") {}
};

TEST_F(AArch64FPTest, FloatingPointInstructions) {
  const auto &Tgt = State.getSnippyTarget();
  const auto &II = State.getInstrInfo();
  EXPECT_TRUE(Tgt.isFloatingPoint(II.get(AArch64::FADDHrr)));
  EXPECT_TRUE(Tgt.isFloatingPoint(II.get(AArch64::FMOVSi)));
  EXPECT_TRUE(Tgt.isFloatingPoint(II.get(AArch64::FCMPDrr)));
  EXPECT_TRUE(Tgt.isFloatingPoint(II.get(AArch64::FADDv2f32)));
  EXPECT_TRUE(Tgt.isFloatingPoint(II.get(AArch64::FABSv4f32)));
  EXPECT_FALSE(Tgt.isFloatingPoint(II.get(AArch64::ADDXrr)));
  EXPECT_TRUE(Tgt.canProduceNaN(II.get(AArch64::FSQRTDr)));
  EXPECT_TRUE(Tgt.canProduceNaN(II.get(AArch64::FSUBSrr)));
  EXPECT_FALSE(Tgt.canProduceNaN(II.get(AArch64::FMOVDi)));
}

TEST_F(AArch64FPTest, RegisterStorageAndIndicesIncludeEveryView) {
  const auto &Tgt = State.getSnippyTarget();
  const auto &RI = State.getRegInfo();
  for (unsigned ID : {AArch64::FPR8RegClassID, AArch64::FPR16RegClassID,
                      AArch64::FPR32RegClassID, AArch64::FPR64RegClassID,
                      AArch64::FPR128RegClassID}) {
    const auto &RC = RI.getRegClass(ID);
    for (unsigned I = 0; I != 32; ++I) {
      Register Reg = RC.getRegister(I);
      EXPECT_EQ(Tgt.regToIndex(Reg), I);
      EXPECT_EQ(Tgt.regToStorage(Reg), ID == AArch64::FPR128RegClassID
                                           ? RegStorageType::VReg
                                           : RegStorageType::FReg);
    }
  }
  EXPECT_EQ(Tgt.regToIndex(AArch64::FP), 29u);
  EXPECT_EQ(Tgt.regToIndex(AArch64::LR), 30u);
  EXPECT_EQ(Tgt.regToIndex(AArch64::W30), 30u);
}

TEST_F(AArch64FPTest, NaNHandlerIsAnExplicitTargetOptIn) {
  const auto &Tgt = State.getSnippyTarget();
  EXPECT_FALSE(Tgt.SnippyTarget::createFPNaNPropagationHandler());
  EXPECT_TRUE(Tgt.createFPNaNPropagationHandler());
}

TEST_F(AArch64FPTest, NaNOperandShapesDescribeIndexedAndNarrowingOperations) {
  const auto *Indexed = getFPNaNInstructionInfo(AArch64::FMULv4i32_indexed);
  ASSERT_NE(Indexed, nullptr);
  EXPECT_EQ(Indexed->ElementBits, 32u);
  EXPECT_EQ(Indexed->Lanes, 4u);
  EXPECT_EQ(Indexed->Inputs[1].Lanes, 1u);
  EXPECT_EQ(Indexed->Inputs[1].IndexOperand, 3u);
  const auto *Narrow = getFPNaNInstructionInfo(AArch64::FCVTNv4i32);
  ASSERT_NE(Narrow, nullptr);
  EXPECT_EQ(Narrow->FirstLane, 2u);
  EXPECT_FALSE(Narrow->ClearsUpper);
  EXPECT_EQ(Narrow->Inputs[0].ElementBits, 0u);
  EXPECT_EQ(Narrow->Inputs[1].ElementBits, 64u);
  const auto *Wide = getFPNaNInstructionInfo(AArch64::FCVTLv4i32);
  ASSERT_NE(Wide, nullptr);
  EXPECT_EQ(Wide->Inputs[0].FirstLane, 2u);
}

TEST_F(AArch64FPTest, YAMLRoundTripPreservesPhysicalRegisterBits) {
  for (unsigned Width : {0u, 64u, 128u}) {
    AArch64RegisterState Initial(Width, &State.getSubtargetInfo());
    Initial.XRegs[30] = 0xfedcba9876543210ULL;
    if (Width) {
      Initial.VRegs[31] = APInt(Width, 0x7ff8000000000001ULL);
      if (Width == 128)
        Initial.VRegs[31].insertBits(APInt(64, 0x800000003f800000ULL), 64);
      Initial.FPCR = 1u << 22;
      Initial.FPSR = 0x9f;
    }
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("snippy-aarch64-state", "yaml", FD, Path));
    llvm::scope_exit Cleanup([&] { sys::fs::remove(Path); });
    {
      raw_fd_ostream OS(FD, true);
      Initial.saveAsYAMLFile(OS);
    }
    AArch64RegisterState Loaded(Width, &State.getSubtargetInfo());
    WarningsT Warnings;
    Loaded.loadFromYamlFile(Path, Warnings, State.getSnippyTarget());
    EXPECT_TRUE(Warnings.empty());
    EXPECT_TRUE(Initial == Loaded);
  }
}

TEST_F(AArch64FPTest, WRegistersMergeIntoXRegisterLowBits) {
  constexpr uint64_t XBase = 0xfedcba9876543210ULL;
  constexpr uint32_t WBase = 0x89abcdefu;
  auto writeRegistersFile = [](int FD, bool WithX) {
    raw_fd_ostream OS(FD, true);
    OS << "registers:\n";
    if (WithX)
      for (unsigned I = 0; I != 31; ++I)
        OS << "  - [X" << I << ", 0x" << utohexstr(XBase + I) << "]\n";
    for (unsigned I = 0; I != 31; ++I)
      OS << "  - [W" << I << ", 0x" << utohexstr(WBase + I) << "]\n";
  };
  for (unsigned Width : {64u, 128u}) {
    for (bool WithX : {true, false}) {
      AArch64RegisterState RegState(Width, &State.getSubtargetInfo());
      SmallString<128> Path;
      int FD;
      ASSERT_FALSE(sys::fs::createTemporaryFile("snippy-aarch64-state", "yaml",
                                                FD, Path));
      llvm::scope_exit Cleanup([&] { sys::fs::remove(Path); });
      writeRegistersFile(FD, WithX);
      WarningsT Warnings;
      RegState.loadFromYamlFile(Path, Warnings, State.getSnippyTarget());
      EXPECT_TRUE(Warnings.empty());
      for (unsigned I = 0; I != 31; ++I) {
        EXPECT_EQ(RegState.XRegs[I] & 0xffffffffULL, uint64_t(WBase) + I);
        if (WithX)
          EXPECT_EQ(RegState.XRegs[I] >> 32, (XBase + I) >> 32);
      }
    }
  }
}

} // namespace
} // namespace llvm::snippy
