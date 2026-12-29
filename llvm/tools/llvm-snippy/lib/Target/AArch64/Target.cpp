//===-- Target.cpp ----------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "snippy/Target/Target.h"
#include "snippy/Generator/Policy.h"

#include "AArch64.h"
#include "AArch64AsmGenerator.h"
#include "AArch64AsmPrinter.h"
#include "AArch64ExpandImm.h"
#include "AArch64FPNaN.h"
#include "AArch64Generated.h"
#include "AArch64InstrInfo.h"
#include "AArch64RegisterInfo.h"
#include "AArch64Subtarget.h"
#include "MCTargetDesc/AArch64MCTargetDesc.h"
#include "TargetConfig.h"
#include "TargetGenContext.h"
#include "Utils/AArch64BaseInfo.h"
#include "snippy/Generator/GenerationUtils.h"
#include "snippy/Simulator/Targets/AArch64.h"
#include "snippy/Support/DiagnosticInfo.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/iterator_range.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCInstBuilder.h"
#include "llvm/MC/MCInstrDesc.h"
#include "llvm/MC/MCRegister.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/FormatVariadic.h"

#include <vector>

using namespace llvm;

// FIX: experimental AArch64 support, remove after bringup
#define SNIPPY_UNIMPLEMENTED()                                                 \
  snippy::fatal(llvm::Twine("AArch64 experimental: ") + __PRETTY_FUNCTION__ +  \
                " at " + __FILE__ + ":" + llvm::Twine(__LINE__))

struct AArch64MemInfo {
  unsigned AccessSize; // total bytes accessed
  unsigned Alignment;  // required base-address alignment
  unsigned BaseOpIdx;  // operand index of the base register (Rn)
};

static std::optional<AArch64MemInfo> getAArch64MemInfo(unsigned Opcode) {
  if (Opcode == AArch64::PRFMui || Opcode == AArch64::PRFUMi)
    return std::nullopt;
  TypeSize Scale = TypeSize::getFixed(0);
  TypeSize Width = TypeSize::getFixed(0);
  int64_t MinOff, MaxOff;
  if (!AArch64InstrInfo::getMemOpInfo(Opcode, Scale, Width, MinOff, MaxOff))
    return std::nullopt;
  if (Scale.isScalable() || Width.isScalable())
    return std::nullopt;

  unsigned ScaleVal = Scale.getKnownMinValue();
  unsigned WidthVal = Width.getKnownMinValue();
  if (ScaleVal == 0 || WidthVal == 0)
    return std::nullopt;

  // UI-form: unsigned 12-bit scaled offset (MinOff=0, MaxOff=4095).
  // LDUR-form: signed 9-bit unscaled offset (Scale=1, MinOff=-256, MaxOff=255).
  //   Both have base register at operand index 1.
  // Pair-form: signed 7-bit scaled offset (MinOff=-64, MaxOff=63).
  //   Base register is at operand index 2.
  // Pre/post-indexed have the same offset ranges as LDUR/pair but emit 4
  // operands with an early-clobber writeback; they are excluded via
  // isPairMem/isUnscaledMem which list only the non-update variants.
  unsigned BaseOpIdx;
  if (snippy::isPairMem(Opcode))
    BaseOpIdx = 2;
  else if (MinOff == 0 && MaxOff == 4095) // UI-form
    BaseOpIdx = 1;
  else if (snippy::isUnscaledMem(Opcode)) // LDUR/STUR
    BaseOpIdx = 1;
  else
    return std::nullopt; // pre/post-indexed or SVE, not yet supported

  unsigned Alignment = std::min(ScaleVal, 8u);
  return AArch64MemInfo{WidthVal, Alignment, BaseOpIdx};
}

/// Expand a MOVi32imm or MOVi64imm pseudo instruction to one or more
/// real move-immediate instructions to synthesize the immediate.
static bool expandMOVImm(APInt Value, MCRegister DstReg,
                         SmallVectorImpl<MCInst> &Insts) {
  uint64_t Imm = Value.getZExtValue();
  uint64_t BitSize = Value.getBitWidth();

  if (DstReg == AArch64::XZR || DstReg == AArch64::WZR) {
    llvm_unreachable("Destination register could not be zero");
  }

  SmallVector<AArch64_IMM::ImmInsnModel, 4> Insn;
  AArch64_IMM::expandMOVImm(Imm, BitSize, Insn);
  assert(Insn.size() != 0);

  for (auto I = Insn.begin(), E = Insn.end(); I != E; ++I) {
    switch (I->Opcode) {
    default:
      llvm_unreachable("unhandled!");
      break;

    case AArch64::ORRWri:
    case AArch64::ORRXri:
      if (I->Op1.value() == 0) {
        Insts.push_back(MCInstBuilder(I->Opcode)
                            .addReg(DstReg)
                            .addReg(BitSize == 32 ? AArch64::WZR : AArch64::XZR)
                            .addImm(I->Op2.value()));
      } else {
        Insts.push_back(
            MCInstBuilder(I->Opcode).addReg(DstReg).addReg(DstReg).addImm(
                I->Op2.value()));
      }
      break;
    case AArch64::ORRWrs:
    case AArch64::ORRXrs: {
      Insts.push_back(MCInstBuilder(I->Opcode)
                          .addReg(DstReg)
                          .addReg(DstReg)
                          .addReg(DstReg)
                          .addImm(I->Op2.value()));
    } break;
    case AArch64::ANDXri:
    case AArch64::EORXri:
      if (I->Op1.value() == 0) {
        Insts.push_back(MCInstBuilder(I->Opcode)
                            .addReg(DstReg)
                            .addReg(BitSize == 32 ? AArch64::WZR : AArch64::XZR)
                            .addImm(I->Op2.value()));
      } else {
        Insts.push_back(
            MCInstBuilder(I->Opcode).addReg(DstReg).addReg(DstReg).addImm(
                I->Op2.value()));
      }
      break;
    case AArch64::MOVNWi:
    case AArch64::MOVNXi:
    case AArch64::MOVZWi:
    case AArch64::MOVZXi: {
      Insts.push_back(MCInstBuilder(I->Opcode)
                          .addReg(DstReg)
                          .addImm(I->Op1.value())
                          .addImm(I->Op2.value()));
    } break;
    case AArch64::MOVKWi:
    case AArch64::MOVKXi: {
      Insts.push_back(MCInstBuilder(I->Opcode)
                          .addReg(DstReg)
                          .addReg(DstReg)
                          .addImm(I->Op1.value())
                          .addImm(I->Op2.value()));
    } break;
    }
  }
  return true;
}
namespace llvm {
namespace snippy {
namespace {

class SnippyAArch64Target : public SnippyTarget {
public:
  SnippyAArch64Target() = default;

