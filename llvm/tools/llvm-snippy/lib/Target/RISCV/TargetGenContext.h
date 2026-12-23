//===-- TargetGenContext.h --------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_SNIPPY_LIB_TARGET_RISCV_TARGETGENCONTEXT_H
#define LLVM_TOOLS_LLVM_SNIPPY_LIB_TARGET_RISCV_TARGETGENCONTEXT_H

#include "snippy/Generator/Policy.h"
#include "snippy/Target/Target.h"

#include "RVVUnitConfig.h"

#include <optional>

#include "RISCVUtils.h"

namespace llvm {
namespace snippy {

struct RVVModeInfo final {
  unsigned VsetOpcode;
  // If VM == nullopt instructions can't use V0 as a mask, but can use V0 as
  // destination operand, otherwise instructions can use V0 as a mask, but can't
  // use it as destination operand.
  std::optional<APInt> VM;
  RVVConfiguration Config;
  const MachineBasicBlock *MBBGuard = nullptr;

  bool operator==(const RVVModeInfo &Other) const {
    if ((VM && !Other.VM) || (!VM && Other.VM))
      return false;
    return VsetOpcode == Other.VsetOpcode && Config == Other.Config &&
           ((!VM && !Other.VM) || APInt::isSameValue(*VM, *Other.VM)) &&
           MBBGuard == Other.MBBGuard;
  }

  void print(raw_ostream &OS) const {
    OS << "VsetOpcode: " << VsetOpcode << ", ";
    if (VM) {
      SmallString<16> VMStr;
      VM->toString(VMStr, 16, /*Signed=*/false);
      OS << "VM: 0x" << VMStr << ", ";
    } else {
      OS << "No VM, ";
    }
    Config.print(OS);
  }
};

struct VSETWeightOverrides {
  VSETWeightOverrides() {
    setVSETVLWeight(OpcodeHistogramEntry::IgnoredWeight);
    setVSETVLIWeight(OpcodeHistogramEntry::IgnoredWeight);
    setVSETIVLIWeight(OpcodeHistogramEntry::IgnoredWeight);
  }

  void setVSETVLWeight(double W) { Result[0] = {RISCV::VSETVL, W}; }
  void setVSETVLIWeight(double W) { Result[1] = {RISCV::VSETVLI, W}; }
  void setVSETIVLIWeight(double W) { Result[2] = {RISCV::VSETIVLI, W}; }

  const auto &getEntries() const { return Result; }

private:
  std::array<OpcodeHistogramEntry, 3> Result;
};

struct RISCVMemInitRegs final {
  unsigned Start, Size, Seed, Offset, TmpA, TmpB, TmpC;

  bool contains(unsigned Reg) const {
    return Reg == Start || Reg == Size || Reg == Seed || Reg == Offset ||
           Reg == TmpA || Reg == TmpB || Reg == TmpC;
  }
};

struct RISCVModeChangingContext : public ModeChangingContext {
  RVVModeInfo RVVMode;
  OpcodesAvailability HasAvailableOpcodes;
  RISCVModeChangingContext(const RVVModeInfo &RVVMode,
                           OpcodesAvailability HasAvailableOpcodes)
      : RVVMode(RVVMode), HasAvailableOpcodes(HasAvailableOpcodes) {}
  void print(raw_ostream &OS) const override { RVVMode.print(OS); }
  OpcodesAvailability getOpcodesAvailability() const override {
    return HasAvailableOpcodes;
  }
};

class RISCVGeneratorContext : public TargetGenContextInterface {
public:
  RISCVGeneratorContext(
      RISCVConfigurationInfo &&RISCVConfigIn,
      DenseSet<unsigned> OpcodesWithNonIntersectingMemAccesses);

  const RVVConfigurationInfo &getVUConfigInfo() const {
    return RISCVConfig.getVUConfig();
  }
  const BaseConfigurationInfo &getBaseConfigInfo() const {
    return RISCVConfig.getBaseConfig();
  }

  const RVVModeInfo &getActiveRVVMode(const MachineBasicBlock &MBB) const {
    // FIXME: this is kind of non re-entrant (meaning we have a potential
    // issue in case if RISCVGeneratorContext is reused)
    assert(hasActiveRVVMode(MBB));
    return CurrentRVVMode;
  }

