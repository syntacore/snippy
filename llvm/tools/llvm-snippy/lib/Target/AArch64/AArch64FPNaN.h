//===-- AArch64FPNaN.h ------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_SNIPPY_LIB_TARGET_AARCH64_AARCH64FPNAN_H
#define LLVM_TOOLS_LLVM_SNIPPY_LIB_TARGET_AARCH64_AARCH64FPNAN_H

#include "snippy/Generator/FPRNaNIdentifier.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/APInt.h"

#include <array>
#include <memory>

namespace llvm::snippy {

class FPNaNPropagationHandler;
class SnippyTarget;

const fltSemantics &getAArch64FPSemantics(unsigned Bits);

class AArch64FPNaNRegisterState {
  // Known bits allow sound reinterpretation between overlapping IEEE formats.
  APInt KnownBits = APInt(128, 0);
  APInt KnownMask = APInt(128, 0);
  std::array<std::array<FPRNaNState, 8>, 3> States;
  std::array<unsigned, 3> Pending = {};

  static unsigned formatIndex(unsigned Bits);
  void updateOverlappingViews(unsigned FirstBit, unsigned BitCount);
  void invalidatePending(unsigned FirstBit, unsigned BitCount);

public:
  AArch64FPNaNRegisterState();

  FPRNaNState get(unsigned ElementBits, unsigned Lane) const;
  void invalidate(unsigned FirstBit, unsigned BitCount);
  void writeKnownBits(unsigned FirstBit, const APInt &Value);
  void requestOverwrite(unsigned ElementBits, unsigned FirstLane,
                        unsigned Lanes);
  unsigned getPendingMask(unsigned ElementBits) const;
  bool hasPending() const;
  void writeFloatingResult(unsigned ElementBits, unsigned FirstLane,
                           ArrayRef<FPRNaNState> Values, bool ClearUpper);
};

std::unique_ptr<FPNaNPropagationHandler>
createAArch64FPNaNPropagationHandler(const SnippyTarget &Target);

} // namespace llvm::snippy
#endif