  void generateWriteValueSeq(InstructionGenerationContext &IGC, APInt Value,
                             MCRegister DestReg,
                             SmallVectorImpl<MCInst> &Insts) const override {
    auto &RI = IGC.ProgCtx.getLLVMState().getRegInfo();
    if (AArch64::FPR8RegClass.contains(DestReg) ||
        AArch64::FPR16RegClass.contains(DestReg) ||
        AArch64::FPR32RegClass.contains(DestReg) ||
        AArch64::FPR64RegClass.contains(DestReg) ||
        AArch64::FPR128RegClass.contains(DestReg)) {
      unsigned Width = getRegBitWidth(DestReg, IGC);
      if (Value.getActiveBits() > Width)
        snippy::fatal("Value does not fit in the destination FP register");
      Value = Value.zextOrTrunc(Width);
      auto RP = IGC.pushRegPool();
      auto Scratch = getNonZeroReg("scratch for FP initialization", RI,
                                   RI.getRegClass(AArch64::GPR64RegClassID),
                                   *RP, IGC.MBB, AccessMaskBit::SupportRW);
      auto WScratch = RI.getSubReg(Scratch, AArch64::sub_32);
      if (Width <= 32) {
        MCRegister SReg = DestReg;
        if (Width < 32)
          SReg = RI.getMatchingSuperReg(
              DestReg, Width == 8 ? AArch64::bsub : AArch64::hsub,
              &RI.getRegClass(AArch64::FPR32RegClassID));
        expandMOVImm(Value.zextOrTrunc(32), WScratch, Insts);
        Insts.push_back(
            MCInstBuilder(AArch64::FMOVWSr).addReg(SReg).addReg(WScratch));
      } else {
        MCRegister DReg =
            Width == 128 ? RI.getSubReg(DestReg, AArch64::dsub) : DestReg;
        expandMOVImm(Value.extractBits(64, 0), Scratch, Insts);
        Insts.push_back(
            MCInstBuilder(AArch64::FMOVXDr).addReg(DReg).addReg(Scratch));
        if (Width == 128) {
          expandMOVImm(Value.extractBits(64, 64), Scratch, Insts);
          Insts.push_back(MCInstBuilder(AArch64::INSvi64gpr)
                              .addReg(DestReg)
                              .addReg(DestReg)
                              .addImm(1)
                              .addReg(Scratch));
        }
      }
      return;
    }
    assert(Value.getBitWidth() <= 64);
    if (DestReg == AArch64::SP) {
      auto &RI = IGC.ProgCtx.getLLVMState().getRegInfo();
      auto &GPR64 = RI.getRegClass(AArch64::GPR64RegClassID);
      auto &MBB = IGC.MBB;
      MCRegister Tmp =
          getNonZeroReg("scratch for SP", RI, GPR64, IGC.getRegPool(), MBB);
      expandMOVImm(Value, Tmp, Insts);
      Insts.push_back(MCInstBuilder(AArch64::ADDXri)
                          .addReg(AArch64::SP)
                          .addReg(Tmp)
                          .addImm(0)
                          .addImm(0));
      return;
    }
    expandMOVImm(Value, DestReg, Insts);
  }

  [[noreturn]] void reportUnimplementedError() const {
    snippy::fatal("Experimental AArch64 support");
  }

  bool matchesArch(Triple::ArchType Arch) const override;

  std::unique_ptr<IRegisterState>
  createRegisterState(const TargetGenContextInterface &TgtGenCtx,
                      const TargetSubtargetInfo &ST) const override {
    const auto &Subtarget = static_cast<const AArch64Subtarget &>(ST);
    return std::make_unique<AArch64RegisterState>(Subtarget.hasNEON()      ? 128
                                                  : Subtarget.hasFPARMv8() ? 64
                                                                           : 0,
                                                  &Subtarget);
  }

  std::unique_ptr<TargetGenContextInterface>
  createTargetContext(LLVMState &State, const Config &Cfg,
                      const TargetSubtargetInfo *STI,
                      const RegPoolWrapper &RP) const override {
    return std::make_unique<AArch64GeneratorContext>();
  }

  std::unique_ptr<TargetConfigInterface> createTargetConfig() const override {
    return std::make_unique<AArch64ConfigInterface>();
  }

  void checkInstrTargetDependency(const OpcodeHistogram &H,
                                  const OpcodeCache &OpCC,
                                  const ProgramConfig &ProgramCfg,
                                  const PassConfig &PassCfg) const override {
    // TODO: add load instr if targets are dependent
  }

  bool isModeSwitchInstr(unsigned Opcode) const override { return false; }

  bool modeSwitchIsSupport(const SnippyProgramContext &ProgCtx) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool needToGenerateModeSwitches(
      const SnippyProgramContext &ProgCtx) const override {
    return false;
  }

  double
  getModeSwitchProbability(const SnippyProgramContext &ProgCtx) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void checkTrackingRestrictions(const OpcodeHistogram &H) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  Error checkOperandsReinitializationSupported(
      unsigned Opcode, const MCInstrInfo &InstrInfo) const override {
    return Error::success();
  }

  std::pair<std::shared_ptr<const ModeChangingContext>, OpcodeFilterType>
  selectModeChangeAndGetFilter(const SnippyProgramContext &ProgCtx,
                               const MachineBasicBlock &MBB,
                               MDNode *MetadataMark) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  std::pair<std::shared_ptr<const ModeChangingContext>, OpcodeFilterType>
  selectModeChangeWithAvailableOpcodesAndGetFilter(
      const SnippyProgramContext &ProgCtx, const MachineBasicBlock &MBB,
      MDNode *MetadataMark) const override {
    SNIPPY_UNIMPLEMENTED();
  };

  void generateModeChange(const ModeChangingContext &MCC,
                          InstructionGenerationContext &IGC,
                          MDNode *MetadataMark) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  std::vector<Register>
  getRegsForSelfcheck(const MachineInstr &MI,
                      InstructionGenerationContext &IGC) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  std::unique_ptr<SelfcheckTargetConfigInterface>
  createSelfcheckTargetConfig() const override {
    SNIPPY_UNIMPLEMENTED();
  }

  std::string
  validateSelfcheckConfig(const SelfcheckConfig &SelfcheckCfg,
                          const OpcodeHistogram &Histogram) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  std::string getDefaultLastInstr() const override {
    return std::string("RET");
  }

  void generateRegsInit(InstructionGenerationContext &IGC,
                        const IRegisterState &R) const override {
    const auto &Regs = static_cast<const AArch64RegisterState &>(R);
    const auto &RI = IGC.ProgCtx.getLLVMState().getRegInfo();
    auto RP = IGC.pushRegPool();
    if (Regs.FPWidth) {
      writeValueToCSR(IGC, APInt(32, Regs.FPCR), AArch64SysReg::FPCR);
      writeValueToCSR(IGC, APInt(32, Regs.FPSR), AArch64SysReg::FPSR);
      const auto &RC =
          RI.getRegClass(Regs.FPWidth == 128 ? AArch64::FPR128RegClassID
                                             : AArch64::FPR64RegClassID);
      for (auto [Idx, Value] : enumerate(Regs.VRegs)) {
        auto Reg = RC.getRegister(Idx);
        if (!RP->isReserved(getFirstPhysReg(Reg, RI), IGC.MBB))
          writeValueToReg(IGC, Value, Reg);
      }
    }
    // Initialize GPRs last because FP initialization uses scratch GPRs.
    for (auto [Idx, Value] : enumerate(Regs.XRegs)) {
      auto Reg = regIndexToMCReg(IGC, Idx, RegStorageType::XReg);
      if (!RP->isReserved(getFirstPhysReg(Reg, RI), IGC.MBB))
        writeValueToReg(IGC, APInt(64, Value), Reg);
    }
  }

  unsigned getFPRegsCount(const TargetSubtargetInfo &ST) const override {
    return static_cast<const AArch64Subtarget &>(ST).hasFPARMv8()
               ? AArch64::FPR64RegClass.getNumRegs()
               : 0;
  }

  bool requiresCustomGeneration(const MCInstrDesc &InstrDesc) const override {
    return false;
  }

  void generateCustomInst(
      const MCInstrDesc &InstrDesc,
      planning::InstructionGenerationContext &InstrGenCtx,
      ArrayRef<planning::PreselectedOpInfo> Preselected) const override {
    llvm_unreachable("AArch64 uses createOperandGenerator; generateCustomInst "
                     "should never be called");
  }

  std::unique_ptr<SnippyOperandGenerator>
  createOperandGenerator(planning::InstructionGenerationContext &IGC,
                         const MCInstrDesc &InstrDesc) const override {
    return std::make_unique<AArch64OpndGenerator>(IGC, InstrDesc);
  }