  const std::optional<RVVModeInfo>
  getRVVModeIfActive(const MachineBasicBlock &MBB) const {
    // FIXME: this is kind of non re-entrant (meaning we have a potential
    // issue in case if RISCVGeneratorContext is reused)
    if (hasActiveRVVMode(MBB))
      return CurrentRVVMode;
    return std::nullopt;
  }

  VSETWeightOverrides getVSETOverrides(const MachineBasicBlock &MBB) const {
    // Note: by default all entries are marked as ignored
    VSETWeightOverrides Result;
    // VSET* weights are overriden if we have a bias-based mode changing
    // scheme or if no pending RVV mode is selected
    // See ModeChangeInfo type definition for details
    if (hasActiveRVVMode(MBB) && !getVUConfigInfo().isModeChangeArtificial())
      return Result;

    const auto &ModeChangeInfo = getVUConfigInfo().getModeChangeInfo();
    if (!ModeChangeInfo.RVVPresentInHistogram)
      return Result;

    Result.setVSETVLWeight(ModeChangeInfo.WeightVSETVL);
    Result.setVSETVLIWeight(ModeChangeInfo.WeightVSETVLI);
    Result.setVSETIVLIWeight(ModeChangeInfo.WeightVSETIVLI);

    if (!hasActiveRVVMode(MBB) && getVUConfigInfo().isModeChangeArtificial() &&
        all_of(Result.getEntries(),
               [](const auto &E) { return E.Weight == 0; })) {
      // Mode change prob is zero, but we must initialize RVV unit.
      // FIXME: Constant of 1.0 is not the best choice. It must likely depend on
      // other rvv instructions weights.
      Result.setVSETVLWeight(1.0);
      Result.setVSETVLIWeight(1.0);
      Result.setVSETIVLIWeight(1.0);
    }
    return Result;
  }

  bool hasActiveRVVMode(const MachineBasicBlock &MBB) const {
    return CurrentRVVMode.MBBGuard == &MBB;
  }

  auto getELEN() const { return getVUConfigInfo().getELEN(); }

  auto getVLENB() const { return getVUConfigInfo().getVLENB(); }

  auto getVLEN() const { return getVUConfigInfo().getVLEN(); }

  VLMUL getLMUL(const MachineBasicBlock &MBB) const {
    return getActiveRVVMode(MBB).Config.PrimaryCfg.LMUL;
  }

  VSEW getSEW(const MachineBasicBlock &MBB) const {
    return getActiveRVVMode(MBB).Config.PrimaryCfg.SEW;
  }

  unsigned getVL(const MachineBasicBlock &MBB) const {
    return getActiveRVVMode(MBB).Config.PrimaryCfg.VL;
  }

  const RISCVMemInitRegs &getMemInitRegs() const {
    assert(MemInitRegs.has_value() &&
           "getMemInitRegs was called before allocateMemoryInitializationRegs");
    return *MemInitRegs;
  }
  // if FollowCallingConvention is true, then signature of the __snippy_random
  // is follows:
  //  size_t - 8 bytes for RV64, 4 bytes for RV32
  //  void __snippy_random(size_t Start, size_t Size,
  //                       size_t Seed,  size_t Offset);
  //  (additionally it uses a4, a5, a6 regs as temporary)
  // Start  - section start
  // Size   - size of the section
  // Seed   - memory seed
  // Offset - should be zero
  void allocateMemoryInitializationRegs(InstructionGenerationContext &IGC,
                                        bool FollowCallingConvention) {

    std::array<unsigned, 7> Regs{/*Start*/ RISCV::X10,
                                 /*Size*/ RISCV::X11,
                                 /*Seed*/ RISCV::X12,
                                 /*Offset*/ RISCV::X13,
                                 /*TmpA*/ RISCV::X14,
                                 /*TmpB*/ RISCV::X15,
                                 /*TmpC*/ RISCV::X16};
    auto &RP = IGC.getRegPool();
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &RegInfo = State.getRegInfo();

    if (FollowCallingConvention) {
      auto Reserved = llvm::find_if(Regs, [&](unsigned Reg) {
        return RP.isReserved(Reg, AccessMaskBit::SupportRW);
      });
      if (Reserved != Regs.end()) {
        snippy::fatal(
            State.getCtx(), "Cannot allocate memory initialization registers",
            "--external-mem-init-routine uses fixed ABI registers; " +
                RP.describeReservedAccess(*Reserved, AccessMaskBit::SupportRW) +
                ".");
      }
    } else {
      // Override default argument registers with randomly chosen ones.
      const auto &RegClass = RegInfo.getRegClass(RISCV::GPRNoX0RegClassID);
      auto RA = ProgCtx.getReturnAddress();
      // __snippy_random ends with ret instruction,
      //  so return address register shouldn't be used to generate memory
      auto Filter = [RA](auto Reg) { return Reg == RA; };
      Regs = RP.getNAvailableRegisters<Regs.size()>(
          "Function call regs", RegInfo, RegClass, IGC.MBB, Filter);
    }

    // Registers must not be overridden by caller code
    for (auto &&Reg : Regs)
      RP.addReserved(Reg);

    auto &&[Start, Size, Seed, Offset, TmpA, TmpB, TmpC] = Regs;
    MemInitRegs = {Start, Size, Seed, Offset, TmpA, TmpB, TmpC};
  }

