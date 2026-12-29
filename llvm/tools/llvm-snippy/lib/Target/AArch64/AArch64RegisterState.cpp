//===-- AArch64RegisterState.cpp ------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "snippy/Config/RegisterHistogram.h"
#include "snippy/Simulator/Targets/AArch64.h"
#include "snippy/Support/DiagnosticInfo.h"
#include "snippy/Support/RandUtil.h"
#include "llvm/ADT/STLExtras.h"

#include <array>

namespace llvm::snippy {

void AArch64RegisterState::randomize() {
  for (auto &Value : XRegs)
    Value = RandEngine::genAPInt(64).getZExtValue();
  for (auto &Value : VRegs)
    Value = RandEngine::genAPInt(FPWidth);
  FPCR = 0;
  FPSR = 0;
}

void AArch64RegisterState::loadFromYamlFile(StringRef Path, WarningsT &Warnings,
                                            const SnippyTarget &Tgt) {
  auto RH = loadRegistersFromYaml(Path, Tgt, *ST, Warnings);
  const std::array<StringRef, 7> Classes = {"X", "W", "H", "S", "D", "Q", "PC"};
  auto SpecialRegs = std::move(RH.Registers.SpecialRegs);
  RH.Registers.SpecialRegs.clear();
  checkRegisterClasses(RH.Registers, Classes, &Tgt);
  checkRegisterClasses(RH.Histograms, Classes);
  randomize();
  std::vector<uint64_t> GPRs;
  getRegisterGroup(RH, XRegs.size(), "X", 64, GPRs);
  if (!GPRs.empty())
    XRegs = std::move(GPRs);
  // W registers alias the low 32 bits of the corresponding X registers. The
  // upper 32 bits are preserved from the randomized or explicitly set values.
  std::vector<uint64_t> WRegs;
  getRegisterGroup(RH, XRegs.size(), "W", 32, WRegs);
  if (!WRegs.empty())
    for (auto [Idx, Value] : enumerate(WRegs))
      XRegs[Idx] = (XRegs[Idx] & ~0xFFFFFFFFULL) | (Value & 0xFFFFFFFFULL);

  bool HasFPValues = false;
  for (auto [Name, Width] : {std::pair<StringRef, unsigned>{"H", 16},
                             {"S", 32},
                             {"D", 64},
                             {"Q", 128}}) {
    bool Present =
        llvm::any_of(RH.Registers.ClassValues,
                     [&](const auto &V) { return V.RegType == Name; }) ||
        llvm::any_of(RH.Histograms.ClassHistograms,
                     [&](const auto &H) { return H.RegType == Name; });
    if (!Present)
      continue;
    if (HasFPValues)
      snippy::fatal(
          "Specify only one of H, S, D or Q in the initial register state");
    if (Width > FPWidth)
      snippy::fatal(
          "Initial FP register values require unavailable target features");
    HasFPValues = true;
    std::vector<APInt> Values;
    getRegisterGroup(RH, VRegs.size(), Name, Width, Values);
    if (!Values.empty()) {
      for (auto &Value : Values)
        Value = Value.zextOrTrunc(FPWidth);
      VRegs = std::move(Values);
    }
  }
  for (const auto &[Name, Value] : SpecialRegs) {
    if (Name != "FPCR" && Name != "FPSR")
      snippy::fatal("Unsupported AArch64 register in initial state: " + Name);
    if (!FPWidth || Value.getActiveBits() > 32)
      snippy::fatal("Invalid initial value for " + Name);
    (Name == "FPCR" ? FPCR : FPSR) = Value.getZExtValue();
  }
  if (llvm::any_of(RH.Registers.ClassValues,
                   [](const auto &V) { return V.RegType == "PC"; }))
    Warnings.emplace_back("PC value from YAML has been ignored");
}

void AArch64RegisterState::saveAsYAMLFile(raw_ostream &OS) const {
  AllRegisters Regs;
  Regs.addRegisterGroup("X", XRegs);
  if (FPWidth) {
    Regs.addRegisterGroup(FPWidth == 128 ? "Q" : "D", FPWidth, VRegs);
    Regs.addRegister("FPCR", APInt(32, FPCR));
    Regs.addRegister("FPSR", APInt(32, FPSR));
  }
  Regs.saveAsYAML(OS);
}

bool AArch64RegisterState::operator==(const IRegisterState &Other) const {
  const auto &R = static_cast<const AArch64RegisterState &>(Other);
  return FPWidth == R.FPWidth && XRegs == R.XRegs && VRegs == R.VRegs &&
         FPCR == R.FPCR && FPSR == R.FPSR;
}

} // namespace llvm::snippy