  bool needsLowering(const MCInstrDesc &InstrDesc) const override {
    return false;
  }
  void lowerInstruction(InstructionGenerationContext &IGC,
                        MachineInstr &MI) const override {
    return;
  }

  void
  generateCallToMemInitRoutine(InstructionGenerationContext &IGC,
                               size_t SectionStart, size_t SectionSize,
                               MemorySeedTy Seed,
                               const Function &ExternalGFunc) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MemInitCallGenResult getSectionStateAfterMemInitRoutine(
      SnippyProgramContext &ProgCtx, const TargetSubtargetInfo &STI,
      size_t SectionSize, MemorySeedTy Seed) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void
  generateRandomGenFunction(InstructionGenerationContext &IGC) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  unsigned getRandomGenFunctionMaxSize() const override {
    SNIPPY_UNIMPLEMENTED();
  }

  std::vector<unsigned>
  getRegListForMemCpyForSMC(InstructionGenerationContext &IGC) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void generateMemCpyForSMC(MachineFunction &MF,
                            SnippyProgramContext &ProgCtx) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void generateMemorytInitializationAtAddresses(
      InstructionGenerationContext &IGC,
      const MemoryMap &Addresses) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  virtual MachineInstr *generateFinalInst(InstructionGenerationContext &IGC,
                                          unsigned LastInstr) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  const MCRegisterClass &
  getRegClass(const InstructionGenerationContext &IGC,
              unsigned OperandRegClassID, unsigned OpIndex,
              const MCInstrDesc &InstrDesc,
              const MCRegisterInfo &RegInfo) const override {
    return RegInfo.getRegClass(OperandRegClassID);
  }

  std::vector<MCRegister> getRegsSuitableForSP() const override {
    // TODO: re-check register class
    std::vector<MCRegister> Result;
    copy(AArch64::GPR64noipRegClass, std::back_inserter(Result));
    return Result;
  }

  std::vector<MCRegister>
  getRegsSuitableForRA(std::optional<unsigned> CallOpcode) const override {
    if (CallOpcode)
      return {AArch64::LR};
    std::vector<MCRegister> Result;
    copy(AArch64::GPR64commonRegClass, std::back_inserter(Result));
    return Result;
  }

  void getImplicitDefRegs(unsigned Opcode,
                          SmallVectorImpl<MCRegister> &OutRegs) const override {
  }

  MCRegister getStackPointer() const override {
    // TODO: do we need to support 32-bit SP(WSP)
    return AArch64::SP;
  }

  MCRegister getReturnAddress() const override { return AArch64::LR; }

  bool isRegClassSupported(MCRegister Reg) const override {
    return AArch64::GPR64allRegClass.contains(Reg) ||
           AArch64::GPR32allRegClass.contains(Reg) ||
           AArch64::FPR8RegClass.contains(Reg) ||
           AArch64::FPR16RegClass.contains(Reg) ||
           AArch64::FPR32RegClass.contains(Reg) ||
           AArch64::FPR64RegClass.contains(Reg) ||
           AArch64::FPR128RegClass.contains(Reg);
  }

  void initRegWithSPAddr(InstructionGenerationContext &IGC,
                         MCRegister Reg) const {
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto RP = IGC.pushRegPool();
    auto &RI = State.getRegInfo();
    auto &RegClass = RI.getRegClass(AArch64::GPR64RegClassID);
    auto &MBB = IGC.MBB;
    RP->addReserved(getFirstPhysReg(Reg, RI), MBB);
    auto ScratchReg =
        getNonZeroReg("scratch register for stack addr", RI, RegClass, *RP, MBB,
                      AccessMaskBit::SupportRW);
    auto XRegBitSize = getRegBitWidth(ScratchReg, IGC);
    auto &StaticStackCtx = ProgCtx.getStaticStack();
    writeValueToReg(IGC, APInt(XRegBitSize, StaticStackCtx.getSPAddrLocal()),
                    ScratchReg);
    StaticStackCtx.setRegWithSPAddrLocal(ScratchReg);
  }