  std::pair<unsigned, bool> getOperandEMUL(const MCInstrDesc &InstrDesc,
                                           unsigned OpIndex,
                                           const MachineBasicBlock &MBB) const {
    assert(isVectorRegClass(InstrDesc.operands()[OpIndex].RegClass) &&
           "EMUL exists only for vector registers");
    // EMUL - effective LMUL of each vector operand.
    auto Opcode = InstrDesc.getOpcode();
    auto ELEN = getELEN();
    auto LMUL = getLMUL(MBB);
    auto SEW = static_cast<unsigned>(getSEW(MBB));
    constexpr std::pair<unsigned, bool> EMUL1 = {/* Multiplier */ 1,
                                                 /* IsFractional */ false};

    if (isRVVScalarMove(Opcode))
      return EMUL1;
    auto EEW = getOperandEEW(InstrDesc, OpIndex, SEW);
    // riscv-v-spec-1.0: For the purpose of determining register group overlap
    // constraints, mask elements have EEW=1. A vector mask occupies only one
    // vector register regardless of SEW and LMUL (=> EMUL = 1).
    if (EEW == 1)
      return EMUL1;

    // riscv-v-spec-1.0: Scalar operands can be taken from element 0 of a vector
    // register (.vs suffix denotes the second operand is a scalar stored in
    // element 0 of a vector register). Any vector register can be used to hold
    // a scalar regardless of the current LMUL setting (=> EMUL = 1).
    if (isRVVReduction(Opcode) &&
        (/* vd */ OpIndex == 0 || /* vs1 */ OpIndex == 2))
      return EMUL1;

    // Vector unit-stride and constant-stride use the EEW/EMUL encoded
    // in the instruction for the data values.
    //
    // E.G. (Unit-Stride):
    //
    //           vle16.v vd, (rs1), vm          # 16-bit unit-stride load
    //           vsse32.v vs3, (rs1), rs2, vm   # 32-bit strided store
    //
    // E.G. (Strided):
    //
    //           vlseg8e8.v vd, (rs1), vm
    //                                          # Load eight vector registers
    //                                          with eight byte fields.
    //
    // Conclusion: EMUL of destination vector register vd, must be calculated.
    // There are no more vector operands in this instruction (mask does not
    // require EMUL calculation), so there is an assertion.
    if (isRVVUnitStrideLoadStore(Opcode) || isRVVUnitStrideFFLoad(Opcode) ||
        isRVVUnitStrideSegLoadStore(Opcode) || isRVVStridedLoadStore(Opcode) ||
        isRVVStridedSegLoadStore(Opcode)) {
      assert(OpIndex == 0 && "We can be here only for vd vector operand");
      auto EEW = getDataElementWidth(Opcode) * CHAR_BIT;
      return computeDecodedEMUL(ELEN, SEW, EEW, LMUL);
    }

    // For Vector Indexed Loads and Stores Instructions EMULs of the operands
    // are different.
    //
    // E.G. (Indexed):
    //
    //          vluxei32.v vd, (rs1), vs2, vm
    //                                         # unordered 32-bit
    //                                         indexed load of SEW data
    //
    // The destination vector register group (vd) has EEW = SEW,
    // EMUL = LMUL = 1, while the index vector register group (vs2) has
    // EEW encoded in the instruction (32) with
    // EMUL = (32 / SEW) * LMUL.
    //
    // E.G. (Segment Indexed):
    //
    // Format:  vluxseg<nf>ei<eew>.v vd, (rs1), vs2, vm
    //
    //          vsetvli a1, t0, e8, ta, ma
    //          vluxseg3ei32.v v4, (x5), v3
    //                                         # Load bytes at
    //                                         addresses x5+v3[i] into v4[i],
    //                                         addresses x5+v3[i]+1 into v5[i],
    //                                         addresses x5+v3[i]+2 into v6[i].
    //
    // The destination vector register group (vd, i.e v4) has EEW = SEW = 8,
    // EMUL = LMUL = 1, while the index vector register group (vs2, i.e. v3) has
    // EEW encoded in the instruction (32) with
    // EMUL = (EEW / SEW) * LMUL = (32 / 8) * 1 = 4.

    // Conclusion: EMUL of index vector register, which are specified by the
    // third operand (OpIndex == 2), must be calculated. While for another
    // vector operand EMUL is simply equal to the LMUL.
    auto [Multiplier, IsFractional] = decodeVLMUL(LMUL);
    if (isRVVIndexedLoadStore(Opcode) || isRVVIndexedSegLoadStore(Opcode)) {
      if (OpIndex == 0)
        return std::make_pair(Multiplier, IsFractional);
      assert(OpIndex == 2 && "We can be here only for index vector operand");
      auto EIEW = getIndexElementWidth(Opcode);
      return computeDecodedEMUL(ELEN, SEW, EIEW, LMUL);
    }

    if (isRVVWholeRegisterInstr(Opcode))
      return std::make_pair(getRVVWholeRegisterCount(Opcode),
                            /*IsFractional=*/0);
    return computeDecodedEMUL(ELEN, SEW, EEW, LMUL);
  }

