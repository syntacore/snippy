//===-- AArch64FPNaN.cpp
//---------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AArch64FPNaN.h"
#include "AArch64Generated.h"
#include "AArch64RegisterInfo.h"
#include "AArch64Subtarget.h"
#include "snippy/Generator/GenerationUtils.h"
#include "snippy/Generator/Interpreter.h"
#include "snippy/Generator/Policy.h"
#include "snippy/Generator/SimulatorContext.h"
#include "snippy/Target/Target.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"

namespace llvm::snippy {

namespace {

class AArch64FPNaNPropagationHandler final : public FPNaNPropagationHandler {
  const SnippyTarget &Target;
  std::array<AArch64FPNaNRegisterState, 32> Registers;
  static bool isFPRegister(MCRegister Reg) {
    return AArch64::FPR16RegClass.contains(Reg) ||
           AArch64::FPR32RegClass.contains(Reg) ||
           AArch64::FPR64RegClass.contains(Reg) ||
           AArch64::FPR128RegClass.contains(Reg);
  }

  bool mayBeNaN(const MachineInstr &MI, unsigned Operand,
                const AArch64FPOperandInfo &Info, const MCRegisterInfo &RI,
                std::optional<unsigned> ResultLane = std::nullopt) const {
    auto Reg = MI.getOperand(Operand).getReg().asMCReg();
    assert(isFPRegister(Reg));
    const auto &State = Registers[RI.getEncodingValue(Reg)];
    unsigned First = Info.FirstLane;
    if (Info.IndexOperand)
      First += MI.getOperand(Info.IndexOperand).getImm();
    unsigned Count = Info.Lanes;
    if (ResultLane && !Info.IndexOperand && Info.Lanes > 1) {
      First += *ResultLane;
      Count = 1;
    }
    for (unsigned Lane = First; Lane != First + Count; ++Lane)
      if (State.get(Info.ElementBits, Lane) != FPRNaNState::NOT_NAN)
        return true;
    return false;
  }

  void invalidateDefinitions(const MachineInstr &MI, const MCRegisterInfo &RI) {
    for (const auto &Def : MI.defs()) {
      if (!Def.isReg() || !Def.getReg().isPhysical())
        continue;
      for (MCRegAliasIterator Alias(Def.getReg().asMCReg(), &RI, true);
           Alias.isValid(); ++Alias) {
        if (!AArch64::FPR128RegClass.contains(*Alias))
          continue;
        unsigned Index = RI.getEncodingValue(*Alias);
        Registers[Index].invalidate(0, 128);
      }
    }
  }

  void overwrite(InstructionGenerationContext &IGC, unsigned Index) {
    auto &State = IGC.ProgCtx.getLLVMState();
    const auto &RI = State.getRegInfo();
    bool HasNEON = IGC.getSubtarget<AArch64Subtarget>().hasNEON();
    auto RP = IGC.pushRegPool();
    for (unsigned Bits : {16u, 32u, 64u}) {
      unsigned Mask = Registers[Index].getPendingMask(Bits);
      if (!Mask)
        continue;
      auto &Sampler = IGC.getOrCreateFloatOverwriteValueSampler(
          getAArch64FPSemantics(Bits));
      // One scratch GPR suffices for all lanes of this element width.
      unsigned Scratch = 0;
      unsigned Opcode = 0;
      if (HasNEON) {
        Scratch = RP->getAvailableRegister(
            "scratch for FP lane initialization", RI,
            RI.getRegClass(AArch64::GPR64RegClassID), IGC.MBB,
            [](unsigned R) { return R == AArch64::XZR || R == AArch64::WZR; },
            AccessMaskBit::SupportRW);
        Opcode = Bits == 16   ? AArch64::INSvi16gpr
                 : Bits == 32 ? AArch64::INSvi32gpr
                              : AArch64::INSvi64gpr;
        if (Bits < 64)
          Scratch = RI.getSubReg(Scratch, AArch64::sub_32);
      }
      for (unsigned Lane = 0; Lane != 128 / Bits; ++Lane) {
        if (!(Mask & (1u << Lane)))
          continue;
        auto Sample = Sampler.sample();
        if (!Sample)
          snippy::fatal(Sample.takeError());
        const auto &Value = Sample->Value;
        assert(Value.getBitWidth() == Bits);
        if (HasNEON) {
          Target.writeValueToReg(IGC, Value.zextOrTrunc(Bits == 64 ? 64 : 32),
                                 Scratch);
          auto Reg =
              RI.getRegClass(AArch64::FPR128RegClassID).getRegister(Index);
          getSupportInstBuilder(Target, IGC.MBB, IGC.Ins, State.getCtx(),
                                State.getInstrInfo().get(Opcode))
              .addDef(Reg)
              .addReg(Reg)
              .addImm(Lane)
              .addReg(Scratch);
          // INS preserves every other element, including pending NaNs.
          Registers[Index].writeKnownBits(Lane * Bits, Value);
        } else {
          assert(Lane == 0);
          unsigned Class = Bits == 16   ? AArch64::FPR16RegClassID
                           : Bits == 32 ? AArch64::FPR32RegClassID
                                        : AArch64::FPR64RegClassID;
          auto Reg = RI.getRegClass(Class).getRegister(Index);
          Target.writeValueToReg(IGC, Value, Reg);
          // The scalar write touches exactly `Bits` register bits; the rest of
          // the register is preserved by the hardware and stays unknown.
          Registers[Index].writeKnownBits(0, Value);
        }
      }
    }
  }

public:
  explicit AArch64FPNaNPropagationHandler(const SnippyTarget &Target)
      : Target(Target) {}

