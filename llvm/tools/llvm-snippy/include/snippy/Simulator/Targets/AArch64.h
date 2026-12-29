//===-- AArch64.h ------------------------------------------------*- C++-*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_SNIPPY_SIMULATOR_TARGETS_AARCH64_H
#define LLVM_TOOLS_LLVM_SNIPPY_SIMULATOR_TARGETS_AARCH64_H

#include "../Simulator.h"

#include "snippy/Support/DynLibLoader.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"

namespace llvm {
namespace snippy {

struct AArch64RegisterState : public IRegisterState {
  unsigned FPWidth;
  const MCSubtargetInfo *ST;
  std::vector<uint64_t> XRegs;
  std::vector<APInt> VRegs;
  uint32_t FPCR = 0;
  uint32_t FPSR = 0;

  explicit AArch64RegisterState(unsigned FPWidth, const MCSubtargetInfo *ST)
      : FPWidth(FPWidth), ST(ST), XRegs(31),
        VRegs(FPWidth ? 32 : 0, APInt(FPWidth ? FPWidth : 1, 0)) {
    assert(FPWidth == 0 || FPWidth == 64 || FPWidth == 128);
  }

  void loadFromYamlFile(StringRef, WarningsT &, const SnippyTarget &) override;
  void saveAsYAMLFile(raw_ostream &) const override;

  void randomize() override;
  bool operator==(const IRegisterState &) const override;
};

std::unique_ptr<SimulatorInterface> createAArch64Simulator(
    llvm::snippy::DynamicLibrary &ModelLib, const SimulationConfig &Cfg,
    RVMCallbackHandler *CallbackHandler, const TargetSubtargetInfo &Subtarget);

} // namespace snippy
} // namespace llvm
#endif // LLVM_TOOLS_LLVM_SNIPPY_SIMULATOR_TARGETS_AARCH64_H