  unsigned getOperandRegsCount(const MCInstrDesc &InstrDesc, unsigned OpIndex,
                               const MachineBasicBlock &MBB) const {
    assert(OpIndex < InstrDesc.operands().size());
    auto Operand = InstrDesc.operands()[OpIndex];
    auto OperandRegClassID = Operand.RegClass;
    if (!isVectorRegClass(OperandRegClassID))
      return 1;

    auto [Multiplier, IsFractional] = getOperandEMUL(InstrDesc, OpIndex, MBB);
    if (IsFractional)
      Multiplier = 1;
    auto Opcode = InstrDesc.getOpcode();
    if (isRVVSegLoadStore(Opcode) && OpIndex == 0)
      return Multiplier * getNumFields(Opcode);
    return Multiplier;
  }

  // This function differs from the RISCVVType::decodeVLMUL in that it also
  // handles the reserved LMUL
  static std::pair<unsigned, bool> decodeVLMUL(VLMUL LMUL) {
    if (LMUL == VLMUL::LMUL_RESERVED)
      return std::make_pair(1 << static_cast<unsigned>(LMUL), false);
    return RISCVVType::decodeVLMUL(LMUL);
  }

  const RVVConfiguration &getCurrentRVVCfg(const MachineBasicBlock &MBB) const {
    return getActiveRVVMode(MBB).Config;
  }

  void updateActiveRVVModeVM(const MachineBasicBlock *NewMBBGuard,
                             const std::optional<APInt> &NewVM) {
    CurrentRVVMode.MBBGuard = NewMBBGuard;
    CurrentRVVMode.VM = NewVM;
  }

  void updateActiveRVVModeConfig(const MachineBasicBlock *NewMBBGuard,
                                 unsigned VsetOpcode,
                                 const RVVConfiguration &NewConfig) {
    CurrentRVVMode.MBBGuard = NewMBBGuard;
    CurrentRVVMode.VsetOpcode = VsetOpcode;
    CurrentRVVMode.Config = NewConfig;
  }

  bool disallowIntersectingMemoryAccesses(unsigned Opcode) const;

private:
  RVVModeInfo CurrentRVVMode;
  RISCVConfigurationInfo RISCVConfig;
  DenseSet<unsigned> DisallowedIntersectingMemAccessesForOpcodes;
  std::optional<RISCVMemInitRegs> MemInitRegs;
};

} // namespace snippy
} // namespace llvm
#endif // LLVM_TOOLS_LLVM_SNIPPY_LIB_TARGET_RISCV_TARGETGENCONTEXT_H