  void process(MachineBasicBlock::iterator Begin,
               MachineBasicBlock::iterator End,
               InstructionGenerationContext &IGC) override {
    const auto &RI = IGC.ProgCtx.getLLVMState().getRegInfo();
    const auto &Config = IGC.getCommonCfg().FPUConfig.Overwrite;
    for (const auto &MI : make_range(Begin, End)) {
      const auto *Info = getFPNaNInstructionInfo(MI.getOpcode());
      if (!Info) {
        invalidateDefinitions(MI, RI);
        continue;
      }
      auto Reg = MI.getOperand(0).getReg().asMCReg();
      unsigned Index = RI.getEncodingValue(Reg);
      bool HasInput = false, AnyInput = false, AllInputs = true;
      for (unsigned I = 0; I != Info->Inputs.size(); ++I) {
        const auto &Input = Info->Inputs[I];
        if (!Input.ElementBits)
          continue;
        bool MayBeNaN = mayBeNaN(MI, I + 1, Input, RI);
        HasInput = true;
        AnyInput |= MayBeNaN;
        AllInputs &= MayBeNaN;
      }
      SmallVector<FPRNaNState, 8> Results;
      for (unsigned Lane = 0; Lane != Info->Lanes; ++Lane) {
        bool Possible = Info->CanGenerateNaN;
        for (unsigned I = 0; I != Info->Inputs.size(); ++I) {
          const auto &Input = Info->Inputs[I];
          if (!Input.ElementBits)
            continue;
          auto Corresponding = !Info->MixesLanes && Input.Lanes == Info->Lanes
                                   ? std::optional<unsigned>(Lane)
                                   : std::nullopt;
          Possible |= mayBeNaN(MI, I + 1, Input, RI, Corresponding);
        }
        Results.push_back(Possible ? FPRNaNState::POSSIBLY_NAN
                                   : FPRNaNState::NOT_NAN);
      }
      unsigned RewriteMask = 0;
      unsigned AllLanes = (1u << Info->Lanes) - 1;
      switch (Config.Mode) {
      case FloatOverwriteMode::IF_ANY_OPERAND:
        RewriteMask = AnyInput ? AllLanes : 0;
        break;
      case FloatOverwriteMode::IF_ALL_OPERANDS:
        RewriteMask = HasInput && AllInputs ? AllLanes : 0;
        break;
      case FloatOverwriteMode::IF_MODEL_DETECTED_NAN: {
        auto Raw = IGC.SimCtx.getInterpreter().readReg(Reg);
        if (!Raw)
          snippy::fatal(Raw.takeError());
        for (unsigned Lane = 0; Lane != Info->Lanes; ++Lane) {
          auto Bits = Raw->extractBits(
              Info->ElementBits, (Info->FirstLane + Lane) * Info->ElementBits);
          bool NaN =
              APFloat(getAArch64FPSemantics(Info->ElementBits), Bits).isNaN();
          Results[Lane] =
              NaN ? FPRNaNState::DEFINITELY_NAN : FPRNaNState::NOT_NAN;
          if (NaN)
            RewriteMask |= 1u << Lane;
        }
        break;
      }
      case FloatOverwriteMode::DISABLED:
        break;
      }
      Registers[Index].writeFloatingResult(Info->ElementBits, Info->FirstLane,
                                           Results, Info->ClearsUpper);
      for (unsigned Lane = 0; Lane != Info->Lanes; ++Lane)
        if (RewriteMask & (1u << Lane))
          Registers[Index].requestOverwrite(Info->ElementBits,
                                            Info->FirstLane + Lane, 1);
    }
    if (Config.Mode == FloatOverwriteMode::DISABLED)
      return;
    // H, S, D and Q aliases share one physical register in the ratio.
    unsigned Count =
        llvm::count_if(Registers, [](const auto &R) { return R.hasPending(); });
    if (Config.NaNRatio &&
        static_cast<double>(Count) / Registers.size() < *Config.NaNRatio)
      return;
    for (unsigned Index = 0; Index != Registers.size(); ++Index)
      if (Registers[Index].hasPending())
        overwrite(IGC, Index);
  }
};

} // namespace

std::unique_ptr<FPNaNPropagationHandler>
createAArch64FPNaNPropagationHandler(const SnippyTarget &Target) {
  return std::make_unique<AArch64FPNaNPropagationHandler>(Target);
}

} // namespace llvm::snippy
