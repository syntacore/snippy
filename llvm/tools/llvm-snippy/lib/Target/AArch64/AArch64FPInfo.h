//===-- AArch64FPInfo.h -----------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_SNIPPY_LIB_TARGET_AARCH64_AARCH64FPINFO_H
#define LLVM_TOOLS_LLVM_SNIPPY_LIB_TARGET_AARCH64_AARCH64FPINFO_H

#include <array>

namespace llvm::snippy {

struct AArch64FPOperandInfo {
  unsigned ElementBits;
  unsigned Lanes;
  unsigned IndexOperand;
  unsigned FirstLane;
};

struct AArch64FPInstructionInfo {
  unsigned ElementBits;
  unsigned Lanes;
  // Slots refer to explicit operands 1..4; zero widths skip non-FP operands.
  std::array<AArch64FPOperandInfo, 4> Inputs;
  bool CanGenerateNaN;
  unsigned FirstLane;
  bool ClearsUpper;
  bool MixesLanes;
};

} // namespace llvm::snippy
#endif