  void generateSpillToStack(
      InstructionGenerationContext &IGC, MCRegister Reg, MCRegister SP,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const override {
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &MBB = IGC.MBB;
    assert(ProgCtx.stackEnabled() &&
           "An attempt to generate spill but stack was not enabled.");
    auto SpillSize = static_cast<int64_t>(
        getSpillSizeInBytes(Reg, ProgCtx, IGC.getSubtargetImpl()));

    if (ProgCtx.getConfig().StaticStack) {
      auto &StaticStackCtx = ProgCtx.getStaticStack();
      if (!StaticStackCtx.isSPInReg())
        initRegWithSPAddr(IGC, Reg);
      StaticStackCtx.setSPAddrLocal(StaticStackCtx.getSPAddrLocal() -
                                    SpillSize);
      SP = StaticStackCtx.getRegWithSPAddrLocal();
    }
    auto &Ins = IGC.Ins;
    const auto &InstrInfo = State.getInstrInfo();
    auto &Ctx = State.getCtx();
    // Directly produce instruction:
    // sub sp, sp, SpillSize, #lsl 0
    getSupportInstBuilder(*this, MBB, Ins, Ctx, InstrInfo.get(AArch64::SUBXri))
        .addDef(SP)
        .addReg(SP)
        .addImm(SpillSize)
        .addImm(0);

    storeRegToAddrInReg(IGC, SP, Reg);
  }

  unsigned getNonZeroReg(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass,
                         const RegPoolWrapper &RP, const MachineBasicBlock &MBB,
                         AccessMaskBit Mask = AccessMaskBit::RW) const {
    // TODO: check how to remove all regs connected with X0
    return RP.getAvailableRegister(
        Desc, RI, RegClass, MBB,
        /*Filter*/
        [](unsigned Reg) { return Reg == AArch64::XZR || Reg == AArch64::WZR; },
        Mask);
  }

  void storeRegToAddrInReg(InstructionGenerationContext &IGC,
                           MCRegister AddrReg, MCRegister Reg,
                           unsigned BytesToWrite = 0) const {
    assert((AArch64::GPR64RegClass.contains(AddrReg) ||
            AArch64::GPR64spRegClass.contains(AddrReg)) &&
           "Expected address register be GPR64 or GPR64sp");

    auto &MBB = IGC.MBB;
    auto &Ins = IGC.Ins;
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    const auto &InstrInfo = State.getInstrInfo();

    unsigned RegSize = getRegBitWidth(Reg, IGC);
    unsigned StoreSize = BytesToWrite ? BytesToWrite * 8 : RegSize;

    if (AArch64::GPR64RegClass.contains(Reg) ||
        AArch64::GPR64spRegClass.contains(Reg) ||
        AArch64::GPR32RegClass.contains(Reg)) {

      unsigned StoreOp;
      if (StoreSize == 64) {
        StoreOp = AArch64::STRXui;
      } else if (StoreSize == 32) {
        StoreOp = AArch64::STRWui;
      } else if (StoreSize == 16) {
        StoreOp = AArch64::STRHHui;
      } else if (StoreSize == 8) {
        StoreOp = AArch64::STRBBui;
      } else {
        snippy::fatal(
            formatv("Unsupported store size for GPR: {0} bits", StoreSize));
      }

      getSupportInstBuilder(*this, MBB, Ins, Ctx, InstrInfo.get(StoreOp))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }

    else if (AArch64::FPR8RegClass.contains(Reg)) {
      assert(StoreSize == 8 && "FPR8 requires 8-bit store");
      getSupportInstBuilder(*this, MBB, Ins, Ctx,
                            InstrInfo.get(AArch64::STRBui))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    } else if (AArch64::FPR16RegClass.contains(Reg)) {
      assert(StoreSize == 16 && "FPR16 requires 16-bit store");
      getSupportInstBuilder(*this, MBB, Ins, Ctx,
                            InstrInfo.get(AArch64::STRHui))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }
    // TODO: check FPR32_with_hsub_in_FPR16_loRegClass
    else if (AArch64::FPR32RegClass.contains(Reg)) {
      assert(StoreSize == 32 && "FPR32 requires 32-bit store");
      getSupportInstBuilder(*this, MBB, Ins, Ctx,
                            InstrInfo.get(AArch64::STRSui))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    } else if (AArch64::FPR64RegClass.contains(Reg)) {
      assert(StoreSize == 64 && "FPR64 requires 64-bit store");
      getSupportInstBuilder(*this, MBB, Ins, Ctx,
                            InstrInfo.get(AArch64::STRDui))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    } else if (AArch64::FPR128RegClass.contains(Reg)) {
      assert(StoreSize == 128 && "FPR128 requires 128-bit store");
      getSupportInstBuilder(*this, MBB, Ins, Ctx,
                            InstrInfo.get(AArch64::STRQui))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }
    // Special registers
    else if (Reg == AArch64::NZCV) {
      auto &RI = State.getRegInfo();
      auto RP = IGC.pushRegPool();
      auto &RegClass = RI.getRegClass(AArch64::GPR64RegClassID);
      auto ScratchReg = getNonZeroReg("scratch reg for NZCV", RI, RegClass, *RP,
                                      MBB, AccessMaskBit::SupportRW);
      // Directly read NZCV value to temporary register and store it to stack
      getSupportInstBuilder(*this, MBB, Ins, Ctx, InstrInfo.get(AArch64::MRS))
          .addReg(ScratchReg)
          .addImm(AArch64SysReg::NZCV)
          .addReg(Reg); // TODO: check should I add side effects

      getSupportInstBuilder(*this, MBB, Ins, Ctx,
                            InstrInfo.get(AArch64::STRXui))
          .addReg(ScratchReg)
          .addReg(AddrReg)
          .addImm(0);
    }
    // TODO: check support of other sysregs
    else if (AArch64::PPRRegClass.contains(Reg) ||
             AArch64::PPR_3bRegClass.contains(Reg) ||
             AArch64::PNRRegClass.contains(Reg)) {
      if (AArch64::PPRRegClass.contains(Reg) ||
          AArch64::PPR_3bRegClass.contains(Reg)) {
        getSupportInstBuilder(*this, MBB, Ins, Ctx,
                              InstrInfo.get(AArch64::STR_PXI))
            .addReg(Reg)
            .addReg(AddrReg)
            .addImm(0);
      } else if (AArch64::PNRRegClass.contains(Reg)) {
        getSupportInstBuilder(*this, MBB, Ins, Ctx,
                              InstrInfo.get(AArch64::STR_PXI))
            .addReg(Reg)
            .addReg(AddrReg)
            .addImm(0);
      }
    }

    else if (AArch64::ZPRRegClass.contains(Reg) ||
             AArch64::ZPR_4bRegClass.contains(Reg)) {
      getSupportInstBuilder(*this, MBB, Ins, Ctx,
                            InstrInfo.get(AArch64::STR_ZXI))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }

    else if (AArch64::MPRRegClass.contains(Reg)) {
      snippy::fatal("Matrix register storing unsupported now");
    }

    else {
      snippy::fatal(formatv(
          "Cannot generate store to memory for AArch64 register {0}", Reg));
    }
  }
  void generateReloadFromStack(
      InstructionGenerationContext &IGC, MCRegister Reg, MCRegister SP,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const override {
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &MBB = IGC.MBB;
    assert(ProgCtx.stackEnabled() &&
           "An attempt to generate reload but stack was not enabled.");
    auto SpillSize = static_cast<int64_t>(
        getSpillSizeInBytes(Reg, ProgCtx, IGC.getSubtargetImpl()));

    if (ProgCtx.getConfig().StaticStack) {
      // When we don't have a stack pointer, we spill registers in
      // a statically allocated stack area for each function.
      auto &StaticStackCtx = ProgCtx.getStaticStack();
      if (!StaticStackCtx.isSPInReg())
        initRegWithSPAddr(IGC, Reg);
      StaticStackCtx.setSPAddrLocal(StaticStackCtx.getSPAddrLocal() +
                                    SpillSize);
      SP = StaticStackCtx.getRegWithSPAddrLocal();
    }
    auto &Ins = IGC.Ins;
    const auto &InstrInfo = State.getInstrInfo();
    auto &Ctx = State.getCtx();
    loadRegFromAddrInReg(IGC, SP, Reg);
    getSupportInstBuilder(*this, MBB, Ins, Ctx, InstrInfo.get(AArch64::ADDXri))
        .addDef(SP)
        .addReg(SP)
        .addImm(SpillSize)
        .addImm(0);
  }

  void generatePopNoReload(InstructionGenerationContext &IGC,
                           MCRegister Reg) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  unsigned getRegBitWidth(MCRegister Reg,
                          InstructionGenerationContext &IGC) const override {
    // TODO: check if all possible regs are covered...
    if (AArch64::GPR64RegClass.contains(Reg) ||
        AArch64::GPR64spRegClass.contains(Reg)) {
      return 64;
    }

    if (AArch64::GPR32RegClass.contains(Reg)) {
      return 32;
    }

    if (AArch64::FPR8RegClass.contains(Reg))
      return 8;
    if (AArch64::FPR16RegClass.contains(Reg))
      return 16;
    if (AArch64::FPR32RegClass.contains(Reg))
      return 32;
    if (AArch64::FPR64RegClass.contains(Reg))
      return 64;
    if (AArch64::FPR128RegClass.contains(Reg))
      return 128;

    return 64;
  }

  unsigned getCSRBitWidth(unsigned CSR,
                          InstructionGenerationContext &IGC) const override {
    if (CSR == AArch64SysReg::FPCR || CSR == AArch64SysReg::FPSR)
      return 32;
    snippy::fatal("Unsupported AArch64 system register");
  }

  MCRegister regIndexToMCReg(InstructionGenerationContext &IGC, unsigned RegIdx,
                             RegStorageType Storage) const override {
    const auto &RI = IGC.ProgCtx.getLLVMState().getRegInfo();
    if (Storage == RegStorageType::XReg) {
      assert(RegIdx < 32);
      if (RegIdx == 31)
        return AArch64::XZR;
      if (RegIdx == 29)
        return AArch64::FP;
      if (RegIdx == 30)
        return AArch64::LR;
      return AArch64::X0 + RegIdx;
    }
    assert(RegIdx < 32);
    return RI
        .getRegClass(Storage == RegStorageType::FReg
                         ? AArch64::FPR64RegClassID
                         : AArch64::FPR128RegClassID)
        .getRegister(RegIdx);
  }

  RegStorageType regToStorage(Register Reg) const override {
    if (AArch64::GPR64allRegClass.contains(Reg) ||
        AArch64::GPR32allRegClass.contains(Reg))
      return RegStorageType::XReg;
    if (AArch64::FPR128RegClass.contains(Reg))
      return RegStorageType::VReg;
    if (isFloatingPoint(Reg.asMCReg()) || AArch64::FPR8RegClass.contains(Reg))
      return RegStorageType::FReg;
    snippy::fatal("Unsupported AArch64 register storage");
  }

  unsigned regToIndex(Register Reg) const override {
    if (Reg == AArch64::FP || Reg == AArch64::W29)
      return 29;
    if (Reg == AArch64::LR || Reg == AArch64::W30)
      return 30;
    for (const auto *RC : {&AArch64::GPR64allRegClass,
                           &AArch64::GPR32allRegClass, &AArch64::FPR8RegClass,
                           &AArch64::FPR16RegClass, &AArch64::FPR32RegClass,
                           &AArch64::FPR64RegClass, &AArch64::FPR128RegClass}) {
      if (RC->contains(Reg)) {
        if (regToStorage(Reg) == RegStorageType::XReg) {
          if (Reg == AArch64::SP || Reg == AArch64::WSP ||
              Reg == AArch64::XZR || Reg == AArch64::WZR)
            return 31;
          return Reg - (AArch64::GPR32allRegClass.contains(Reg) ? AArch64::W0
                                                                : AArch64::X0);
        }
        return Reg - RC->getRegister(0);
      }
    }
    snippy::fatal("Unsupported AArch64 register index");
  }

  unsigned getNumRegs(RegStorageType Storage,
                      const TargetSubtargetInfo &SubTgt) const override {
    const auto &ST = static_cast<const AArch64Subtarget &>(SubTgt);
    switch (Storage) {
    case RegStorageType::XReg:
      return 31;
    case RegStorageType::FReg:
      return ST.hasFPARMv8() ? 32 : 0;
    case RegStorageType::VReg:
      return ST.hasNEON() ? 32 : 0;
    }
    llvm_unreachable("Unknown register storage");
  }

  unsigned
  getSpillSizeInBytes(MCRegister Reg, SnippyProgramContext &ProgCtx,
                      const TargetSubtargetInfo &SubTgt) const override {
    // TODO: make real spillsize in future
    return 16u;
  }

  std::vector<MCRegister>
  getCallerSavedRegs(const MachineFunction &MF,
                     ArrayRef<std::string> RegGroups) const override {
    // SNIPPY_UNIMPLEMENTED();
    // TODO: add registers here
    return {};
  }

  std::vector<std::string> getCallerSavedRegGroups() const override {
    // TODO: check it
    return {"X", "W", "D"};
  }

  std::vector<std::string> getCallerSavedLiveRegGroups() const override {
    // SNIPPY_UNIMPLEMENTED();
    return {};
  }

  unsigned getSpillAlignmentInBytes(MCRegister Reg,
                                    const LLVMState &State) const override {
    // TODO: we can store register more efficient
    return 16u;
  }

  MachineInstr *
  generateMemoryBarrier(InstructionGenerationContext &IGC) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineInstr *generateCall(InstructionGenerationContext &IGC,
                             const Function &Target, MDNode *MM,
                             std::optional<unsigned> OptOpcode, MCRegister RA,
                             unsigned CalleeNodeId) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineInstr *generateTailCall(InstructionGenerationContext &IGC,
                                 const Function &Target) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineInstr *generateReturn(InstructionGenerationContext &IGC,
                               MCRegister RA) const override {
    auto &State = IGC.ProgCtx.getLLVMState();
    const auto &InstrInfo = State.getInstrInfo();
    auto MIB =
        getSupportInstBuilder(*this, IGC.MBB, IGC.Ins,
                              IGC.MBB.getParent()->getFunction().getContext(),
                              InstrInfo.get(AArch64::RET))
            .addReg(RA);
    return MIB;
  }

  MachineInstr *generateNop(InstructionGenerationContext &IGC) const override {
    auto &State = IGC.ProgCtx.getLLVMState();
    const auto &InstrInfo = State.getInstrInfo();
    auto MIB =
        getSupportInstBuilder(*this, IGC.MBB, IGC.Ins,
                              IGC.MBB.getParent()->getFunction().getContext(),
                              InstrInfo.get(AArch64::HINT))
            .addImm(0);
    return MIB;
  }

  unsigned getTransformSequenceLength(InstructionGenerationContext &IGC,
                                      APInt OldValue, APInt NewValue,
                                      MCRegister Register) const override {
    SNIPPY_UNIMPLEMENTED();
  }
  void transformValueInReg(InstructionGenerationContext &IGC, APInt OldValue,
                           APInt NewValue, MCRegister Register) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void loadEffectiveAddressInReg(InstructionGenerationContext &IGC,
                                 MCRegister Register, uint64_t BaseAddr,
                                 uint64_t Stride,
                                 MCRegister IndexReg) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineOperand generateMemoryRelatedImmediate(
      const MCInstrDesc &InstrDesc, unsigned OperandIdx,
      const StridedImmediate &StridedImm, const SnippyProgramContext &ProgCtx,
      const CommonPolicyConfig &Cfg,
      ArrayRef<planning::PreselectedOpInfo> PregeneratedOperands,
      MemAddr Addr) const override {
    // AArch64 uses createOperandGenerator, so the offset is already produced
    // by add...Operands
    // This path is only reached for burst mode; return a fixed 0 offset.
    assert(getAArch64MemInfo(InstrDesc.getOpcode()));
    if (StridedImm.isInitialized() &&
        StridedImm.getMin() == StridedImm.getMax())
      return MachineOperand::CreateImm(StridedImm.getMin());
    return MachineOperand::CreateImm(0);
  }

  MachineOperand
  generateTargetOperand(const MCInstrDesc &InstrDesc, unsigned OperandIdx,
                        const StridedImmediate &StridedImm,
                        const SnippyProgramContext &ProgCtx,
                        const CommonPolicyConfig &Cfg) const override {
    snippy::fatal("Requested generation for an unexpected operand type.");
  }

  unsigned getMaxInstrSize() const override { return 4u; }

  std::set<unsigned>
  getPossibleInstrsSize(const TargetSubtargetInfo &STI) const override {
    // NOTE: Thumb is only AArch32 extension
    return {4u};
  }

  bool isMultipleReg(Register Reg, const MCRegisterInfo &RI) const override {
    if (Reg == AArch64::NoRegister)
      return false;
    // If there is only one subreg in subregs,
    // then this register does not consist of smaller ones, which means it is
    // physical
    // TODO: check how X and W regs are encoded
    auto Subregs = RI.subregs_inclusive(Reg);
    return std::distance(Subregs.begin(), Subregs.end()) != 1;
  }

  bool isPhysRegClass(unsigned RegClassID,
                      const MCRegisterInfo &RI) const override {
    const auto &RC = RI.getRegClass(RegClassID);
    return std::all_of(RC.begin(), RC.end(), [this, &RI](unsigned Reg) {
      return !isMultipleReg(Reg, RI);
    });
  }

  Register getFirstPhysReg(Register Reg,
                           const MCRegisterInfo &RI) const override {
    if (Reg == AArch64::NoRegister)
      return Reg;
    auto Subregs = RI.subregs_inclusive(Reg);
    // TODO: rework phys registers mapping
    static_assert(
        AArch64::X0 < AArch64::X28 &&
        "The value of enum is expected to increase with increasing size of "
        "the GPR register");
    return *std::min_element(Subregs.begin(), Subregs.end());
  }

  void
  getSubregsInclusive(Register Reg, const MCRegisterInfo &RI,
                      SmallVectorImpl<Register> &OutPhysRegs) const override {
    OutPhysRegs.clear();
    if (Reg == AArch64::NoRegister)
      return;
    llvm::append_range(OutPhysRegs, RI.subregs_inclusive(Reg));
  }

  void
  getPhysRegsFromUnit(Register RegUnit, const MCRegisterInfo &RI,
                      SmallVectorImpl<Register> &OutPhysRegs) const override {
    OutPhysRegs.clear();
    if (RegUnit == AArch64::NoRegister)
      return;
    if (!isMultipleReg(RegUnit, RI)) {
      OutPhysRegs.push_back(RegUnit);
      return;
    }

    auto Subregs = RI.subregs_inclusive(RegUnit);
    copy_if(Subregs, std::back_inserter(OutPhysRegs),
            [this, &RI](auto &SubReg) { return !isMultipleReg(SubReg, RI); });
  }

  void getPhysRegsWithoutOverlaps(
      Register RegUnit, const MCRegisterInfo &RI,
      SmallVectorImpl<Register> &OutPhysRegs) const override {
    OutPhysRegs.clear();
    if (RegUnit == AArch64::NoRegister)
      return;
    if (!isRegClassSupported(RegUnit.asMCReg()))
      snippy::fatal("Unsupported AArch64 register for operand initialization");
    OutPhysRegs.push_back(RegUnit);
  }

  unsigned getMaxBranchDstMod(unsigned Opcode) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineBasicBlock *
  getBranchDestination(const MachineInstr &Branch) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool mayBeScheduled(const MachineInstr &MI) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineBasicBlock *generateBranch(InstructionGenerationContext &IGC,
                                    const MCInstrDesc &InstrDesc,
                                    MachineBasicBlock *Dst
  ) const override {
    SNIPPY_UNIMPLEMENTED();
  }


  MachineInstr &insertIndirectJump(InstructionGenerationContext &IGC,
                                   MachineBasicBlock &TBB,
                                   unsigned Opcode) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void insertFallbackBranch(MachineBasicBlock &From, MachineBasicBlock &To,
                            const LLVMState &State) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool replaceBranchDest(MachineInstr &Branch,
                         MachineBasicBlock &NewDestMBB) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool replaceBranchDest(MachineInstr &Branch,
                         MachineBasicBlock::iterator To) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool replaceBranchDest(MachineBasicBlock &BranchMBB,
                         MachineBasicBlock &OldDestMBB,
                         MachineBasicBlock &NewDestMBB) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void addTargetSpecificPasses(PassManagerWrapper &PM) const override {}

  void addTargetLegalizationPasses(PassManagerWrapper &PM) const override {
    // Expand pseudo MOVi{64,32}imm
    PM.add(createAArch64ExpandPseudoLegacyPass());
  }

  bool is64Bit(const TargetMachine &TM) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool isSelfcheckAllowed(const SnippyProgramContext &ProgCtx,
                          const SelfcheckConfig &SelfcheckCfg,
                          const MachineInstr &MI) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool isAtomicMemInstr(const MCInstrDesc &InstrDesc) const override {
    return false;
  }

  bool isVectorInstr(const MCInstrDesc &InstrDesc) const override {
    return false;
  }

  Error
  hasMandatoryTargetFeaturesForSMC(const MCSubtargetInfo &SI) const override {
    return createStringError(inconvertibleErrorCode(),
                             "SMC generation supported only for RISC-V");
  }

  bool isUnsupportedForSMC(const MCInstrDesc &InstrDesc) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool
  canBeGeneratedAsCommonInstr(const MCInstrDesc &InstrDesc) const override {
    return true;
  }

  void getEncodedMCInstr(const MachineInstr *MI, const MCCodeEmitter &MCCE,
                         AsmPrinter &AP, const MCSubtargetInfo &STI,
                         SmallVector<char> &OutBuf) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  SmallVector<unsigned>
  getImmutableRegs(const MCRegisterClass &MCRegClass) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  const MCRegisterClass &
  getMCRegClassForBranch(SnippyProgramContext &ProgCtx,
                         const MachineInstr &Instr) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineInstr &
  updateLoopBranch(MachineInstr &Branch, const MCInstrDesc &InstrDesc,
                   ArrayRef<Register> ReservedRegs) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  unsigned
  getNumRegsForLoopBranch(const MCInstrDesc &BranchDesc) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  unsigned getLoopOverhead() const override { SNIPPY_UNIMPLEMENTED(); }

  unsigned getInstrSize(const MachineInstr &Inst,
                        LLVMState &State) const override {
    return 4u;
  }

  LoopType getLoopType(MachineInstr &Branch) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  LoopCounterInitResult insertLoopInit(InstructionGenerationContext &IGC,
                                       MachineInstr &Branch,
                                       const Branchegram &Branches,
                                       ArrayRef<Register> ReservedRegs,
                                       unsigned NIter) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  LoopCounterInsertionResult insertLoopCounter(
      InstructionGenerationContext &IGC, MachineInstr &Branch,
      ArrayRef<Register> ReservedRegs, unsigned NIter,
      RegToValueType &ExitingValues,
      const LoopCounterInitResult &CounterInitInfo) const override {
    SNIPPY_UNIMPLEMENTED();
  }


  virtual void initializeTargetPasses() const override {
    auto *PM = PassRegistry::getPassRegistry();
    initializeAArch64ExpandPseudoLegacyPass(*PM);
  }

  unsigned countAddrsToGenerate(unsigned Opcode) const override {
    return getAArch64MemInfo(Opcode).has_value() ? 1 : 0;
  }

  std::pair<AddressParts, MemAddresses>
  breakDownAddr(InstructionGenerationContext &IGC, AddressInfo AddrInfo,
                const MCInstrDesc &InstrDesc,
                SmallVectorImpl<planning::PreselectedOpInfo> &Preselected,
                unsigned AddrIdx,
                std::optional<MemAddr> MainPart = std::nullopt) const override {
    auto MemInfo = getAArch64MemInfo(InstrDesc.getOpcode());
    assert(MemInfo && "breakDownAddr called for non-memory instruction");
    assert(AddrIdx == 0);
    unsigned BaseIdx = MemInfo->BaseOpIdx;
    assert(Preselected[BaseIdx].isReg());

    // The operand generator already chose a raw immediate index (see
    // addUImm12OffsetOperands / addImmScaledOperands / addImmOperands).
    // Compute base = Addr - Scale * index so the instruction accesses Addr.
    TypeSize Scale = TypeSize::getFixed(0);
    TypeSize Width = TypeSize::getFixed(0);
    int64_t MinOff, MaxOff;
    AArch64InstrInfo::getMemOpInfo(InstrDesc.getOpcode(), Scale, Width, MinOff,
                                   MaxOff);
    int64_t ScaleVal = static_cast<int64_t>(Scale.getKnownMinValue());

    int64_t RawImm = 0;
    unsigned OffsetIdx = BaseIdx + 1;
    if (OffsetIdx < Preselected.size() && Preselected[OffsetIdx].isImm())
      RawImm = Preselected[OffsetIdx].getImm().getMin();

    uint64_t BaseVal =
        AddrInfo.Address - static_cast<uint64_t>(ScaleVal * RawImm);
    auto Part = AddressPart{Preselected[BaseIdx].getReg(), APInt(64, BaseVal)};
    return {{std::move(Part)}, {AddrInfo.Address}};
  }

  unsigned getWriteValueSequenceLength(InstructionGenerationContext &IGC,
                                       APInt Value,
                                       MCRegister Register) const override {
    SmallVector<MCInst> Insts;
    generateWriteValueSeq(IGC, Value, Register, Insts);
    return Insts.size();
  }

  static void addGeneratedInstrsToBB(InstructionGenerationContext &IGC,
                                     ArrayRef<MCInst> Insts,
                                     const SnippyTarget &Tgt) {
    auto &MBB = IGC.MBB;
    auto &Ins = IGC.Ins;
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &InstrInfo = State.getInstrInfo();

    for (const auto &Inst : Insts) {
      auto MIB = getSupportInstBuilder(Tgt, MBB, Ins, State.getCtx(),
                                       InstrInfo.get(Inst.getOpcode()));
      assert(Inst.begin()->isReg() &&
             "In write instructions, the first operand "
             "is always the destination register");
      MIB.addDef(Inst.begin()->getReg());
      llvm::for_each(llvm::drop_begin(Inst), [&MIB](const auto &Op) {
        if (Op.isReg())
          MIB.addReg(Op.getReg());
        else if (Op.isImm())
          MIB.addImm(Op.getImm());
        else
          llvm_unreachable("Unknown operand type");
      });
    }
  }
  void writeValueToReg(InstructionGenerationContext &IGC, APInt Value,
                       unsigned DstReg) const override {
    if (!isRegClassSupported(DstReg)) {
      snippy::fatal("Unsupported register class for value initialization");
    }

    SmallVector<MCInst> InstrsForWrite;
    generateWriteValueSeq(IGC, Value, DstReg, InstrsForWrite);
    addGeneratedInstrsToBB(IGC, InstrsForWrite, *this);
  }
  void writeValueToCSR(InstructionGenerationContext &IGC, APInt Value,
                       unsigned DstReg) const override {
    if (DstReg != AArch64SysReg::FPCR && DstReg != AArch64SysReg::FPSR)
      snippy::fatal("Unsupported AArch64 system register initialization");
    auto &State = IGC.ProgCtx.getLLVMState();
    const auto &RI = State.getRegInfo();
    auto RP = IGC.pushRegPool();
    auto Scratch = getNonZeroReg("scratch for FP control register", RI,
                                 RI.getRegClass(AArch64::GPR64RegClassID), *RP,
                                 IGC.MBB, AccessMaskBit::SupportRW);
    writeValueToReg(IGC, Value.zextOrTrunc(64), Scratch);
    getSupportInstBuilder(*this, IGC.MBB, IGC.Ins, State.getCtx(),
                          State.getInstrInfo().get(AArch64::MSR))
        .addImm(DstReg)
        .addReg(Scratch);
  }

  void copyRegToReg(InstructionGenerationContext &IGC, MCRegister Rs,
                    MCRegister Rd) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void swapRegs(InstructionGenerationContext &IGC, MCRegister First,
                MCRegister Second) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineInstr *loadSymbolAddress(InstructionGenerationContext &IGC,
                                  unsigned DestReg,
                                  const GlobalValue *Target) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MCInst generateLoadRegFromAddrInReg(InstructionGenerationContext &IGC,
                                      MCRegister AddrReg,
                                      MCRegister Reg) const {
    assert(AArch64::GPR64allRegClass.contains(AddrReg) &&
           "Expected address register be GPR64");
    if (AArch64::GPR32RegClass.contains(Reg)) {
      return MCInstBuilder(AArch64::LDRWui)
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }
    if (AArch64::GPR64allRegClass.contains(Reg)) {
      return MCInstBuilder(AArch64::LDRXui)
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }
    if (AArch64::FPR8RegClass.contains(Reg)) {
      return MCInstBuilder(AArch64::LDRBui)
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }
    if (AArch64::FPR16RegClass.contains(Reg)) {
      return MCInstBuilder(AArch64::LDRHui)
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }
    if (AArch64::FPR32RegClass.contains(Reg)) {
      return MCInstBuilder(AArch64::LDRSui)
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }
    if (AArch64::FPR64RegClass.contains(Reg)) {
      return MCInstBuilder(AArch64::LDRDui)
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }
    if (AArch64::FPR128RegClass.contains(Reg)) {
      return MCInstBuilder(AArch64::LDRQui)
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    }

    snippy::fatal(
        formatv("Cannot generate load from memory for register {0}", Reg));
    return {};
  }

  void generateLoadRegFromAddr(InstructionGenerationContext &IGC, uint64_t Addr,
                               MCRegister Reg,
                               SmallVectorImpl<MCInst> &Insts) const {
    auto &MBB = IGC.MBB;
    auto &RP = IGC.getRegPool();
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &RI = State.getRegInfo();
    auto &RegClass = RI.getRegClass(AArch64::GPR64RegClassID);
    auto XScratchReg = getNonZeroReg("scratch register for addr", RI, RegClass,
                                     RP, MBB, AccessMaskBit::SupportRW);
    // Form address in scratch register.
    generateWriteValueSeq(IGC, APInt(getRegBitWidth(XScratchReg, IGC), Addr),
                          XScratchReg, Insts);
    Insts.push_back(generateLoadRegFromAddrInReg(IGC, XScratchReg, Reg));
  }

  void loadRegFromAddr(
      InstructionGenerationContext &IGC, uint64_t Addr, MCRegister Reg,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const override {
    SmallVector<MCInst> InstrsForWrite;
    generateLoadRegFromAddr(IGC, Addr, Reg, InstrsForWrite);
    addGeneratedInstrsToBB(IGC, InstrsForWrite, *this);
  }

  void loadRegFromAddrInReg(
      InstructionGenerationContext &IGC, MCRegister AddrReg, MCRegister Reg,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const override {
    const auto LoadInstr = generateLoadRegFromAddrInReg(IGC, AddrReg, Reg);
    addGeneratedInstrsToBB(IGC, {LoadInstr}, *this);
  }

  MCRegister
  getTmpRegisterForCheckSumSelfcheck(InstructionGenerationContext &IGC,
                                     const RegPoolWrapper &RP) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool canHoldCheckSum(MCRegister Reg) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void generateRegMove(MachineBasicBlock &MBB, MachineBasicBlock::iterator Ins,
                       LLVMContext &Context, const MCInstrInfo &InstrInfo,
                       MCRegister SrcReg, MCRegister DstReg) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void
  generateCheckSumForSelfcheck(InstructionGenerationContext &IGC,
                               MCRegister AccReg, bool OverwriteAcc,
                               ArrayRef<MCRegister> SrcRegs) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void generateCheckForCheckSumSelfcheck(InstructionGenerationContext &IGC,
                                         MCRegister AccReg,
                                         MCRegister RefReg) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void storeRegToAddr(InstructionGenerationContext &IGC, uint64_t Addr,
                      MCRegister Reg, unsigned BytesToWrite) const override {
    auto &MBB = IGC.MBB;
    auto RP = IGC.pushRegPool();
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &RI = State.getRegInfo();
    auto &RegClass = RI.getRegClass(AArch64::GPR64RegClassID);
    RP->addReserved(getFirstPhysReg(Reg, RI), MBB);
    auto ScratchReg = getNonZeroReg("scratch register for addr", RI, RegClass,
                                    *RP, MBB, AccessMaskBit::SupportRW);
    auto XRegBitSize = getRegBitWidth(ScratchReg, IGC);

    writeValueToReg(IGC, APInt(XRegBitSize, Addr), ScratchReg);
    storeRegToAddrInReg(IGC, ScratchReg, Reg, BytesToWrite);
  }

  void storeValueToAddr(InstructionGenerationContext &IGC, uint64_t Addr,
                        APInt Value) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void preselectAccessSizeOperand(InstructionGenerationContext &IGC,
                                  const MCInstrDesc &InstrDesc,
                                  SmallVectorImpl<planning::PreselectedOpInfo>
                                      &Preselected) const override {
    // AArch64 memory instructions have no access-size operand to preselect.
  }

  AddressGenInfo selectAddrGenInfoForInstr(
      const SnippyProgramContext &ProgCtx, unsigned Opcode,
      const MachineBasicBlock &MBB,
      ArrayRef<planning::PreselectedOpInfo> Preselected = {}) const override {
    auto MemInfo = getAArch64MemInfo(Opcode);
    assert(MemInfo);
    return AddressGenInfo::singleAccess(MemInfo->AccessSize, MemInfo->Alignment,
                                        /*AllowMisalign=*/false,
                                        /*Burst=*/false);
  }

  void
  getSelectionOperandsOrder(InstructionGenerationContext &IGC,
                            const MCInstrDesc &InstrDesc,
                            SmallVectorImpl<unsigned> &Indices) const override {
    Indices.resize(InstrDesc.getNumOperands());
    std::iota(Indices.begin(), Indices.end(), 0u);
  }

  void excludeFromMemRegsForInstr(
      const MCInstrDesc &InstrDesc, const MCRegisterInfo &RI,
      SmallVectorImpl<Register> &Regs,
      std::optional<MemAddr> Addr = std::nullopt,
      const CommonPolicyConfig *Cfg = nullptr) const override {
    // No special register exclusions for AArch64 memory instructions.
  }

  void excludeRegsForOperand(
      InstructionGenerationContext &IGC, const MCRegisterClass &RC,
      const MCInstrDesc &InstrDesc, unsigned OpIndex,
      ArrayRef<planning::PreselectedOpInfo> PregeneratedOperands,
      SmallVectorImpl<Register> &Result) const override {
    if (!IGC.hasCfg<DefaultPolicyConfig>() ||
        !IGC.getCfg<DefaultPolicyConfig>().isApplyValuegramEachInstr())
      return;
    // Zero registers cannot hold sampled operand values.
    Result.push_back(AArch64::XZR);
    Result.push_back(AArch64::WZR);
  }

  void includeRegs(unsigned Opcode, const MCRegisterClass &RC,
                   SmallVectorImpl<Register> &Result) const override {}

  const TargetRegisterClass &getAddrRegClass() const override {
    return AArch64::GPR64spRegClass;
  }

  unsigned getAddrRegLen(const TargetMachine &TM) const override { return 64u; }

  bool canUseInBurstMode(const MCInstrDesc &InstrDesc) const override {
    return false;
  }

  bool canInitializeOperand(const MCInstrDesc &InstrDesc, unsigned OpIndex,
                            const LLVMState &State) const override {
    assert(InstrDesc.getNumOperands() > OpIndex &&
           "This must be the index of the operand");
    auto Operand = InstrDesc.operands()[OpIndex];
    if (Operand.OperandType != MCOI::OperandType::OPERAND_REGISTER)
      return false;
    auto MemInfo = getAArch64MemInfo(InstrDesc.getOpcode());
    if (MemInfo && OpIndex == MemInfo->BaseOpIdx)
      return false;
    return true;
  }

  StridedImmediate getImmOffsetRangeForMemAccessInst(
      const MCInstrDesc &InstrDesc) const override {
    auto MemInfo = getAArch64MemInfo(InstrDesc.getOpcode());
    if (!MemInfo)
      return StridedImmediate(0);
    TypeSize Scale = TypeSize::getFixed(0);
    TypeSize Width = TypeSize::getFixed(0);
    int64_t MinOff, MaxOff;
    if (!AArch64InstrInfo::getMemOpInfo(InstrDesc.getOpcode(), Scale, Width,
                                        MinOff, MaxOff))
      return StridedImmediate(0);
    int64_t ScaleVal = Scale.getKnownMinValue();
    return StridedImmediate(MinOff / ScaleVal, MaxOff / ScaleVal, 1);
  }

  unsigned getImmOffsetAlignmentForMemAccessInst(
      const MCInstrDesc &InstrDesc) const override {
    return 1;
  }

  unsigned getInternalOpcode(unsigned Opc) const override { return Opc; }

  unsigned getOriginalOpcode(unsigned Opc) const override { return Opc; }

  bool isCall(unsigned Opcode) const override { return snippy::isCall(Opcode); }
  bool isSPRelative(unsigned Opcode) const override {
    return snippy::isSPRelative(Opcode);
  }

  void allocateMemoryInitializationRegs(
      InstructionGenerationContext &IGC,
      bool FollowCallingConvention) const override {
    SNIPPY_UNIMPLEMENTED();
  }
  std::vector<OpcodeHistogramEntry>
  getPolicyOverrides(const SnippyProgramContext &ProgCtx,
                     const MachineBasicBlock &MBB) const override {
    return {};
  }

  std::vector<MCRegister>
  getCalleeSavedRegs(const MCSubtargetInfo &SubTgt) const override {
    // TODO: reuse definitions from MCRegisterInfo
    return {AArch64::X19, AArch64::X20, AArch64::X21, AArch64::X22,
            AArch64::X23, AArch64::X24, AArch64::X25, AArch64::X26,
            AArch64::X27, AArch64::X28, AArch64::FP,  AArch64::LR,
            AArch64::D8,  AArch64::D9,  AArch64::D10, AArch64::D11,
            AArch64::D12, AArch64::D13, AArch64::D14, AArch64::D15};
  }

  std::vector<MCRegister> getGlobalStateRegs() const override {
    SNIPPY_UNIMPLEMENTED();
  }

  void
  appendTraceSNTFConverter(Observer *Obs, const LLVMState &State,
                           Interpreter &I, const PassConfig &PassCfg,
                           const SnippyProgramContext &ProgCtx) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool canProduceNaN(const MCInstrDesc &InstrDesc) const override {
    const auto *Info = getFPNaNInstructionInfo(InstrDesc.getOpcode());
    return Info ? Info->CanGenerateNaN : InstrDesc.mayRaiseFPException();
  }

  std::unique_ptr<FPNaNPropagationHandler>
  createFPNaNPropagationHandler() const override {
    return createAArch64FPNaNPropagationHandler(*this);
  }

  std::optional<std::pair<MCRegister, const MCRegisterClass *>>
  tryGetNaNRegisterAndClass(InstructionGenerationContext &InstrGenCtx,
                            MCRegister Reg) const override {
    auto &RI = InstrGenCtx.ProgCtx.getLLVMState().getRegInfo();
    for (unsigned ID : {AArch64::FPR16RegClassID, AArch64::FPR32RegClassID,
                        AArch64::FPR64RegClassID}) {
      const auto &RC = RI.getRegClass(ID);
      if (RC.contains(Reg))
        return std::make_pair(Reg, &RC);
    }
    return std::nullopt;
  }

  bool isFloatingPoint(MCRegister Reg) const override {
    return AArch64::FPR16RegClass.contains(Reg) ||
           AArch64::FPR32RegClass.contains(Reg) ||
           AArch64::FPR64RegClass.contains(Reg);
  }

  bool isFloatingPoint(const MCInstrDesc &InstrDesc) const override {
    return snippy::isFloatingPointInstruction(InstrDesc.getOpcode());
  }

  std::unique_ptr<AsmPrinter>
  createAsmPrinter(TargetMachine &TM,
                   std::unique_ptr<MCStreamer> Streamer) const override {
    return std::unique_ptr<AsmPrinter>(
        TM.getTarget().createAsmPrinter(TM, std::move(Streamer)));
  }

  CLMBBAddrSelectParams
  getCLMBBAddrSelectParams(const TargetSubtargetInfo &STI) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineBasicBlock::iterator
  insertJumpThroughRelocation(InstructionGenerationContext &IGC,
                              uint64_t Addr) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  MachineBasicBlock::iterator generateJump(MachineBasicBlock &MBB,
                                           MachineBasicBlock::iterator Ins,
                                           MachineBasicBlock &TBB,
                                           LLVMState &State) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool fitsCondBranch(uint64_t Distance) const override {
    SNIPPY_UNIMPLEMENTED();
  }

  bool fitsUncondBranch(uint64_t Distance) const override {
    SNIPPY_UNIMPLEMENTED();
  }


  void addAsmPrinterFlags(MachineInstr &MI) const override {}

  Error checkOperandsReinitializationForbidden(unsigned Opcode) const override {
    return Error::success();
  }

  size_t getNumImmOperands(const MCInstrDesc &InstrDesc) const override {
    return count_if(InstrDesc.operands(),
                    [](const auto &Op) { return Op.RegClass < 0; });
  }

  bool shouldPreselectOperandInBurstMode(const MCInstrDesc &InstrDesc,
                                         unsigned OpIdx) const override {
    return false;
  }
}; // class SnippyAArch64Target

bool SnippyAArch64Target::matchesArch(Triple::ArchType Arch) const {
  return Arch == Triple::aarch64;
}

} // namespace

static SnippyTarget *getTheAArch64SnippyTarget() {
  static SnippyAArch64Target Target;
  return &Target;
}

void InitializeAArch64SnippyTarget() {
  SnippyTarget::registerTarget(getTheAArch64SnippyTarget());
}

} // namespace snippy
} // namespace llvm
