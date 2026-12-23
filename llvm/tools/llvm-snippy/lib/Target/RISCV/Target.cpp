//===-- Target.cpp ----------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "snippy/Generator/GenerationUtils.h"
#include "snippy/Generator/GeneratorContext.h"
#include "snippy/Generator/GlobalsPool.h"
#include "snippy/Generator/Policy.h"
#include "snippy/Generator/RegsReservedForLoop.h"
#include "snippy/Generator/SMCManager.h"
#include "snippy/Generator/SimulatorContext.h"
#include "snippy/Generator/SnippyLoopInfo.h"
#include "snippy/Generator/SnippyOperandGenerator.h"
#include "snippy/GeneratorUtils/LLVMState.h"
#include "snippy/GeneratorUtils/RegisterPool.h"

#include "snippy/Config/Config.h"
#include "snippy/Config/ImmediateHistogram.h"
#include "snippy/Config/OpcodeHistogram.h"
#include "snippy/Config/RegisterHistogram.h"
#include "snippy/CreatePasses.h"
#include "snippy/Support/DynLibLoader.h"
#include "snippy/Support/Options.h"
#include "snippy/Support/RandUtil.h"
#include "snippy/Support/Utils.h"
#include "snippy/Target/Target.h"

#include "snippy/Simulator/RISCVRegTypes.h"
#include "snippy/Simulator/RISCVTraceObserver.h"
#include "snippy/Simulator/Targets/RISCV.h"

#include "TargetConfig.h"
#include "TargetGenContext.h"

#include "MCTargetDesc/RISCVBaseInfo.h"
#include "MCTargetDesc/RISCVInstPrinter.h"
#include "MCTargetDesc/RISCVMCTargetDesc.h"
#include "MCTargetDesc/RISCVMatInt.h"
#include "RISCV.h"
#include "RISCVAsmPrinter.h"
#include "RISCVInstrInfo.h"
#include "RISCVRegisterInfo.h"
#include "RISCVSubtarget.h"
#include "RISCVUtils.h"
#include "TargetGenContext.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Sequence.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/SmallVectorExtras.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/Register.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/MC/MCInstrDesc.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/DynamicLibrary.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <numeric>

#define DEBUG_TYPE "snippy-riscv"

#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/TargetRegistry.h"

// include isOpcodeAvailable.
#define GET_AVAILABLE_OPCODE_CHECKER
#include "RISCVGenInstrInfo.inc"
#undef GET_AVAILABLE_OPCODE_CHECKER

#define SNIPPY_RISCV_EXCLUDED_OPCODES_DEF
#include "RISCVGenerated.inc"
#undef SNIPPY_RISCV_EXCLUDED_OPCODES_DEF

namespace llvm {
#define GET_REGISTER_MATCHER
#include "RISCVGenAsmMatcher.inc"
namespace snippy {

enum class DisableMisalignedAccessMode { None, All, AtomicsOnly };

enum class RVVModeChangeMode {
  MC_ANY,
  MC_VSETIVLI,
  MC_VSETVLI,
  MC_VSETVL,
};

enum class RVVInitMode {
  Splats,
  Loads,
  Mixed,
  Slides,
};

enum class LoopControlLogicCompressionMode { On, Random, Off };

llvm::cl::OptionCategory
    SnippyRISCVOptions("llvm-snippy RISCV-specific options");

struct RVVInitModeEnumOption
    : public snippy::EnumOptionMixin<RVVInitModeEnumOption> {
  static void doMapping(EnumMapper &Mapper) {
    Mapper.enumCase(
        RVVInitMode::Splats, "splats",
        "Write value to xreg and move it to vreg using VMV.V.X instruction");
    Mapper.enumCase(
        RVVInitMode::Loads, "loads",
        "Load value from read-only section using VL1RE8.V instruction");
    Mapper.enumCase(RVVInitMode::Slides, "slides",
                    "Write value to xreg and slide it into vreg using "
                    "VSLIDE1DOWN.VX instruction. Repeat until vreg is filled");
    Mapper.enumCase(RVVInitMode::Mixed, "mixed",
                    "Use load for v0 and slides for v1-v31 initialization");
  }
};

static snippy::opt<RVVInitMode>
    RVVInitModeOpt("rvv-init-mode",
                   cl::desc("Controls how to initialize vector registers"),
                   RVVInitModeEnumOption::getClValues(),
                   cl::init(RVVInitMode::Mixed), cl::cat(SnippyRISCVOptions));

static snippy::opt<std::string> DumpRVVConfigurationInfo(
    "riscv-dump-rvv-config",
    cl::desc("Print verbose information about selected RVV configurations"),
    cl::init(""), cl::ValueOptional, cl::cat(SnippyRISCVOptions));

struct DisableMisalignedAccessEnumOption
    : public snippy::EnumOptionMixin<DisableMisalignedAccessEnumOption> {
  static void doMapping(EnumMapper &Mapper) {
    Mapper.enumCase(DisableMisalignedAccessMode::None, "false",
                    "enable misalign access");
    Mapper.enumCase(DisableMisalignedAccessMode::All, "",
                    "disable misaligned access for all loads/stores");
    Mapper.enumCase(DisableMisalignedAccessMode::All, "true",
                    "disable misaligned access for all loads/stores");
    Mapper.enumCase(DisableMisalignedAccessMode::All, "all",
                    "disable misaligned access for all loads/stores");
    Mapper.enumCase(DisableMisalignedAccessMode::AtomicsOnly, "atomics-only",
                    "disable misaligned access for atomic loads/stores only");
  }
};

static snippy::opt<DisableMisalignedAccessMode>
    RISCVDisableMisaligned("riscv-disable-misaligned-access",
                           DisableMisalignedAccessEnumOption::getClValues(),
                           cl::desc("disable misaligned load/store generation"),
                           cl::cat(SnippyRISCVOptions), cl::ValueOptional,
                           cl::init(DisableMisalignedAccessMode::All));

struct LoopControlLogicCompressionEnumOption
    : public snippy::EnumOptionMixin<LoopControlLogicCompressionEnumOption> {
  static void doMapping(EnumMapper &Mapper) {
    Mapper.enumCase(LoopControlLogicCompressionMode::On, "on",
                    "use compressed instruction as much as it possible");
    Mapper.enumCase(LoopControlLogicCompressionMode::Random, "random",
                    "compressed instructions may be used for loop counters");
    Mapper.enumCase(
        LoopControlLogicCompressionMode::Off, "off",
        "avoid using compressed instruction as much as it possible ");
  }
};

static snippy::opt<LoopControlLogicCompressionMode> LoopControlLogicCompression(
    "riscv-loop-control-logic-compression",
    LoopControlLogicCompressionEnumOption::getClValues(),
    cl::desc(
        "choose a policy for using compressed instruction for loop counters"),
    cl::cat(SnippyRISCVOptions), cl::ValueOptional,
    cl::init(LoopControlLogicCompressionMode::On));

// FIXME: Make Init*RegsFromMemory options target independent
static snippy::opt<bool> InitFRegsFromMemory(
    "riscv-init-fregs-from-memory",
    cl::desc("use preinitialized memory for initializing floating registers"),
    cl::cat(SnippyRISCVOptions));

static snippy::opt<bool>
    SelfcheckRVV("enable-selfcheck-rvv",
                 cl::desc("turning on selfcheck for rvv instructions"),
                 cl::Hidden, cl::init(false));

struct RVVModeChangeEnumOption
    : public snippy::EnumOptionMixin<RVVModeChangeEnumOption> {
  static void doMapping(EnumMapper &Mapper) {
    Mapper.enumCase(RVVModeChangeMode::MC_ANY, "any", "anything goes");
    Mapper.enumCase(RVVModeChangeMode::MC_VSETIVLI, "vsetivli",
                    "prefer vsetivli");
    Mapper.enumCase(RVVModeChangeMode::MC_VSETVLI, "vsetvli", "prefer vsetvli");
    Mapper.enumCase(RVVModeChangeMode::MC_VSETVL, "vsetvl", "prefer vsetvl");
  }
};

static snippy::opt<RVVModeChangeMode> RVVModeChangePreferenceOpt(
    "riscv-preference-for-rvv-mode-change",
    cl::desc("Preferences for RVV mode changing instructions (debug only)"),
    RVVModeChangeEnumOption::getClValues(), cl::Hidden,
    cl::init(RVVModeChangeMode::MC_ANY), cl::cat(SnippyRISCVOptions));

static snippy::opt<RegexOption> RVVDisallowIntersectingMemAccesses(
    "riscv-disallow-intersecting-mem-accesses",
    cl::desc(
        "Regex matching RVV opcodes that shall not access intersecting memory "
        "regions. Only applicable to strided or indexed operations."),
    cl::cat(SnippyRISCVOptions));

} // namespace snippy

LLVM_SNIPPY_OPTION_DEFINE_ENUM_OPTION_YAML(snippy::RVVInitMode,
                                           snippy::RVVInitModeEnumOption)

LLVM_SNIPPY_OPTION_DEFINE_ENUM_OPTION_YAML(
    snippy::DisableMisalignedAccessMode,
    snippy::DisableMisalignedAccessEnumOption)

LLVM_SNIPPY_OPTION_DEFINE_ENUM_OPTION_YAML(
    snippy::LoopControlLogicCompressionMode,
    snippy::LoopControlLogicCompressionEnumOption)

LLVM_SNIPPY_OPTION_DEFINE_ENUM_OPTION_YAML(snippy::RVVModeChangeMode,
                                           snippy::RVVModeChangeEnumOption)

namespace snippy {

static snippy::opt<size_t> ReservationSetSize(
    "riscv-reservation-set-size",
    cl::desc("Set the maximum reservation set size in bytes. It is expected "
             "that each reservation set is aligned on the provided size."),
    cl::init(64), cl::cat(SnippyRISCVOptions));

namespace {
bool isCompressedBranch(unsigned Opcode) {
  return Opcode == RISCV::C_BEQZ || Opcode == RISCV::C_BNEZ;
}

bool isEqBranch(unsigned Opcode) {
  return Opcode == RISCV::BEQ || Opcode == RISCV::C_BEQZ;
}

unsigned hasNonZeroRegAvailable(const MCRegisterInfo &RI,
                                const RegPoolWrapper &RP,
                                AccessMaskBit Mask = AccessMaskBit::RW) {
  return RP.getNumAvailable(RI.getRegClass(RISCV::GPRNoX0RegClassID), Mask);
}

unsigned getNonZeroReg(const Twine &Desc, const MCRegisterInfo &RI,
                       const RegPoolWrapper &RP, const MachineBasicBlock &MBB,
                       AccessMaskBit Mask = AccessMaskBit::RW) {
  return RP.getAvailableRegister(
      Desc, RI, RI.getRegClass(RISCV::GPRNoX0RegClassID), MBB, Mask);
}

unsigned getTmpRegForFuncAddr(MDNode *MetadataMark, const Twine &Desc,
                              const MCRegisterInfo &RI,
                              const RegPoolWrapper &RP,
                              const MachineBasicBlock &MBB) {
  // If call is external, then we cannot use register X2 as the function
  // address, since we must maintain a pointer to the top of the stack in it.
  if (checkMetadata(MetadataMark, SnippyMetadata::ExternalCall))
    return RP.getAvailableRegister(
        Desc, RI, RI.getRegClass(RISCV::GPRNoX0X2RegClassID), MBB);
  return getNonZeroReg(Desc, RI, RP, MBB);
}

template <bool StrictBarrier = true>
static void reportSchedulingBarrier(const MachineInstr &MI, raw_ostream &OS) {
  if constexpr (StrictBarrier)
    OS << "Unsupported scheduling instruction : ";
  else
    OS << "Currently unsupported scheduling instruction : ";
  MI.print(OS);
}

static bool isSupportedLoadStore(unsigned Opcode) {
  return isLoadStore(Opcode) || isCLoadStore(Opcode) || isFPLoadStore(Opcode) ||
         isCFPLoadStore(Opcode) || isRVVUnitStrideLoadStore(Opcode) ||
         isRVVStridedLoadStore(Opcode) || isRVVUnitStrideFFLoad(Opcode) ||
         isRVVIndexedLoadStore(Opcode) || isRVVUnitStrideSegLoadStore(Opcode) ||
         isRVVStridedSegLoadStore(Opcode) || isRVVIndexedSegLoadStore(Opcode) ||
         isRVVWholeRegLoadStore(Opcode) ||
         isRVVUnitStrideMaskLoadStore(Opcode) || isZicbo(Opcode) ||
         isZcmpSPRelative(Opcode);
}

static MCRegister regIndexToMCReg(unsigned RegIdx, RegStorageType Storage,
                                  bool hasDExt) {
  switch (Storage) {
  case RegStorageType::XReg:
    return RISCV::X0 + RegIdx;
  case RegStorageType::FReg:
    return hasDExt ? (RISCV::F0_D + RegIdx) : (RISCV::F0_F + RegIdx);
  case RegStorageType::VReg:
    return RISCV::V0 + RegIdx;
  }
  llvm_unreachable("Unknown storage type");
}

static inline unsigned
getIncOpcodeForLoopCounter(const InstructionGenerationContext &IGC) {
  if (!IGC.getSubtarget<RISCVSubtarget>().hasStdExtC())
    return RISCV::ADDI;

  if (LoopControlLogicCompression.getValue() ==
      LoopControlLogicCompressionMode::Random) {
    auto OpcodeChoice = RandEngine::genBool();
    return OpcodeChoice ? RISCV::C_ADDI : RISCV::ADDI;
  }
  return LoopControlLogicCompression.getValue() ==
                 LoopControlLogicCompressionMode::On
             ? RISCV::C_ADDI
             : RISCV::ADDI;
}

static RegStorageType regToStorage(Register Reg) {
  using namespace llvm::RISCV;
  auto ContainedIn =
      [Reg](std::initializer_list<const TargetRegisterClass *> Classes) {
        return any_of(Classes,
                      [Reg](const auto *RC) { return RC->contains(Reg); });
      };

  if (ContainedIn({&GPRRegClass, &GPRF16RegClass, &GPRF32RegClass}))
    return RegStorageType::XReg;
  if (ContainedIn(
          {&FPR16RegClass, &FPR32RegClass, &FPR64RegClass, &FPR128RegClass}))
    return RegStorageType::FReg;
  if (ContainedIn({&VRRegClass, &VRM2RegClass, &VRM4RegClass, &VRM8RegClass,
                   &VRN2M1RegClass, &VRN2M2RegClass, &VRN2M4RegClass,
                   &VRN3M1RegClass, &VRN3M2RegClass, &VRN4M1RegClass,
                   &VRN4M2RegClass, &VRN5M1RegClass, &VRN6M1RegClass,
                   &VRN7M1RegClass, &VRN8M1RegClass}))
    return RegStorageType::VReg;

  llvm_unreachable("Unknown register");
}

void takeVSETPrefIntoAccount(VSETWeightOverrides &Overrides) {
  auto Preference = RVVModeChangePreferenceOpt.getValue();
  if (Preference == RVVModeChangeMode::MC_ANY)
    return;

  const auto &Result = Overrides.getEntries();
  auto WeightSum =
      std::accumulate(Result.begin(), Result.end(), 0.0,
                      [](auto Acc, auto Entry) { return Acc + Entry.Weight; });

  switch (Preference) {
  case RVVModeChangeMode::MC_VSETVL:
    Overrides.setVSETVLWeight(WeightSum);
    Overrides.setVSETVLIWeight(0.0);
    Overrides.setVSETIVLIWeight(0.0);
    return;
  case RVVModeChangeMode::MC_VSETVLI:
    Overrides.setVSETVLIWeight(WeightSum);
    Overrides.setVSETVLWeight(0.0);
    Overrides.setVSETIVLIWeight(0.0);
    return;
  case RVVModeChangeMode::MC_VSETIVLI:
    Overrides.setVSETIVLIWeight(WeightSum);
    Overrides.setVSETVLWeight(0.0);
    Overrides.setVSETVLIWeight(0.0);
    return;
  default:
    snippy::fatal("Unknown vset* preference for rvv mode change");
  }
}

RISCVMatInt::InstSeq getIntMatInstrSeq(APInt Value,
                                       InstructionGenerationContext &IGC) {
  [[maybe_unused]] const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
  assert((ST.getXLen() == 64 && Value.getBitWidth() == 64) ||
         (ST.getXLen() == 32 && isInt<32>(Value.getSExtValue())));

  auto &ProgCtx = IGC.ProgCtx;
  return RISCVMatInt::generateInstSeq(
      Value.getSExtValue(), ProgCtx.getLLVMState().getSubtargetInfo());
}

// Uses XNOR to reset V0
void generateRVVMaskReset(InstructionGenerationContext &IGC,
                          const MCInstrInfo &InstrInfo,
                          const SnippyTarget &Tgt) {
  assert(!IGC.getRegPool().isReserved(RISCV::V0));
  auto &MBB = IGC.MBB;
  auto &Ins = IGC.Ins;
  getSupportInstBuilder(Tgt, MBB, Ins,
                        MBB.getParent()->getFunction().getContext(),
                        InstrInfo.get(RISCV::VMXNOR_MM))
      .addReg(RISCV::V0, RegState::Define)
      .addReg(RISCV::V0, RegState::Undef)
      .addReg(RISCV::V0, RegState::Undef);
}

// Usually we first choose opcode for the mode change instruction and then
// choose RVV mode according to the opcode.
static unsigned
selectDesiredModeChangeInstruction(RVVModeChangeMode Preference,
                                   const RISCVGeneratorContext &TargetContext,
                                   std::optional<unsigned> VL = std::nullopt) {
  switch (Preference) {
  case RVVModeChangeMode::MC_ANY: {
    const auto &ModeChangeInfo =
        TargetContext.getVUConfigInfo().getModeChangeInfo();
    std::array<double, 3> VSETOpcodesP =
        ModeChangeInfo.getRelativeWeights(VL ? *VL : 0);

    // NOTE: this, probably, should be an assert. However, we don't have
    // proper checks at the configuration phase
    if (std::all_of(VSETOpcodesP.begin(), VSETOpcodesP.end(),
                    [](const auto &P) { return P <= 0.0; })) {
      if (VL)
        snippy::fatal(
            formatv("The specified restrictions on VSET* instructions "
                    "do not allow to produce VL of {0}. Please, adjust "
                    "the histogram or change the set of "
                    "reachable RVV configurations",
                    *VL));
      snippy::fatal("Current weights of VSET* instructions do not "
                    "allow to produce any RVV configuration. Please, adjust "
                    "the histogram or RVV configuration unit.");
    }

    std::array VsetOpcodes = {RISCV::VSETVL, RISCV::VSETVLI, RISCV::VSETIVLI};
    std::discrete_distribution<unsigned> Dist(VSETOpcodesP.begin(),
                                              VSETOpcodesP.end());
    return RandEngine::selectFromContainerWeighted(VsetOpcodes, Dist);
  }
  case RVVModeChangeMode::MC_VSETIVLI:
    return RISCV::VSETIVLI;
  case RVVModeChangeMode::MC_VSETVLI:
    return RISCV::VSETVLI;
  case RVVModeChangeMode::MC_VSETVL:
    return RISCV::VSETVL;
  }
  llvm_unreachable("unexpected RVV mode change preference");
}

// This function creates RVVMode with nomask and default config: LMUL = 1,
// SEW = GPRegSize, VL = VLEN/SEW
static RVVModeInfo
getSEWXlenVLMaxSupportRVVMode(InstructionGenerationContext &IGC,
                              const MachineBasicBlock &MBB) {
  auto &RGC = IGC.ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
  // Values get in and out of the vector unit in this mode through an X
  // register, so an element must not be wider than one.
  auto SEW = std::min<unsigned>(ST.getELen(), ST.getXLen());
  const auto VL = RGC.getVLEN() / SEW;

  RVVConfiguration Config = {{static_cast<VSEW>(SEW), VLMUL::LMUL_1, VL},
                             VMAMode::MU,
                             VTAMode::TU,
                             VXRMMode::RNU};
  unsigned DesiredOpcode = RVVModeChangePreferenceOpt.isSpecified()
                               ? selectDesiredModeChangeInstruction(
                                     RVVModeChangePreferenceOpt, RGC, VL)
                               : RISCV::VSETIVLI;
  return RVVModeInfo{DesiredOpcode, /*VM=*/std::nullopt, Config, &MBB};
}

// TODO: We should expect that one instruction can have multiple operands of the
// same type.
template <typename Predicate>
static unsigned getOperandIdx(const MCInstrDesc &InstrDesc, Predicate Pred) {
  auto Ops = InstrDesc.operands();
  auto MemMCOpInfo = llvm::find_if(Ops, Pred);
  assert(MemMCOpInfo != Ops.end());
  return std::distance(Ops.begin(), MemMCOpInfo);
}

static unsigned getMemOperandIdx(const MCInstrDesc &InstrDesc) {
  [[maybe_unused]] auto Opcode = InstrDesc.getOpcode();
  assert(isSupportedLoadStore(Opcode) || isAtomicAMO(Opcode) ||
         isLrInstr(Opcode) || isScInstr(Opcode));
  return getOperandIdx(InstrDesc, [](const MCOperandInfo &Op) {
    return Op.OperandType == MCOI::OperandType::OPERAND_MEMORY;
  });
}

static unsigned getImmOperandIdx(const MCInstrDesc &InstrDesc) {
  return getOperandIdx(InstrDesc, [](const MCOperandInfo &Op) {
    return Op.OperandType == MCOI::OperandType::OPERAND_IMMEDIATE ||
           (Op.OperandType >= MCOI::OperandType::OPERAND_FIRST_TARGET &&
            Op.RegClass == -1);
  });
}

static const planning::PreselectedOpInfo &
getMemOperand(const MCInstrDesc &InstrDesc,
              SmallVectorImpl<planning::PreselectedOpInfo> &Preselected) {
  unsigned Idx = getMemOperandIdx(InstrDesc);
  planning::PreselectedOpInfo &MemOp = Preselected[Idx];
  assert(MemOp.isReg() && "Memory operand is expected to be a register");
  return MemOp;
}

static uint64_t uintToTargetXLen(bool Is64Bit, uint64_t Value) {
  return Is64Bit ? Value : static_cast<uint32_t>(Value);
}

static MemAddresses generateStridedMemAccesses(MemAddr Base,
                                               int long long Stride, size_t N,
                                               bool Is64Bit) {
  MemAddresses Addresses(N);
  std::generate(Addresses.begin(), Addresses.end(),
                [Base, Stride, Is64Bit, i = 0]() mutable {
                  return uintToTargetXLen(Is64Bit, Base + Stride * i++);
                });
  return Addresses;
}

static std::pair<AddressParts, MemAddresses> breakDownAddrForRVVStrided(
    AddressInfo AddrInfo, const MCInstrDesc &InstrDesc,
    SmallVectorImpl<planning::PreselectedOpInfo> &Preselected,
    InstructionGenerationContext &IGC, bool Is64Bit,
    std::optional<MemAddr> MainPartAddr = std::nullopt) {
  auto Opcode = InstrDesc.getOpcode();
  assert(isRVVStridedLoadStore(Opcode) || isRVVStridedSegLoadStore(Opcode));

  const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
  auto &ProgCtx = IGC.ProgCtx;
  auto &TgtCtx = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  auto VL = TgtCtx.getVL(IGC.MBB);
  unsigned AddrRegIdx = getMemOperandIdx(InstrDesc);
  const auto &AddrReg = Preselected[AddrRegIdx];
  assert(AddrReg.isReg());
  auto AddrValue = AddrInfo.Address;
  if (VL == 0)
    // When VL is zero, we may leave any values in address base and stride
    // registers.
    return std::make_pair(AddressParts{}, MemAddresses{});
  AddressPart MainPart{AddrReg.getReg(), APInt(ST.getXLen(), AddrValue)};

  if (VL == 1)
    // When VL is one, we may leave any value in the stride register.
    return std::make_pair(AddressParts{std::move(MainPart)},
                          MemAddresses{uintToTargetXLen(Is64Bit, AddrValue)});

  // Stride operand must be the next after the addr reg.
  assert((Preselected.size() > AddrRegIdx + 1) && "Expected stride operand");
  const auto &StrideReg = Preselected[AddrRegIdx + 1];
  assert(StrideReg.isReg() && "Stride operand must be reg");
  assert(StrideReg.getReg() != AddrReg.getReg() &&
         "Stride and addr regs cannot match");
  assert(AddrInfo.MinStride >= 1);

  if (StrideReg.getReg() == RISCV::X0) {
    // We cannot write to X0. No additional randomization is possible.
    MemAddresses Addresses(
        VL, uintToTargetXLen(Is64Bit, MainPart.Value.getZExtValue()));
    return std::make_pair(AddressParts{std::move(MainPart)},
                          std::move(Addresses));
  }

  // Try to choose a stride different from zero. To do that we find the
  // maximum possible stride for the given AddrInfo and randomize it in
  // [MinStride, MaxStride]. The chosen stride must not contradict memory
  // scheme (stride % AddrInfo.MinStride == 0). When Stride is 0, AccessSize
  // equals element size.
  // The maximum size we can read is
  //    `MaxOffset = (VL - 1) * MaxStride`
  // => `MaxStride = MaxOffset / (VL - 1)`
  // We can choose any stride when VL is one.
  assert(VL > 1 && "Cases for VL = 0 and 1 must have been processed above");
  auto MaxStride = AddrInfo.MaxOffset / (VL - 1);
  // We will randomize the stride multiplier to exclude illegal strides.
  int long long MaxStrideMultiplier = MaxStride / AddrInfo.MinStride;
  long long StrideMultiplier = [&]() {
    // Avoid using Stride = 0 when intersecting memory accesses are disallowed.
    if (TgtCtx.disallowIntersectingMemoryAccesses(Opcode)) {
      assert(MaxStrideMultiplier > 0);
      auto Res = RandEngine::genInRangeExclusive<decltype(MaxStrideMultiplier)>(
          -MaxStrideMultiplier, 0);
      if (RandEngine::genBool())
        Res *= -1;
      return Res;
    }

    return RandEngine::genInRangeInclusive(-MaxStrideMultiplier,
                                           MaxStrideMultiplier);
  }();

  auto Stride =
      StrideMultiplier * static_cast<int long long>(AddrInfo.MinStride);
  if (MainPartAddr) {
    Stride = AddrValue - MainPartAddr.value();
    MainPart.Value = *MainPartAddr;
  } else if (Stride < 0) {
    // When Stride is negative, change starting position such that last read
    // will start at the original AddrValue. It means that we must start
    // reading from the last element. `(VL - 1) * |Stride|`
    // calculates the last element offset.
    AddrValue += (VL - 1) * (-Stride);
    MainPart.Value = APInt(ST.getXLen(), AddrValue);
  }
  auto Addresses = generateStridedMemAccesses(MainPart.Value.getZExtValue(),
                                              Stride, VL, Is64Bit);

  AddressPart StridePart{StrideReg.getReg(), APInt(ST.getXLen(), Stride)};
  AddressParts Parts = {std::move(MainPart), std::move(StridePart)};

  return std::make_pair(std::move(Parts), std::move(Addresses));
}

static APInt getMaxPossibleIndexValue(size_t IndexElementWidth, size_t XLen) {
  // From the specification: All Zve* extensions support all vector load and
  // store instructions (Section 31.7), except Zve64* extensions do not
  // support EEW=64 for index values when XLEN=32.
  assert(IndexElementWidth <= XLen);
  return APInt::getMaxValue(IndexElementWidth).zext(XLen);
}

static APInt getMaxPossibleIndexValue(const MCInstrDesc &InstrDesc,
                                      size_t XLen) {
  return getMaxPossibleIndexValue(getIndexElementWidth(InstrDesc.getOpcode()),
                                  XLen);
}

/// Randomly select an address used for indexed RVV ops. See the detailed
/// comment in breakDownAddrForRVVIndexed for the reasoning. IndexShiftHeadroom
/// is the number of consecutive bytes reachable from the selected base address
/// via indices in range [0, maxPossibleIndexValue].
static APInt getBaseAddressForRVVIndexed(size_t XLen, APInt FirstLegalAddr,
                                         APInt LastLegalAddr,
                                         const MCInstrDesc &InstrDesc,
                                         std::optional<MemAddr> Preselected,
                                         APInt IndexShiftHeadroom) {
  if (Preselected)
    return APInt(XLen, *Preselected);

  // This can happen if the selected scheme has a large stride specified and the
  // instruction uses a small index register. TODO: Do something better then
  // erroring out. Hard problem to solve and unclear whether it's worth solving.
  // TODO: Return Expected and include the machine instr in the error message.
  auto MaxPossibleIndexValue = getMaxPossibleIndexValue(InstrDesc, XLen);
  if (IndexShiftHeadroom.ugt(MaxPossibleIndexValue)) {
    snippy::fatal("Can't fulfill non-intersecting RVV index requirements",
                  Twine("Instruction needs to access ")
                      .concat(Twine(IndexShiftHeadroom.getZExtValue()))
                      .concat(" consecutive bytes, but maximum "
                              "represenatable index is ")
                      .concat(Twine(MaxPossibleIndexValue.getZExtValue())));
  }

  assert(FirstLegalAddr.getBitWidth() == XLen);
  assert(LastLegalAddr.getBitWidth() == XLen);

  auto IndexShiftMaxValue = RandEngine::genInRangeInclusive(
      getMaxPossibleIndexValue(InstrDesc, XLen) - IndexShiftHeadroom);

  LLVM_DEBUG(dbgs().indent(2)
             << "IndexShiftMaxValue: 0x"
             << utohexstr(IndexShiftMaxValue.getZExtValue()) << "\n");

  // Pick the legal random Base' value with the index constraints for current
  // instruction. When IndexShiftHeadroom is nonzero, we also ensure that the
  // base address is selected in such a way, that the resulting legal index
  // range can be used to access IndexShiftHeadroom consecutive bytes. Note that
  // IndexShiftMaxValue reduces the maximum offset that can be applied to the
  // start of the range (FirstLegalAddr), but LastLegalAddr is affected in a
  // different manner - it has to be reduced, not increased like it happens with
  // MinBase.

  // NOTE: All arithmetic is modulo XLen and it's expected that these operations
  // will overflow. Either both at the same time or just one.
  auto MinBase = FirstLegalAddr - IndexShiftMaxValue;
  auto MaxBase =
      MinBase + ((LastLegalAddr - IndexShiftHeadroom) - FirstLegalAddr);

  LLVM_DEBUG(dbgs().indent(2)
             << "MinBase: 0x" << utohexstr(MinBase.getZExtValue()) << "\n");
  LLVM_DEBUG(dbgs().indent(2)
             << "MaxBase: 0x" << utohexstr(MaxBase.getZExtValue()) << "\n");

  // This range can be presented in two types:
  // --|MinBase ... MaxBase|-- and |0 ... MaxBase|--|MinBase ... 2^{xlen} - 1|
  // The second case is valid and can be legal in case of overflow. In such
  // case Index' must wrap Base' around zero

  APInt BaseAddr(XLen, 0);

  if (MinBase.ule(MaxBase)) {
    BaseAddr = RandEngine::genInRangeInclusive(MinBase.getZExtValue(),
                                               MaxBase.getZExtValue());
  } else {
    // This is the logic for the case when the valid base address is either
    // in the range from 0 to MaxBase or from MinBase to 2^{xlen} - 1.
    // To ensure a uniform distribution, we first generate a random number
    // within the total length of the valid range.
    //
    // Note: In this case, MaxBase < MinBase, MinBase is included, MaxBase is
    // excluded from the range. AddrRangeLength = (MaxBase - 0) + ((2^{xlen} -
    // 1) - MinBase + 1).

    auto AddrRangeLength = APInt::getMaxValue(XLen) - MinBase + 1 + MaxBase;
    BaseAddr = RandEngine::genInRangeInclusive(AddrRangeLength);

    // If randomly generated BaseAddr suits to the first range -> nothing to do
    // Otherwise, we pick the value from the second range as
    // BaseAddr = (2^{xlen} - 1) - (BaseAddr - MaxBase),
    // which is equivalent to:
    // BaseAddr = MaxBase - BaseAddr
    if (BaseAddr.ugt(MaxBase))
      BaseAddr = MaxBase - BaseAddr;
  }
  return BaseAddr;
}

static std::pair<AddressParts, MemAddresses> breakDownAddrForRVVIndexed(
    AddressInfo AddrInfo, const MCInstrDesc &InstrDesc,
    SmallVectorImpl<planning::PreselectedOpInfo> &Preselected,
    const InstructionGenerationContext &IGC, const SnippyTarget &Tgt,
    bool Is64Bit, std::optional<MemAddr> MainPartAddr = std::nullopt) {
  auto Opcode = InstrDesc.getOpcode();

  assert(isRVVIndexedLoadStore(Opcode) || isRVVIndexedSegLoadStore(Opcode));
  // Validate AddressInfo invariants.
  assert(AddrInfo.MinStride != 0);
  assert(AddrInfo.MinOffset <= 0);
  assert(AddrInfo.MaxOffset >= 0);
  assert(AddrInfo.MinOffset % static_cast<int64_t>(AddrInfo.MinStride) == 0);
  assert(AddrInfo.MaxOffset % static_cast<int64_t>(AddrInfo.MinStride) == 0);

  auto &ProgCtx = IGC.ProgCtx;
  auto &TgtCtx = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
  auto XLen = ST.getXLen();
  unsigned VL = TgtCtx.getVL(IGC.MBB);
  if (VL == 0)
    // When VL is zero we may leave any values in address base and index
    // registers.
    return std::make_pair(AddressParts{}, MemAddresses{});
  unsigned AddrRegIdx = getMemOperandIdx(InstrDesc);
  assert((Preselected.size() > AddrRegIdx + 1) && "Expected index operand");
  const auto &AddrReg = Preselected[AddrRegIdx];
  assert(AddrReg.isReg());
  auto &IdxOp = Preselected[AddrRegIdx + 1];
  assert(IdxOp.isReg() && "Index operand must have register type");
  auto IdxReg = Tgt.getFirstPhysReg(IdxOp.getReg().id(),
                                    ProgCtx.getLLVMState().getRegInfo());
  assert(RISCV::VRRegClass.contains(IdxReg) && "Index operand must be vreg");
  // EEW of index element.
  auto EIEW = getIndexElementWidth(Opcode);

  LLVM_DEBUG(dbgs() << "breakDownAddrForRVVIndexed\n";
             dbgs().indent(2) << "Instruction: "
                              << ProgCtx.getLLVMState().getInstrInfo().getName(
                                     InstrDesc.getOpcode())
                              << "\n");

  // For indexed loads/stores, only base address + index must be legal according
  // to the memory scheme, but base address by itself doesn't have to be. So the
  // base address can be offset by some amount, as long as the final access is
  // still legal.
  //
  // Start by generating an offset for the base address.
  // The minimum value of the base address's offset is such that after adding
  // the maximum possible offset that can stored in the index register to the
  // final base address, the access is still legal according to the memory
  // scheme
  //
  // We have the following legal range (note: MinOffset <= 0):
  // --|Base + MinOffset ... Base + MaxOffset|--
  // Let Base' be some randomly chosen base address. Let Index' be a random
  // value. in the picked index register. The idea is that Base' + Index' for
  // any Index satisfies the following condition:
  // Base + MinOffset <= Base' + Index' <= Base + MaxOffset

  // Originally we need to create just (xlen + 1)-bit signed immediates, but
  // initial values might be near uint64_t::max (sign bit equals `1`). If xlen
  // is 64-bit, APInt ctor in such cases will create sign extended 65-bit (xlen
  // + 1) immediate that is not the value we need.
  auto Address =
      APInt(XLen, AddrInfo.Address, /* signed */ false).zext(XLen + 1);
  auto MinOffset =
      APInt(XLen, AddrInfo.MinOffset, /* signed */ true).sext(XLen + 1);
  auto MaxOffset =
      APInt(XLen, AddrInfo.MaxOffset, /* signed */ true).zext(XLen + 1);

  // Get the legal range
  bool OV = false;
  auto FirstLegalAddr = Address.sadd_ov(MinOffset, OV);
  assert(!OV && "Must not overflow");
  assert(FirstLegalAddr.sge(0) && "Cannot be negative");
  FirstLegalAddr = FirstLegalAddr.trunc(XLen);
  auto LastLegalAddr = Address.sadd_ov(MaxOffset, OV).trunc(XLen);
  assert(!OV && "Must not overflow");
  // FirstLegalAddr and LastLegalAddr must be reachable from AddrInfo.Address
  // with AddrInfo.MinStride
  [[maybe_unused]] uint64_t AddrStrideRemainder =
      AddrInfo.Address % AddrInfo.MinStride;
  assert(AddrStrideRemainder ==
         (FirstLegalAddr.getZExtValue() % AddrInfo.MinStride));
  assert(AddrStrideRemainder ==
         (LastLegalAddr.getZExtValue() % AddrInfo.MinStride));

  auto BaseAddr = getBaseAddressForRVVIndexed(
      ST.getXLen(), FirstLegalAddr, LastLegalAddr, InstrDesc, MainPartAddr,
      // NOTE: It's not clear how to handle cases when the index range is too
      // small to reach into VL unique elements when the scheme has a large
      // stride.
      /*IndexShiftHeadroom=*/TgtCtx.disallowIntersectingMemoryAccesses(Opcode)
          ? APInt(XLen, AddrInfo.MinStride * (VL - 1))
          : APInt::getZero(XLen));

  LLVM_DEBUG(dbgs().indent(2)
             << Twine("Generated BaseAddress 0x")
                    .concat(Twine(utohexstr(BaseAddr.getZExtValue())))
                    .concat("\n"));

  auto [IndexMinValue, IndexMaxValue] = [&]() -> std::pair<APInt, APInt> {
    if (FirstLegalAddr.uge(BaseAddr))
      // This is the simple case where BaseAddr is chosen to a value just before
      // the range [FirstLegalAddr, LastLegalAddr]:
      // |---|BaseAddr|-----|FirstLegalAddr|-------|LastLegalAddr|-------|
      //              ^-----^ = IndexMinValue
      return {FirstLegalAddr - BaseAddr, LastLegalAddr - BaseAddr};

    if (BaseAddr.ule(LastLegalAddr)) {
      // Another case where BaseAddr lies between FirstLegalAddr and
      // LastLegalAddr.
      // |---|FirstLegalAddr|-----|BaseAddr|-------|LastLegalAddr|-------|
      //                                      ^- First address reachable via
      //                                         MinStride from FirstLegalAddr
      uint64_t Rem = (BaseAddr - FirstLegalAddr).urem(AddrInfo.MinStride);
      APInt MinIndex =
          Rem ? APInt(XLen, AddrInfo.MinStride - Rem) : APInt::getZero(XLen);
      // FirstLegalAddr <= BaseAddr <= LastLegalAddr
      return {MinIndex, LastLegalAddr - BaseAddr};
    }

    APInt MaxXLenValue = APInt::getMaxValue(XLen);
    return {(MaxXLenValue - (BaseAddr - FirstLegalAddr)) + 1,
            (MaxXLenValue - (BaseAddr - LastLegalAddr)) + 1};
  }();

  LLVM_DEBUG(dbgs().indent(2)
             << Twine("IndexMinValue 0x")
                    .concat(Twine(utohexstr(IndexMinValue.getZExtValue())))
                    .concat(", IndexMaxValue 0x")
                    .concat(utohexstr(IndexMaxValue.getZExtValue()))
                    .concat("\n"));

  if (MainPartAddr) {
    assert(*MainPartAddr >= FirstLegalAddr.getZExtValue());
    assert(*MainPartAddr <= LastLegalAddr.getZExtValue());
    IndexMaxValue = APInt(XLen, LastLegalAddr.getZExtValue() - *MainPartAddr);
    IndexMinValue = APInt::getZero(XLen);
  }

  auto MaxPossibleIndexValue = getMaxPossibleIndexValue(EIEW, XLen);
  IndexMaxValue = IndexMaxValue.ugt(MaxPossibleIndexValue)
                      ? MaxPossibleIndexValue
                      : IndexMaxValue;

  assert(IndexMaxValue.uge(IndexMinValue));
  auto MaxN = (IndexMaxValue - IndexMinValue).udiv(AddrInfo.MinStride);

  std::vector<uint64_t> StridesTakenForElements = unwrapOrFatal(
      TgtCtx.disallowIntersectingMemoryAccesses(Opcode)
          ? RandEngine::genNUniqInInterval<uint64_t>(0, MaxN.getZExtValue(), VL)
          : RandEngine::genNInRangeInclusive<uint64_t>(0, MaxN.getZExtValue(),
                                                       VL));

  AddressPart MainPart{AddrReg.getReg(), BaseAddr};

  AddressParts ValueToReg = {MainPart};
  MemAddresses Addresses;
  auto VLEN = TgtCtx.getVLEN();
  unsigned NIdxsPerVReg = VLEN / EIEW;
  while (VL > 0) {
    LLVM_DEBUG(dbgs().indent(2)
               << Twine("Current VL : ").concat(Twine(VL)).concat("\n"));
    // Get the number of indices we can write into one VReg. One VReg can hold
    // no more than NIdxsPerVReg. So, we might need to write not a single
    // register but a group.
    auto NElts = std::min(VL, NIdxsPerVReg);
    auto Offsets = APInt::getZero(VLEN);
    for (size_t ElemIdx = 0; ElemIdx < NElts; ++ElemIdx) {
      auto N = StridesTakenForElements.back();
      StridesTakenForElements.pop_back();
      auto IndexValue = IndexMinValue + AddrInfo.MinStride * N;

      assert(IndexValue.ule(IndexMaxValue));
      assert(IndexValue.uge(IndexMinValue));
      assert(IndexValue.getActiveBits() <= EIEW);

      Offsets.insertBits(IndexValue.getZExtValue(), ElemIdx * EIEW, EIEW);
      LLVM_DEBUG(APInt Index(EIEW, IndexValue.getZExtValue());
                 dbgs().indent(4)
                 << "Generated IndexValue [" + Twine(ElemIdx) + "] : 0x" +
                        Twine(utohexstr(Index.getZExtValue())) + "\n");

      // Verify that generated address is legal according to memory scheme
      [[maybe_unused]] auto FinalAddress = BaseAddr + IndexValue;
      LLVM_DEBUG(dbgs().indent(4)
                 << ("Generated FinalAddress 0x" +
                     Twine(utohexstr(FinalAddress.getZExtValue()))) +
                        "\n");
      assert(FinalAddress.uge(FirstLegalAddr));
      assert(FinalAddress.ule(LastLegalAddr));
      assert(FinalAddress.urem(AddrInfo.MinStride) ==
             AddrInfo.Address % AddrInfo.MinStride);
      Addresses.push_back((BaseAddr + IndexValue).getZExtValue());
    }
    VL -= NElts;
    ValueToReg.emplace_back(IdxReg++, Offsets);
  }

  return std::make_pair(std::move(ValueToReg), std::move(Addresses));
}

static std::pair<AddressParts, MemAddresses> breakDownAddrForInstrWithImmOffset(
    AddressInfo AddrInfo, const MCInstrDesc &InstrDesc,
    SmallVectorImpl<planning::PreselectedOpInfo> &Preselected,
    InstructionGenerationContext &IGC, bool Is64Bit,
    std::optional<MemAddr> MainPart = std::nullopt) {
  [[maybe_unused]] auto Opcode = InstrDesc.getOpcode();
  assert(isLoadStore(Opcode) || isCLoadStore(Opcode) || isFPLoadStore(Opcode) ||
         isCFPLoadStore(Opcode) || isZcmpPushPop(Opcode));

  const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
  unsigned AddrRegIdx = getMemOperandIdx(InstrDesc);
  const auto &AddrReg = Preselected[AddrRegIdx];
  assert(AddrReg.isReg());
  // Offset operand must be the next after the addr reg.
  assert((Preselected.size() > AddrRegIdx + 1) && "Expected offset operand");
  const auto &AddrImm = Preselected[AddrRegIdx + 1];
  assert(AddrImm.isImm() && "Offset operand must be imm");
  unsigned AddrBits = ST.getXLen();

  int64_t Offset = AddrImm.getImm().getMin() * (!MainPart.has_value());

  llvm::APInt AddrValue =
      AddrInfo.Address - llvm::APInt(AddrBits, Offset, /*isSigned*/ true);
  // If we've chosen X0 as address register, address is completely defined by
  // the offset (imm).
  assert(AddrReg.getReg() != RISCV::X0 || AddrValue == 0);
  auto Part = AddressPart{AddrReg.getReg(), AddrValue};
  return std::make_pair<AddressParts, MemAddresses>(
      {std::move(Part)}, {uintToTargetXLen(Is64Bit, AddrInfo.Address)});
}

inline bool hasScInstr(const OpcodeHistogram &H) {
  return H.isAnyNonZero(RISCV::SC_D, RISCV::SC_D_AQ, RISCV::SC_D_AQRL,
                        RISCV::SC_D_RL, RISCV::SC_W, RISCV::SC_W_AQ,
                        RISCV::SC_W_AQRL, RISCV::SC_W_RL);
}

inline bool hasLrInstr(const OpcodeHistogram &H) {
  return H.isAnyNonZero(RISCV::LR_D, RISCV::LR_D_AQ, RISCV::LR_D_AQRL,
                        RISCV::LR_D_RL, RISCV::LR_W, RISCV::LR_W_AQ,
                        RISCV::LR_W_AQRL, RISCV::LR_W_RL);
}

inline bool checkPairedLrScInstrs(const OpcodeHistogram &H) {
  return hasScInstr(H) && hasLrInstr(H);
}

static DisableMisalignedAccessMode getMisalignedAccessMode() {
  if (!RISCVDisableMisaligned.isSpecified())
    return DisableMisalignedAccessMode::None;

  return RISCVDisableMisaligned.getValue();
}

template <typename It> static void storeWordToMem(It MemIt, uint32_t Value) {
  auto RegAsBytes = std::vector<uint8_t>{};
  convertNumberToBytesArray(Value, std::back_inserter(RegAsBytes));
  std::copy(RegAsBytes.rbegin(), RegAsBytes.rend(), MemIt);
}

static void
addGeneratedInstrsToBB(InstructionGenerationContext &IGC,
                       ArrayRef<MCInst> Insts, const SnippyTarget &Tgt,
                       SnippyMetadata MetadataMark = SnippyMetadata::Support) {
  auto &MBB = IGC.MBB;
  auto &Ins = IGC.Ins;
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &InstrInfo = State.getInstrInfo();

  for (const auto &Inst : Insts) {
    auto MIB = getInstBuilder(
        getMetadataMark(State.getCtx(), MetadataMark, SnippyMetadata::Support),
        Tgt, MBB, Ins, State.getCtx(), InstrInfo.get(Inst.getOpcode()));
    assert(Inst.begin()->isReg() && "In write instructions, the first operand "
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

static unsigned getRelativeImmOperandIdx(unsigned Opcode,
                                         const SnippyProgramContext &ProgCtx,
                                         unsigned AbsoluteOpIdx) {
  const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
  const auto &Operands = InstrInfo.get(Opcode).operands();
  assert(Operands.size() > AbsoluteOpIdx);
  assert(isImmediateOperand(Operands[AbsoluteOpIdx].OperandType));
  return count_if(
      make_range(Operands.begin(), std::next(Operands.begin(), AbsoluteOpIdx)),
      [](const auto &OpInfo) {
        return isImmediateOperand(OpInfo.OperandType);
      });
}

static std::pair<std::optional<unsigned>, std::optional<unsigned>>
getVectorSources(const MCInstrDesc &InstrDesc) {
  assert(isRVV(InstrDesc.getOpcode()));
  auto NumOperands = InstrDesc.getNumOperands();
  const auto &Operands = InstrDesc.operands();
  std::pair<std::optional<unsigned>, std::optional<unsigned>> Result = {
      std::nullopt, std::nullopt};
  auto IsStore = InstrDesc.mayStore();
  auto SourceIdx = IsStore ? 0u : 1u;
  if (InstrDesc.getNumOperands() <= SourceIdx)
    return Result;
  // For vector instrs TIED_TO constraint can has only first operand
  if (InstrDesc.getOperandConstraint(SourceIdx, MCOI::TIED_TO) >= 0 ||
      !isVectorRegClass(Operands[SourceIdx].RegClass))
    ++SourceIdx;

  auto IsVectorSource = [&](auto Idx) {
    if (Idx >= NumOperands)
      return false;
    assert(InstrDesc.getOperandConstraint(Idx, MCOI::TIED_TO) == -1);
    const auto &Operand = Operands[Idx];
    return Idx < NumOperands &&
           (Operand.OperandType == MCOI::OperandType::OPERAND_REGISTER) &&
           Operand.RegClass != RISCV::VMV0RegClassID &&
           isVectorRegClass(Operand.RegClass);
  };

  if (IsVectorSource(SourceIdx))
    Result.first = SourceIdx;
  ++SourceIdx;
  // skip rs1 base address register
  if (IsStore)
    ++SourceIdx;
  if (Result.first && IsVectorSource(SourceIdx))
    Result.second = SourceIdx;
  assert(SourceIdx + 1 >= NumOperands ||
         none_of(iota_range<unsigned>(SourceIdx + 1, NumOperands,
                                      /* Inclusive */ false),
                 [&](auto Idx) { return IsVectorSource(Idx); }) &&
             "There should have been no more vector operands left");
  return Result;
}

static void initExcludeResult(unsigned OpIndex, const MCInstrDesc &InstrDesc,
                              const InstructionGenerationContext &IGC,
                              SmallVectorImpl<Register> &Result) {
  auto &ProgCtx = IGC.ProgCtx;
  const auto &TgtCtx =
      ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  const auto &VM = TgtCtx.getActiveRVVMode(IGC.MBB).VM;
  // If VM == nullopt instructions can't use V0 as a mask, but can use V0 as
  // destination operand and temporary register.
  if (!VM)
    return;
  // Otherwise instructions can use V0 as a mask, but can't use it as
  // destination operand or temporary register.
  [[maybe_unused]] auto Operand = InstrDesc.operands()[OpIndex];
  assert(Operand.RegClass != RISCV::VMV0RegClassID);
  auto &State = ProgCtx.getLLVMState();
  constexpr auto DestIdx = 0u;
  if ((OpIndex != DestIdx) &&
      State.isReinitializableOperand(InstrDesc, OpIndex))
    return;
  Result.push_back(RISCV::V0);
}

static void excludeForSPRelative(unsigned RCID,
                                 SmallVectorImpl<Register> &Result) {
  if (RCID == RISCV::SPRegClassID)
    return;
  Result.push_back(RISCV::X2);
}

static void
excludeForCmMvsa01(unsigned OpIndex,
                   ArrayRef<planning::PreselectedOpInfo> PregeneratedOperands,
                   SmallVectorImpl<Register> &Result) {
  constexpr auto R2s = 1u;
  // cm.mvsa01 (Zcmp): for the encoding to be legal r1s' != r2s'
  if (OpIndex != R2s)
    return;
  Result.push_back(/* r1s' */ PregeneratedOperands[0].getReg());
}

using VRegGetterT = std::function<std::optional<Register>(unsigned Idx)>;
// VRegGetter may return std::nullopt when the vector operand-register has not
// been preselected yet.
static void pushIfSelected(unsigned OpIndex, VRegGetterT VRegGetter,
                           SmallVectorImpl<Register> &Result) {
  if (auto VReg = VRegGetter(OpIndex))
    Result.push_back(*VReg);
}

static void excludeForStridedLoadStore(
    unsigned OpIndex,
    ArrayRef<planning::PreselectedOpInfo> PregeneratedOperands,
    const MCInstrDesc &InstrDesc, unsigned RCID,
    const SnippyProgramContext &ProgCtx, SmallVectorImpl<Register> &Result) {
  auto &State = ProgCtx.getLLVMState();
  const auto &TgtCtx =
      ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  // Addr base reg and stride reg shouldn't match as it's unlikely that a
  // memory scheme will allow such accesses: `base + n * stride` where n = [0;
  // VLMAX], base reg == stride reg.
  if (TgtCtx.disallowIntersectingMemoryAccesses(InstrDesc.getOpcode()) &&
      RCID == RISCV::GPRRegClassID) {
    SmallVector<Register> Res;
    const auto &Tgt = State.getSnippyTarget();
    Tgt.getPhysRegsFromUnit(RISCV::X0, State.getRegInfo(), Res);
    Result.reserve(Result.size() + Res.size());
    copy(Res, std::back_inserter(Result));
  }
  if (/* rs2 */ OpIndex != 2)
    return;
  Result.push_back(/* rs1 */ PregeneratedOperands[1].getReg());
}

static void excludeForVMV0RegClass(unsigned OpIndex,
                                   InstructionGenerationContext &IGC,
                                   const MCInstrDesc &InstrDesc,
                                   VRegGetterT VRegGetter,
                                   SmallVectorImpl<Register> &Result) {
  if (isRVVuseV0RegExplicitly(InstrDesc.getOpcode()))
    return;
  auto &ProgCtx = IGC.ProgCtx;
  const auto &TgtCtx =
      ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  auto &MBB = IGC.MBB;
  if (!TgtCtx.getActiveRVVMode(MBB).VM) {
    Result.push_back(RISCV::V0);
    return;
  }
  auto NumOperands = InstrDesc.getNumOperands();
  auto IsOpV0 = [&](auto OpIdx) {
    auto VecReg = VRegGetter(OpIdx);
    return VecReg && *VecReg == RISCV::V0;
  };
  auto NeedExcludeV0Src =
      any_of(iota_range<unsigned>(/*FirstSrcRegIdx=*/1u, NumOperands,
                                  /*Inclusive=*/false),
             [&](auto OpIdx) {
               if (!IsOpV0(OpIdx))
                 return false;
               auto SEW = static_cast<unsigned>(TgtCtx.getSEW(MBB));
               return getOperandEEW(InstrDesc, OpIdx, SEW) != 1;
             });
  if (NeedExcludeV0Src) {
    Result.push_back(RISCV::V0);
    return;
  }
  constexpr auto DestIdx = 0u;
  if (!IsOpV0(DestIdx))
    return;
  // rvv-spec-1.0: The destination vector register group for a masked vector
  // instruction cannot overlap the source mask register (v0).
  Result.push_back(RISCV::V0);
}

static void excludeForIndexedSegLoad(unsigned OpIndex,
                                     InstructionGenerationContext &IGC,
                                     const MCInstrDesc &InstrDesc,
                                     VRegGetterT VRegGetter,
                                     SmallVectorImpl<Register> &Result) {
  constexpr auto DestIdx = 0u;
  auto &ProgCtx = IGC.ProgCtx;
  const auto &TgtCtx =
      ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  auto &MBB = IGC.MBB;
  // For vector indexed segment loads, the destination vector register
  // groups cannot overlap the source vector register group (specified
  // by vs2), else the instruction encoding is reserved.
  auto AddConstraint = [&](unsigned Idx) {
    auto RegsCount = TgtCtx.getOperandRegsCount(InstrDesc, Idx, MBB);
    if (auto BaseReg = VRegGetter(Idx)) {
      Result.resize(Result.size() + RegsCount);
      std::iota(Result.end() - RegsCount, Result.end(), *BaseReg);
    }
  };

  constexpr auto Vs2Idx = 2u;
  auto Vs2RegsCount = TgtCtx.getOperandRegsCount(InstrDesc, Vs2Idx, MBB);
  auto DestRegsCount = TgtCtx.getOperandRegsCount(InstrDesc, DestIdx, MBB);
  if (OpIndex == DestIdx) {
    // If DestRegsCount >= Vs2RegsCount, vs2 not yet preselect.
    if (DestRegsCount >= Vs2RegsCount)
      return;
    AddConstraint(Vs2Idx);
  }
  assert(OpIndex == Vs2Idx);
  // If DestRegsCount < Vs2RegsCount, vd not yet preselect.
  if (DestRegsCount < Vs2RegsCount)
    return;
  AddConstraint(DestIdx);
}

static void excludeForDest(InstructionGenerationContext &IGC,
                           const MCInstrDesc &InstrDesc, VRegGetterT VRegGetter,
                           SmallVectorImpl<Register> &Result) {
  auto &ProgCtx = IGC.ProgCtx;
  const auto &TgtCtx =
      ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  auto &MBB = IGC.MBB;
  auto Opcode = InstrDesc.getOpcode();

  const auto &VM = TgtCtx.getActiveRVVMode(IGC.MBB).VM;
  // For VM case we already exclude V0 in initExcludeResult
  if (!VM && isRVVuseV0RegExplicitly(Opcode))
    Result.push_back(RISCV::V0);

  auto &&[VFirstSrc, VSecondSrc] = getVectorSources(InstrDesc);
  if (!VFirstSrc) {
    assert(!VSecondSrc);
    return;
  }

  constexpr auto DestIdx = 0u;
  auto AddDestSrcConstraint = [&](unsigned VSrcIdx) {
    auto DestCount = TgtCtx.getOperandRegsCount(InstrDesc, DestIdx, MBB);
    auto VsCount = TgtCtx.getOperandRegsCount(InstrDesc, VSrcIdx, MBB);
    // If BaseVsReg == nullopt or VsCount < DestCount, vs not preselect.
    if (auto BaseVsReg = VRegGetter(VSrcIdx);
        BaseVsReg && (VsCount >= DestCount)) {
      if (!canSrcDestOperandsOverlap(Opcode))
        Result.push_back(*BaseVsReg);
      // Check dest-source constraint
      //   * The destination EEW is smaller than the source EEW, and the
      //     lowest-numbered register in the
      //     destination vector register group is the same as the
      //     lowest-numbered register in the source vector register group.
      //     (For example, when LMUL=1, vnsrl.wi v0, v0, 3 is legal, but a
      //     destination of v1 is not).
      auto RegsCount = VsCount - DestCount;
      Result.resize(Result.size() + RegsCount);
      std::iota(Result.end() - RegsCount, Result.end(), *BaseVsReg + DestCount);
    }
  };
  AddDestSrcConstraint(*VFirstSrc);
  if (!VSecondSrc)
    return;
  AddDestSrcConstraint(*VSecondSrc);
}

static void excludeIfDestEEWBiggerEEW(unsigned OpIndex,
                                      InstructionGenerationContext &IGC,
                                      const MCInstrDesc &InstrDesc,
                                      VRegGetterT VRegGetter,
                                      SmallVectorImpl<Register> &Result) {
  auto &ProgCtx = IGC.ProgCtx;
  const auto &TgtCtx =
      ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  auto &MBB = IGC.MBB;
  constexpr auto DestIdx = 0u;
  // A destination vector register group can overlap a source vector
  // register group only if one of the following holds:
  //   * The destination EEW is greater than the source EEW, the source
  //     EMUL is at least 1, and the highest numbered register in the
  //     destination vector register group is the same as the
  //     highest-numbered register in the source vector register group.
  //     (For example, when LMUL=8, vzext.vf4 v0, v6 is legal, but a
  //     source of v0, v2, or v4 is not).
  auto DestCount = TgtCtx.getOperandRegsCount(InstrDesc, DestIdx, MBB);
  auto [VsMultiplier, VsIsFractional] =
      TgtCtx.getOperandEMUL(InstrDesc, OpIndex, MBB);
  if (!canSrcDestOperandsOverlap(InstrDesc.getOpcode()) || VsIsFractional)
    VsMultiplier = 0;
  assert(DestCount >= VsMultiplier);
  auto RegsCount = DestCount - VsMultiplier;
  Result.resize(Result.size() + RegsCount);
  if (auto DestReg = VRegGetter(DestIdx))
    std::iota(Result.end() - RegsCount, Result.end(), *DestReg);
}

static void excludeIfDestEEWEqualEEW(unsigned Opcode, VRegGetterT VRegGetter,
                                     SmallVectorImpl<Register> &Result) {
  if (canSrcDestOperandsOverlap(Opcode))
    return;
  constexpr auto DestIdx = 0u;
  pushIfSelected(DestIdx, VRegGetter, Result);
}

static bool isNecessaryExcludeRegisters(InstructionGenerationContext &IGC,
                                        const MCInstrDesc &InstrDesc) {
  auto Opcode = InstrDesc.getOpcode();
  std::vector<unsigned> Indices(InstrDesc.getNumOperands());
  std::iota(Indices.begin(), Indices.end(), 0u);
  auto &ProgCtx = IGC.ProgCtx;
  const auto &TgtCtx =
      ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  auto &MBB = IGC.MBB;

  std::vector<unsigned> OperandEEWs;
  auto SEW = static_cast<unsigned>(TgtCtx.getSEW(MBB));
  transform(Indices, std::back_inserter(OperandEEWs),
            [&](auto Idx) { return getOperandEEW(InstrDesc, Idx, SEW); });
  // If the opcode is illegal for the current configuration, then all
  // calculations do not make sense and we can select any register for the
  // operand.
  const auto *STI = &MBB.getParent()->getSubtarget();
  const auto *Subtarget = static_cast<const RISCVSubtarget *>(STI);
  const auto &PrimaryCfg = TgtCtx.getActiveRVVMode(MBB).Config.PrimaryCfg;
  if (!isLegalRVVInstr(Opcode, PrimaryCfg, TgtCtx.getVLEN(), Subtarget))
    return false;
  // If instruction has only one vector operand (EEW != 0), then we don't
  // exclude anything.
  if (count_if(OperandEEWs, [](auto EEW) { return EEW != 0; }) == 1)
    return false;
  // If instruction vector operands have identical EEWs, then we don't
  // exclude anything.
  assert(!OperandEEWs.empty());
  return !all_of(OperandEEWs,
                 [DestEEW = getOperandEEW(InstrDesc, /* DestIdx */ 0, SEW)](
                     auto EEW) { return EEW == DestEEW; }) ||
         !canSrcDestOperandsOverlap(Opcode);
}

static void excludeForSources(const MCInstrDesc &InstrDesc, unsigned OpIndex,
                              InstructionGenerationContext &IGC,
                              VRegGetterT VRegGetter,
                              SmallVectorImpl<Register> &Result) {
  if (isRVVuseV0RegExplicitly(InstrDesc.getOpcode())) {
    Result.push_back(RISCV::V0);
    return;
  }
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &TgtCtx =
      ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  auto &MBB = IGC.MBB;
  auto SEW = static_cast<unsigned>(TgtCtx.getSEW(MBB));
  auto EEW = getOperandEEW(InstrDesc, OpIndex, SEW);
  auto &&[VFirstSrc, VSecondSrc] = getVectorSources(InstrDesc);
  // Check source-source overlap constraint
  if (VFirstSrc && VSecondSrc) {
    // SrcIdx -- the index of another source vector register. Not the one we
    // are processing now.
    auto SrcIdx = *VFirstSrc;
    if (OpIndex == SrcIdx)
      SrcIdx = *VSecondSrc;

    auto SrcRegsCount = TgtCtx.getOperandRegsCount(InstrDesc, SrcIdx, MBB);
    auto SrcEEW = getOperandEEW(InstrDesc, SrcIdx, SEW);
    // A vector register cannot be used to provide source operands with more
    // than one EEW for a single instruction. A mask register source is
    // considered to have EEW=1 for this constraint. An encoding that would
    // result in the same vector register being read with two or more
    // different EEWs, including when the vector register appears at different
    // positions within two or more vector register groups, is reserved.
    if (auto SrcReg = VRegGetter(SrcIdx); SrcReg && (SrcEEW != EEW)) {
      const auto &RegInfo = State.getRegInfo();
      const auto &Tgt = State.getSnippyTarget();
      auto BaseReg = Tgt.getFirstPhysReg(*SrcReg, RegInfo);
      [[maybe_unused]] const auto &VRegClass =
          RegInfo.getRegClass(RISCV::VRRegClassID);
      assert(VRegClass.contains(BaseReg));
      Result.resize(Result.size() + SrcRegsCount);
      std::iota(Result.end() - SrcRegsCount, Result.end(), BaseReg);
    }
  }
}

class SnippyRISCVTarget final : public SnippyTarget {

  void generateWriteValueSeq(InstructionGenerationContext &IGC, APInt Value,
                             MCRegister DestReg,
                             SmallVectorImpl<MCInst> &Insts) const override {
    // FIXME: This should not happen. Callers should not write to X0.
    // (might be acceptable to call with DestReg == X0 and Value == 0)
    if (DestReg == RISCV::X0)
      return;

    if (RISCV::VRRegClass.contains(DestReg)) {
      generateWriteValueV(IGC, Value, DestReg, Insts);
      return;
    }

    if (RISCV::FPR64RegClass.contains(DestReg) ||
        RISCV::FPR32RegClass.contains(DestReg) ||
        RISCV::FPR16RegClass.contains(DestReg)) {
      generateWriteValueFP(IGC, Value, DestReg, Insts);
      return;
    }
    const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
    assert((ST.getXLen() == 64 && Value.getBitWidth() == 64) ||
           (ST.getXLen() == 32 && isInt<32>(Value.getSExtValue())));

    llvm::transform(RISCVMatInt::generateInstSeq(Value.getSExtValue(), ST),
                    std::back_inserter(Insts),
                    [DestReg, SrcReg = Register(RISCV::X0),
                     NumInstr = 0](const auto &Inst) mutable {
                      auto InstBuilder =
                          MCInstBuilder(Inst.getOpcode()).addReg(DestReg);
                      if (NumInstr++ == 1)
                        SrcReg = DestReg;
                      switch (Inst.getOpndKind()) {
                      case RISCVMatInt::Imm:
                        return InstBuilder.addImm(Inst.getImm());
                      case RISCVMatInt::RegX0:
                        return InstBuilder.addReg(SrcReg).addReg(RISCV::X0);
                      case RISCVMatInt::RegReg:
                        return InstBuilder.addReg(SrcReg).addReg(SrcReg);
                      case RISCVMatInt::RegImm:
                        return InstBuilder.addReg(SrcReg).addImm(Inst.getImm());
                      }
                      llvm_unreachable("Unsupported register type");
                    });
  }

  const auto &getMemInitRegs(SnippyProgramContext &ProgCtx) const {
    return ProgCtx.getTargetContext()
        .getImpl<RISCVGeneratorContext>()
        .getMemInitRegs();
  }

  void createStoreToAddr(InstructionGenerationContext &IGC, MemAddr Addr,
                         MemoryUnit Value, const MCInstrInfo &InstrInfo) const {
    auto &ProgCtx = IGC.ProgCtx;
    auto &MBB = IGC.MBB;
    const auto &MemInitRegs = getMemInitRegs(ProgCtx);

    auto AddrReg = MemInitRegs.Offset;
    auto ValueReg = MemInitRegs.TmpA;
    auto APAddr = APInt(getRegBitWidth(AddrReg, IGC), Addr);
    writeValueToReg(IGC, APAddr, AddrReg);
    auto APValue = APInt(getRegBitWidth(ValueReg, IGC), Value);
    writeValueToReg(IGC, APValue, ValueReg);

    getSupportInstBuilder(*this, MBB, MBB.end(),
                          MBB.getParent()->getFunction().getContext(),
                          InstrInfo.get(RISCV::SB))
        .addReg(ValueReg)
        .addReg(AddrReg)
        .addImm(0x0);
  }

  // inserts registers initialization at the begining of MBB
  void initRegsForRandFuncCall(InstructionGenerationContext &IGC,
                               size_t SectionStart, size_t SectionSize,
                               MemorySeedTy Seed) const {
    auto &ProgCtx = IGC.ProgCtx;
    const auto &MemInitRegs = getMemInitRegs(ProgCtx);

    auto APSectStart =
        APInt(getRegBitWidth(MemInitRegs.Start, IGC), SectionStart);
    writeValueToReg(IGC, APSectStart, MemInitRegs.Start);

    auto APSectSize = APInt(getRegBitWidth(MemInitRegs.Size, IGC), SectionSize);
    writeValueToReg(IGC, APSectSize, MemInitRegs.Size);

    auto APSeed = APInt(getRegBitWidth(MemInitRegs.Seed, IGC), Seed);
    writeValueToReg(IGC, APSeed, MemInitRegs.Seed);

    auto APOffset = APInt(getRegBitWidth(MemInitRegs.Offset, IGC), 0);
    writeValueToReg(IGC, APOffset, MemInitRegs.Offset);
  }

  void allocateMemoryInitializationRegs(
      InstructionGenerationContext &IGC,
      bool FollowCallingConvention) const override {
    auto &ProgCtx = IGC.ProgCtx;
    auto &RGC = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    RGC.allocateMemoryInitializationRegs(IGC, FollowCallingConvention);
  }

public:
  std::unique_ptr<TargetGenContextInterface>
  createTargetContext(LLVMState &State, const Config &Cfg,
                      const TargetSubtargetInfo *STI,
                      const RegPoolWrapper &RP) const override;

  std::unique_ptr<TargetConfigInterface> createTargetConfig() const override;

  std::unique_ptr<SimulatorInterface>
  createSimulator(llvm::snippy::DynamicLibrary &ModelLib,
                  const SimulationConfig &Cfg,
                  const TargetGenContextInterface *TgtGenCtx,
                  RVMCallbackHandler *CallbackHandler,
                  const TargetSubtargetInfo &Subtarget) const override;

  const MCRegisterClass &
  getRegClass(const InstructionGenerationContext &IGC,
              unsigned OperandRegClassID, unsigned OpIndex,
              const MCInstrDesc &InstrDesc,
              const MCRegisterInfo &RegInfo) const override;

  bool matchesArch(Triple::ArchType Arch) const override {
    return Arch == Triple::riscv32 || Arch == Triple::riscv64;
  }

  bool checkOpcodeSupported(int Opcode,
                            const MCSubtargetInfo &SI) const override {
    // FIXME: This check is required because currently basic
    // ISA configuration is enough for FENCE_I generation. However, starting
    // with ISA version 2.1 FENCE_I is a part of Zifencei extension
    if (Opcode == RISCV::FENCE_I &&
        !SI.hasFeature(RISCV::FeatureStdExtZifencei))
      return false;

    const auto &Features = SI.getFeatureBits();

    return RISCV_MC::isOpcodeAvailable(Opcode, Features) &&
           !snippyRISCVIsOpcodeExcluded(Opcode);
  }

  Error checkOperandsReinitializationSupported(
      unsigned Opcode, const MCInstrInfo &InstrInfo) const override {
    if (isRVVModeSwitch(Opcode))
      return createStringError(
          makeErrorCode(Errc::InvalidArgument),
          Twine(InstrInfo.getName(Opcode))
              .concat(" can not be used in 'operands-reinitialization'"));
    return Error::success();
  }

  Error checkOperandsReinitializationForbidden(unsigned Opcode) const override {
    return Error::success();
  }

  bool isPseudoAllowed(unsigned Opcode) const override {
    switch (Opcode) {
    case RISCV::PAUSE:
    // Floating-point CSR control.
    case RISCV::ReadFFLAGS:
    // For clearing and reading fflags when used with per-opcode `imm-hist`.
    case RISCV::WriteFFLAGSImm:
    case RISCV::SwapFFLAGSImm:
    case RISCV::ReadFRM:
    // Allows setting rounding mode when combined with per-opcode `imm-hist`.
    case RISCV::WriteFRMImm:
    case RISCV::SwapFRMImm:
    // Allows setting frm/fflags when combined with per-opcode
    // `operands-reinitialization`.
    case RISCV::WriteFRM:
    case RISCV::WriteFFLAGS:
    case RISCV::WriteFCSR:

    case RISCV::ReadFCSR:
    case RISCV::WriteFCSRImm:
    case RISCV::SwapFCSRImm:
    case RISCV::PseudoC_JRB:
    case RISCV::NTL_ALL:
    case RISCV::NTL_P1:
    case RISCV::NTL_PALL:
    case RISCV::NTL_S1:
    case RISCV::C_NTL_ALL:
    case RISCV::C_NTL_P1:
    case RISCV::C_NTL_PALL:
    case RISCV::C_NTL_S1:
    // This is snippy-internal opcode.
    // Users should use CM_JT
    case RISCV::PseudoSnippyCM_JT:
    case RISCV::PseudoNOP:
    // Hint variants of compressed instructions. These expand to the real
    // encodable compressed forms (see RISCVInstrInfoC.td), so it is safe to let
    // llvm-snippy generate them.
    case RISCV::C_ADDI_HINT_IMM_ZERO:
    case RISCV::C_LI_HINT:
    case RISCV::C_LUI_HINT:
    case RISCV::C_MV_HINT:
    case RISCV::C_ADD_HINT:
    case RISCV::C_SLLI_HINT:
    case RISCV::C_SLLI64_HINT:
    case RISCV::C_SRLI64_HINT:
    case RISCV::C_SRAI64_HINT:
    case RISCV::LR_W_AQ_RL:
    case RISCV::LR_D_AQ_RL:
    case RISCV::SC_W_AQ_RL:
    case RISCV::SC_D_AQ_RL:
    case RISCV::AMOSWAP_W_AQ_RL:
    case RISCV::AMOADD_W_AQ_RL:
    case RISCV::AMOXOR_W_AQ_RL:
    case RISCV::AMOAND_W_AQ_RL:
    case RISCV::AMOOR_W_AQ_RL:
    case RISCV::AMOMIN_W_AQ_RL:
    case RISCV::AMOMAX_W_AQ_RL:
    case RISCV::AMOMINU_W_AQ_RL:
    case RISCV::AMOMAXU_W_AQ_RL:
    case RISCV::AMOSWAP_D_AQ_RL:
    case RISCV::AMOADD_D_AQ_RL:
    case RISCV::AMOXOR_D_AQ_RL:
    case RISCV::AMOAND_D_AQ_RL:
    case RISCV::AMOOR_D_AQ_RL:
    case RISCV::AMOMIN_D_AQ_RL:
    case RISCV::AMOMAX_D_AQ_RL:
    case RISCV::AMOMINU_D_AQ_RL:
    case RISCV::AMOMAXU_D_AQ_RL:
    case RISCV::AMOCAS_W_AQ_RL:
    case RISCV::AMOCAS_D_RV32_AQ_RL:
    case RISCV::AMOCAS_D_RV64_AQ_RL:
    case RISCV::AMOCAS_Q_AQ_RL:
    case RISCV::AMOCAS_B_AQ_RL:
    case RISCV::AMOCAS_H_AQ_RL:
    case RISCV::AMOSWAP_B_AQ_RL:
    case RISCV::AMOADD_B_AQ_RL:
    case RISCV::AMOXOR_B_AQ_RL:
    case RISCV::AMOAND_B_AQ_RL:
    case RISCV::AMOOR_B_AQ_RL:
    case RISCV::AMOMIN_B_AQ_RL:
    case RISCV::AMOMAX_B_AQ_RL:
    case RISCV::AMOMINU_B_AQ_RL:
    case RISCV::AMOMAXU_B_AQ_RL:
    case RISCV::AMOSWAP_H_AQ_RL:
    case RISCV::AMOADD_H_AQ_RL:
    case RISCV::AMOXOR_H_AQ_RL:
    case RISCV::AMOAND_H_AQ_RL:
    case RISCV::AMOOR_H_AQ_RL:
    case RISCV::AMOMIN_H_AQ_RL:
    case RISCV::AMOMAX_H_AQ_RL:
    case RISCV::AMOMINU_H_AQ_RL:
    case RISCV::AMOMAXU_H_AQ_RL:
    case RISCV::LB_AQ_RL:
    case RISCV::LH_AQ_RL:
    case RISCV::LW_AQ_RL:
    case RISCV::LD_AQ_RL:
    case RISCV::SB_AQ_RL:
    case RISCV::SH_AQ_RL:
    case RISCV::SW_AQ_RL:
    case RISCV::SD_AQ_RL:
    case RISCV::MOPR0:
    case RISCV::MOPR1:
    case RISCV::MOPR2:
    case RISCV::MOPR3:
    case RISCV::MOPR4:
    case RISCV::MOPR5:
    case RISCV::MOPR6:
    case RISCV::MOPR7:
    case RISCV::MOPR8:
    case RISCV::MOPR9:
    case RISCV::MOPR10:
    case RISCV::MOPR11:
    case RISCV::MOPR12:
    case RISCV::MOPR13:
    case RISCV::MOPR14:
    case RISCV::MOPR15:
    case RISCV::MOPR16:
    case RISCV::MOPR17:
    case RISCV::MOPR18:
    case RISCV::MOPR19:
    case RISCV::MOPR20:
    case RISCV::MOPR21:
    case RISCV::MOPR22:
    case RISCV::MOPR23:
    case RISCV::MOPR24:
    case RISCV::MOPR25:
    case RISCV::MOPR26:
    case RISCV::MOPR27:
    case RISCV::MOPR28:
    case RISCV::MOPR29:
    case RISCV::MOPR30:
    case RISCV::MOPR31:
    case RISCV::MOPRR0:
    case RISCV::MOPRR1:
    case RISCV::MOPRR2:
    case RISCV::MOPRR3:
    case RISCV::MOPRR4:
    case RISCV::MOPRR5:
    case RISCV::MOPRR6:
    case RISCV::MOPRR7:
    case RISCV::C_MOP3:
    case RISCV::C_MOP7:
    case RISCV::C_MOP9:
    case RISCV::C_MOP11:
    case RISCV::C_MOP13:
    case RISCV::C_MOP15:
      return true;
    default:
      return false;
    }
  }

  std::unique_ptr<IRegisterState>
  createRegisterState(const TargetGenContextInterface &TgtGenCtx,
                      const TargetSubtargetInfo &ST) const override {
    const auto &RST = static_cast<const RISCVSubtarget &>(ST);
    const auto &RGC = static_cast<const RISCVGeneratorContext &>(TgtGenCtx);
    return std::make_unique<RISCVRegisterState>(RST, RGC.getVLEN());
  }

  std::vector<Register>
  getRegsForSelfcheck(const MachineInstr &MI,
                      InstructionGenerationContext &IGC) const override {
    // NOTE: This function can return X0 as a register to be checked.

    constexpr auto DestIdx = 0u;
    const auto &FirstDestOperand = MI.getOperand(DestIdx);
    assert(FirstDestOperand.isReg());
    auto BaseDestRegister = FirstDestOperand.getReg();
    const auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    if (isRVVWholeRegisterInstr(MI.getOpcode()))
      BaseDestRegister = State.getSnippyTarget().getFirstPhysReg(
          BaseDestRegister, State.getRegInfo());
    const auto &TgtCtx =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    auto DestRegsNum =
        TgtCtx.getOperandRegsCount(MI.getDesc(), DestIdx, IGC.MBB);
    std::vector<Register> Regs(DestRegsNum);
    std::iota(Regs.begin(), Regs.end(), BaseDestRegister);
    return Regs;
  }

  std::unique_ptr<SelfcheckTargetConfigInterface>
  createSelfcheckTargetConfig() const override {
    return std::make_unique<RISCVSelfcheckTargetConfig>();
  }

  std::string
  validateSelfcheckConfig(const SelfcheckConfig &SelfcheckCfg,
                          const OpcodeHistogram &Histogram) const override {
    if (Histogram.contains(RISCV::AUIPC))
      return std::string("AUIPC is not supported for selfcheck");

    const auto *RVSelfcheckTgtCfg =
        static_cast<const RISCVSelfcheckTargetConfig *>(SelfcheckCfg.STC.get());
    if (!RVSelfcheckTgtCfg)
      return std::string();

    if (auto Err = diagnoseIfOptionAndOptionalAreBothSet(
            RVSelfcheckTgtCfg->SelfcheckRVVEnabled, SelfcheckRVV,
            "enable-selfcheck-rvv"))
      return toString(std::move(Err));

    return std::string();
  }

  std::string getDefaultLastInstr() const override {
    return std::string("EBREAK");
  }

  std::vector<OpcodeHistogramEntry>
  getPolicyOverrides(const SnippyProgramContext &ProgCtx,
                     const MachineBasicBlock &MBB) const override {
    auto &RISCVCtx =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    auto Overrides = RISCVCtx.getVSETOverrides(MBB);
    takeVSETPrefIntoAccount(Overrides);
    auto Entries = Overrides.getEntries();
    return {Entries.begin(), Entries.end()};
  }

  bool isModeSwitchInstr(unsigned Opcode) const override {
    return isRVVModeSwitch(Opcode);
  }

  bool needToGenerateModeSwitches(
      const SnippyProgramContext &ProgCtx) const override {
    const auto &RGC =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    const auto &ModeChangeInfo = RGC.getVUConfigInfo().getModeChangeInfo();
    return ModeChangeInfo.RVVPresentInHistogram;
  }

  bool modeSwitchIsSupport(const SnippyProgramContext &ProgCtx) const override {
    const auto &RGC =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    return RGC.getVUConfigInfo().isModeChangeArtificial();
  }

  // The return value is the ratio between the number of mode switches
  // and the total number of primary instructions.
  double
  getModeSwitchProbability(const SnippyProgramContext &ProgCtx) const override {
    const auto &RGC =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    const auto &ModeChangeInfo = RGC.getVUConfigInfo().getModeChangeInfo();

    assert(ModeChangeInfo.RVVPresentInHistogram);
    auto VSETWeight = ModeChangeInfo.WeightVSETVL +
                      ModeChangeInfo.WeightVSETVLI +
                      ModeChangeInfo.WeightVSETIVLI;

    double VSETProbability = VSETWeight / ModeChangeInfo.TotalHistWeight;
    // VSETWeight can be equal to TotalHistWeight, but FP division may round the
    // ratio to slightly more than 1.0. Clamp to keep the result within [0, 1].
    return std::clamp(VSETProbability, 0.0, 1.0);
  }

  std::pair<std::shared_ptr<const ModeChangingContext>, OpcodeFilterType>
  selectModeChangeAndGetFilter(
      const SnippyProgramContext &ProgCtx, const MachineBasicBlock &MBB,
      MDNode *MetadataMark,
      const WithAvailability<RVVModeInfo> &&NewRVVMode) const {
    const auto &RGC =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    const auto *STI = &MBB.getParent()->getSubtarget();
    const auto *Subtarget = static_cast<const RISCVSubtarget *>(STI);

    auto [RVVMode, HasAvailableOpcodes] = NewRVVMode;
    const auto &PrimaryCfg = RVVMode.Config.PrimaryCfg;
    auto Filter = createOpcodeFilter(PrimaryCfg, RGC.getVLEN(), *Subtarget);
    return std::make_pair(std::make_shared<RISCVModeChangingContext>(
                              RVVMode, HasAvailableOpcodes),
                          std::move(Filter));
  }

  std::pair<std::shared_ptr<const ModeChangingContext>, OpcodeFilterType>
  selectModeChangeAndGetFilter(const SnippyProgramContext &ProgCtx,
                               const MachineBasicBlock &MBB,
                               MDNode *MetadataMark) const override {
    return selectModeChangeAndGetFilter(
        ProgCtx, MBB, MetadataMark,
        createRVVMode(MBB, ProgCtx,
                      &RVVConfigurationInfo::selectConfiguration));
  }

  std::pair<std::shared_ptr<const ModeChangingContext>, OpcodeFilterType>
  selectModeChangeWithAvailableOpcodesAndGetFilter(
      const SnippyProgramContext &ProgCtx, const MachineBasicBlock &MBB,
      MDNode *MetadataMark) const override {
    return selectModeChangeAndGetFilter(
        ProgCtx, MBB, MetadataMark,
        createRVVMode(
            MBB, ProgCtx,
            &RVVConfigurationInfo::selectConfigurationWithAvailableOpcodes));
  }

  void generateModeChange(const ModeChangingContext &MCC,
                          InstructionGenerationContext &IGC,
                          MDNode *MetadataMark) const override {
    const auto &ProgCtx = IGC.ProgCtx;
    const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
    const auto &RVMCC = static_cast<const RISCVModeChangingContext &>(MCC);
    generateRVVModeUpdate(IGC, InstrInfo, RVMCC.RVVMode, MetadataMark);
  }

  void checkInstrTargetDependency(const OpcodeHistogram &H,
                                  const OpcodeCache &OpCC,
                                  const ProgramConfig &ProgramCfg,
                                  const PassConfig &PassCfg) const override {
    for (auto &&Opcode : H.uniqueOpcodes()) {
      // NOTE: these checks are just a safety measure to control that we
      // process only supported instructions
      if (isLrInstr(Opcode) || isScInstr(Opcode) || isLrInstrCompat(Opcode) ||
          isScInstrCompat(Opcode) || isAtomicAMO(Opcode) ||
          isSupportedLoadStore(Opcode))
        continue;
      const auto *InstrDesc = OpCC.desc(Opcode);
      assert(InstrDesc);
      if (InstrDesc->mayLoad() || InstrDesc->mayStore())
        snippy::fatal("Memory instruction " + Twine(OpCC.name(Opcode)) +
                      " is unsupported");
    }

    auto HasCalls = H.hasCallInstrs(*this);
    if (HasCalls &&
        H.hasInstrs([](unsigned Opcode) { return Opcode == RISCV::CM_POP; }))
      snippy::fatal("The generation of calls with CM_POP instruction from "
                    "the Zcmp extension is not supported.");

    if (!H.hasInstrs(isZcmpPopret))
      return;
    if (!HasCalls)
      snippy::fatal("The generation CM_POPRET and CM_POPRETZ instructions "
                    "from the Zcmp extension "
                    "without calls is not possible.");
    if (ProgramCfg.StackPointer != RISCV::X2)
      snippy::fatal("With CM_POPRET and CM_POPRETZ instructions"
                    " please set stack pointer to SP.");
    if (ProgramCfg.ReturnAddress != RISCV::X1)
      snippy::fatal("Cannot generate cm.popret(z) with non-abi return adress "
                    "register. Please, use redefine-ra=RA");

    auto &CGLayout = PassCfg.CGLayout;
    bool GenerateRAError = false;
    std::visit(OverloadedCallable(
                   [&GenerateRAError](const FunctionDescs &Descs) -> void {
                     if (std::any_of(Descs.Descs.begin(), Descs.Descs.end(),
                                     [](const auto &FuncDesc) {
                                       return FuncDesc.RandomizeRA;
                                     }))
                       GenerateRAError = true;
                   },
                   [&GenerateRAError](const CallGraphLayout &CGLayout) -> void {
                     if (CGLayout.RandomizeRA)
                       GenerateRAError = true;
                   }),
               CGLayout);
    if (GenerateRAError)
      snippy::fatal(
          "Cannot generate cm.popret(z) with non-abi return adress "
          "register. Please, turn off return address register randomization");
  }

  void checkTrackingRestrictions(const OpcodeHistogram &H) const override {
    // LR/SC pairs have may-fail behaviour on model.
    // So we don't allow such generation.
    if (checkPairedLrScInstrs(H))
      snippy::fatal("selfcheck / backtrack / address-value-hazards execution "
                    "with both LR/SC is prohibited");
  }

  void generateRegsInit(InstructionGenerationContext &IGC,
                        const IRegisterState &R) const override {
    const auto &Regs = static_cast<const RISCVRegisterState &>(R);
    // A common register pool to be used during initialization
    auto RP = IGC.pushRegPool();

    // Done before GPR initialization since scratch registers are used
    if (!Regs.FRegs.empty())
      generateFPRInit(IGC, Regs);

    // Done before GPR initialization since scratch registers are used
    if (!Regs.VRegs.empty() &&
        (RVVInitModeOpt.getValue() == RVVInitMode::Mixed ||
         RVVInitModeOpt.getValue() == RVVInitMode::Slides ||
         RVVInitModeOpt.getValue() == RVVInitMode::Loads))
      generateVRegsInit(IGC, Regs);

    generateGPRInit(IGC, Regs);

    if (!Regs.VRegs.empty() && RVVInitModeOpt.getValue() == RVVInitMode::Splats)
      generateVRegsInitWithSplats(IGC, Regs);
  }

  unsigned getFPRegsCount(const TargetSubtargetInfo &ST) const override {
    const auto &RST = static_cast<const RISCVSubtarget &>(ST);
    unsigned RegsCount = 0;
    if (RST.hasStdExtZfh() || RST.hasStdExtZfhmin())
      RegsCount += RISCV::FPR16RegClass.getNumRegs();
    if (RST.hasStdExtF())
      RegsCount += RISCV::FPR32RegClass.getNumRegs();
    if (RST.hasStdExtD())
      RegsCount += RISCV::FPR64RegClass.getNumRegs();

    return RegsCount;
  }

  void generateGPRInit(InstructionGenerationContext &IGC,
                       const RISCVRegisterState &Regs) const {
    auto &MBB = IGC.MBB;
    auto &RP = IGC.getRegPool();
    // Initialize registers (except X0) before taking a branch
    assert(Regs.XRegs[0] == 0);
    for (auto [RegIdx, Value] : drop_begin(enumerate(Regs.XRegs))) {
      auto Reg = regIndexToMCReg(IGC, RegIdx, RegStorageType::XReg);
      if (!RP.isReserved(Reg, MBB))
        writeValueToReg(IGC, APInt(getRegBitWidth(Reg, IGC), Value), Reg);
    }
  }

  void generateFPRInit(InstructionGenerationContext &IGC,
                       const RISCVRegisterState &Regs) const {
    auto &MBB = IGC.MBB;
    auto &RP = IGC.getRegPool();
    // Initialize registers before taking a branch
    for (auto [RegIdx, Value] : enumerate(Regs.FRegs)) {
      auto FPReg = regIndexToMCReg(IGC, RegIdx, RegStorageType::FReg);
      if (!RP.isReserved(FPReg, MBB))
        writeValueToReg(IGC, APInt(getRegBitWidth(FPReg, IGC), Value), FPReg);
    }
  }

  void generateVRegsInit(InstructionGenerationContext &IGC,
                         const RISCVRegisterState &Regs) const {
    [[maybe_unused]] const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
    assert(ST.hasStdExtV());
    generateFilteredVRegsInit(IGC, Regs);
  }

  // If Filter(Reg) is true, than Reg won't be inited
  void generateFilteredVRegsInit(
      InstructionGenerationContext &IGC, const RISCVRegisterState &Regs,
      const std::function<bool(Register)> &Filter = [](Register) {
        return false;
      }) const {
    auto &MBB = IGC.MBB;
    auto &RP = IGC.getRegPool();
    for (auto [RegIdx, Value] : enumerate(Regs.VRegs)) {
      auto Reg = regIndexToMCReg(IGC, RegIdx, RegStorageType::VReg);
      // Skip reserved registers
      if (RP.isReserved(Reg, MBB) || Filter(Reg))
        continue;
      writeValueToReg(IGC, Value, Reg);
    }
  }

  void generateVRegsInitWithSplats(InstructionGenerationContext &IGC,
                                   const RISCVRegisterState &Regs) const {
    assert(IGC.getSubtarget<RISCVSubtarget>().hasStdExtV());

    auto &MBB = IGC.MBB;
    auto &RP = IGC.getRegPool();
    auto &State = IGC.ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    const auto &InstrInfo = State.getInstrInfo();

    const auto InitMode = getSEWXlenVLMaxSupportRVVMode(IGC, MBB);
    generateRVVModeUpdate(IGC, InstrInfo, InitMode,
                          getMetadataMark(Ctx, SnippyMetadata::Support));

    auto GetSplatSource = [&](unsigned RegIdx) -> MCRegister {
      constexpr auto Access = AccessMaskBit::SupportR;
      auto XReg = regIndexToMCReg(IGC, RegIdx, RegStorageType::XReg);

      if (!RP.isReserved(XReg, MBB, Access))
        return XReg;
      // We don't really care value from which XReg will get into VReg.
      const auto &RegInfo = State.getRegInfo();
      return RP.getAvailableRegister("RVV splat source", RegInfo,
                                     RegInfo.getRegClass(RISCV::GPRRegClassID),
                                     MBB, Access);
    };

    auto InsertPos = MBB.getFirstTerminator();

    auto VRegsAmt = Regs.VRegs.size();
    for (auto RegIdx : seq(VRegsAmt)) {
      auto VReg = regIndexToMCReg(IGC, RegIdx, RegStorageType::VReg);
      if (RP.isReserved(VReg, MBB))
        continue;

      auto XReg = GetSplatSource(RegIdx);
      getSupportInstBuilder(*this, MBB, InsertPos, Ctx,
                            InstrInfo.get(RISCV::VMV_V_X), VReg)
          .addReg(XReg);
    }
  }

  bool is64Bit(const TargetMachine &TM) const override {
    assert(TM.getTargetTriple().isRISCV());
    return TM.getTargetTriple().isRISCV64();
  }

  bool isMultipleReg(Register Reg, const MCRegisterInfo &RI) const override {
    if (Reg == RISCV::NoRegister)
      return false;
    // If there is only one subreg in subregs,
    // then this register does not consist of smaller ones, which means it is
    // physical
    auto Subregs = RI.subregs_inclusive(Reg);
    return std::distance(Subregs.begin(), Subregs.end()) != 1;
  }

  bool isPhysRegClass(unsigned RegClassID,
                      const MCRegisterInfo &RI) const override {
    if (RegClassID == RISCV::VMV0RegClassID)
      return false;
    const auto &RC = RI.getRegClass(RegClassID);
    // Architectural GPRs gained Zhinx subregisters, but remain single
    // physical registers from Snippy's perspective.
    if (any_of(RC, [](MCRegister Reg) {
          return RISCV::X0 <= Reg && Reg <= RISCV::X31;
        }))
      return true;
    return std::all_of(RC.begin(), RC.end(), [this, &RI](unsigned Reg) {
      return !isMultipleReg(Reg, RI);
    });
  }

  Register getFirstPhysReg(Register Reg,
                           const MCRegisterInfo &RI) const override {
    if (Reg == RISCV::NoRegister)
      return Reg;
    // GPRs now have Zhinx subregisters.  They are aliases used for register
    // allocation, not separate architectural registers for Snippy's model.
    if (RISCV::X0 <= Reg && Reg <= RISCV::X31)
      return Reg;
    if (RISCV::X0_H <= Reg && Reg <= RISCV::X31_H)
      return RISCV::X0 + (Reg - RISCV::X0_H);
    if (RISCV::X0_W <= Reg && Reg <= RISCV::X31_W)
      return RISCV::X0 + (Reg - RISCV::X0_W);
    auto Subregs = RI.subregs_inclusive(Reg);
    // The following comparisons rely on the location of the registers in the
    // file RISCVGenRegisterInfo.inc. All registers except FP are written in
    // order of increasing size.
    static_assert(
        RISCV::F0_D < RISCV::F0_F && RISCV::F0_F < RISCV::F0_H &&
        "The value of enum is expected to decrease with increasing size of "
        "the FP register");
    if (Reg >= RISCV::F0_D && Reg <= RISCV::F31_H)
      return *std::max_element(Subregs.begin(), Subregs.end());
    // Select the smallest of the subregisters, which is in fact a physical
    // register.
    static_assert(
        RISCV::V0 < RISCV::V0M2 &&
        "The value of enum is expected to increase with increasing size of "
        "the rvv register");
    static_assert(
        RISCV::X0 < RISCV::X31 &&
        "The value of enum is expected to increase with increasing size of "
        "the GPR register");
    return *std::min_element(Subregs.begin(), Subregs.end());
  }

  void
  getSubregsInclusive(Register Reg, const MCRegisterInfo &RI,
                      SmallVectorImpl<Register> &OutPhysRegs) const override {
    OutPhysRegs.clear();
    if (Reg == RISCV::NoRegister)
      return;
    llvm::append_range(OutPhysRegs, RI.subregs_inclusive(Reg));
  }

  void
  getPhysRegsFromUnit(Register RegUnit, const MCRegisterInfo &RI,
                      SmallVectorImpl<Register> &OutPhysRegs) const override {
    OutPhysRegs.clear();
    if (RegUnit == RISCV::NoRegister)
      return;
    if (!isMultipleReg(RegUnit, RI)) {
      OutPhysRegs.push_back(RegUnit);
      return;
    }

    auto Subregs = RI.subregs_inclusive(RegUnit);
    OutPhysRegs.reserve(range_size(Subregs));
    copy_if(Subregs, std::back_inserter(OutPhysRegs),
            [this, &RI](auto &SubReg) { return !isMultipleReg(SubReg, RI); });
  }

  // This function is different from getPhysRegsFromUnit in that
  // it returns physical registers without overlaps.
  //
  // E.G.:
  //         getPhysRegsWithoutOverlaps(F0_D) -> F0_D
  //         getPhysRegsFromUnit(F0_D)        -> F0_D, F0_F, F0_H
  void getPhysRegsWithoutOverlaps(
      Register RegUnit, const MCRegisterInfo &RI,
      SmallVectorImpl<Register> &OutPhysRegs) const override {
    static_assert(
        RISCV::F0_D < RISCV::F31_D && RISCV::F0_F < RISCV::F31_F &&
        RISCV::F0_H < RISCV::F31_H &&
        "The value of enum is expected to increase with increasing number of "
        "FP register");
    OutPhysRegs.clear();
    if ((RISCV::F0_D <= RegUnit && RegUnit <= RISCV::F31_D) ||
        (RISCV::F0_F <= RegUnit && RegUnit <= RISCV::F31_F) ||
        (RISCV::F0_H <= RegUnit && RegUnit <= RISCV::F31_H)) {
      OutPhysRegs.push_back(RegUnit);
      return;
    }
    if ((RISCV::X0 <= RegUnit && RegUnit <= RISCV::X31) ||
        (RISCV::X0_W <= RegUnit && RegUnit <= RISCV::X31_W) ||
        (RISCV::X0_H <= RegUnit && RegUnit <= RISCV::X31_H)) {
      OutPhysRegs.push_back(RegUnit);
      return;
    }
    getPhysRegsFromUnit(RegUnit, RI, OutPhysRegs);
  }

  bool isSelfcheckAllowed(const SnippyProgramContext &ProgCtx,
                          const SelfcheckConfig &SelfcheckCfg,
                          const MachineInstr &MI) const override {
    auto Opcode = MI.getOpcode();
    auto IsSelfcheckAllowed = [&](unsigned Opcode,
                                  bool SelfcheckRVVEnabled) -> bool {
      [[maybe_unused]] static constexpr StringRef SelfcheckDisabledMessage =
          "Selfcheck is disabled for this instruction\n";
      if (isRVV(Opcode) && !SelfcheckRVVEnabled) {
        LLVM_DEBUG(dbgs() << SelfcheckDisabledMessage; MI.print(dbgs());
                   dbgs() << "NOTE: for RVV instructions you need to use "
                             "--enable-selfcheck-rvv option\n";);
        return false;
      }

      if (MI.getDesc().getNumDefs())
        return true;

      if (SelfcheckCfg.isMemoryBasedSelfcheckModeEnabled()) {
        LLVM_DEBUG(dbgs() << SelfcheckDisabledMessage; MI.print(dbgs()););
        return false;
      }

      if (isStore(Opcode) || isCStore(Opcode) || isFPStore(Opcode) ||
          isCFPStore(Opcode))
        return true;

      LLVM_DEBUG(dbgs() << SelfcheckDisabledMessage; MI.print(dbgs()););

      return false;
    };

    if (!SelfcheckCfg.STC.get())
      return IsSelfcheckAllowed(Opcode, SelfcheckRVV);

    const auto *RVSelfcheckTgtCfg =
        static_cast<const RISCVSelfcheckTargetConfig *>(SelfcheckCfg.STC.get());

    bool SelfcheckRVVEnabled = RVSelfcheckTgtCfg->SelfcheckRVVEnabled.value_or(
        SelfcheckRVV.getValue());
    return IsSelfcheckAllowed(Opcode, SelfcheckRVVEnabled);
  }

  bool isAtomicMemInstr(const MCInstrDesc &InstrDesc) const override {
    return isAtomicAMO(InstrDesc.getOpcode()) ||
           isScInstr(InstrDesc.getOpcode()) || isLrInstr(InstrDesc.getOpcode());
  }

  // "Vector" here means multiple access instruction
  bool isVectorInstr(const MCInstrDesc &InstrDesc) const override {
    return isRVV(InstrDesc.getOpcode()) &&
           !isRVVWholeRegLoadStore(InstrDesc.getOpcode());
  }

  Error
  hasMandatoryTargetFeaturesForSMC(const MCSubtargetInfo &SI) const override {
    if (!checkOpcodeSupported(RISCV::FENCE_I, SI))
      return createStringError(
          inconvertibleErrorCode(),
          "SMC generation required Zifencei extension to be enabled");
    return Error::success();
  }

  bool isUnsupportedForSMC(const MCInstrDesc &InstrDesc) const override {
    return isRVV(InstrDesc.getOpcode());
  }

  bool isDivOpcode(unsigned Opcode) const override {
    return Opcode == RISCV::DIV;
  }

  bool requiresCustomGeneration(const MCInstrDesc &InstrDesc) const override {
    return false;
  }

  bool needsLowering(const MCInstrDesc &InstrDesc) const override {
    return InstrDesc.getOpcode() == RISCV::PseudoSnippyCM_JT;
  }

  bool
  canBeGeneratedAsCommonInstr(const MCInstrDesc &InstrDesc) const override {
    // Zcmp poprets generated separately in RISCVZcmpPopretCombine pass
    return !isZcmpPopret(InstrDesc.getOpcode());
  }

  void getEncodedMCInstr(const MachineInstr *MI, const MCCodeEmitter &MCCE,
                         AsmPrinter &AP, const MCSubtargetInfo &STI,
                         SmallVector<char> &OutBuf) const override {
    MCInst OutInst;
    lowerRISCVMachineInstrToMCInst(AP, MI, OutInst);

    SmallVector<MCFixup> Fixups;
    MCCE.encodeInstruction(OutInst, OutBuf, Fixups, STI);
  }

  void generateCustomInst(
      const MCInstrDesc &InstrDesc,
      planning::InstructionGenerationContext &InstrGenCtx,
      ArrayRef<planning::PreselectedOpInfo> Preselected) const override {
    assert(requiresCustomGeneration(InstrDesc));
    llvm_unreachable("Not used at the moment");
  }

  std::unique_ptr<SnippyOperandGenerator>
  createOperandGenerator(planning::InstructionGenerationContext &IGC,
                         const MCInstrDesc &InstrDesc) const override {
    return nullptr;
  }

  void lowerInstruction(InstructionGenerationContext &IGC,
                        MachineInstr &MI) const override {
    assert(needsLowering(MI.getDesc()));
    const auto Opcode = MI.getDesc().getOpcode();
    const auto &State = IGC.ProgCtx.getLLVMState();
    auto &II = State.getInstrInfo();
    const auto OpcodeName = II.getName(Opcode);
    switch (Opcode) {
    case RISCV::PseudoSnippyCM_JT:
      return expandPseudoCM_JT(IGC, MI);
    default:
      std::string ErrorMessage =
          ("Unexpected opcode '" + OpcodeName + "' in " + __func__).str();
      llvm_unreachable(ErrorMessage.c_str());
    }
  }

  // From RISC-V spec v2.2:
  //     All branch instructions use the B-type instruction format. The 12-bit
  //     B-immediate encodes signed offsets in multiples of 2, and is added to
  //     the current pc to give the target address.
  static constexpr unsigned kMaxBranchDst = 1 << 13;
  // Max branch destination modulo
  static constexpr unsigned kMaxBranchDstMod = (kMaxBranchDst - 2) / 2;
  // Same for compressed branches
  static constexpr unsigned kMaxCompBranchDst = 1 << 9;
  // Max branch destination modulo
  static constexpr unsigned kMaxCompBranchDstMod = (kMaxCompBranchDst - 2) / 2;
  // Same for unconditional branches
  static constexpr unsigned kMaxJumpDst = 1 << 22;
  // Max branch destination modulo
  static constexpr unsigned kMaxJumpDstMod = (kMaxJumpDst - 2) / 2;

  unsigned getMaxInstrSize() const override { return kMaxSupportedInstrSize; }

  std::set<unsigned>
  getPossibleInstrsSize(const TargetSubtargetInfo &STI) const override {
    const auto &ST = static_cast<const RISCVSubtarget &>(STI);
    bool STSupportsCompressed = ST.hasStdExtC() || ST.hasStdExtZca() ||
                                ST.hasStdExtZcb() || ST.hasStdExtZcd() ||
                                ST.hasStdExtZce() || ST.hasStdExtZcf();
    if (STSupportsCompressed)
      return {kCompressedInstrSize, kMaxSupportedInstrSize};
    return {kMaxSupportedInstrSize};
  }

  unsigned getMaxBranchDstMod(unsigned Opcode) const override {
    return isCompressedBranch(Opcode) ? kMaxCompBranchDstMod : kMaxBranchDstMod;
  }

  MachineBasicBlock *
  getBranchDestination(const MachineInstr &Branch) const override {
    assert(Branch.isBranch() && "Only branches expected");
    auto DestBBOpNum = Branch.getNumExplicitOperands() - 1;
    auto &DestOp = Branch.getOperand(DestBBOpNum);
    if (!DestOp.isMBB())
      return nullptr;
    return DestOp.getMBB();
  }
  bool branchDestinationIsMBB(const MachineInstr &Branch) const {
    assert(Branch.isBranch());
    auto DestBBOpNum = Branch.getNumExplicitOperands() - 1;
    return Branch.getOperand(DestBBOpNum).isMBB();
  }

  bool mayBeScheduled(const MachineInstr &MI) const override {
    if (MI.isTerminator())
      return false;
    if (checkMetadata(MI, SnippyMetadata::Bundle) &&
        !checkMetadata(MI, SnippyMetadata::Support))
      return false;
    if (MI.hasUnmodeledSideEffects() || (MI.getOpcode() == RISCV::AUIPC)) {
      LLVM_DEBUG(reportSchedulingBarrier(MI, dbgs()));
      return false;
    }
    if (MI.getOpcode() == RISCV::PseudoNOP)
      return false;

    auto Opcode = MI.getOpcode();
    if (MI.isCall() || isRVV(Opcode) || snippy::isFloatingPoint(Opcode)) {
      LLVM_DEBUG(
          reportSchedulingBarrier</* StrictBarrier */ false>(MI, dbgs()));
      return false;
    }

    const auto *MBB = MI.getParent();
    assert(MBB);
    if (std::next(MI.getIterator()) == MBB->end())
      return false;

    return true;
  }

  MachineInstr *generateCM_JT(InstructionGenerationContext &IGC,
                              MachineBasicBlock &Target) const {
    assert(IGC.getSubtarget<RISCVSubtarget>().hasStdExtZcmt());
    const auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &OpcodeCache = ProgCtx.getOpcodeCache();
    auto Opcode = RISCV::CM_JT;
    const MCInstrDesc *MIDesc = OpcodeCache.desc(Opcode);
    assert(MIDesc != nullptr);

    auto OperandType = MIDesc->operands()[0].OperandType;
    StridedImmediate ImmLimits(
        /* MinIn */ 0,
        /* MaxIn */ APInt::getMaxValue(/* numBits */ 32).getZExtValue(),
        /* StrideIn */ 1);
    auto Index =
        genImmOperandForOpcode(Opcode, /* ImmediateHistogramSequence */ nullptr,
                               OperandType, ImmLimits, State);
    assert(Index <= 31); // 5 bits for immediate
    auto RP = IGC.pushRegPool();
    const auto &RI = State.getRegInfo();
    auto TmpReg =
        getNonZeroReg("tmp register to store address of BasicBlock to "
                      "jmp table (zcmt extension)",
                      RI, *RP, IGC.MBB);

    loadBBAddress(IGC, TmpReg, Target);
    prepareJmpTable(IGC, Index, TmpReg);
    auto &Ctx = State.getCtx();
    const auto &InstrInfo = IGC.ProgCtx.getLLVMState().getInstrInfo();

    return getMainInstBuilder(*this, IGC.MBB, IGC.Ins, Ctx,
                              InstrInfo.get(Opcode))
        .addImm(Index);
  }

  void expandPseudoCM_JT(InstructionGenerationContext &IGC,
                         MachineInstr &MI) const {
    auto *TargetBB = getBranchDestination(MI);
    assert(TargetBB);
    generateCM_JT(IGC, *TargetBB);
    MI.eraseFromParent();
  }

  MachineInstr &insertIndirectJump(InstructionGenerationContext &IGC,
                                   MachineBasicBlock &TBB,
                                   unsigned Opcode) const override {
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &InstrInfo = State.getInstrInfo();
    [[maybe_unused]] auto &BranchDesc = InstrInfo.get(Opcode);
    auto &MBB = IGC.MBB;
    const auto OpcodeName = InstrInfo.getName(Opcode);
    switch (Opcode) {
    case RISCV::PseudoC_JRB:
      assert(BranchDesc.operands()[0].OperandType == MCOI::OPERAND_REGISTER);
      TBB.setMachineBlockAddressTaken();
      return *getMainInstBuilder(*this, MBB, IGC.Ins,
                                 MBB.getParent()->getFunction().getContext(),
                                 InstrInfo.get(RISCV::PseudoSnippyC_JRB))
                  .addMBB(&TBB)
                  .getInstr();
    case RISCV::PseudoSnippyCM_JT:
      return *getMainInstBuilder(*this, MBB, IGC.Ins,
                                 MBB.getParent()->getFunction().getContext(),
                                 InstrInfo.get(RISCV::PseudoSnippyCM_JT))
                  .addMBB(&TBB)
                  .getInstr();
    default:
      snippy::fatal("Indirect branch with opcode '" + OpcodeName +
                    "' is not supported");
    }
  }

  MachineBasicBlock *generateBranch(InstructionGenerationContext &IGC,
                                    const MCInstrDesc &InstrDesc,
                                    MachineBasicBlock *Dst) const override {
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto RP = IGC.pushRegPool();
    auto &MBB = IGC.MBB;
    auto *MF = MBB.getParent();
    auto *NextMBB = [&]() {
      if (Dst)
        return Dst;
      auto *NewMBB = createMachineBasicBlock(*MF);
      MF->insert(++MachineFunction::iterator(&MBB), NewMBB);
      NewMBB->transferSuccessorsAndUpdatePHIs(&MBB);
      return NewMBB;
    }();
    MBB.addSuccessor(NextMBB);

    auto Opcode = InstrDesc.getOpcode();
    const auto &InstrInfo = State.getInstrInfo();
    const auto &BranchDesc = InstrInfo.get(Opcode);
    if (BranchDesc.isUnconditionalBranch()) {
      const auto *RVInstrInfo =
          State.getSubtarget<RISCVSubtarget>(*MF).getInstrInfo();
      RVInstrInfo->insertUnconditionalBranch(MBB, NextMBB, DebugLoc());
      return NextMBB;
    }
    if (BranchDesc.isIndirectBranch()) {
      insertIndirectJump(IGC, *NextMBB, Opcode);
      return NextMBB;
    }

    const auto &RegInfo = State.getRegInfo();
    auto MIB = getMainInstBuilder(*this, MBB, MBB.end(),
                                  MBB.getParent()->getFunction().getContext(),
                                  BranchDesc);
    const auto &MCRegClass =
        RegInfo.getRegClass(BranchDesc.operands()[0].RegClass);
    auto FirstReg = RP->getAvailableRegister("for branch condition", RegInfo,
                                             MCRegClass, MBB);
    MIB.addReg(FirstReg);
    if (!isCompressedBranch(Opcode)) {
      unsigned SecondReg = RP->getAvailableRegister("for branch condition",
                                                    RegInfo, MCRegClass, MBB);
      MIB.addReg(SecondReg);
    }
    MIB.addMBB(NextMBB);

    insertFallbackBranch(MBB, *NextMBB, State);
    return NextMBB;
  }

  bool fitsCompressedBranch(unsigned Distance) const {
    return Distance <= kMaxCompBranchDstMod;
  }

  bool fitsBranch(unsigned Distance) const {
    return Distance <= kMaxBranchDstMod;
  }

  bool fitsJump(unsigned Distance) const { return Distance <= kMaxJumpDstMod; }

  void insertFallbackBranch(MachineBasicBlock &From, MachineBasicBlock &To,
                            const LLVMState &State) const override {
    const auto &InstrInfo = State.getInstrInfo();
    getSupportInstBuilder(*this, From, From.end(),
                          From.getParent()->getFunction().getContext(),
                          InstrInfo.get(RISCV::PseudoBR))
        .addMBB(&To);
  }
  bool replaceBranchDest(MachineInstr &Branch,
                         MachineBasicBlock::iterator To) const override {
    assert(Branch.isBranch());
    auto DestOpIdx = Branch.getNumExplicitOperands() - 1;
    Branch.removeOperand(DestOpIdx);
    auto *Symbol = To->getPreInstrSymbol();
    assert(Symbol);
    auto NewDestOperand = MachineOperand::CreateMCSymbol(Symbol);
    Branch.addOperand(NewDestOperand);
    return true;
  }

  bool replaceBranchDest(MachineInstr &Branch,
                         MachineBasicBlock &NewDestMBB) const override {
    auto ShouldReplaceSuccessor = branchDestinationIsMBB(Branch);
    MachineBasicBlock *OldDestBB = nullptr;
    if (ShouldReplaceSuccessor) {
      OldDestBB = getBranchDestination(Branch);
      if (OldDestBB == &NewDestMBB)
        return false;
    }
    assert(Branch.getNumExplicitOperands() >= 1);
    auto DestBBOpNum = Branch.getNumExplicitOperands() - 1;
    Branch.removeOperand(DestBBOpNum);

    auto NewDestOperand = MachineOperand::CreateMBB(&NewDestMBB);
    Branch.addOperand(NewDestOperand);

    if (!ShouldReplaceSuccessor)
      return true;
    assert(OldDestBB);
    auto *BranchBB = Branch.getParent();
    assert(BranchBB);
    if (Branch.isConditionalBranch()) {
      auto &FallbackBranch = *Branch.getNextNode();
      assert(FallbackBranch.isBranch());
      auto *FallbackDestMBB = getBranchDestination(FallbackBranch);
      if (FallbackDestMBB != OldDestBB)
        BranchBB->replaceSuccessor(OldDestBB, &NewDestMBB);
      else
        BranchBB->addSuccessor(&NewDestMBB);
    } else {
      BranchBB->replaceSuccessor(OldDestBB, &NewDestMBB);
    }

    return true;
  }

  bool replaceBranchDest(MachineBasicBlock &BranchMBB,
                         MachineBasicBlock &OldDestMBB,
                         MachineBasicBlock &NewDestMBB) const override {
    if (&OldDestMBB == &NewDestMBB)
      return false;

    auto NewDestOperand = MachineOperand::CreateMBB(&NewDestMBB);
    for (auto &Branch : BranchMBB.terminators()) {
      auto BranchDestMBB = getBranchDestination(Branch);
      if (BranchDestMBB != &OldDestMBB)
        continue;
      auto DestBBOpNum = Branch.getNumExplicitOperands() - 1;
      Branch.removeOperand(DestBBOpNum);
      Branch.addOperand(NewDestOperand);
    }

    BranchMBB.replaceSuccessor(&OldDestMBB, &NewDestMBB);

    return true;
  }

  SmallVector<unsigned>
  getImmutableRegs(const MCRegisterClass &MCRegClass) const override {
    SmallVector<unsigned> ImmutableRegsNums;
    if (MCRegClass.contains(RISCV::X0))
      return {RISCV::X0};
    return {};
  }

  /// If target supports compressed instructions return GPRC, use GPR either
  const MCRegisterClass &
  getMCRegClassForBranch(SnippyProgramContext &ProgCtx,
                         const MachineInstr &Instr) const override {
    assert(Instr.isBranch() && "Branch expected");
    auto OpsInfo = Instr.getDesc().operands();
    auto *RegOperand =
        std::find_if(OpsInfo.begin(), OpsInfo.end(), [](const auto &OpInfo) {
          return OpInfo.OperandType == MCOI::OperandType::OPERAND_REGISTER;
        });
    assert(RegOperand != OpsInfo.end() &&
           "All supported branches expected to have at least one register "
           "operand");
    auto &State = ProgCtx.getLLVMState();
    auto &RI = State.getRegInfo();
    auto RCID = RegOperand->RegClass;
    if (RCID == RISCV::GPRCRegClassID ||
        !State.getSubtarget<RISCVSubtarget>(*Instr.getParent()->getParent())
             .hasStdExtC())
      return RI.getRegClass(RCID);

    auto CompressionMode = LoopControlLogicCompression.getValue();
    if (CompressionMode == LoopControlLogicCompressionMode::Off)
      return RI.getRegClass(RISCV::GPRNoGPRCRegClassID);

    constexpr auto MinNumOfBranchGPRC = 2;
    auto *MBB = Instr.getParent();
    assert(MBB);
    const auto &RP = ProgCtx.getRegisterPoolView();
    auto NAvailableRegs =
        RP.getNumAvailable(RI.getRegClass(RISCV::GPRCRegClassID), *MBB);
    if (CompressionMode == LoopControlLogicCompressionMode::On &&
        NAvailableRegs >= MinNumOfBranchGPRC)
      return RI.getRegClass(RISCV::GPRCRegClassID);

    return RI.getRegClass(RISCV::GPRRegClassID);
  }

  /// RISCV Loops:
  ///
  /// If loop-counters: random-init is set, we have an Offset for
  /// register values. Only zero Offset is supported for C_BNEZ.
  /// If loop-counters: random-stride is set, we have a StrideOffset for
  /// register values.
  /// * BEQ, C_BEQZ:
  ///   -- Init --
  ///     Stride = 1 (= StrideOffset)
  ///     CounterReg = 0 (Offset)
  ///   -- Latch --
  ///     CounterReg += Stride
  ///     LimitReg = Offset + StrideOffset * NIter - 1
  ///     LimitReg = SLT LimitReg, CounterReg
  ///   -- Branch --
  ///     BEQ LimitReg, X0
  ///     C_BEQZ LimitReg
  ///
  /// * BNE, C_BNEZ:
  ///   -- Init --
  ///     Stride = 1 (= StrideOffset)
  ///     LimitReg = 0 (= Offset)
  ///     CounterReg = NIter (= NIter * Stride + Offset)
  ///   -- Latch --
  ///     CounterReg -= Stride
  ///   -- Branch --
  ///     BNE CounterReg, LimitReg
  ///     C_BNEZ CounterReg
  ///
  /// * BLT, BLTU:
  ///   -- Init --
  ///     Stride = 1 (= StrideOffset)
  ///     LimitReg = NIter (= NIter * Stride + Offset)
  ///     CounterReg = 0 (= Offset)
  ///   -- Latch --
  ///     CounterReg += Stride
  ///   -- Branch --
  ///     BLT CounterReg, LimitReg
  ///     BLTU CounterReg, LimitReg
  ///
  /// * BGE, BGEU:
  ///   -- Init --
  ///     Stride = 1 (= StrideOffset)
  ///     LimitReg = 0 (= Offset)
  ///     CounterReg = NIter (= NIter * Stride + Offset)
  ///   -- Latch --
  ///     CounterReg -= Stride
  ///   -- Branch --
  ///     BGE CounterReg, LimitReg
  ///     BGEU CounterReg, LimitReg

  MachineInstr &
  updateLoopBranch(MachineInstr &Branch, const MCInstrDesc &InstrDesc,
                   ArrayRef<Register> ReservedRegs) const override {
    assert(Branch.isBranch() && "Branch expected");
    auto *BranchMBB = Branch.getParent();
    auto *DestBB = getBranchDestination(Branch);
    assert(DestBB);
    auto Opcode = Branch.getOpcode();
    bool EqBranch = isEqBranch(Opcode);
    assert((!EqBranch || ReservedRegs.size() == MaxNumOfReservedRegsForLoop) &&
           "Equal branches expected to have two reserved registers");

    auto FirstReg =
        EqBranch ? ReservedRegs[LimitRegIdx] : ReservedRegs[CounterRegIdx];
    auto NewBranch =
        getMainInstBuilder(*this, *BranchMBB, Branch,
                           BranchMBB->getParent()->getFunction().getContext(),
                           InstrDesc)
            .addReg(FirstReg);
    if (!isCompressedBranch(Opcode)) {
      auto SecondReg = EqBranch ? RISCV::X0 : ReservedRegs[LimitRegIdx];
      NewBranch.addReg(SecondReg);
    }
    NewBranch.addMBB(DestBB);

    return *NewBranch.getInstr();
  }

  unsigned
  getNumRegsForLoopBranch(const MCInstrDesc &BranchDesc) const override {
    assert(BranchDesc.isBranch() && "Branch expected");
    auto Opcode = BranchDesc.getOpcode();
    bool EqBranch = isEqBranch(Opcode);

    auto FilterOpReg = [](const auto &OpInfo) {
      return OpInfo.OperandType == MCOI::OperandType::OPERAND_REGISTER;
    };
    unsigned NumRegsToReserv =
        EqBranch ? MaxNumOfReservedRegsForLoop
                 : count_if(BranchDesc.operands(), FilterOpReg);

    assert((NumRegsToReserv >= MinNumOfReservedRegsForLoop) &&
           (NumRegsToReserv <= MaxNumOfReservedRegsForLoop) &&
           "Only branches with one or two register operands are expected for "
           "RISC-V");

    return NumRegsToReserv;
  }

  unsigned getInstrSize(const MachineInstr &Inst,
                        LLVMState &State) const override {
    auto &RISCVSTI =
        State.getSubtarget<RISCVSubtarget>(*Inst.getParent()->getParent());
    auto *RISCVII = RISCVSTI.getInstrInfo();
    assert(RISCVII);
    return RISCVII->getInstSizeInBytes(Inst);
  }

  LoopType getLoopType(MachineInstr &Branch) const override {
    switch (Branch.getOpcode()) {
    case RISCV::BEQ:
    case RISCV::C_BEQZ:
    case RISCV::BLT:
    case RISCV::BLTU:
      return LoopType::UpCount;
    case RISCV::BNE:
    case RISCV::C_BNEZ:
    case RISCV::BGE:
    case RISCV::BGEU:
      return LoopType::DownCount;
    default:
      llvm_unreachable("Unsupported branch type");
    }
  }

  uint64_t getMaxGenValueForRegs(InstructionGenerationContext &IGC,
                                 const Branchegram &Branches,
                                 ArrayRef<Register> ReservedRegs) const {
    auto &ProgCtx = IGC.ProgCtx;
    const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
    auto VLEN =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>().getVLEN();
    auto CounterReg = ReservedRegs[CounterRegIdx];
    auto MaxCounterRegVal =
        RISCVRegisterState::getMaxRegValueForSize(ST, CounterReg.id(), VLEN);
    if (ReservedRegs.size() == 1)
      return MaxCounterRegVal;

    auto LimitReg = ReservedRegs[LimitRegIdx];
    auto MaxLimitRegVal =
        RISCVRegisterState::getMaxRegValueForSize(ST, LimitReg, VLEN);
    return std::min(MaxCounterRegVal, MaxLimitRegVal);
  }

  using WarnDataPair = std::pair<std::optional<SnippyDiagnosticInfo>, unsigned>;

  static WarnDataPair
  getRandLoopCounterInitValue(InstructionGenerationContext &IGC, unsigned NIter,
                              const Branchegram &Branches,
                              ArrayRef<Register> ReservedRegs,
                              unsigned MaxCounterVal) {
    if (!Branches.isRandomCountersInitRequested())
      return {std::nullopt, 0u};

    auto [MinRegOpt, MaxRegOpt] = Branches.LoopCounters.InitRange.value();
    auto Min = MinRegOpt.value_or(0);
    // We need to handle the case when our counter may overflows during the
    // iteration.
    auto BoundaryVal = MaxCounterVal - NIter;
    auto UnsafeMax = MaxRegOpt.value_or(MaxCounterVal);
    auto Max = std::min(UnsafeMax, BoundaryVal);
    if (Max < Min)
      return {
          SnippyDiagnosticInfo(
              "The range of values for initializing loop "
              "counters conflicts with the number of iterations (overflow is "
              "possible)",
              "The loop counters will be initialized with the closest possible "
              "number to the specified minimum value of the range.",
              llvm::DS_Warning, WarningName::LoopCounterOutOfRange),
          Max};
    return {std::nullopt, RandEngine::genInRangeInclusive(Min, Max)};
  }

  static WarnDataPair getRandLoopCounterStrideValue(
      InstructionGenerationContext &IGC, const Branchegram &Branches,
      ArrayRef<Register> ReservedRegs, unsigned RegRandOffset, unsigned NIter,
      unsigned MaxCounterVal) {
    if (!Branches.isRandomCountersStrideRequested())
      return {std::nullopt, 1u};

    auto IncOpcode = getIncOpcodeForLoopCounter(IGC);
    unsigned MaxImmVal = maxIntN(getImmSizeInBits(IncOpcode));
    auto [MinStrideOpt, MaxStrideOpt] =
        Branches.LoopCounters.StrideRange.value();
    unsigned Min = std::min(MinStrideOpt.value_or(1), MaxImmVal);
    unsigned Max = std::min(MaxStrideOpt.value_or(MaxImmVal), MaxImmVal);
    // We need to handle the case where the specified range is outside the valid
    // range for the immediate of a loop counter increment instruction. We also
    // need to handle the case when our counter may overflows during the
    // iteration.
    auto BoundaryVal = MaxCounterVal - RegRandOffset;
    auto IsOverflowPossible = Max * NIter > BoundaryVal;
    if ((MinStrideOpt.has_value() && MinStrideOpt.value() > MaxImmVal) ||
        (MaxStrideOpt.has_value() && MaxStrideOpt.value() > MaxImmVal) ||
        IsOverflowPossible) {
      if (IsOverflowPossible)
        Max = std::max(1u, BoundaryVal / NIter);
      if (Max < Min)
        Min = 1;
      return {SnippyDiagnosticInfo(
                  llvm::formatv(
                      "The stride range is now limited to '[{0}, {1}]' to "
                      "prevent overflow errors. Try reducing one of the "
                      "following: the value "
                      "range for loop counter initialization, the value range "
                      "for the stride, or the number of iterations.",
                      Min, Max),
                  llvm::DS_Warning, WarningName::LoopStrideOutOfRange),
              RandEngine::genInRangeInclusive(Min, Max)};
    }
    assert(Max >= Min);
    return {std::nullopt, RandEngine::genInRangeInclusive(Min, Max)};
  }

  LoopCounterInitResult insertLoopInit(InstructionGenerationContext &IGC,
                                       MachineInstr &Branch,
                                       const Branchegram &Branches,
                                       ArrayRef<Register> ReservedRegs,
                                       unsigned NIter) const override {
    assert(Branch.isBranch() && "Branch expected");
    assert((ReservedRegs.size() != MaxNumOfReservedRegsForLoop ||
            ReservedRegs[CounterRegIdx] != ReservedRegs[LimitRegIdx]) &&
           "Counter and Limit registers expected to be different");

    auto CounterReg = ReservedRegs[CounterRegIdx];
    auto MaxCounterVal = getMaxGenValueForRegs(IGC, Branches, ReservedRegs);
    auto [InitDiag, RegRandOffset] = getRandLoopCounterInitValue(
        IGC, NIter, Branches, ReservedRegs, MaxCounterVal);
    auto [StrideDiag, RegRandStride] = getRandLoopCounterStrideValue(
        IGC, Branches, ReservedRegs, RegRandOffset, NIter, MaxCounterVal);
    switch (Branch.getOpcode()) {
    case RISCV::BEQ:
    case RISCV::C_BEQZ: {
      auto StartCounterRegVal = RegRandOffset;
      writeValueToReg(
          IGC, APInt(getRegBitWidth(CounterReg, IGC), StartCounterRegVal),
          CounterReg);
      break;
    }
    case RISCV::BNE: {
      auto StartCounterRegVal = NIter * RegRandStride + RegRandOffset;
      writeValueToReg(
          IGC, APInt(getRegBitWidth(CounterReg, IGC), StartCounterRegVal),
          CounterReg);
      auto LimitReg = ReservedRegs[LimitRegIdx];
      auto LimitRegVal = RegRandOffset;
      writeValueToReg(IGC, APInt(getRegBitWidth(LimitReg, IGC), LimitRegVal),
                      LimitReg);
      break;
    }
    case RISCV::C_BNEZ: {
      auto StartCounterRegVal = NIter * RegRandStride;
      writeValueToReg(
          IGC, APInt(getRegBitWidth(CounterReg, IGC), StartCounterRegVal),
          CounterReg);
      assert(
          (ReservedRegs.size() == MinNumOfReservedRegsForLoop) &&
          "In RISC-V for compressed branch C_BNEZ only one register CounterReg "
          "expected to be reserved for loop");
      RegRandOffset = 0;
      break;
    }
    case RISCV::BLT:
    case RISCV::BLTU: {
      auto StartCounterRegVal = RegRandOffset;
      writeValueToReg(
          IGC, APInt(getRegBitWidth(CounterReg, IGC), StartCounterRegVal),
          CounterReg);
      auto LimitReg = ReservedRegs[LimitRegIdx];
      auto LimitRegVal = NIter * RegRandStride + RegRandOffset;
      writeValueToReg(IGC, APInt(getRegBitWidth(LimitReg, IGC), LimitRegVal),
                      LimitReg);
      break;
    }
    case RISCV::BGE:
    case RISCV::BGEU: {
      auto StartCounterRegVal = NIter * RegRandStride + RegRandOffset;
      writeValueToReg(
          IGC, APInt(getRegBitWidth(CounterReg, IGC), StartCounterRegVal),
          CounterReg);
      auto LimitReg = ReservedRegs[LimitRegIdx];
      auto LimitRegVal = RegRandOffset + 1;
      writeValueToReg(IGC, APInt(getRegBitWidth(LimitReg, IGC), LimitRegVal),
                      LimitReg);
      break;
    }
    default:
      llvm_unreachable("Unsupported branch type");
    }
    return {InitDiag, StrideDiag,
            APInt(getRegBitWidth(CounterReg, IGC), RegRandOffset),
            APInt(getRegBitWidth(CounterReg, IGC), RegRandStride)};
  }

  LoopCounterInsertionResult insertLoopCounter(
      InstructionGenerationContext &IGC, MachineInstr &Branch,
      ArrayRef<Register> ReservedRegs, unsigned NIter,
      RegToValueType &ExitingValues,
      const LoopCounterInitResult &CounterInitInfo) const override {
    assert(Branch.isBranch() && "Branch expected");
    assert((ReservedRegs.size() != MaxNumOfReservedRegsForLoop ||
            ReservedRegs[CounterRegIdx] != ReservedRegs[LimitRegIdx]) &&
           "Counter and limit registers expected to be different");
    assert(NIter);

    auto Pos = IGC.Ins;
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &MBB = *Pos->getParent();
    const auto &InstrInfo = State.getInstrInfo();
    APInt MinCounterVal;
    auto ADDIOp = getIncOpcodeForLoopCounter(IGC);

    auto RegCounterOffset = CounterInitInfo.MinCounterVal.getZExtValue();
    auto CounterReg = ReservedRegs[CounterRegIdx];

    switch (Branch.getOpcode()) {
    case RISCV::BEQ:
    case RISCV::C_BEQZ: {
      auto LimitReg = ReservedRegs[LimitRegIdx];
      getSupportInstBuilder(*this, MBB, Pos,
                            MBB.getParent()->getFunction().getContext(),
                            InstrInfo.get(ADDIOp))
          .addReg(CounterReg, RegState::Define)
          .addReg(CounterReg)
          .addImm(CounterInitInfo.StrideVal.getZExtValue());
      // Since we have only two reserved registers for the loop, we have to
      // update the boundary value for the CounterReg at each iteration, which
      // we write into the LimitReg.
      writeValueToReg(
          IGC,
          APInt(getRegBitWidth(CounterReg, IGC),
                RegCounterOffset +
                    CounterInitInfo.StrideVal.getZExtValue() * NIter - 1),
          LimitReg);

      getSupportInstBuilder(*this, MBB, Pos,
                            MBB.getParent()->getFunction().getContext(),
                            InstrInfo.get(RISCV::SLT))
          .addReg(LimitReg, RegState::Define)
          .addReg(LimitReg)
          .addReg(CounterReg);
      ExitingValues[CounterReg] = APInt(
          getRegBitWidth(CounterReg, IGC),
          RegCounterOffset + CounterInitInfo.StrideVal.getZExtValue() * NIter);
      MinCounterVal =
          APInt(getRegBitWidth(LimitReg, IGC), RegCounterOffset + 1);
      ExitingValues[LimitReg] = APInt(getRegBitWidth(LimitReg, IGC), 1);
      break;
    }
    case RISCV::C_BNEZ:
      assert(RegCounterOffset == 0 &&
             "C_BNEZ is not supported with non zero value of the loop counter");
      [[fallthrough]];
    case RISCV::BNE:
      getSupportInstBuilder(*this, MBB, Pos,
                            MBB.getParent()->getFunction().getContext(),
                            InstrInfo.get(ADDIOp))
          .addReg(CounterReg, RegState::Define)
          .addReg(CounterReg)
          .addImm(-CounterInitInfo.StrideVal.getSExtValue());
      ExitingValues[CounterReg] =
          APInt(getRegBitWidth(CounterReg, IGC), RegCounterOffset);
      MinCounterVal = APInt(getRegBitWidth(CounterReg, IGC), RegCounterOffset);
      break;
    case RISCV::BLT:
    case RISCV::BLTU:
      getSupportInstBuilder(*this, MBB, Pos,
                            MBB.getParent()->getFunction().getContext(),
                            InstrInfo.get(ADDIOp))
          .addReg(CounterReg, RegState::Define)
          .addReg(CounterReg)
          .addImm(CounterInitInfo.StrideVal.getZExtValue());
      ExitingValues[CounterReg] =
          APInt(getRegBitWidth(CounterReg, IGC), RegCounterOffset + NIter);
      MinCounterVal =
          APInt(getRegBitWidth(CounterReg, IGC), RegCounterOffset + 1);
      break;
    case RISCV::BGE:
    case RISCV::BGEU:
      getSupportInstBuilder(*this, MBB, Pos,
                            MBB.getParent()->getFunction().getContext(),
                            InstrInfo.get(ADDIOp))
          .addReg(CounterReg, RegState::Define)
          .addReg(CounterReg)
          .addImm(-CounterInitInfo.StrideVal.getSExtValue());
      ExitingValues[CounterReg] =
          APInt(getRegBitWidth(CounterReg, IGC), RegCounterOffset);
      MinCounterVal = APInt(getRegBitWidth(CounterReg, IGC), RegCounterOffset);
      break;
    default:
      llvm_unreachable("Unsupported branch type");
    }

    return {std::nullopt, NIter, MinCounterVal};
  }

  // * 1 or 2 instructions for init
  // * Fallback branch for preheader
  // * 1 or 2 instructions for latch
  static constexpr auto kOverheadPerLoop = 4;

  unsigned getLoopOverhead() const override { return kOverheadPerLoop; }

  void
  generateCallToMemInitRoutine(InstructionGenerationContext &IGC,
                               size_t SectionStart, size_t SectionSize,
                               MemorySeedTy Seed,
                               const Function &ExternalGenFunc) const override {
    initRegsForRandFuncCall(IGC, SectionStart, SectionSize, Seed);
    auto *MM = getMetadataMark(IGC.ProgCtx.getLLVMState().getCtx(),
                               SnippyMetadata::Support);
    generateCall(IGC, ExternalGenFunc, MM, /*Opcode=*/std::nullopt,
                 IGC.ProgCtx.getReturnAddress(), /*CalleeNodeId=*/0);
  }

  // This code should be equal to machine code in
  // generateCallToMemInitRoutine(),
  //  so it is simplified for easier comparison.
  // It is assumed that all registers are GP.
  // MIR code prototype is presented in generateRandomGenFunction() function
  // comments.
  MemInitCallGenResult getSectionStateAfterMemInitRoutine(
      SnippyProgramContext &ProgCtx, const TargetSubtargetInfo &STI,
      size_t SectionSize, MemorySeedTy MemSeed) const override {
    constexpr auto WordSize = 4;
    if (SectionSize % WordSize != 0)
      snippy::fatal("RW section size is not aligned to the word size");
    std::vector<unsigned char> Memory(SectionSize);
    size_t Offset = 0u;
    // This is SplitMix32 algorithm, so values are 32-bit
    auto TmpA = APInt{32, 0u};
    auto TmpB = APInt{32, 0u};
    auto Seed = APInt{32, MemSeed};
    do {
      Seed += 0x9e3779b9;
      TmpA = Seed.lshr(16);
      TmpB = Seed ^ TmpA;
      TmpB *= 0x21f0aaad;
      TmpA = TmpB.lshr(15);
      TmpB = TmpB ^ TmpA;
      TmpB *= 0x735a2d97;
      TmpA = TmpB.lshr(15);
      TmpB = TmpB ^ TmpA;
      storeWordToMem(Memory.begin() + Offset, TmpB.getLimitedValue(UINT32_MAX));
      Offset += WordSize;
    } while (Offset < SectionSize);
    return Memory;
  }

  // Generates function for random sections initialization.
  // This is SplitMix32 algorithm with 32 bit multiplication emulation

  //   uint32_t splitmix32(void) {
  //     seed += 0x9e3779b9;
  //     uint32_t A = seed >> 16;
  //     uint32_t B = seed ^ A;
  //     B *= 0x21f0aaad;
  //     A = B >> 15;
  //     B = B ^ A;
  //     B *= 0x735a2d97;
  //     A = B >> 15;
  //     B = B ^ A;
  //     return B;
  //   }

  // 'Magic' sequences for multiplication emulation were acquired using compiler
  // [riscv32-unknown-linux-gnu-g++ 14.2.0]
  // with flags [-O1 -march=rv32id] and functions:

  // uint32_t mul(uint32_t A) {
  //   return A * 0x21f0aaad;
  // }
  // uint32_t mul(uint32_t A) {
  //   return A * 0x735a2d97;
  // }

  // For 32 bit target the resulting function will be as below.
  // For >32 bit target there will be additional shifts clearing top bits before
  // every SRLI instruction.

  // loop:
  //   li %A 0x9e3779b9
  //   add %Seed %Seed %A
  //   srli %A %Seed 16
  //   xor %B %Seed %A

  //   slli    %A, %B, 10 \
  //   sub     %A, %A, %B  \
  //   slli    %A, %A, 2    \
  //   add     %A, %A, %B    \
  //   slli    %C, %A, 3      \
  //   sub     %C, %C, %A      \
  //   slli    %A, %C, 6        \
  //   sub     %A, %A, %C        MUL %B %B 0x21f0aaad
  //   slli    %C, %A, 7       /
  //   add     %A, %A, %C     /
  //   slli    %A, %A, 2     /
  //   add     %A, %A, %B   /
  //   slli    %A, %A, 2   /
  //   sub     %B, %B, %A /

  //   srli    %A, %B, 15
  //   xor     %B, %B, %A

  //   slli    %C, %B, 10 \
  //   sub     %C, %C, %B  \
  //   slli    %C, %C, 2    \
  //   sub     %C, %C, %B    \
  //   slli    %C, %C, 2      \
  //   sub     %C, %C, %B      \
  //   slli    %A, %C, 3        \
  //   sub     %A, %A, %C        \
  //   slli    %A, %A, 2          \
  //   add     %A, %A, %B          MUL %A %B 0x735a2d97
  //   slli    %A, %A, 2         /
  //   add     %A, %A, %B       /
  //   slli    %A, %A, 2       /
  //   sub     %A, %A, %B     /
  //   slli    %C, %A, 5     /
  //   add     %A, %A, %C   /
  //   slli    %A, %A, 3   /
  //   sub     %A, %A, %B /

  //   slri    %B, %A, 15
  //   xor     %B, %A, %B

  //   add %A, %Offset, %Start
  //   SW  %A, %B, 0x0
  //   ADDI %Offset, %Offset, 4
  //   BLT %Offset, %Size, loop
  //   ret

  void
  generateRandomGenFunction(InstructionGenerationContext &IGC) const override {
    auto &MF = *IGC.MBB.getParent();
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
    auto GPRegSize = ST.getXLen();

    auto *HeaderMBB = createMachineBasicBlock(MF);
    auto *BodyMBB = createMachineBasicBlock(MF);
    MF.push_front(BodyMBB);
    MF.push_front(HeaderMBB);
    HeaderMBB->addSuccessor(BodyMBB);
    auto *ExitMBB = &IGC.MBB;

    BodyMBB->addSuccessor(BodyMBB);
    BodyMBB->addSuccessor(ExitMBB);

    const auto &InstrInfo = State.getInstrInfo();
    const auto &CallRegs = getMemInitRegs(ProgCtx);
    //--header--
    getSupportInstBuilder(*this, *HeaderMBB, HeaderMBB->end(), Ctx,
                          InstrInfo.get(RISCV::LUI))
        .addReg(CallRegs.Offset)
        .addImm(0x0);

#define BUILD_INSTR(instr, reg1, reg2, reg3)                                   \
  do {                                                                         \
    getSupportInstBuilder(*this, *BodyMBB, BodyMBB->end(), Ctx,                \
                          InstrInfo.get(RISCV::instr))                         \
        .addReg(CallRegs.reg1)                                                 \
        .addReg(CallRegs.reg2)                                                 \
        .addReg(CallRegs.reg3);                                                \
  } while (0)

#define BUILD_INSTR_IMM(instr, reg1, reg2, imm)                                \
  do {                                                                         \
    getSupportInstBuilder(*this, *BodyMBB, BodyMBB->end(), Ctx,                \
                          InstrInfo.get(RISCV::instr))                         \
        .addReg(CallRegs.reg1)                                                 \
        .addReg(CallRegs.reg2)                                                 \
        .addImm(imm);                                                          \
  } while (0)

    // =====  BODY  =====
    // increase seed by 0x9e3779b9
    getSupportInstBuilder(*this, *BodyMBB, BodyMBB->end(), Ctx,
                          InstrInfo.get(RISCV::LUI))
        .addReg(CallRegs.TmpA)
        .addImm(0x9e378);
    BUILD_INSTR_IMM(ADDI, TmpA, TmpA, 0x9b9);
    BUILD_INSTR(ADD, Seed, Seed, TmpA);
    // clear all but lower 32 bits
    if (GPRegSize > 32) {
      BUILD_INSTR_IMM(SLLI, Seed, Seed, GPRegSize - 32);
      BUILD_INSTR_IMM(SRLI, Seed, Seed, GPRegSize - 32);
    }
    BUILD_INSTR_IMM(SRLI, TmpA, Seed, 16);
    BUILD_INSTR(XOR, TmpB, Seed, TmpA);
    // multiplication: TmpB = TmpB * 0x21f0aaad:
    BUILD_INSTR_IMM(SLLI, TmpA, TmpB, 10);
    BUILD_INSTR(SUB, TmpA, TmpA, TmpB);
    BUILD_INSTR_IMM(SLLI, TmpA, TmpA, 2);
    BUILD_INSTR(ADD, TmpA, TmpA, TmpB);
    BUILD_INSTR_IMM(SLLI, TmpC, TmpA, 3);
    BUILD_INSTR(SUB, TmpC, TmpC, TmpA);
    BUILD_INSTR_IMM(SLLI, TmpA, TmpC, 6);
    BUILD_INSTR(SUB, TmpA, TmpA, TmpC);
    BUILD_INSTR_IMM(SLLI, TmpC, TmpA, 7);
    BUILD_INSTR(ADD, TmpA, TmpA, TmpC);
    BUILD_INSTR_IMM(SLLI, TmpA, TmpA, 2);
    BUILD_INSTR(ADD, TmpA, TmpA, TmpB);
    BUILD_INSTR_IMM(SLLI, TmpA, TmpA, 2);
    BUILD_INSTR(SUB, TmpB, TmpB, TmpA);
    // end of multiplication
    if (GPRegSize > 32) {
      BUILD_INSTR_IMM(SLLI, TmpB, TmpB, GPRegSize - 32);
      BUILD_INSTR_IMM(SRLI, TmpB, TmpB, GPRegSize - 32);
    }
    BUILD_INSTR_IMM(SRLI, TmpA, TmpB, 15);
    BUILD_INSTR(XOR, TmpB, TmpB, TmpA);
    // multiplication: TmpA = TmpB * 0x735a2d97
    BUILD_INSTR_IMM(SLLI, TmpC, TmpB, 10);
    BUILD_INSTR(SUB, TmpC, TmpC, TmpB);
    BUILD_INSTR_IMM(SLLI, TmpC, TmpC, 2);
    BUILD_INSTR(SUB, TmpC, TmpC, TmpB);
    BUILD_INSTR_IMM(SLLI, TmpC, TmpC, 2);
    BUILD_INSTR(SUB, TmpC, TmpC, TmpB);
    BUILD_INSTR_IMM(SLLI, TmpA, TmpC, 3);
    BUILD_INSTR(SUB, TmpA, TmpA, TmpC);
    BUILD_INSTR_IMM(SLLI, TmpA, TmpA, 2);
    BUILD_INSTR(ADD, TmpA, TmpA, TmpB);
    BUILD_INSTR_IMM(SLLI, TmpA, TmpA, 2);
    BUILD_INSTR(ADD, TmpA, TmpA, TmpB);
    BUILD_INSTR_IMM(SLLI, TmpA, TmpA, 2);
    BUILD_INSTR(SUB, TmpA, TmpA, TmpB);
    BUILD_INSTR_IMM(SLLI, TmpC, TmpA, 5);
    BUILD_INSTR(ADD, TmpA, TmpA, TmpC);
    BUILD_INSTR_IMM(SLLI, TmpA, TmpA, 3);
    BUILD_INSTR(SUB, TmpA, TmpA, TmpB);
    // end of multiplication
    if (GPRegSize > 32) {
      BUILD_INSTR_IMM(SLLI, TmpA, TmpA, GPRegSize - 32);
      BUILD_INSTR_IMM(SRLI, TmpA, TmpA, GPRegSize - 32);
    }
    BUILD_INSTR_IMM(SRLI, TmpB, TmpA, 15);
    BUILD_INSTR(XOR, TmpB, TmpA, TmpB);
    // save to memory:
    BUILD_INSTR(ADD, TmpA, Offset, Start);
    BUILD_INSTR_IMM(SW, TmpB, TmpA, 0x0);
    constexpr auto WordSize = 4;
    BUILD_INSTR_IMM(ADDI, Offset, Offset, WordSize);
    getSupportInstBuilder(*this, *BodyMBB, BodyMBB->end(), Ctx,
                          InstrInfo.get(RISCV::BLT))
        .addReg(CallRegs.Offset)
        .addReg(CallRegs.Size)
        .addMBB(BodyMBB);

#undef BUILD_INSTR
#undef BUILD_INSTR_IMM
  }

  // Used in BlockGenPlanningPass to calculate size limit,
  // as there is no __snippy_random yet.
  // The actual size can be smaller if compressed code is used, and it's almost
  // impossible to predict correct size with compressed instructions.
  unsigned getRandomGenFunctionMaxSize() const override { return 212; }

  std::vector<unsigned>
  getRegListForMemCpyForSMC(InstructionGenerationContext &IGC) const override {
    auto &ProgCtx = IGC.ProgCtx;
    auto RA = ProgCtx.getReturnAddress();
    const auto &State = ProgCtx.getLLVMState();
    const auto &RegInfo = State.getRegInfo();
    const auto &RegClass = RegInfo.getRegClass(RISCV::GPRNoX0RegClassID);

    auto Filter = [&ProgCtx, RA](auto Reg) {
      return Reg == ProgCtx.getStackPointer() || Reg == RA;
    };

    auto RP = IGC.pushRegPool();
    if (ProgCtx.followTargetABI()) {
      std::vector<unsigned> Regs = {RISCV::X10, RISCV::X11, RISCV::X12,
                                    RISCV::X13};
      auto CallerSaved = getCallerSavedRegs(
          *IGC.MBB.getParent(), {regTypeToString(RegType::X).str()});
      for (auto &Reg : Regs) {
        if (!Filter(Reg) &&
            !RP->isReserved(Reg, IGC.MBB, AccessMaskBit::SupportRW)) {
          continue;
        }
        Reg = RP->getAvailableRegister(
            "MemCpy call regs", RegInfo, RegClass, IGC.MBB,
            [&](auto Candidate) {
              return Filter(Candidate) ||
                     !llvm::is_contained(CallerSaved, Candidate) ||
                     llvm::is_contained(Regs, Candidate);
            },
            AccessMaskBit::SupportRW);
      }
      return Regs;
    }
    auto Regs = RP->getNAvailableRegisters("MemCpy call regs", RegInfo,
                                           RegClass, Filter, 4);
    assert(Regs.size() == 4);
    return Regs;
  }

  void generateMemCpyForSMC(MachineFunction &MF,
                            SnippyProgramContext &ProgCtx) const override {
    auto &State = ProgCtx.getLLVMState();

    // FIXME: Probably there is an opportunity to make it faster:
    // f.e substitute with library version, or add runtime checkers
    // for 4/8 allignment, compess?

    const auto &ST = static_cast<const RISCVSubtarget &>(MF.getSubtarget());
    auto &&[LdOpcode, StOpcode, Step] =
        (ST.hasStdExtC())
            ? std::tuple{RISCV::LHU, RISCV::SH, 0x2}
            : std::tuple{ST.getXLen() == 64 ? RISCV::LWU : RISCV::LW, RISCV::SW,
                         0x4};

    auto *EntryMBB = snippy::createMachineBasicBlock(MF);
    MF.push_back(EntryMBB);
    auto *PrehederMBB = snippy::createMachineBasicBlock(MF);
    MF.push_back(PrehederMBB);
    auto *LoopBodyMBB = snippy::createMachineBasicBlock(MF);
    MF.push_back(LoopBodyMBB);
    auto *ExitMBB = snippy::createMachineBasicBlock(MF);
    MF.push_back(ExitMBB);

    EntryMBB->addSuccessor(ExitMBB);
    EntryMBB->addSuccessor(PrehederMBB);
    PrehederMBB->addSuccessor(LoopBodyMBB);
    LoopBodyMBB->addSuccessor(LoopBodyMBB);
    LoopBodyMBB->addSuccessor(ExitMBB);

    const auto &InstrInfo = State.getInstrInfo();

    auto CallRegs = ProgCtx.getSMCManager().getSMCRegList();

    // BGE $x0, $x12, ExitMBB
    BuildMI(*EntryMBB, EntryMBB->end(), MIMetadata(), InstrInfo.get(RISCV::BGE))
        .addReg(RISCV::X0)
        .addReg(CallRegs[2]) // $x12
        .addMBB(ExitMBB);
    // $x12 = ADD $x10, $x12
    BuildMI(*PrehederMBB, PrehederMBB->end(), MIMetadata(),
            InstrInfo.get(RISCV::ADD))
        .addReg(CallRegs[2])  // $x12
        .addReg(CallRegs[0])  // $x10
        .addReg(CallRegs[2]); // $x12
    // $x13 = LBU $x11, 0
    BuildMI(*LoopBodyMBB, LoopBodyMBB->end(), MIMetadata(),
            InstrInfo.get(LdOpcode))
        .addReg(CallRegs[3]) // $x13
        .addReg(CallRegs[1]) // $x11
        .addImm(0x0);
    // $x11 = ADDI $x11, 1
    BuildMI(*LoopBodyMBB, LoopBodyMBB->end(), MIMetadata(),
            InstrInfo.get(RISCV::ADDI))
        .addReg(CallRegs[1]) // $x11
        .addReg(CallRegs[1]) // $x11
        .addImm(Step);
    // SB $x13, $x10, 0
    BuildMI(*LoopBodyMBB, LoopBodyMBB->end(), MIMetadata(),
            InstrInfo.get(StOpcode))
        .addReg(CallRegs[3]) // $x13
        .addReg(CallRegs[0]) // $x10
        .addImm(0x0);
    // $x10 = ADDI $x10, 1
    BuildMI(*LoopBodyMBB, LoopBodyMBB->end(), MIMetadata(),
            InstrInfo.get(RISCV::ADDI))
        .addReg(CallRegs[0]) // $x10
        .addReg(CallRegs[0]) // $x10
        .addImm(Step);
    // BNE $x10, $x12, ExitMBB
    BuildMI(*LoopBodyMBB, LoopBodyMBB->end(), MIMetadata(),
            InstrInfo.get(RISCV::BNE))
        .addReg(CallRegs[0]) // $x10
        .addReg(CallRegs[2]) // $x12
        .addMBB(LoopBodyMBB);
  }

  // Generates function that generates passed memory state in the snippet.
  // Generation result:
  //  ---materialization of addr to %X10---
  //  ---materialization of value to %X11---
  //  SB %X10 %x11 0x0
  void generateMemorytInitializationAtAddresses(
      InstructionGenerationContext &IGC,
      const MemoryMap &Addresses) const override {
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &AllowedRegs = getMemInitRegs(ProgCtx);

    auto RP = IGC.pushRegPool();
    [[maybe_unused]] auto RA = ProgCtx.getReturnAddress();
    assert(!AllowedRegs.contains(RA));
    for (unsigned Reg = RISCV::X0; Reg <= RISCV::X31; ++Reg)
      if (!AllowedRegs.contains(Reg))
        RP->addReserved(Reg);

    for (auto [Addr, Value] : Addresses)
      createStoreToAddr(IGC, Addr, Value, State.getInstrInfo());
  }

  MachineInstr *generateFinalInst(InstructionGenerationContext &IGC,
                                  unsigned LastInstrOpc) const override {
    auto &ProgCtx = IGC.ProgCtx;
    const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
    auto MIB =
        getSupportInstBuilder(*this, IGC.MBB, IGC.Ins,
                              IGC.MBB.getParent()->getFunction().getContext(),
                              InstrInfo.get(LastInstrOpc));
    return MIB;
  }

  std::optional<unsigned>
  findRegisterByName(const StringRef RegName) const override {
    StringRef NumericName = RegName;
    if (NumericName.consume_front_insensitive("f")) {
      unsigned Index = 0;
      if (!NumericName.getAsInteger(10, Index) && Index < 32)
        // Multiple FPR views have the same assembler name.  Snippy register
        // files describe the widest supported architectural FP state.
        return RISCV::F0_D + Index;
    }
    Register Reg = 0;
    Reg = MatchRegisterAltName(RegName);
    if (Reg == RISCV::NoRegister)
      Reg = MatchRegisterName(RegName);
    if (Reg == RISCV::NoRegister)
      return std::nullopt;
    // Zhinx subregisters deliberately have the same assembler names as GPRs.
    // Normalize an ambiguous matcher result to the architectural register;
    // Snippy's configuration and simulator state are expressed in full GPRs.
    if (RISCV::X0_H <= Reg && Reg <= RISCV::X31_H)
      Reg = RISCV::X0 + (Reg - RISCV::X0_H);
    else if (RISCV::X0_W <= Reg && Reg <= RISCV::X31_W)
      Reg = RISCV::X0 + (Reg - RISCV::X0_W);
    return Reg;
  }

  unsigned getSpillAlignmentInBytes(MCRegister Reg,
                                    const LLVMState &State) const override {
    // TODO: return actual minimum alignment of Reg.
    return 16u;
  }

  unsigned getRegBitWidth(MCRegister Reg, SnippyProgramContext &ProgCtx,
                          const TargetSubtargetInfo &SubTgt) const {
    const auto &ST = static_cast<const RISCVSubtarget &>(SubTgt);
    auto VLEN =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>().getVLEN();
    return snippy::getRegBitWidth(ST, Reg, VLEN);
  }

  unsigned getRegBitWidth(MCRegister Reg,
                          InstructionGenerationContext &IGC) const override {
    return getRegBitWidth(Reg, IGC.ProgCtx, IGC.getSubtarget<RISCVSubtarget>());
  }

  unsigned getCSRBitWidth(unsigned CSR,
                          InstructionGenerationContext &IGC) const override {
    const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
    assert(is_contained(getSupportedSysRegs(ST), CSR) && "unsupported CSR");
    return RISCVSimulatorSysRegs::getBitWidth(
        ST, static_cast<RISCVSimulatorSysReg>(CSR));
  }

  MCRegister regIndexToMCReg(InstructionGenerationContext &IGC, unsigned RegIdx,
                             RegStorageType Storage) const override {
    const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
    return snippy::regIndexToMCReg(RegIdx, Storage, ST.hasStdExtD());
  }

  RegStorageType regToStorage(Register Reg) const override {
    return snippy::regToStorage(Reg);
  }

  unsigned regToIndex(Register Reg) const override {
    return snippy::regToIndex(Reg);
  }

  unsigned getNumRegs(RegStorageType Storage,
                      const TargetSubtargetInfo &SubTgt) const override {
    const auto &ST = static_cast<const RISCVSubtarget &>(SubTgt);
    switch (Storage) {
    case RegStorageType::XReg:
      return getRISCVNumGPRs(ST);
    case RegStorageType::FReg:
      return (ST.hasStdExtF() || ST.hasStdExtD()) ? 32u : 0u;
    case RegStorageType::VReg:
      return ST.hasStdExtV() ? 32u : 0u;
    }
    llvm_unreachable("Unknown storage type");
  }

  unsigned
  getSpillSizeInBytes(MCRegister Reg, SnippyProgramContext &ProgCtx,
                      const TargetSubtargetInfo &SubTgt) const override {
    unsigned RegSize = getRegBitWidth(Reg, ProgCtx, SubTgt) / RISCV_CHAR_BIT;
    auto &State = ProgCtx.getLLVMState();
    const auto &ST = static_cast<const RISCVSubtarget &>(SubTgt);
    // This is due to the fact that CM_POPRET reloads consecutive RegSize bytes
    // from the stack into callee-saved registers, which means we must spill
    // them in consecutive RegSize bytes.
    if (ST.hasStdExtZcmp())
      return RegSize;
    auto Alignment = getSpillAlignmentInBytes(Reg, State);
    assert(Alignment && "Alignment size can't be zero");
    // Get the least number of alignment sizes that fully fits register.
    return Alignment * divideCeil(RegSize, Alignment);
  }

  std::vector<std::string> getCallerSavedRegGroups() const override {
    return {regTypeToString(RegType::X).str(),
            regTypeToString(RegType::F).str(),
            regTypeToString(RegType::V).str()};
  }

  std::vector<std::string> getCallerSavedLiveRegGroups() const override {
    return {regTypeToString(RegType::X).str(),
            regTypeToString(RegType::F).str()};
  }

  std::vector<MCRegister>
  getCallerSavedRegs(const MachineFunction &MF,
                     ArrayRef<std::string> RegGroups) const override {
    using namespace llvm::RISCV;

    if (RegGroups.empty())
      return {};

    const auto &SubTgt = MF.getSubtarget();
    std::vector<MCRegister> CallerRegs;
    if (llvm::is_contained(RegGroups, regTypeToString(RegType::X)))
      CallerRegs.insert(CallerRegs.end(),
                        {X1,                             /* Return address */
                         X5, X6, X7, X28, X29, X30, X31, /* Temporaries */
                         X10, X11, /* Function arguments/return values */
                         X12, X13, X14, X15, X16,
                         X17 /* Function arguments */});

    if (llvm::is_contained(RegGroups, regTypeToString(RegType::F))) {
      if (SubTgt.hasFeature(FeatureStdExtD))
        CallerRegs.insert(CallerRegs.end(),
                          {F0_D,  F1_D,  F2_D,  F3_D,  F4_D,  F5_D,  F6_D,
                           F7_D,  F28_D, F29_D, F30_D, F31_D, /* Temporaries */
                           F10_D, F11_D, /* Arguments / return values */
                           F12_D, F13_D, F14_D, F15_D, F16_D, F17_D,
                           /* Arguments */});
      else if (SubTgt.hasFeature(FeatureStdExtF))
        CallerRegs.insert(CallerRegs.end(),
                          {F0_F,  F1_F,  F2_F,  F3_F,  F4_F,  F5_F,  F6_F,
                           F7_F,  F28_F, F29_F, F30_F, F31_F, /* Temporaries */
                           F10_F, F11_F, /* Arguments / return values */
                           F12_F, F13_F, F14_F, F15_F, F16_F, F17_F,
                           /* Arguments */});
    }

    auto HasVectorRegs = [&MF] {
      return llvm::any_of(MF, [](auto &&MBB) {
        return llvm::any_of(MBB,
                            [](auto &&MI) { return isRVV(MI.getOpcode()); });
      });
    };
    if (llvm::is_contained(RegGroups, regTypeToString(RegType::V))) {
      if (SubTgt.hasFeature(FeatureStdExtV) && HasVectorRegs())
        CallerRegs.insert(CallerRegs.end(),
                          {
                              V0,  V1,  V2,  V3,  V4,  V5,  V6,  V7,
                              V8,  V9,  V10, V11, V12, V13, V14, V15,
                              V16, V17, V18, V19, V20, V21, V22, V23,
                              V24, V25, V26, V27, V28, V29, V30, V31,
                          });
    }
    return CallerRegs;
  }

  std::vector<MCRegister>
  getCalleeSavedRegs(const MCSubtargetInfo &SubTgt) const override {
    using namespace llvm::RISCV;

    std::vector<MCRegister> PreservedRegs{
        X1 /* Return address */, X3 /* Global pointer */,
        X4 /* Thread pointer */, X8 /* Frame pointer */,
        /* Saved registers (s1-s11) */
        X9, X18, X19, X20, X21, X22, X23, X24, X25, X26, X27};

    if (SubTgt.hasFeature(FeatureStdExtD))
      PreservedRegs.insert(PreservedRegs.end(),
                           {/* Saved registers (fs0, fs1, fs2-fs11) */ F8_D,
                            F9_D, F18_D, F19_D, F20_D, F21_D, F22_D, F23_D,
                            F24_D, F25_D, F26_D, F27_D});
    else if (SubTgt.hasFeature(FeatureStdExtF))
      PreservedRegs.insert(PreservedRegs.end(),
                           {/* Saved registers (fs0, fs1, fs2-fs11) */ F8_F,
                            F9_F, F18_F, F19_F, F20_F, F21_F, F22_F, F23_F,
                            F24_F, F25_F, F26_F, F27_F});

    return PreservedRegs;
  }

  std::vector<MCRegister>
  getSubtargetReservedRegs(const MCSubtargetInfo &SubTgt) const override {
    using namespace llvm::RISCV;
    if (SubTgt.hasFeature(FeatureStdExtE)) {
      return {X16, X17, X18, X19, X20, X21, X22, X23,
              X24, X25, X26, X27, X28, X29, X30, X31};
    }
    return {};
  }

  void normalizeRegisterValues(AllRegisters &Registers,
                               const MCSubtargetInfo &SubTgt,
                               WarningsT &Warnings) const override {
    if (!SubTgt.hasFeature(RISCV::FeatureStdExtE))
      return;

    auto &Groups = Registers.ClassValues;
    auto GPRGroup = find_if(Groups, [](const RegisterClassValues &Group) {
      return Group.RegType == regTypeToString(RegType::X);
    });
    assert(GPRGroup != Groups.end());

    if (GPRGroup->Values.size() > RISCVNumGPRsE) {
      GPRGroup->Values.resize(RISCVNumGPRsE);
      Warnings.emplace_back(
          "ignoring X16-X31 in RVE register YAML; specify only X0-X15");
    }
  }

  // X3 is a thread pointer and X4 is a global pointer. We must preserve them so
  // they have valid values when we call external functions.
  std::vector<MCRegister> getGlobalStateRegs() const override {
    return {RISCV::X3, RISCV::X4};
  }

  void
  appendTraceSNTFConverter(Observer *Obs, const LLVMState &State,
                           Interpreter &I, const PassConfig &PassCfg,
                           const SnippyProgramContext &ProgCtx) const override {
    auto *RISCVObserver = static_cast<RISCVTraceObserver *>(Obs);
    auto &TFCfg = PassCfg.TFOpts;
    auto *TargetCfg = static_cast<RISCVConfigInterface *>(
        ProgCtx.getConfig().TargetConfig.get());
    auto XLen = getAddrRegLen(State.getTargetMachine());
    auto SNTFFlags = TargetCfg->SNTFFlags;
    auto PathOpt = TFCfg.TraceSNTFPath;
    assert(PathOpt.has_value());
    RISCVObserver->Converters.push_back(std::make_unique<RISCVConverterSNTF>(
        XLen, *ProgCtx.getLinker().getStartPC(), TFCfg.LastPC, I,
        PathOpt.value(), SNTFFlags));
  }

  std::vector<MCRegister> getRegsSuitableForSP() const override {
    std::vector<MCRegister> Result;
    copy(RISCV::GPRNoX0RegClass, std::back_inserter(Result));
    return Result;
  }

  std::vector<MCRegister>
  getRegsSuitableForRA(std::optional<unsigned> CallOpcode) const override {
    [[maybe_unused]] std::vector<MCRegister> Result;
    copy(RISCV::GPRNoX0RegClass, std::back_inserter(Result));

    if (!CallOpcode)
      return Result;
    switch (*CallOpcode) {
    case RISCV::C_JAL:
    case RISCV::C_JALR:
    case RISCV::CM_JALT:
      return {RISCV::X1};
    case RISCV::JAL:
    case RISCV::JALR:
      return Result;
    default:
      llvm_unreachable("Bad call opcode");
    }
    return Result;
  }

  void getImplicitDefRegs(unsigned Opcode,
                          SmallVectorImpl<MCRegister> &OutRegs) const override {
    // cm.mva01s overwrites registers x10 and x11
    if (Opcode != RISCV::CM_MVA01S)
      return;
    OutRegs.append({RISCV::X10, RISCV::X11});
  }

  MCRegister getStackPointer() const override { return RISCV::X2; }
  MCRegister getReturnAddress() const override { return RISCV::X1; }

  bool isRegClassSupported(MCRegister Reg) const override {
    return RISCV::GPRRegClass.contains(Reg) ||
           RISCV::FPR16RegClass.contains(Reg) ||
           RISCV::FPR32RegClass.contains(Reg) ||
           RISCV::FPR64RegClass.contains(Reg) ||
           RISCV::VRRegClass.contains(Reg);
  }

  void initRegWithSPAddr(InstructionGenerationContext &IGC,
                         MCRegister Reg) const {
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto RP = IGC.pushRegPool();
    auto &RI = State.getRegInfo();
    auto &MBB = IGC.MBB;
    RP->addReserved(getFirstPhysReg(Reg, RI), MBB);
    auto ScratchReg = getNonZeroReg("scratch register for stack addr", RI, *RP,
                                    MBB, AccessMaskBit::SupportRW);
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
      // When we don't have a stack pointer, we spill registers in
      // a statically allocated stack area for each function.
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
    getInstBuilder(
        getMetadataMark(State.getCtx(), MetadataMark, SnippyMetadata::Support),
        *this, MBB, Ins, Ctx, InstrInfo.get(RISCV::ADDI))
        .addDef(SP)
        .addReg(SP)
        .addImm(-SpillSize);

    storeRegToAddrInReg(IGC, SP, Reg, /*BytesToWrite */ 0, MetadataMark);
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
    loadRegFromAddrInReg(IGC, SP, Reg, MetadataMark);
    getInstBuilder(
        getMetadataMark(State.getCtx(), MetadataMark, SnippyMetadata::Support),
        *this, MBB, Ins, Ctx, InstrInfo.get(RISCV::ADDI))
        .addDef(SP)
        .addReg(SP)
        .addImm(SpillSize);
  }

  void generatePopNoReload(InstructionGenerationContext &IGC,
                           MCRegister Reg) const override {
    auto &ProgCtx = IGC.ProgCtx;
    auto &MBB = IGC.MBB;
    auto &Ins = IGC.Ins;
    assert(ProgCtx.stackEnabled() &&
           "An attempt to generate stack pop but stack was not enabled.");
    auto &State = ProgCtx.getLLVMState();
    auto SP = ProgCtx.getStackPointer();
    const auto &InstrInfo = State.getInstrInfo();
    auto &Ctx = State.getCtx();

    getSupportInstBuilder(*this, MBB, Ins, Ctx, InstrInfo.get(RISCV::ADDI))
        .addDef(SP)
        .addReg(SP)
        .addImm(getSpillSizeInBytes(Reg, ProgCtx, IGC.getSubtargetImpl()));
  }

  std::pair<MachineInstr *, MCSymbol *>
  loadUpperPC(InstructionGenerationContext &IGC, unsigned DestReg,
              const GlobalValue *Target) const {
    auto &Ins = IGC.Ins;
    auto &MBB = IGC.MBB;
    auto &ProgCtx = IGC.ProgCtx;
    const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    MachineFunction *MF = MBB.getParent();
    MachineInstr *MIAUIPC =
        getFormAddrInstBuilder(*this, MBB, Ins, Ctx,
                               InstrInfo.get(RISCV::AUIPC))
            .addDef(DestReg)
            .addGlobalAddress(Target, 0, RISCVII::MO_PCREL_HI);
    MCSymbol *AUIPCSymbol = MF->getContext().createNamedTempSymbol("pcrel_hi");
    MIAUIPC->setPreInstrSymbol(*MF, AUIPCSymbol);
    return std::make_pair(MIAUIPC, AUIPCSymbol);
  }
  MachineInstr *loadSymbolAddress(InstructionGenerationContext &IGC,
                                  unsigned DestReg,
                                  const GlobalValue *Target) const override {
    auto &Ins = IGC.Ins;
    auto &MBB = IGC.MBB;
    auto &ProgCtx = IGC.ProgCtx;
    const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();

    // Cannot emit PseudoLLA here, because this pseudo instruction is expanded
    // by RISCVPreRAExpandPseudo pass, which runs before register allocation.
    // That's why create auipc + addi pair manually.

    auto [_, AUIPCSymbol] = loadUpperPC(IGC, DestReg, Target);

    return getFormAddrInstBuilder(*this, MBB, Ins, Ctx,
                                  InstrInfo.get(RISCV::ADDI))
        .addDef(DestReg)
        .addReg(DestReg)
        .addSym(AUIPCSymbol, RISCVII::MO_PCREL_LO);
  }

  MachineInstr *loadBBAddress(InstructionGenerationContext &IGC,
                              unsigned DestReg,
                              MachineBasicBlock &Target) const {
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &II = State.getInstrInfo();
    auto &MBB = IGC.MBB;
    MachineOperand Symbol = MachineOperand::CreateMBB(&Target);
    Symbol.setTargetFlags(RISCVII::MO_PCREL_HI);
    MCSymbol *AUIPCSymbol =
        State.getMCContext().createNamedTempSymbol("pcrel_hi");

    MachineInstr *MIAUIPC =
        getSupportInstBuilder(*this, MBB, IGC.Ins, State.getCtx(),
                              II.get(RISCV::AUIPC), DestReg)
            .add(Symbol);

    MIAUIPC->setPreInstrSymbol(*Target.getParent(), AUIPCSymbol);

    return getSupportInstBuilder(*this, MBB, IGC.Ins, State.getCtx(),
                                 II.get(RISCV::ADDI), DestReg)
        .addReg(DestReg)
        .addSym(AUIPCSymbol, RISCVII::MO_PCREL_LO);
  }

  MachineInstr *generateFenceI(InstructionGenerationContext &IGC) const {
    auto &ProgCtx = IGC.ProgCtx;
    const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    return getSupportInstBuilder(*this, IGC.MBB, IGC.Ins, Ctx,
                                 InstrInfo.get(RISCV::FENCE_I));
  }

  MachineInstr *
  generateMemoryBarrier(InstructionGenerationContext &IGC) const override {
    return generateFenceI(IGC);
  }

  MachineInstr *generateJAL(InstructionGenerationContext &IGC,
                            const Function &Target, MCRegister RA,
                            MDNode *MetadataMark) const {
    auto &ProgCtx = IGC.ProgCtx;
    const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    return getInstBuilder(MetadataMark, *this, IGC.MBB, IGC.Ins, Ctx,
                          InstrInfo.get(RISCV::PseudoJALCall))
        .addDef(RA)
        .addGlobalAddress(&Target, 0, 0);
  }

  MachineInstr *generateCJAL(InstructionGenerationContext &IGC,
                             const Function &Target,
                             MDNode *MetadataMark) const {
    auto &ProgCtx = IGC.ProgCtx;
    const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    return getInstBuilder(MetadataMark, *this, IGC.MBB, IGC.Ins, Ctx,
                          InstrInfo.get(RISCV::C_JAL))
        .addGlobalAddress(&Target, 0, 0);
  }

  void prepareJmpTable(InstructionGenerationContext &IGC, size_t Index,
                       unsigned RegisterWithAddr) const {
    assert(IGC.getSubtarget<RISCVSubtarget>().hasStdExtZcmt());
    assert(Index <= 255);
    auto &ProgCtx = IGC.ProgCtx;

    auto &GP = ProgCtx.getOrAddGlobalsPoolFor(
        IGC.getSnippyModule(), "Failed to get GP for jump table creation");
    // We want to have some constant with table size
    size_t AddrLen = IGC.getSubtarget<RISCVSubtarget>().getXLen();
    size_t TableSize = AddrLen * 256;
    APInt PreTable(/* numBits */ TableSize, /* Value */ 0xdeadbeef);

    StringRef TableName = "jvt table";
    auto *GV = GP.getGV(TableName);
    if (!GV)
      GV = GP.createGV(PreTable, /* alignment */ 1 << 6,
                       GlobalValue::InternalLinkage, TableName,
                       "Table for zcmt extension", /* IsConstant */ false);

    // TODO: we might want to add random here
    size_t StartAddr = GP.getGVAddress(GV);
    size_t PosAddress = StartAddr + AddrLen * Index / RISCV_CHAR_BIT;
    storeRegToAddr(IGC, PosAddress, RegisterWithAddr);
    writeValueToCSR(IGC, APInt(AddrLen, StartAddr), RISCVSimulatorSysReg::JVT);
  }

  MachineInstr *generateCM_JALT(InstructionGenerationContext &IGC,
                                const Function &Target,
                                MDNode *MetadataMark) const {
    assert(IGC.getSubtarget<RISCVSubtarget>().hasStdExtZcmt());
    const auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &OpcodeCache = ProgCtx.getOpcodeCache();
    auto Opcode = RISCV::CM_JALT;
    const MCInstrDesc *MIDesc = OpcodeCache.desc(Opcode);
    assert(MIDesc != nullptr);

    auto OperandType = MIDesc->operands()[0].OperandType;
    StridedImmediate ImmLimits(
        /* MinIn */ 0,
        /* MaxIn */ APInt::getMaxValue(/* numBits */ 32).getZExtValue(),
        /* StrideIn */ 1);
    auto Index =
        genImmOperandForOpcode(Opcode, /* ImmediateHistogramSequence */ nullptr,
                               OperandType, ImmLimits, State);

    auto RP = IGC.pushRegPool();
    const auto &RI = State.getRegInfo();
    auto TmpReg = getNonZeroReg("tmp register to store address of function to "
                                "jmp table (zcmt extension)",
                                RI, *RP, IGC.MBB);
    loadSymbolAddress(IGC, TmpReg, &Target);
    prepareJmpTable(IGC, Index, TmpReg);

    auto &Ctx = State.getCtx();
    const auto &InstrInfo = IGC.ProgCtx.getLLVMState().getInstrInfo();

    return getInstBuilder(MetadataMark, *this, IGC.MBB, IGC.Ins, Ctx,
                          InstrInfo.get(Opcode))
        .addImm(Index);
  }

  MachineInstr *generateCJALR(InstructionGenerationContext &IGC,
                              const Function &Target, MDNode *MetadataMark,
                              unsigned CalleeNodeId) const {
    auto &ProgCtx = IGC.ProgCtx;
    const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    const auto &RI = State.getRegInfo();

    auto RP = IGC.pushRegPool();
    auto Reg = getTmpRegForFuncAddr(
        MetadataMark, "scratch register for storing function address", RI, *RP,
        IGC.MBB);
    auto [_, AUIPCSymbol] = loadUpperPC(IGC, Reg, &Target);
    const bool IsSupport = checkMetadata(MetadataMark, SnippyMetadata::Support);

    getFormAddrInstBuilder(*this, IGC.MBB, IGC.Ins, Ctx,
                           InstrInfo.get(RISCV::ADDI))
        .addDef(Reg)
        .addReg(Reg)
        .addSym(AUIPCSymbol, RISCVII::MO_PCREL_LO);

    // According to the spec LSB is set to zero, so we can make RS value odd
    if (!IsSupport)
      getFormAddrInstBuilder(*this, IGC.MBB, IGC.Ins, Ctx,
                             InstrInfo.get(RISCV::ADDI))
          .addDef(Reg)
          .addReg(Reg)
          .addImm(RandEngine::genBool());

    auto CJalr = getInstBuilder(MetadataMark, *this, IGC.MBB, IGC.Ins, Ctx,
                                InstrInfo.get(RISCV::C_JALR))
                     .addReg(Reg);
    return CJalr;
  }

  MachineInstr *generateJALR(InstructionGenerationContext &IGC,
                             const Function &Target, MCRegister RA,
                             MDNode *MetadataMark, bool Tail = false,
                             unsigned CalleeNodeId = 0) const {
    auto &ProgCtx = IGC.ProgCtx;
    const auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    const auto &RI = State.getRegInfo();

    auto RP = IGC.pushRegPool();
    auto Reg = getTmpRegForFuncAddr(
        MetadataMark, "scratch register for storing function address", RI, *RP,
        IGC.MBB);
    auto [_, AUIPCSymbol] = loadUpperPC(IGC, Reg, &Target);

    const bool IsSupport = checkMetadata(MetadataMark, SnippyMetadata::Support);

    if (IsSupport) {
      auto Jalr = getInstBuilder(
          MetadataMark, *this, IGC.MBB, IGC.Ins, Ctx,
          InstrInfo.get(Tail ? RISCV::PseudoJALRTail : RISCV::PseudoJALRCall));
      if (!Tail)
        Jalr.addDef(RA);
      Jalr.addReg(Reg).addSym(AUIPCSymbol, RISCVII::MO_PCREL_LO);
      return Jalr;
    }

    // According to the RISC-V spec:
    // "The target address is obtained by adding the sign-extended 12-bit
    // I-immediate to the register rs1, then setting the least-significant bit
    // of the result to zero." This means both TargetAddress and
    // [TargetAddress + 1] are valid. To cover as many cases as possible,
    // we pick any valid imm[11:0], then add an opposite value to the source
    // register containing a TargetAddress. It is also safe to adjust it by 1.
    // However, there is a corner case when |Imm| == ImmMax that requires
    // special handling.
    static constexpr auto ImmMin = -(1 << 11);
    static constexpr auto ImmMax = (1 << 11) - 1;
    auto Imm = RandEngine::genInRangeInclusive(ImmMin, ImmMax);

    getFormAddrInstBuilder(*this, IGC.MBB, IGC.Ins, Ctx,
                           InstrInfo.get(RISCV::ADDI))
        .addDef(Reg)
        .addReg(Reg)
        .addSym(AUIPCSymbol, RISCVII::MO_PCREL_LO);

    getFormAddrInstBuilder(*this, IGC.MBB, IGC.Ins, Ctx,
                           InstrInfo.get(RISCV::ADDI))
        .addDef(Reg)
        .addReg(Reg)
        .addImm(std::clamp(-Imm, ImmMin, ImmMax));

    getFormAddrInstBuilder(*this, IGC.MBB, IGC.Ins, Ctx,
                           InstrInfo.get(RISCV::ADDI))
        .addDef(Reg)
        .addReg(Reg)
        .addImm(RandEngine::genBool() + (Imm == ImmMin));

    auto Jalr = getInstBuilder(
        MetadataMark, *this, IGC.MBB, IGC.Ins, Ctx,
        InstrInfo.get(Tail ? RISCV::PseudoJALRTail : RISCV::PseudoJALRCall));
    if (!Tail)
      Jalr.addDef(RA);
    Jalr.addReg(Reg).addImm(Imm);
    return Jalr;
  }

  MachineInstr *generateCall(InstructionGenerationContext &IGC,
                             const Function &Target, MDNode *MM,
                             std::optional<unsigned> OptOpcode, MCRegister RA,
                             unsigned CalleeNodeId) const override {
    auto Opcode = OptOpcode.value_or(RISCV::JALR);
    assert(isCall(Opcode) && "Expected call here");
    switch (Opcode) {
    case RISCV::JAL:
      return generateJAL(IGC, Target, RA, MM);
    case RISCV::JALR:
      return generateJALR(IGC, Target, RA, MM, /*Tail=*/false, CalleeNodeId);
    case RISCV::C_JAL:
      assert(RA == RISCV::X1);
      return generateCJAL(IGC, Target, MM);
    case RISCV::C_JALR:
      assert(RA == RISCV::X1);
      return generateCJALR(IGC, Target, MM, CalleeNodeId);
    case RISCV::CM_JALT:
      assert(RA == RISCV::X1);
      return generateCM_JALT(IGC, Target, MM);
    default:
      snippy::fatal("Unsupported call instruction");
    }
  }

  MachineInstr *generateTailCall(InstructionGenerationContext &IGC,
                                 const Function &Target) const override {
    auto &State = IGC.ProgCtx.getLLVMState();
    return generateJALR(
        IGC, Target, RISCV::X0,
        getMetadataMark(State.getCtx(), SnippyMetadata::Support),
        /* Tail */ true);
  }

  MachineInstr *generateReturn(InstructionGenerationContext &IGC,
                               MCRegister RA) const override {
    auto &State = IGC.ProgCtx.getLLVMState();
    const auto &InstrInfo = State.getInstrInfo();
    auto MIB =
        getSupportInstBuilder(*this, IGC.MBB, IGC.Ins,
                              IGC.MBB.getParent()->getFunction().getContext(),
                              InstrInfo.get(RISCV::PseudoJALRRet))
            .addReg(RA);
    return MIB;
  }

  MachineInstr *generateNop(InstructionGenerationContext &IGC) const override {
    auto &State = IGC.ProgCtx.getLLVMState();
    const auto &InstrInfo = State.getInstrInfo();
    if (IGC.getSubtarget<RISCVSubtarget>().hasStdExtC())
      return getSupportInstBuilder(
          *this, IGC.MBB, IGC.Ins,
          IGC.MBB.getParent()->getFunction().getContext(),
          InstrInfo.get(RISCV::C_NOP));

    return getSupportInstBuilder(
               *this, IGC.MBB, IGC.Ins,
               IGC.MBB.getParent()->getFunction().getContext(),
               InstrInfo.get(RISCV::ADDI), RISCV::X0)
        .addReg(RISCV::X0)
        .addImm(0);
  }

  unsigned getTransformSequenceLength(InstructionGenerationContext &IGC,
                                      APInt OldValue, APInt NewValue,
                                      MCRegister Register) const override {
    if (!RISCV::GPRRegClass.contains(Register))
      snippy::fatal("transform of value in register is supported only for GPR");

    if (NewValue.eq(OldValue))
      return 0u;

    bool WillUseAdd = NewValue.ugt(OldValue);
    bool Overflowed = false;
    APInt ValueToWrite =
        APInt(WillUseAdd ? NewValue.usub_ov(OldValue, Overflowed)
                         : OldValue.usub_ov(NewValue, Overflowed));
    assert(!Overflowed && "Expression expect to not overflow");

    // Transform sequence has length of materialization of ValueToWwite in
    // scratch register plus one operation
    // (that is Register = ADD/SUB Register, ScratchReg).
    return getWriteValueSequenceLength(IGC, ValueToWrite, Register) + 1;
  }

  void transformValueInReg(InstructionGenerationContext &IGC, APInt OldValue,
                           APInt NewValue, MCRegister Register) const override {
    if (NewValue.eq(OldValue))
      return;

    auto RP = IGC.pushRegPool();
    auto &MBB = IGC.MBB;
    auto &Ins = IGC.Ins;
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &RI = State.getRegInfo();
    const auto &InstrInfo = State.getInstrInfo();

    if (!RISCV::GPRRegClass.contains(Register) ||
        !hasNonZeroRegAvailable(RI, *RP, AccessMaskBit::W)) {
      writeValueToReg(IGC, NewValue, Register);
      return;
    }
    // Materialization sequence should not touch Register.
    // Float and vector registers does not need to be reserved, the sequence of
    // their initializations does not touch float and vector registers.
    RP->addReserved(Register, AccessMaskBit::W);

    // First need to choose another not X0 reg to materialize
    // difference value in.
    auto ScratchReg =
        getNonZeroReg("scratch register for transforming value", RI, *RP, MBB);

    // Choose final operation based on value relation.
    bool WillUseAdd = NewValue.ugt(OldValue);
    bool Overflowed = false;
    auto ValueToWrite =
        APInt(WillUseAdd ? NewValue.usub_ov(OldValue, Overflowed)
                         : OldValue.usub_ov(NewValue, Overflowed));
    writeValueToReg(IGC, ValueToWrite, ScratchReg);
    assert(!Overflowed && "Expression expect to not overflow");
    assert(
        getTransformSequenceLength(IGC, OldValue, NewValue, Register) ==
            (getWriteValueSequenceLength(IGC, ValueToWrite, ScratchReg) + 1) &&
        "Generated sequence length does not match expected one");
    getSupportInstBuilder(*this, MBB, Ins, State.getCtx(),
                          InstrInfo.get(WillUseAdd ? RISCV::ADD : RISCV::SUB),
                          Register)
        .addReg(Register)
        .addReg(ScratchReg);
  }

  void loadEffectiveAddressInReg(InstructionGenerationContext &IGC,
                                 MCRegister Register, uint64_t BaseAddr,
                                 uint64_t Stride,
                                 MCRegister IndexReg) const override {
    auto RP = IGC.pushRegPool();
    auto &MBB = IGC.MBB;
    auto &Ins = IGC.Ins;
    assert(RISCV::GPRRegClass.contains(Register, IndexReg) &&
           "Only GPR registers are supported");

    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &RI = State.getRegInfo();
    const auto &InstrInfo = State.getInstrInfo();

    auto XRegBitSize = getRegBitWidth(Register, IGC);
    writeValueToReg(IGC, APInt(XRegBitSize, Stride), Register);
    getSupportInstBuilder(*this, MBB, Ins, State.getCtx(),
                          InstrInfo.get(RISCV::MUL), Register)
        .addReg(Register)
        .addReg(IndexReg);

    RP->addReserved(Register);
    if (!hasNonZeroRegAvailable(RI, *RP))
      snippy::fatal("Can't find suitable scratch register");

    auto AddrReg = getNonZeroReg("Scratch register for BaseAddr", RI, *RP, MBB);

    writeValueToReg(IGC, APInt(XRegBitSize, BaseAddr), AddrReg);
    getSupportInstBuilder(*this, MBB, Ins, State.getCtx(),
                          InstrInfo.get(RISCV::ADD), Register)
        .addReg(Register)
        .addReg(AddrReg);
  }

  MachineOperand createOperandForOpType(const MCInstrDesc &MIDesc,
                                        unsigned OperandIdx,
                                        const StridedImmediate &StridedImm,
                                        const ImmediateHistogramSequence *IH,
                                        const LLVMState &State) const {
    auto Opcode = MIDesc.getOpcode();
    auto OperandType = MIDesc.operands()[OperandIdx].OperandType;
    assert(OperandType != RISCVOp::OPERAND_VMASK);
    return MachineOperand::CreateImm(
        genImmOperandForOpcode(Opcode, IH, OperandType, StridedImm, State));
  }

  int64_t genImmOperandForOpcode(unsigned Opcode,
                                 const ImmediateHistogramSequence *IH,
                                 unsigned OperandType,
                                 const StridedImmediate &StridedImm,
                                 const LLVMState &State) const {
    const auto &TM = State.getTargetMachine();
    // NOTE: need to be in sync with
    // llvm/lib/Target/RISCV/MCTargetDesc/RISCVBaseInfo.h(RISCVOp)
    // llvm/lib/Target/RISCV/RISCVInstrInfo.cpp
    // (RISCVInstrInfo::verifyInstruction)
    using namespace RISCVOp;
    switch (OperandType) {
    default:
      snippy::fatal(formatv(
          "Requested generation for an unexpected immediate operand type: {0}.",
          OperandType));
    case OPERAND_UIMM1:
      return genImmUINT<1>(IH, StridedImm);
    case OPERAND_UIMM2:
      return genImmUINT<2>(IH, StridedImm);
    case OPERAND_UIMM2_LSB0:
      return genImmUINTWithNZeroLSBs<2, 1>(IH, StridedImm);
    case OPERAND_UIMM3:
      return genImmUINT<3>(IH, StridedImm);
    case OPERAND_UIMM4:
      return genImmUINT<4>(IH, StridedImm);
    case OPERAND_UIMM5: {
      // Has to be in sync with llvm/lib/Target/RISCV/RISCVInstrInfo.td
      // Specifically with WriteSysRegImm and SwapSysRegImm classes.
      bool IsFRMSysRegWrite =
          (Opcode == RISCV::WriteFRMImm || Opcode == RISCV::SwapFRMImm);
      // When the immediate histogram is not specified and the operation writes
      // to FRM only generate non-reserved values.
      if (!IH && IsFRMSysRegWrite) {
        using namespace RISCVFPRndMode;
        // When generating immediates for operations that modify the FRM
        // we should generate only valid rounding modes and not use the dynamic
        // mode, since that value is reserved.
        return snippy::selectFrom(RNE, RTZ, RDN, RUP, RMM);
      }
      return genImmUINT<5>(IH, StridedImm);
    }
    case OPERAND_UIMM5_NONZERO:
      return genImmNonZeroUINT<5>(IH, StridedImm);
    case OPERAND_UIMM6:
      return genImmUINT<6>(IH, StridedImm);
    case OPERAND_UIMM7:
      return genImmUINT<7>(IH, StridedImm);
    case OPERAND_UIMM7_LSB00:
      return genImmUINTWithNZeroLSBs<7, 2>(IH, StridedImm);
    case OPERAND_UIMM8:
      return genImmUINT<8>(IH, StridedImm);
    case OPERAND_UIMM8_LSB00:
      return genImmUINTWithNZeroLSBs<8, 2>(IH, StridedImm);
    case OPERAND_UIMM8_GE32:
      return genImmInInterval<32, (1 << 8) - 1>(IH, StridedImm);
    case OPERAND_UIMM8_LSB000:
      return genImmUINTWithNZeroLSBs<8, 3>(IH, StridedImm);
    case OPERAND_UIMM9_LSB000:
      return genImmUINTWithNZeroLSBs<9, 3>(IH, StridedImm);
    case OPERAND_UIMM12:
      return genImmUINT<12>(IH, StridedImm);
    case OPERAND_SIMM5:
      return genImmSINT<5>(IH, StridedImm);
    case OPERAND_SIMM5_PLUS1:
      return genImmSINTWithOffset<5, 1>(IH, StridedImm);
    case OPERAND_SIMM6:
      return genImmSINT<6>(IH, StridedImm);
    case OPERAND_SIMM6_NONZERO:
      return genImmNonZeroSINT<6>(IH, StridedImm);
    case OPERAND_SIMM10_LSB0000_NONZERO:
      return genImmNonZeroSINTWithNZeroLSBs<10, 4>(IH, StridedImm);
    case OPERAND_CLUI_IMM:
      return genImmSINTWithOffset<5, 0xffff0>(IH, StridedImm);
    case OPERAND_UIMM10_LSB00_NONZERO:
      return genImmNonZeroUINTWithNZeroLSBs<10, 2>(IH, StridedImm);
    case OPERAND_SIMM12:
    case OPERAND_SIMM12_LO:
      return genImmSINT<12>(IH, StridedImm);
    case OPERAND_SIMM12_LSB00000:
      return genImmSINTWithNZeroLSBs<12, 5>(IH, StridedImm);
    case OPERAND_UIMM20_LUI:
    case OPERAND_UIMM20_AUIPC:
      return genImmUINT<20>(IH, StridedImm);
    case OPERAND_UIMMLOG2XLEN:
      if (is64Bit(TM))
        return genImmUINT<6>(IH, StridedImm);
      return genImmUINT<5>(IH, StridedImm);
    case OPERAND_UIMMLOG2XLEN_NONZERO:
      if (is64Bit(TM))
        return genImmNonZeroUINT<6>(IH, StridedImm);
      return genImmNonZeroUINT<5>(IH, StridedImm);
    case OPERAND_VTYPEI10:
    case OPERAND_VTYPEI11:
      snippy::fatal("VTYPE immediates should not be randomly sampled");
    case OPERAND_RVKRNUM:
      return genImmInInterval<0, 10>(IH, StridedImm);
    case OPERAND_RVKRNUM_0_7:
      return genImmInInterval<0, 7>(IH, StridedImm);
    case OPERAND_RVKRNUM_1_10:
      return genImmInInterval<1, 10>(IH, StridedImm);
    case OPERAND_RVKRNUM_2_14:
      return genImmInInterval<2, 14>(IH, StridedImm);
    case OPERAND_AVL:
      snippy::fatal("AVL operand generation is not supported. Probably "
                    "snippy still does "
                    "not support vector instructions generation.");
    case OPERAND_FRMARG: {
      // Floating-point operations use either a static rounding mode encoded in
      // the instruction, or a dynamic rounding mode held in frm.
      // 000 - RNE (Round to Nearest, ties to Even)
      // 001 - RTZ (Round towards Zero)
      // 010 - RDN (Round Down)
      // 011 - RUP (Round Up)
      // 100 - RMM (Round to Nearest, ties to Max Magnitude)
      // 101 - <reserved>
      // 110 - <reserved>
      // 111 - DYN (In instruction’s rm field, selects dynamic rounding mode)
      using namespace RISCVFPRndMode;
      if (IH || StridedImm.isInitialized()) {
        // If requested, allow even reserved imm values
        return genImmInInterval<RNE, DYN>(IH, StridedImm);
      }
      // Otherwise, generate only valid static rounding modes or the dynamic
      // one.
      return snippy::selectFrom(RNE, RTZ, RDN, RUP, RMM, DYN);
    }
    case OPERAND_RTZARG:
      return RISCVFPRndMode::RTZ;
    case OPERAND_RLIST: {
      using namespace RISCVZC;
      static_assert(snippy::isContinuous(
          RA, RA_S0, RA_S0_S1, RA_S0_S2, RA_S0_S3, RA_S0_S4, RA_S0_S5, RA_S0_S6,
          RA_S0_S7, RA_S0_S8, RA_S0_S9, RA_S0_S11));

      return genImmInInterval<RA, RA_S0_S11>(IH, StridedImm);
    }
    case OPERAND_STACKADJ: {
      // spimm is the 2-bit number of additional 16-byte address increments
      // allocated for the stack frame. The total stack adjustment represents
      // the total size of the stack frame, which is stack_adj_base (calculated
      // depending on how many registers are in the rlist) added to spimm scaled
      // by 16:
      // stack_adj = stack_adj_base + spimm * 16
      auto SpillAlignment =
          getSpillAlignmentInBytes(/* any saved register */ RISCV::X1, State);
      return genImmInInterval<0b00, 0b11>(IH, StridedImm) * SpillAlignment;
    }
    }
  }

  size_t getNumImmOperands(const MCInstrDesc &InstrDesc) const override {
    const auto &OpsInfo = InstrDesc.operands();
    return count_if(OpsInfo, [](const auto &OpInfo) {
      return isImmediateOperand(OpInfo.OperandType);
    });
  }

  MachineOperand genTargetOpForOpcode(const MCInstrDesc &InstrDesc,
                                      unsigned OperandIdx,
                                      const StridedImmediate &StridedImm,
                                      const SnippyProgramContext &ProgCtx,
                                      const CommonPolicyConfig &Cfg) const {
    auto Opcode = InstrDesc.getOpcode();
    const auto &State = ProgCtx.getLLVMState();
    const auto &OpcSetting = Cfg.ImmHistMap.getConfigForOpcode(Opcode);

    if (OpcSetting.isUniform())
      return createOperandForOpType(InstrDesc, OperandIdx, StridedImm,
                                    /*IH*/ nullptr, State);
    if (OpcSetting.isSequence()) {
      const auto &IH = OpcSetting.getSequence();
      return createOperandForOpType(InstrDesc, OperandIdx, StridedImm, &IH,
                                    State);
    }
    assert(OpcSetting.isPerOperand());
    unsigned RelativeOpIdx =
        getRelativeImmOperandIdx(Opcode, ProgCtx, OperandIdx);
    const auto &OperandsMap = OpcSetting.getOperandsMap();
    if (OperandsMap.isUniformForOperand(RelativeOpIdx))
      return createOperandForOpType(InstrDesc, OperandIdx, StridedImm,
                                    /*IH*/ nullptr, State);
    const auto &IH = OperandsMap.getIHForOperand(RelativeOpIdx);
    return createOperandForOpType(InstrDesc, OperandIdx, StridedImm, &IH,
                                  State);
  }

  MachineOperand generateMemoryRelatedImmediate(
      const MCInstrDesc &InstrDesc, unsigned OperandIdx,
      const StridedImmediate &StridedImm, const SnippyProgramContext &ProgCtx,
      const CommonPolicyConfig &Cfg,
      ArrayRef<planning::PreselectedOpInfo> PregeneratedOperands,
      MemAddr Addr) const override {
    // Handle the case when the memory operand is X0. We ignore StridedImm in
    // that case.
    auto MemOpIdx = getMemOperandIdx(InstrDesc);
    const auto &MemMCReg = PregeneratedOperands[MemOpIdx].getReg().asMCReg();
    if (MemMCReg == RISCV::X0) {
      // For now support only these instructions
      assert(isLoadStore(InstrDesc.getOpcode()) ||
             isFPLoadStore(InstrDesc.getOpcode()));
      // We expect that the address is small enough to fit into immediate,
      // as otherwise X0 would not be generated prior.
      assert(isInt<12>(Addr));
      return MachineOperand::CreateImm(Addr);
    }

    return generateTargetOperand(InstrDesc, OperandIdx, StridedImm, ProgCtx,
                                 Cfg);
  }

  MachineOperand
  generateTargetOperand(const MCInstrDesc &InstrDesc, unsigned OperandIdx,
                        const StridedImmediate &StridedImm,
                        const SnippyProgramContext &ProgCtx,
                        const CommonPolicyConfig &Cfg) const override {
    auto Opcode = InstrDesc.getOpcode();
    const auto &State = ProgCtx.getLLVMState();
    const auto &IHV = Cfg.ImmHistogram;

    if (IHV.holdsAlternative<ImmediateHistogramRegEx>())
      return genTargetOpForOpcode(InstrDesc, OperandIdx, StridedImm, ProgCtx,
                                  Cfg);

    const auto *IH = [&]() -> const ImmediateHistogramSequence * {
      // Disable histogram for loads and stores
      if (isSupportedLoadStore(Opcode))
        return nullptr;
      const auto *Sequence = &IHV.get<ImmediateHistogramSequence>();
      // Fallback case for empty immediate histogram -> generate immediates
      // uniformly.
      return Sequence->empty() ? nullptr : Sequence;
    }();

    return createOperandForOpType(InstrDesc, OperandIdx, StridedImm, IH, State);
  }

  AccessMaskBit getCustomAccessMaskForOperand(const MCInstrDesc &InstrDesc,
                                              unsigned Operand) const override {
    auto Opcode = InstrDesc.getOpcode();
    if (!isRVVIndexedLoadStore(Opcode) && !isRVVIndexedSegLoadStore(Opcode) &&
        !isRVVStridedLoadStore(Opcode) && !isRVVStridedSegLoadStore(Opcode))
      return AccessMaskBit::None;

    // Both indexed and stride rvv load/stores has additional 'memory operand'
    // right after main address operand.
    auto MemOpIdx = getMemOperandIdx(InstrDesc);
    assert((InstrDesc.getNumOperands() > MemOpIdx + 1) &&
           "Expected index/stride operand");
    assert(std::next(InstrDesc.operands().begin(), MemOpIdx + 1)->OperandType ==
           MCOI::OPERAND_REGISTER);

    // That operand will be later referenced in breakDownAddr() and should
    // be available for writing despite being source operand for instruction.
    if (MemOpIdx + 1 == Operand)
      return AccessMaskBit::PrimaryR | AccessMaskBit::SupportW;
    return AccessMaskBit::None;
  }

  void addTargetSpecificPasses(PassManagerWrapper &PM) const override {}

  void addTargetLegalizationPasses(PassManagerWrapper &PM) const override {
    PM.add(createRISCVExpandSnippyPseudoPass());
    PM.add(createRISCVExpandPseudoPostRALegacyPass());
    PM.add(createRISCVExpandPseudoPreEmitLegacyPass());
    PM.add(createRISCVExpandPseudoAtomicsLegacyPass());
    PM.add(createRISCVZcmpPopretCombinePass());
  }

  void initializeTargetPasses() const override {
    auto *PM = PassRegistry::getPassRegistry();
    initializeRISCVExpandPseudoPostRALegacyPass(*PM);
    initializeRISCVExpandPseudoPreEmitLegacyPass(*PM);
    initializeRISCVExpandPseudoAtomicsLegacyPass(*PM);
  }

  unsigned countAddrsToGenerate(unsigned Opcode) const override {
    if (isSupportedLoadStore(Opcode) || isAtomicAMO(Opcode) ||
        isLrInstr(Opcode) || isScInstr(Opcode))
      return 1;
    return 0;
  }

  std::pair<AddressParts, MemAddresses>
  breakDownAddr(InstructionGenerationContext &IGC, AddressInfo AddrInfo,
                const MCInstrDesc &InstrDesc,
                SmallVectorImpl<planning::PreselectedOpInfo> &Preselected,
                unsigned AddrIdx,
                std::optional<MemAddr> MainPart = std::nullopt) const override {
    auto Opcode = InstrDesc.getOpcode();
    assert((isSupportedLoadStore(Opcode) || isAtomicAMO(Opcode) ||
            isLrInstr(Opcode) || isScInstr(Opcode)) &&
           "Requested addr calculation for unsupported instruction");
    assert(AddrIdx == 0 && "RISC-V supports only one address per instruction");

    auto &ProgCtx = IGC.ProgCtx;
    const auto &TM = ProgCtx.getLLVMState().getTargetMachine();

    if (isZcmpPushPop(Opcode)) {
      auto AddrValue = AddrInfo.Address;
      // Since the stack grows downwards, the stores in case cm.push will occur
      // at smaller addresses. Therefore, we must start storing from the largest
      // address.
      if (Opcode == RISCV::CM_PUSH)
        AddrValue += AddrInfo.AccessSize;
      const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
      auto Part = AddressPart{RISCV::X2, APInt(ST.getXLen(), AddrValue)};

      return std::make_pair<AddressParts, MemAddresses>(
          {std::move(Part)}, {uintToTargetXLen(is64Bit(TM), AddrValue)});
    }
    if (isAtomicAMO(Opcode) || isLrInstr(Opcode) || isScInstr(Opcode) ||
        isRVVUnitStrideLoadStore(Opcode) || isRVVUnitStrideFFLoad(Opcode) ||
        isRVVUnitStrideSegLoadStore(Opcode) || isRVVWholeRegLoadStore(Opcode) ||
        isRVVUnitStrideMaskLoadStore(Opcode) || isZicbo(Opcode)) {
      const auto &AddrReg = getMemOperand(InstrDesc, Preselected);
      auto AddrValue = AddrInfo.Address;
      const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
      auto Part = AddressPart{AddrReg.getReg(), APInt(ST.getXLen(), AddrValue)};

      if (isAtomicAMO(Opcode) || isLrInstr(Opcode) || isScInstr(Opcode) ||
          isRVVWholeRegLoadStore(Opcode) || isZicbo(Opcode))
        return std::make_pair<AddressParts, MemAddresses>(
            {std::move(Part)}, {uintToTargetXLen(is64Bit(TM), AddrValue)});

      assert(isRVV(Opcode));
      auto &TgtCtx =
          ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
      auto VL = TgtCtx.getVL(IGC.MBB);
      if (isRVVUnitStrideMaskLoadStore(Opcode))
        // RVV unit-stride mask instructions operate similarly to unmasked
        // byte loads or stores (EEW=8), except that the effective vector
        // length is evl=ceil(vl/8) (i.e. EMUL=1)
        VL = divideCeil(VL, 8);

      auto EEW = getDataElementWidth(Opcode);
      auto Addresses =
          generateStridedMemAccesses(AddrValue, EEW, VL, is64Bit(TM));
      return std::make_pair<AddressParts, MemAddresses>({std::move(Part)},
                                                        std::move(Addresses));
    }

    if (isRVVStridedLoadStore(Opcode) || isRVVStridedSegLoadStore(Opcode))
      return breakDownAddrForRVVStrided(AddrInfo, InstrDesc, Preselected, IGC,
                                        is64Bit(TM), MainPart);
    if (isRVVIndexedLoadStore(Opcode) || isRVVIndexedSegLoadStore(Opcode))
      return breakDownAddrForRVVIndexed(AddrInfo, InstrDesc, Preselected, IGC,
                                        *this, is64Bit(TM), MainPart);
    return breakDownAddrForInstrWithImmOffset(AddrInfo, InstrDesc, Preselected,
                                              IGC, is64Bit(TM), MainPart);
  }

  unsigned getWriteValueSequenceLength(InstructionGenerationContext &IGC,
                                       APInt Value,
                                       MCRegister Register) const override {
    if (RISCV::VRRegClass.contains(Register))
      snippy::fatal("Not implemented for RVV regs yet");

    return getIntMatInstrSeq(Value, IGC).size();
  }

  void writeValueToReg(InstructionGenerationContext &IGC, APInt Value,
                       unsigned DstReg) const override {
    // TODO: Instruction sequence generation for RVV has not been implemented
    // yet, so we write directly.
    if (RISCV::VRRegClass.contains(DstReg)) {
      rvvWriteValue(IGC, Value, DstReg);
      return;
    }

    SmallVector<MCInst> InstrsForWrite;
    generateWriteValueSeq(IGC, Value, DstReg, InstrsForWrite);
    addGeneratedInstrsToBB(IGC, InstrsForWrite, *this);
  }

  void writeValueToCSR(InstructionGenerationContext &IGC, APInt Value,
                       unsigned CSR) const override {
    auto &MBB = IGC.MBB;
    auto &Ins = IGC.Ins;
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &InstrInfo = State.getInstrInfo();
    auto &Ctx = MBB.getParent()->getFunction().getContext();

    using namespace RISCVSimulatorSysRegs;
    using namespace RISCVFPRndMode;

    auto ImmBitSize = getImmSizeInBits(RISCV::CSRRWI);

    if (Value.ugt((1 << ImmBitSize) - 1)) {
      auto RP = IGC.pushRegPool();
      const auto &RI = State.getRegInfo();
      auto TmpReg = getNonZeroReg("tmp register to store value for csr", RI,
                                  *RP, IGC.MBB);

      writeValueToReg(IGC, Value.zext(getRegBitWidth(TmpReg, IGC)), TmpReg);
      getSupportInstBuilder(*this, MBB, Ins, Ctx, InstrInfo.get(RISCV::CSRRW),
                            RISCV::X0)
          .addImm(
              lookupSysReg(static_cast<RISCVSimulatorSysReg>(CSR))->Encoding)
          .addReg(TmpReg);
      return;
    }

    getSupportInstBuilder(*this, MBB, Ins, Ctx, InstrInfo.get(RISCV::CSRRWI),
                          RISCV::X0)
        .addImm(lookupSysReg(static_cast<RISCVSimulatorSysReg>(CSR))->Encoding)
        .addImm(Value.getZExtValue());
  }

  void copyRegToReg(InstructionGenerationContext &IGC, MCRegister Rs,
                    MCRegister Rd) const override {
    assert(RISCV::GPRRegClass.contains(Rs) && RISCV::GPRRegClass.contains(Rd) &&
           "Both src and dst registers must be GPR");
    auto &MBB = IGC.MBB;
    auto &Ins = IGC.Ins;
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &InstrInfo = State.getInstrInfo();
    getSupportInstBuilder(*this, MBB, Ins,
                          MBB.getParent()->getFunction().getContext(),
                          InstrInfo.get(RISCV::ADD), Rd)
        .addReg(Rs)
        .addReg(RISCV::X0);
  }

  void swapRegs(InstructionGenerationContext &IGC, MCRegister First,
                MCRegister Second) const override {
    assert(First != Second && RISCV::GPRNoX0RegClass.contains(First) &&
           RISCV::GPRNoX0RegClass.contains(Second) &&
           "Expected two distinct nonzero GPRs");
    auto &State = IGC.ProgCtx.getLLVMState();
    const auto &InstrInfo = State.getInstrInfo();
    auto EmitXor = [&](MCRegister Dst, MCRegister Src) {
      getSupportInstBuilder(*this, IGC.MBB, IGC.Ins, State.getCtx(),
                            InstrInfo.get(RISCV::XOR), Dst)
          .addReg(Dst)
          .addReg(Src);
    };
    EmitXor(First, Second);
    EmitXor(Second, First);
    EmitXor(First, Second);
  }

  void loadRegFromAddrInReg(
      InstructionGenerationContext &IGC, MCRegister AddrReg, MCRegister Reg,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const override {
    const auto LoadInstr = generateLoadRegFromAddrInReg(IGC, AddrReg, Reg);
    addGeneratedInstrsToBB(IGC, {LoadInstr}, *this, MetadataMark);
  }

  MCInst generateLoadRegFromAddrInReg(InstructionGenerationContext &IGC,
                                      MCRegister AddrReg,
                                      MCRegister Reg) const {
    assert(RISCV::GPRRegClass.contains(AddrReg) &&
           "Expected address register be GPR");

    if (RISCV::GPRRegClass.contains(Reg)) {
      const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
      auto LoadOp = ST.getXLen() == 32 ? RISCV::LW : RISCV::LD;
      return MCInstBuilder(LoadOp).addReg(Reg).addReg(AddrReg).addImm(0);
    }
    if (RISCV::FPR16RegClass.contains(Reg))
      return MCInstBuilder(RISCV::FLH).addReg(Reg).addReg(AddrReg).addImm(0);
    if (RISCV::FPR32RegClass.contains(Reg))
      return MCInstBuilder(RISCV::FLW).addReg(Reg).addReg(AddrReg).addImm(0);
    if (RISCV::FPR64RegClass.contains(Reg))
      return MCInstBuilder(RISCV::FLD).addReg(Reg).addReg(AddrReg).addImm(0);
    if (RISCV::VRRegClass.contains(Reg))
      return MCInstBuilder(RISCV::VL1RE8_V).addReg(Reg).addReg(AddrReg);
    snippy::fatal(
        formatv("Cannot generate load from memory for register {0}", Reg));
    return {};
  }

  void loadRegFromAddr(
      InstructionGenerationContext &IGC, uint64_t Addr, MCRegister Reg,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const override {
    SmallVector<MCInst> InstrsForWrite;
    generateLoadRegFromAddr(IGC, Addr, Reg, InstrsForWrite);
    addGeneratedInstrsToBB(IGC, InstrsForWrite, *this, MetadataMark);
  }

  void generateLoadRegFromAddr(InstructionGenerationContext &IGC, uint64_t Addr,
                               MCRegister Reg,
                               SmallVectorImpl<MCInst> &Insts) const {
    auto &MBB = IGC.MBB;
    auto &RP = IGC.getRegPool();
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &RI = State.getRegInfo();
    auto XScratchReg = getNonZeroReg("scratch register for addr", RI, RP, MBB,
                                     AccessMaskBit::SupportRW);
    // Form address in scratch register.
    generateWriteValueSeq(IGC, APInt(getRegBitWidth(XScratchReg, IGC), Addr),
                          XScratchReg, Insts);
    Insts.push_back(generateLoadRegFromAddrInReg(IGC, XScratchReg, Reg));
  }

  void storeRegToAddrInReg(
      InstructionGenerationContext &IGC, MCRegister AddrReg, MCRegister Reg,
      unsigned BytesToWrite = 0,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const {
    assert(RISCV::GPRRegClass.contains(AddrReg) &&
           "Expected address register be GPR");
    auto &MBB = IGC.MBB;
    auto &Ins = IGC.Ins;
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &Ctx = State.getCtx();
    const auto &InstrInfo = State.getInstrInfo();
    auto MDNode =
        getMetadataMark(State.getCtx(), MetadataMark, SnippyMetadata::Support);
    if (RISCV::GPRRegClass.contains(Reg)) {
      auto StoreOp = getStoreOpcode(BytesToWrite ? BytesToWrite * RISCV_CHAR_BIT
                                                 : getRegBitWidth(Reg, IGC));
      getInstBuilder(MDNode, *this, MBB, Ins, Ctx, InstrInfo.get(StoreOp))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    } else if (RISCV::FPR32RegClass.contains(Reg) ||
               RISCV::FPR16RegClass.contains(Reg)) {
      assert(BytesToWrite == 0 ||
             BytesToWrite * RISCV_CHAR_BIT == getRegBitWidth(Reg, IGC));
      getInstBuilder(MDNode, *this, MBB, Ins, Ctx, InstrInfo.get(RISCV::FSW))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    } else if (RISCV::FPR64RegClass.contains(Reg)) {
      assert(BytesToWrite == 0 ||
             BytesToWrite * RISCV_CHAR_BIT == getRegBitWidth(Reg, IGC));
      getInstBuilder(MDNode, *this, MBB, Ins, Ctx, InstrInfo.get(RISCV::FSD))
          .addReg(Reg)
          .addReg(AddrReg)
          .addImm(0);
    } else if (RISCV::VRRegClass.contains(Reg)) {
      assert(BytesToWrite == 0 ||
             BytesToWrite * RISCV_CHAR_BIT == getRegBitWidth(Reg, IGC));
      getInstBuilder(MDNode, *this, MBB, Ins, Ctx, InstrInfo.get(RISCV::VS1R_V))
          .addReg(Reg)
          .addReg(AddrReg);
    } else {
      snippy::fatal(
          formatv("Cannot generate store to memory for register {0}", Reg));
    }
  }

  MCRegister
  getTmpRegisterForCheckSumSelfcheck(InstructionGenerationContext &IGC,
                                     const RegPoolWrapper &RP) const override {
    auto &State = IGC.ProgCtx.getLLVMState();
    auto &RI = State.getRegInfo();
    return getNonZeroReg("for accumulating check-sum", RI, RP, IGC.MBB);
  }

  bool canHoldCheckSum(MCRegister Reg) const override {
    // The check-sum is accumulated with XOR, so it lives in a writable GPR.
    return RISCV::GPRRegClass.contains(Reg) && Reg != RISCV::X0;
  }

  void generateRegMove(MachineBasicBlock &MBB, MachineBasicBlock::iterator Ins,
                       LLVMContext &Context, const MCInstrInfo &InstrInfo,
                       MCRegister SrcReg, MCRegister DstReg) const override {
    // FIXME: There is no any limits to support any other MOV kinds, but
    // currently snippy requires only FPR to GPR one
    if (!is_contained(RISCV::GPRRegClass, DstReg))
      snippy::fatal("currently MOV to not GPR register is unsupported");

    if (is_contained(RISCV::GPRRegClass, SrcReg)) {
      getSupportInstBuilder(*this, MBB, Ins, Context, InstrInfo.get(RISCV::ADD),
                            DstReg)
          .addReg(SrcReg)
          .addReg(RISCV::X0);
      return;
    }

    unsigned FMVOpc;
    if (RISCV::FPR64RegClass.contains(SrcReg)) {
      FMVOpc = RISCV::FMV_X_D;
    } else if (RISCV::FPR32RegClass.contains(SrcReg)) {
      FMVOpc = RISCV::FMV_X_W;
    } else if (RISCV::FPR16RegClass.contains(SrcReg)) {
      FMVOpc = RISCV::FMV_X_H;
    } else {
      snippy::fatal("unsupported register pair for MOV generation");
    }

    getSupportInstBuilder(*this, MBB, Ins, Context, InstrInfo.get(FMVOpc),
                          DstReg)
        .addReg(SrcReg);
  }

  void
  generateCheckSumForSelfcheck(InstructionGenerationContext &IGC,
                               MCRegister AccReg, bool OverwriteAcc,
                               ArrayRef<MCRegister> SrcRegs) const override;

  void generateCheckForCheckSumSelfcheck(InstructionGenerationContext &IGC,
                                         MCRegister AccReg,
                                         MCRegister RefReg) const override;

  void storeRegToAddr(InstructionGenerationContext &IGC, uint64_t Addr,
                      MCRegister Reg,
                      unsigned BytesToWrite = 0) const override {
    auto &MBB = IGC.MBB;
    auto RP = IGC.pushRegPool();
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &RI = State.getRegInfo();
    RP->addReserved(getFirstPhysReg(Reg, RI), MBB);
    auto ScratchReg = getNonZeroReg("scratch register for addr", RI, *RP, MBB,
                                    AccessMaskBit::SupportRW);
    auto XRegBitSize = getRegBitWidth(ScratchReg, IGC);

    writeValueToReg(IGC, APInt(XRegBitSize, Addr), ScratchReg);
    storeRegToAddrInReg(IGC, ScratchReg, Reg, BytesToWrite);
  }

  void storeValueToAddr(InstructionGenerationContext &IGC, uint64_t Addr,
                        APInt Value) const override {
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &MBB = IGC.MBB;
    auto &RP = IGC.getRegPool();
    auto &RI = State.getRegInfo();

    Register RegForValue;
    auto ValueRegBitSize = Value.getBitWidth();
    if (ValueRegBitSize > (Reg8Bytes * RISCV_CHAR_BIT))
      RegForValue = RP.getAvailableRegister(
          "to write value", RI, RI.getRegClass(RISCV::VRNoV0RegClassID), MBB,
          AccessMaskBit::SupportRW);
    else {
      RegForValue = getNonZeroReg("to write value", RI, RP, MBB,
                                  AccessMaskBit::SupportRW);
      if (ValueRegBitSize > getRegBitWidth(RegForValue, IGC))
        snippy::fatal(State.getCtx(), "Selfcheck error ",
                      "selfcheck is not implemented for rv32 with D ext");
    }
    writeValueToReg(IGC, Value.zext(getRegBitWidth(RegForValue, IGC)),
                    RegForValue);
    assert(ValueRegBitSize % RISCV_CHAR_BIT == 0);
    storeRegToAddr(IGC, Addr, RegForValue, ValueRegBitSize / RISCV_CHAR_BIT);
  }

  void preselectAccessSizeOperand(InstructionGenerationContext &IGC,
                                  const MCInstrDesc &InstrDesc,
                                  SmallVectorImpl<planning::PreselectedOpInfo>
                                      &Preselected) const override {
    auto Opcode = InstrDesc.getOpcode();
    if (!isZcmpPushPop(Opcode))
      return;

    const auto &ProgCtx = IGC.ProgCtx;
    const auto &Cfg = IGC.getCommonCfg();
    auto &RP = IGC.getRegPool();
    auto Access = (Opcode == RISCV::CM_PUSH) ? AccessMaskBit::PrimaryR
                                             : AccessMaskBit::PrimaryW;

    assert(Preselected.size() <= InstrDesc.getNumOperands() &&
           "Too many preselected Zcmp operands");
    const auto Operands = InstrDesc.operands();
    for (auto [OpIdx, PreselectedOp] : enumerate(Preselected)) {
      // might have some operands already preselected
      StridedImmediate StridedImm;
      if (PreselectedOp.isImm())
        StridedImm = PreselectedOp.getImm();

      const auto &MO =
          generateTargetOperand(InstrDesc, OpIdx, StridedImm, ProgCtx, Cfg);
      assert(MO.isImm() && "In ZcmpPushPop all operands must be immediates");
      auto ImmVal = MO.getImm();

      if (Operands[OpIdx].OperandType == RISCVOp::OPERAND_RLIST) {
        auto RList = shrinkZcmpRListToAvailable(ImmVal, [&](MCRegister Reg) {
          return RP.isReserved(Reg, IGC.MBB, Access);
        });
        if (!RList) {
          auto &State = ProgCtx.getLLVMState();
          auto Name = State.getInstrInfo().getName(Opcode);
          snippy::fatal(
              State.getCtx(), "Cannot generate " + Twine(Name),
              "the register list requires ra, but " +
                  RP.describeReservedAccess(RISCV::X1, Access, &IGC.MBB) + ".");
        }
        ImmVal = *RList;
      }
      PreselectedOp = StridedImmediate(ImmVal);
    }
  }

  // In some instructions, operand selection and memory access patterns are
  // closely coupled. For example, in the Zcmp extension, the access size is
  // determined by the immediate operand values. For such instructions we
  // expect these values to be already preselected.
  AddressGenInfo selectAddrGenInfoForInstr(
      const SnippyProgramContext &ProgCtx, unsigned Opcode,
      const MachineBasicBlock &MBB,
      ArrayRef<planning::PreselectedOpInfo> Preselected = {}) const override {
    assert(countAddrsToGenerate(Opcode) && "Instruction doesn't access memory");
    auto MisalignedAccessMode = getMisalignedAccessMode();
    bool DisableMisalign =
        (MisalignedAccessMode == DisableMisalignedAccessMode::All ||
         (MisalignedAccessMode == DisableMisalignedAccessMode::AtomicsOnly &&
          (isAtomicAMO(Opcode) || isScInstr(Opcode) || isLrInstr(Opcode))));

    if (isZcmpPushPop(Opcode)) {
      [[maybe_unused]] const auto *MIDesc =
          ProgCtx.getOpcodeCache().desc(Opcode);
      assert(
          Preselected.size() == MIDesc->getNumOperands() &&
          "ZcmpPushPop instruction must already have all operands preselected");

      const auto &TM = ProgCtx.getLLVMState().getTargetMachine();
      const auto &RList = Preselected[0];
      assert(RList.isImm() && "Preselected Rlist operand must be immediate");
      const auto &ImmRList = RList.getImm();
      assert(ImmRList.getMax() == ImmRList.getMin());
      auto StackAdjBase =
          RISCVZC::getStackAdjBase(ImmRList.getMax(), is64Bit(TM));

      const auto &SpimmOp = Preselected[1];
      assert(SpimmOp.isImm() &&
             "Preselected StackAdj operand must be immediate");
      const auto &ImmSpimm = SpimmOp.getImm();
      assert(ImmSpimm.getMax() == ImmSpimm.getMin());

      return AddressGenInfo::singleAccess(
          /*AccessSize=*/StackAdjBase + ImmSpimm.getMax(),
          /*Alignment=*/
          getSpillAlignmentInBytes(/* any saved register */ RISCV::X1,
                                   ProgCtx.getLLVMState()),
          /*AllowMisalign=*/!DisableMisalign,
          /*Burst=*/false);
    }

    unsigned SEW = 0;
    auto &TgtCtx = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    if (TgtCtx.hasActiveRVVMode(MBB))
      SEW = static_cast<unsigned>(TgtCtx.getSEW(MBB));
    auto NaturalAlignment = getLoadStoreNaturalAlignment(Opcode, SEW);
    if (!DisableMisalign &&
        NaturalAlignment == 0) // happens for atomic instructions for example
      NaturalAlignment = 1;

    auto MakeGenInfoWithAlignment =
        [NaturalAlignment, DisableMisalign](
            size_t AccessSize, size_t NumElements = 1, size_t MinStride = 0) {
          return AddressGenInfo{AccessSize,
                                NaturalAlignment,
                                /*AllowMisalign=*/!DisableMisalign,
                                /*Burst=*/false,
                                /*NumElements=*/NumElements,
                                /*MinStride=*/MinStride};
        };

    // Simple case for non-RVV instructions.
    if (!isRVV(Opcode))
      return MakeGenInfoWithAlignment(getDataElementWidth(Opcode));

    auto VL = TgtCtx.getVL(MBB);
    if (VL == 0 && !isRVVWholeRegLoadStore(Opcode))
      return MakeGenInfoWithAlignment(0);

    if (isRVVUnitStrideMaskLoadStore(Opcode))
      // RVV unit-stride mask instructions operate similarly to unmasked byte
      // loads or stores (EEW=8), except that the effective vector length is
      // evl=ceil(vl/8) (i.e. EMUL=1)
      VL = divideCeil(VL, 8);

    auto AccessSize = getDataElementWidth(Opcode, static_cast<unsigned>(SEW),
                                          TgtCtx.getVLENB());
    auto NFields = 1u;
    if (isRVVUnitStrideSegLoadStore(Opcode) ||
        isRVVStridedSegLoadStore(Opcode) || isRVVIndexedSegLoadStore(Opcode))
      NFields = getNumFields(Opcode);

    unsigned Stride = 0;
    if (isRVVUnitStrideLoadStore(Opcode) || isRVVUnitStrideFFLoad(Opcode) ||
        isRVVUnitStrideSegLoadStore(Opcode) ||
        isRVVUnitStrideMaskLoadStore(Opcode))
      // We treat RVV unit-stride instructions as one consecutive memory
      // access.
      Stride = AccessSize * NFields;

    if (VL == 0) {
      assert(isRVVWholeRegLoadStore(Opcode));
      return MakeGenInfoWithAlignment(AccessSize * NFields);
    }

    if (TgtCtx.disallowIntersectingMemoryAccesses(Opcode)) {
      // Minimum stride to ensure non-intersecting accesses. breakDownAddr needs
      // to exclude strides / indices that would lead to intersecting memory
      // operations. This ensures that breakDownAddr will be able to fulfil that
      // requirement.
      return MakeGenInfoWithAlignment(AccessSize * NFields, VL,
                                      /*MinStride=*/AccessSize * NFields);
    }

    assert(VL);
    return MakeGenInfoWithAlignment(AccessSize * NFields + (VL - 1) * Stride);
  }

  void excludeFromMemRegsForInstr(
      const MCInstrDesc &InstrDesc, const MCRegisterInfo &RI,
      SmallVectorImpl<Register> &Regs,
      std::optional<MemAddr> Addr = std::nullopt,
      const CommonPolicyConfig *Cfg = nullptr) const override {
    auto Opcode = InstrDesc.getOpcode();

    // If the address value is small enough to fit into immediate,
    // we might use X0 as the base address register.
    if (Addr && Cfg) {
      // But if this opcode has custom (non-uniform) immediate histogram, we
      // can't use X0 because that might ruin the distribution of immediate
      // values.
      const auto &OpcToImmMap = Cfg->ImmHistMap;
      bool IsImmHistUniform =
          OpcToImmMap.empty() ||
          OpcToImmMap.getConfigForOpcode(Opcode).isUniform();
      // Compressed loads and stores can't use X0 at all
      bool IsSimpleLoadStore = isLoadStore(Opcode) || isFPLoadStore(Opcode);

      if (IsSimpleLoadStore && IsImmHistUniform) {
        [[maybe_unused]] auto ImmOpIdx = getImmOperandIdx(InstrDesc);
        assert((InstrDesc.operands()[ImmOpIdx].OperandType ==
                    RISCVOp::OPERAND_SIMM12 ||
                InstrDesc.operands()[ImmOpIdx].OperandType ==
                    RISCVOp::OPERAND_SIMM12_LO));
        // Both LoadStores and FPLoadStores have simm12 immediate
        if (isInt<12>(*Addr))
          return;
      }
    }

    if (!isCLoadStore(Opcode) && !isCFPLoadStore(Opcode)) {
      getPhysRegsFromUnit(RISCV::X0, RI, Regs);
      return;
    }

    SmallVector<Register, 32> Result;
    if (isSPRelative(Opcode)) {
      copy_if(getAddrRegClass(), std::back_inserter(Result),
              [](Register Reg) { return Reg != RISCV::X2; });
    } else {
      copy_if(getAddrRegClass(), std::back_inserter(Result), [](Register Reg) {
        return !is_contained(RISCV::GPRCRegClass, Reg);
      });
    }

    Regs.clear();
    transform(Result, std::back_inserter(Regs), [&RI, this](Register Reg) {
      SmallVector<Register> PhRegs;
      getPhysRegsFromUnit(Reg, RI, PhRegs);
      assert(PhRegs.size() == 1 &&
             "Expect only one reg unit for RISC-V addr reg class");
      return PhRegs.front();
    });
  }

  void
  getSelectionOperandsOrder(InstructionGenerationContext &IGC,
                            const MCInstrDesc &InstrDesc,
                            SmallVectorImpl<unsigned> &Indices) const override {
    // For vector instructions, we first select the operands in which a larger
    // number of registers are formed into a register group in order to minimize
    // cases when there are not enough registers.
    auto NumOperands = InstrDesc.getNumOperands();
    auto &ProgCtx = IGC.ProgCtx;
    const auto &TgtCtx =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    auto &MBB = IGC.MBB;
    Indices.resize(NumOperands);
    std::iota(Indices.begin(), Indices.end(), 0u);
    if (!TgtCtx.hasActiveRVVMode(MBB))
      return;
    std::vector<unsigned> OperandRegsCounts;
    transform(Indices, std::back_inserter(OperandRegsCounts), [&](auto Idx) {
      return TgtCtx.getOperandRegsCount(InstrDesc, Idx, MBB);
    });
    sort(Indices, [&OperandRegsCounts](auto Idx1, auto Idx2) {
      return OperandRegsCounts[Idx1] > OperandRegsCounts[Idx2];
    });
  }

  void excludeRegsForOperand(
      InstructionGenerationContext &IGC, const MCRegisterClass &RC,
      const MCInstrDesc &InstrDesc, unsigned OpIndex,
      ArrayRef<planning::PreselectedOpInfo> PregeneratedOperands,
      SmallVectorImpl<Register> &Result) const override {
    auto Opcode = InstrDesc.getOpcode();
    assert(PregeneratedOperands.size() == InstrDesc.getNumOperands());
    // The operand must be a register operand. The RVV mask operand uses the
    // target-defined OPERAND_VMASK OperandType (it still carries the VMV0
    // register class), so it is not OPERAND_REGISTER.
    auto OperandType = InstrDesc.operands()[OpIndex].OperandType;
    assert((OperandType == MCOI::OperandType::OPERAND_REGISTER ||
            RC.getID() == RISCV::VMV0RegClassID) &&
           "Expected a register operand");
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    const auto &TgtCtx =
        ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    auto &MBB = IGC.MBB;
    auto RCID = RC.getID();
    assert(InstrDesc.getOperandConstraint(OpIndex, MCOI::TIED_TO) == -1);
    if (isSPRelative(Opcode))
      return excludeForSPRelative(RCID, Result);
    if (Opcode == RISCV::CM_MVSA01)
      return excludeForCmMvsa01(OpIndex, PregeneratedOperands, Result);
    // The following restrictions apply only to vector instructions.
    if (!isRVV(Opcode))
      return;
    auto Operands = InstrDesc.operands();
    // GetVReg may return std::nullopt when the operand-register has not been
    // preselected yet (or the operand is not a vector register).
    auto GetVReg = [&](unsigned Idx) -> std::optional<Register> {
      const auto &Op = PregeneratedOperands[Idx];
      if (!Op.isReg() || !isVectorRegClass(Operands[Idx].RegClass))
        return std::nullopt;
      const auto &RegInfo = State.getRegInfo();
      auto Reg = getFirstPhysReg(Op.getReg(), RegInfo);
      [[maybe_unused]] const auto &VRegClass =
          RegInfo.getRegClass(RISCV::VRRegClassID);
      assert(VRegClass.contains(Reg));
      return Reg;
    };
    if (RCID == RISCV::VMV0RegClassID)
      return excludeForVMV0RegClass(OpIndex, IGC, InstrDesc, GetVReg, Result);
    initExcludeResult(OpIndex, InstrDesc, IGC, Result);
    if (isRVVStridedLoadStore(Opcode) || isRVVStridedSegLoadStore(Opcode))
      return excludeForStridedLoadStore(OpIndex, PregeneratedOperands,
                                        InstrDesc, RCID, ProgCtx, Result);
    // Non-vector operand.
    if (!isVectorRegClass(RCID))
      return;

    if (!isNecessaryExcludeRegisters(IGC, InstrDesc))
      return;

    // We exclude registers in three stages:
    //   1. OpIndex == DestIdx (except Stores): We need to exclude the registers
    //      for the destination operand (since there is only one, it is enough
    //      to look at all the already selected source operands).
    constexpr auto DestIdx = 0u;
    if (!InstrDesc.mayStore()) {
      // If destination register in not vector register just return.
      if (!isVectorRegClass(InstrDesc.operands()[DestIdx].RegClass))
        return;
      if (OpIndex == DestIdx)
        return excludeForDest(IGC, InstrDesc, GetVReg, Result);
    }

    //   2. OpIdx == SrcIdx: We need to exclude the registers for the source
    //      operand. We need to take into account the possibly already selected:
    //     2.1. Another source operands
    excludeForSources(InstrDesc, OpIndex, IGC, GetVReg, Result);
    if (InstrDesc.mayStore())
      return;
    if (isRVVIndexedSegLoadStore(Opcode))
      return excludeForIndexedSegLoad(OpIndex, IGC, InstrDesc, GetVReg, Result);
    //     2.2. Destination operand
    // Here we separately process all three relations between DestEEW and EEW.
    auto DestCount = TgtCtx.getOperandRegsCount(InstrDesc, DestIdx, MBB);
    auto Count = TgtCtx.getOperandRegsCount(InstrDesc, OpIndex, MBB);
    // vd not yet preselected
    if (DestCount < Count)
      return;
    auto SEW = static_cast<unsigned>(TgtCtx.getSEW(MBB));
    auto DestEEW = getOperandEEW(InstrDesc, DestIdx, SEW);
    auto EEW = getOperandEEW(InstrDesc, OpIndex, SEW);
    if (DestEEW > EEW)
      return excludeIfDestEEWBiggerEEW(OpIndex, IGC, InstrDesc, GetVReg,
                                       Result);
    return excludeIfDestEEWEqualEEW(Opcode, GetVReg, Result);
  }

  void includeRegs(unsigned Opcode, const MCRegisterClass &RC,
                   SmallVectorImpl<Register> &Result) const override {
    if (RC.getID() != RISCV::VMV0RegClassID || isRVVuseV0RegExplicitly(Opcode))
      return;
    Result.push_back(RISCV::NoRegister);
  }

  const TargetRegisterClass &getAddrRegClass() const override {
    return RISCV::GPRRegClass;
  }

  unsigned getAddrRegLen(const TargetMachine &TM) const override {
    return is64Bit(TM) ? 64u : 32u;
  }

  bool canUseInBurstMode(const MCInstrDesc &InstrDesc) const override {
    auto Opcode = InstrDesc.getOpcode();
    return !isRVVModeSwitch(Opcode) && !isCall(Opcode) &&
           !InstrDesc.isBranch() && !InstrDesc.isReturn() &&
           !isZcmpSPRelative(Opcode);
  }

  bool shouldPreselectOperandInBurstMode(const MCInstrDesc &InstrDesc,
                                         unsigned OpIdx) const override {
    assert(OpIdx < InstrDesc.getNumOperands());
    auto Operands = InstrDesc.operands();
    auto OperandType = Operands[OpIdx].OperandType;
    if (OperandType == RISCVOp::OPERAND_VMASK)
      return true;
    if (OperandType != MCOI::OperandType::OPERAND_REGISTER)
      return false;
    auto Opcode = InstrDesc.getOpcode();
    if (isRVV(Opcode))
      return true;
    if (OpIdx < InstrDesc.getNumDefs())
      return true;
    if (!InstrDesc.mayLoad() && !InstrDesc.mayStore())
      return false;
    return OpIdx == getMemOperandIdx(InstrDesc);
  }

  bool canInitializeOperand(const MCInstrDesc &InstrDesc, unsigned OpIndex,
                            const LLVMState &State) const override {
    auto Opcode = InstrDesc.getOpcode();
    // If it is TIED_TO, this register is already selected.
    if (InstrDesc.getOperandConstraint(OpIndex, MCOI::TIED_TO) >= 0)
      return false;
    // We can't initialize registers before control flow instructions
    if (isBaseCFInstr(Opcode) || isCall(Opcode) || Opcode == RISCV::AUIPC)
      return false;
    assert(InstrDesc.getNumOperands() > OpIndex &&
           "This must be the index of the operand");
    auto Operand = InstrDesc.operands()[OpIndex];
    // Registers that are memory addresses can't be initialized.
    // Their type is OperandType::OPERAND_MEMORY.
    if (Operand.OperandType != MCOI::OperandType::OPERAND_REGISTER)
      return false;
    // Both indexed and stride rvv load/stores has additional 'memory operand'
    // right after main address operand.
    if (isRVVIndexedLoadStore(Opcode) || isRVVIndexedSegLoadStore(Opcode) ||
        isRVVStridedLoadStore(Opcode) || isRVVStridedSegLoadStore(Opcode)) {
      // This operand needs special handling and cannot be initialized.
      auto MemOpIdx = getMemOperandIdx(InstrDesc);
      if (MemOpIdx + 1 == OpIndex)
        return false;
    }
    if (isRVV(Opcode)) {
      auto RC = Operand.RegClass;
      // Vector mask operand (v0 register) should not be initialized
      if (static_cast<unsigned>(RC) == RISCV::VMV0RegClassID)
        return false;
    }
    return true;
  }

  unsigned getImmOffsetAlignmentForMemAccessInst(
      const MCInstrDesc &InstrDesc) const override {
    auto Opcode = InstrDesc.getOpcode();
    // Compressed instructions' offset is required to be aligned to element
    // width
    if (isCLoadStore(Opcode))
      return getDataElementWidth(Opcode);
    return 1;
  }

  StridedImmediate getImmOffsetRangeForMemAccessInst(
      const MCInstrDesc &InstrDesc) const override {
    auto Opcode = InstrDesc.getOpcode();
    assert((isSupportedLoadStore(Opcode) || isAtomicAMO(Opcode)) &&
           "Expected memory access instruction");
    if (isLoadStore(Opcode) || isFPLoadStore(Opcode)) {
      assert(getMemOperandIdx(InstrDesc) + 1 < InstrDesc.getNumOperands());
      auto ImmOpType =
          InstrDesc.operands()[getMemOperandIdx(InstrDesc) + 1].OperandType;
      assert((ImmOpType == RISCVOp::OPERAND_SIMM12 ||
              ImmOpType == RISCVOp::OPERAND_SIMM12_LO));
      return StridedImmediate(APInt::getSignedMinValue(12).getSExtValue(),
                              APInt::getSignedMaxValue(12).getSExtValue(), 1);
    }
    if (isCLoadStore(Opcode) || isCFPLoadStore(Opcode)) {
      auto ImmOpType =
          InstrDesc.operands()[getMemOperandIdx(InstrDesc) + 1].OperandType;
      unsigned BitWidth = 0;
      unsigned ZeroBits = 0;
      switch (ImmOpType) {
      default:
        llvm_unreachable("Unknown ImmOpType");
        // c.lhu, c.sh
      case RISCVOp::OPERAND_UIMM1: {
        BitWidth = 1;
      } break;
        // c.lbu, c.sb
      case RISCVOp::OPERAND_UIMM2: {
        BitWidth = 2;
      } break;
        // c.lh
      case RISCVOp::OPERAND_UIMM2_LSB0: {
        BitWidth = 2;
        ZeroBits = 1;
      } break;
        // Base load/store variants
      case RISCVOp::OPERAND_UIMM7_LSB00: {
        BitWidth = 7;
        ZeroBits = 2;
      } break;
      case RISCVOp::OPERAND_UIMM8_LSB00: {
        BitWidth = 8;
        ZeroBits = 2;
      } break;
        // Loads/stores relative to the stack pointer
      case RISCVOp::OPERAND_UIMM8_LSB000: {
        BitWidth = 8;
        ZeroBits = 3;
      } break;
      case RISCVOp::OPERAND_UIMM9_LSB000: {
        BitWidth = 9;
        ZeroBits = 3;
      } break;
      }
      return StridedImmediate(
          0, APInt::getMaxValue(BitWidth - ZeroBits).getZExtValue() << ZeroBits,
          1 << ZeroBits);
    }
    return StridedImmediate(0);
  }

  unsigned getInternalOpcode(unsigned Opc) const override {
    if (Opc == RISCV::PseudoC_JRB)
      snippy::notice("PseudoC_JRB is deprecated", "Use C_JR instead");
    if (Opc == RISCV::PseudoSnippyCM_JT)
      snippy::fatal("PseudoSnippyCM_JT is not supported, use CM_JT instead");

    switch (Opc) {
    case RISCV::C_JR:
      return RISCV::PseudoC_JRB;
    case RISCV::CM_JT:
      return RISCV::PseudoSnippyCM_JT;
    default:
      return Opc;
    }
  }

  unsigned getOriginalOpcode(unsigned InternalOpc) const override {
    switch (InternalOpc) {
    case RISCV::PseudoC_JRB:
      return RISCV::C_JR;
    case RISCV::PseudoSnippyCM_JT:
      return RISCV::CM_JT;
    default:
      return InternalOpc;
    }
  }

  bool isCall(unsigned Opcode) const override { return snippy::isCall(Opcode); }
  bool isSPRelative(unsigned Opcode) const override {
    return snippy::isSPRelative(Opcode);
  }

  void generateRVVModeUpdate(InstructionGenerationContext &IGC,
                             const MCInstrInfo &InstrInfo,
                             const RVVModeInfo &NewRVVMode,
                             MDNode *MetadataMark) const;

  bool generateRVVModeUpdateIfNeeded(InstructionGenerationContext &IGC,
                                     const MCInstrInfo &InstrInfo,
                                     const RVVModeInfo &NewRVVMode) const;

  void rvvWriteValue(InstructionGenerationContext &IGC, APInt Value,
                     unsigned DstReg) const;

  void rvvUnsafeWriteValueUsingXReg(InstructionGenerationContext &IGC,
                                    APInt Value, unsigned DstReg) const;

  void rvvWriteValueUsingXReg(InstructionGenerationContext &IGC, APInt Value,
                              unsigned DstReg) const;

  std::optional<RVVModeInfo>
  rvvWriteValueUsingXRegAndGetOldMode(InstructionGenerationContext &IGC,
                                      APInt Value, unsigned DstReg) const;

  void rvvWriteValueUsingLoad(InstructionGenerationContext &IGC, APInt Value,
                              unsigned DstReg) const;

  void generateWriteValueFromMemory(InstructionGenerationContext &IGC,
                                    APInt Value, unsigned DstReg,
                                    SmallVectorImpl<MCInst> &Insts) const;

  void generateWriteValueFP(InstructionGenerationContext &IGC, APInt Value,
                            unsigned DstReg,
                            SmallVectorImpl<MCInst> &Insts) const;

  void generateWriteValueV(InstructionGenerationContext &IGC, APInt Value,
                           unsigned DstReg,
                           SmallVectorImpl<MCInst> &Insts) const;

  using SelectConfigurationT =
      WithAvailability<RVVConfiguration> (RVVConfigurationInfo::*)(bool) const;
  WithAvailability<RVVModeInfo>
  createRVVMode(const MachineBasicBlock &MBB,
                const SnippyProgramContext &ProgCtx,
                SelectConfigurationT SelectConfiguration) const;

  void generateVTypeChange(InstructionGenerationContext &IGC,
                           const MCInstrInfo &InstrInfo,
                           const RVVModeInfo &NewRVVMode,
                           MDNode *MetadataMark) const;

  void generateV0MaskUpdate(InstructionGenerationContext &IGC, const APInt VM,
                            const MCInstrInfo &InstrInfo) const;

  // NOTE: VSET{I}VL{I} functions are expected to be called by
  // generateVTypeChange only
  void generateVSETIVLI(InstructionGenerationContext &IGC,
                        const MCInstrInfo &InstrInfo, unsigned VTYPE,
                        unsigned VL, MDNode *MetadataMark) const;

  void generateVSETVLI(InstructionGenerationContext &IGC,
                       const MCInstrInfo &InstrInfo, unsigned VTYPE,
                       unsigned VL, MDNode *MetadataMark) const;

  void generateVSETVL(InstructionGenerationContext &IGC,
                      const MCInstrInfo &InstrInfo, unsigned VTYPE, unsigned VL,
                      MDNode *MetadataMark) const;

  bool isFloatingPoint(MCRegister Reg) const override {
    return snippy::isFloatingPointReg(Reg);
  }

  bool isFloatingPoint(const MCInstrDesc &InstrDesc) const override {
    return snippy::isFloatingPoint(InstrDesc.getOpcode());
  }

  bool canProduceNaN(const MCInstrDesc &InstrDesc) const override {
    return snippy::canProduceNaN(InstrDesc);
  }

  // Get the most superregister and its class id. For example, for F1_H, the
  // pair <F1_D, RISCV::FPR64RegClassID> will be returned, if +d extension is
  // enabled, otherwise it will return <F1_F, RISCV::FPR32RegClassID>
  std::optional<std::pair<MCRegister, unsigned>>
  getMostSuperFPRegWithClassID(const InstructionGenerationContext &InstrGenCtx,
                               const MCRegisterInfo &RI, MCRegister Reg) const {
    assert(isFloatingPoint(Reg));
    static constexpr std::array<unsigned, 4> FPRClassesID{
        RISCV::FPR16RegClassID,
        RISCV::FPR32RegClassID,
        RISCV::FPR64RegClassID,
        RISCV::FPR128RegClassID,
    };

    auto &ST = InstrGenCtx.getSubtarget<RISCVSubtarget>();
    SmallVector<MCRegister, 4> SupRegs(RI.superregs(Reg));
    // When any of the zfh, zfhmin, or f extensions are enabled, we can only
    // unNaN FPR32 registers. UnNaN operations on FPR64 registers require
    // instructions from the d extension, which is not present in these
    // configurations. Also handle the case when we have 32-bit GPR registers
    // and can only overwrite single precision FP registers.
    llvm::erase_if(SupRegs, [&](auto SupReg) {
      if (RI.getRegClass(RISCV::FPR64RegClassID).contains(SupReg) &&
          (!ST.hasStdExtD() || ST.getXLen() == 32))
        return true;
      if (RI.getRegClass(RISCV::FPR128RegClassID).contains(SupReg))
        return true;
      // The merged upstream added FPR256 (``F*_Q2``) pair registers that are
      // super-registers of the scalar FPR registers. They are not scalar FP
      // targets for NaN overwriting (which only cares about FPR16/32/64/128),
      // so drop them just like the FPR128 super-registers above.
      if (RI.getRegClass(RISCV::FPR256RegClassID).contains(SupReg))
        return true;
      return false;
    });
    if (SupRegs.empty())
      return std::nullopt;
    // When the +d extension is enabled, the FPR64 register must be obtained. It
    // is a superregister of FPR32
    if (ST.hasStdExtD())
      llvm::erase_if(SupRegs, [&](auto &&SupReg) {
        return !RI.getRegClass(RISCV::FPR64RegClassID).contains(SupReg);
      });
    assert(SupRegs.size() == 1);
    auto SuperReg = SupRegs.front();
    auto ClassIDIter = llvm::find_if(FPRClassesID, [&](auto ID) {
      return RI.getRegClass(ID).contains(SuperReg);
    });
    assert(ClassIDIter != FPRClassesID.end());
    return std::make_pair(SuperReg, *ClassIDIter);
  }

  // Returns an optional pair of the most super-register for the provided `Reg`
  // and its class. Returns nullopt if a super-register does not exist for the
  // `Reg`.
  std::optional<std::pair<MCRegister, const MCRegisterClass *>>
  tryGetNaNRegisterAndClass(InstructionGenerationContext &InstrGenCtx,
                            MCRegister Reg) const override {
    assert(isFloatingPoint(Reg));

    auto &ProgCtx = InstrGenCtx.ProgCtx;
    auto &RI = ProgCtx.getLLVMState().getRegInfo();
    // We only keeps the most superregister because there's no point in
    // flagging the single-precision register as NaN if we're going to
    // overwrite the double-precision register later.
    if (auto OptPair = getMostSuperFPRegWithClassID(InstrGenCtx, RI, Reg);
        OptPair.has_value()) {
      auto [SuperReg, RegClassID] = OptPair.value();
      // If we write to subreg then super register will become NaN
      return std::make_pair(SuperReg, &RI.getRegClass(RegClassID));
    }
    return std::nullopt;
  }

  std::unique_ptr<AsmPrinter>
  createAsmPrinter(TargetMachine &TM,
                   std::unique_ptr<MCStreamer> Streamer) const override {
    return std::unique_ptr<AsmPrinter>(
        TM.getTarget().createAsmPrinter(TM, std::move(Streamer)));
  }

  CLMBBAddrSelectParams
  getCLMBBAddrSelectParams(const TargetSubtargetInfo &STI) const override {
    const auto &ST = static_cast<const RISCVSubtarget &>(STI);
    return {
        // Code layout allows to create misaligned landing pads intentionally.
        Align(ST.hasStdExtC() ? 2 : 4),
    };
  }

  MachineBasicBlock::iterator
  insertJumpThroughRelocation(InstructionGenerationContext &IGC,
                              uint64_t Addr) const override {
    auto &MBB = IGC.MBB;
    auto Ins = IGC.Ins;
    auto &RP = IGC.getRegPool();
    auto &ProgCtx = IGC.ProgCtx;
    auto &State = ProgCtx.getLLVMState();
    auto &RI = State.getRegInfo();
    auto &InstrInfo = State.getInstrInfo();
    auto &RegClass = RI.getRegClass(RISCV::GPRJALRNonX7RegClassID);
    auto Reg =
        RP.getAvailableRegister("Reg to be used by JALR in relocation", RI,
                                RegClass, MBB, AccessMaskBit::PrimaryRW);
    RP.addReserved(Reg);
    IGC.Ins = MBB.getFirstTerminator();
    loadRegFromAddr(IGC, Addr, Reg);
    IGC.Ins = Ins;
    const auto &Opcode = InstrInfo.get(RISCV::PseudoBRIND);
    return *getSupportInstBuilder(*this, MBB, Ins, State.getCtx(), Opcode)
                .addReg(Reg)
                .addImm(0)
                .getInstr();
  }

  MachineBasicBlock::iterator generateJump(MachineBasicBlock &MBB,
                                           MachineBasicBlock::iterator Ins,
                                           MachineBasicBlock &TBB,
                                           LLVMState &State) const override {
    auto &InstrInfo = State.getInstrInfo();
    return *getSupportInstBuilder(*this, MBB, Ins, State.getCtx(),
                                  InstrInfo.get(RISCV::PseudoBR))
                .addMBB(&TBB)
                .getInstr();
  }

  bool fitsCondBranch(uint64_t Distance) const override {
    return fitsBranch(Distance);
  }

  bool fitsUncondBranch(uint64_t Distance) const override {
    return fitsJump(Distance);
  }

  void addAsmPrinterFlags(MachineInstr &MI) const override {
    // Add DoNotCompress flags only to main instructions as they must correspond
    // to the given histogram. On the other hand, we'd like to compress support
    // instructions as much as possible to reduce total overhead.
    if (!checkMetadata(MI, SnippyMetadata::Support))
      MI.setAsmPrinterFlag(RISCV::DoNotCompress);
  }
}; // class SnippyRISCVTarget

// Check that SnippyRISCVTarget contains only vtable pointer
static_assert(sizeof(SnippyRISCVTarget) == sizeof(SnippyTarget),
              "SnippyRISCVTarget must be stateless");

static void xorRegIntoCheckSum(const SnippyRISCVTarget &Tgt,
                               InstructionGenerationContext &IGC,
                               MCRegister AccReg, MCRegister SrcReg) {
  auto &State = IGC.ProgCtx.getLLVMState();
  getSupportInstBuilder(Tgt, IGC.MBB, IGC.Ins, State.getCtx(),
                        State.getInstrInfo().get(RISCV::XOR), AccReg)
      .addReg(AccReg)
      .addReg(SrcReg);
}

template <typename RangeT>
static void foldGPRsIntoCheckSum(const SnippyRISCVTarget &Tgt,
                                 InstructionGenerationContext &IGC,
                                 MCRegister AccReg, bool OverwriteAcc,
                                 RangeT &&SrcRegs) {
  assert(!SrcRegs.empty() && "Expected at least one register");

  auto &State = IGC.ProgCtx.getLLVMState();

  // If overwrite is allowed, simply move the first reg instead of XORing
  if (OverwriteAcc)
    Tgt.generateRegMove(IGC.MBB, IGC.Ins, State.getCtx(), State.getInstrInfo(),
                        *SrcRegs.begin(), AccReg);

  auto Regs = drop_begin(SrcRegs, OverwriteAcc ? 1 : 0);
  for (auto SrcReg : Regs)
    xorRegIntoCheckSum(Tgt, IGC, AccReg, SrcReg);
}

template <typename RangeT>
static void foldFPRsIntoCheckSum(const SnippyRISCVTarget &Tgt,
                                 InstructionGenerationContext &IGC,
                                 MCRegister AccReg, bool OverwriteAcc,
                                 RangeT &&SrcRegs) {
  assert(!SrcRegs.empty() && "Expected at least one register");

  auto &State = IGC.ProgCtx.getLLVMState();
  auto &Ctx = State.getCtx();
  const auto &InstrInfo = State.getInstrInfo();

  auto RP = IGC.pushRegPool();
  RP->addReserved(AccReg);

  // If overwrite is allowed, simply move the first reg instead of XORing
  if (OverwriteAcc)
    Tgt.generateRegMove(IGC.MBB, IGC.Ins, Ctx, InstrInfo, *SrcRegs.begin(),
                        AccReg);

  // Other FP values reach the check-sum through a GPR.
  auto TmpReg = Tgt.getTmpRegisterForCheckSumSelfcheck(IGC, *RP);

  auto Regs = drop_begin(SrcRegs, OverwriteAcc ? 1 : 0);
  for (auto SrcReg : Regs) {
    Tgt.generateRegMove(IGC.MBB, IGC.Ins, Ctx, InstrInfo, SrcReg, TmpReg);
    xorRegIntoCheckSum(Tgt, IGC, AccReg, TmpReg);
  }
}

static void foldPhysRegIntoVectorCheckSum(const SnippyRISCVTarget &Tgt,
                                          InstructionGenerationContext &IGC,
                                          MCRegister Reg, MCRegister VAccReg) {
  auto &State = IGC.ProgCtx.getLLVMState();
  auto &Ctx = State.getCtx();
  const auto &InstrInfo = State.getInstrInfo();
  auto &MBB = IGC.MBB;
  auto &Ins = IGC.Ins;

  Register RedXorSrc = Reg;

  // VAcc[0] = VAcc[0] ^ xor of all elements of RedXorSrc
  getSupportInstBuilder(Tgt, MBB, Ins, Ctx, InstrInfo.get(RISCV::VREDXOR_VS),
                        VAccReg)
      .addReg(RedXorSrc)
      .addReg(VAccReg)
      .addReg(RISCV::NoRegister);
}

template <typename RangeT>
static void foldVRsIntoCheckSum(const SnippyRISCVTarget &Tgt,
                                InstructionGenerationContext &IGC,
                                MCRegister AccReg, bool OverwriteAcc,
                                RangeT &&SrcRegs) {
  assert(!SrcRegs.empty() && "Expected at least one register");

  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  auto &RI = State.getRegInfo();
  auto &Ctx = State.getCtx();
  const auto &InstrInfo = State.getInstrInfo();
  auto &RGC = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  auto &MBB = IGC.MBB;
  auto RP = IGC.pushRegPool();
  RP->addReserved(AccReg);

  // Check that we have only physical registers (width = VLEN)
  assert(none_of(SrcRegs,
                 [&](Register Reg) { return Tgt.isMultipleReg(Reg, RI); }) &&
         "We expect single (non-multi) vector registers only");

  // Reserve physical src registers, to select scratch registers
  for (auto Reg : SrcRegs)
    RP->addReserved(Reg);

  const auto &VRegClass = RI.getRegClass(RISCV::VRNoV0RegClassID);
  auto VAccReg =
      RP->getAvailableRegister("for RVV check-sum accumulator", RI, VRegClass,
                               MBB, AccessMaskBit::SupportRW);
  RP->addReserved(VAccReg);

  // Reducing at SEW = GPRegSize makes every element as wide as the scalar
  // accumulator can take, so no bits of the check-sum are wasted.
  const auto &RVVModeToRestore = RGC.getRVVModeIfActive(MBB);
  const auto &SupportRVVMode = getSEWXlenVLMaxSupportRVVMode(IGC, MBB);
  bool DidRVVModeChange =
      Tgt.generateRVVModeUpdateIfNeeded(IGC, InstrInfo, SupportRVVMode);

  // vmv.v.i writes a whole group, so zeroing is only valid at LMUL 1.
  assert(RGC.getCurrentRVVCfg(MBB).PrimaryCfg.LMUL == VLMUL::LMUL_1);
  getSupportInstBuilder(Tgt, MBB, IGC.Ins, Ctx, InstrInfo.get(RISCV::VMV_V_I),
                        VAccReg)
      .addImm(0);

  // Fold all source registers into the accumulator
  for (auto Reg : SrcRegs)
    foldPhysRegIntoVectorCheckSum(Tgt, IGC, Reg, VAccReg);

  // The reduction result goes right into AccReg when it has nothing to keep
  auto XDstReg = std::invoke([&]() -> MCRegister {
    if (OverwriteAcc)
      return AccReg;
    return getNonZeroReg("for RVV check-sum transfer", RI, *RP, MBB,
                         AccessMaskBit::SupportRW);
  });

  getSupportInstBuilder(Tgt, MBB, IGC.Ins, Ctx, InstrInfo.get(RISCV::VMV_X_S),
                        XDstReg)
      .addReg(VAccReg);
  if (!OverwriteAcc)
    xorRegIntoCheckSum(Tgt, IGC, AccReg, XDstReg);

  if (DidRVVModeChange) {
    assert(RVVModeToRestore.has_value());
    Tgt.generateRVVModeUpdate(IGC, InstrInfo, *RVVModeToRestore,
                              getMetadataMark(Ctx, SnippyMetadata::Support));
  }
}

void SnippyRISCVTarget::generateCheckSumForSelfcheck(
    InstructionGenerationContext &IGC, MCRegister AccReg, bool OverwriteAcc,
    ArrayRef<MCRegister> SrcRegs) const {
  assert(canHoldCheckSum(AccReg));
  assert((!OverwriteAcc || !SrcRegs.empty()) &&
         "There is nothing to override DstReg with");

  auto RP = IGC.pushRegPool();
  RP->addReserved(AccReg);

  auto FilterByStorage = [&](RegStorageType Storage) {
    return make_filter_range(
        SrcRegs, [=](MCRegister Reg) { return regToStorage(Reg) == Storage; });
  };

  auto GPRs = FilterByStorage(RegStorageType::XReg);
  auto FPRs = FilterByStorage(RegStorageType::FReg);
  auto VRs = FilterByStorage(RegStorageType::VReg);

  // Folds are grouped by storage.
  // The first non-empty group overrides DstReg, the rest xor into it.
  if (!GPRs.empty()) {
    foldGPRsIntoCheckSum(*this, IGC, AccReg, OverwriteAcc, GPRs);
    OverwriteAcc = false;
  }
  if (!FPRs.empty()) {
    foldFPRsIntoCheckSum(*this, IGC, AccReg, OverwriteAcc, FPRs);
    OverwriteAcc = false;
  }
  if (!VRs.empty())
    foldVRsIntoCheckSum(*this, IGC, AccReg, OverwriteAcc, VRs);
}

void SnippyRISCVTarget::generateCheckForCheckSumSelfcheck(
    InstructionGenerationContext &IGC, MCRegister AccReg,
    MCRegister RefReg) const {
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  auto &Tgt = State.getSnippyTarget();
  auto &MBB = IGC.MBB;
  auto &InsertPos = IGC.Ins;
  auto &Ctx = State.getCtx();
  auto &InstrInfo = State.getInstrInfo();

  unsigned TrapOpcode = !IGC.getSubtarget<RISCVSubtarget>().hasStdExtC()
                            ? RISCV::EBREAK
                            : RISCV::C_EBREAK;

  getSupportInstBuilder(Tgt, MBB, InsertPos, Ctx, InstrInfo.get(RISCV::BEQ))
      .addReg(AccReg)
      .addReg(RefReg)
      .addImm(kMaxSupportedInstrSize + (TrapOpcode == RISCV::EBREAK
                                            ? kMaxSupportedInstrSize
                                            : kCompressedInstrSize));

  getSupportInstBuilder(Tgt, MBB, InsertPos, Ctx, InstrInfo.get(TrapOpcode));
}

[[noreturn]]
static void reportInitializationFPRegError(LLVMContext &Ctx, const APInt &Value,
                                           StringRef RegName) {
  snippy::fatal(
      Ctx,
      llvm::formatv("Cannot write value '{}' to an FP register {}",
                    llvm::format_hex(Value.getLimitedValue(), /* Width */ 18,
                                     /* Upper */ true),
                    RegName),
      llvm::formatv(
          "on rv32ifd initializing a FP register with "
          "a non-NaN-boxed value is impossible without the '{}' option",
          InitFRegsFromMemory.ArgStr));
}

static bool isNanBoxedSingle(const APInt &Value) {
  constexpr uint64_t Mask = 0xFFFF'FFFF'0000'0000;
  return (Value.getActiveBits() == 64) && ((Value & Mask) == Mask);
}

static unsigned getOpcodeForGPRToFPRInstrAndPrepareValue(
    LLVMContext &Ctx, const RISCVSubtarget &ST, APInt &Value, unsigned DstReg,
    const MCRegisterInfo &RI) {
  auto XLen = ST.getXLen();

  if (ST.hasStdExtD() && ST.isRV32()) {
    if (isNanBoxedSingle(Value)) {
      Value = Value.trunc(32).zext(XLen);
      return RISCV::FMV_W_X;
    }
    reportInitializationFPRegError(Ctx, Value, RI.getName(DstReg));
  }

  Value = Value.zextOrTrunc(XLen);

  if (RISCV::FPR32RegClass.contains(DstReg))
    return RISCV::FMV_W_X;
  if (RISCV::FPR64RegClass.contains(DstReg) && ST.is64Bit())
    return RISCV::FMV_D_X;
  if (RISCV::FPR16RegClass.contains(DstReg))
    return RISCV::FMV_H_X;

  llvm_unreachable("NumBits should be no larger than XLen");
}

void SnippyRISCVTarget::generateWriteValueFromMemory(
    InstructionGenerationContext &IGC, APInt Value, unsigned DstReg,
    SmallVectorImpl<MCInst> &Insts) const {
  assert((RISCV::VRRegClass.contains(DstReg) ||
          RISCV::FPR64RegClass.contains(DstReg) ||
          RISCV::FPR32RegClass.contains(DstReg) ||
          RISCV::FPR16RegClass.contains(DstReg)) &&
         "unexpected register class in generateWriteValueFromMemory");
  std::string RegClassName =
      RISCV::VRRegClass.contains(DstReg) ? "vector" : "float";

  auto NumBits = getRegBitWidth(DstReg, IGC);
  auto &GP = IGC.ProgCtx.getOrAddGlobalsPoolFor(
      IGC.getSnippyModule(), "Failed to allocate global constant for " +
                                 RegClassName + " register value load");
  auto *GV = GP.createGV(Value, /* Alignment */ NumBits / RISCV_CHAR_BIT,
                         /* Linkage */ GlobalValue::InternalLinkage,
                         /* Name */ "global",
                         /* Reason */ "This is needed for updating of " +
                             RegClassName + " register");
  auto GVAddr = GP.getGVAddress(GV);
  generateLoadRegFromAddr(IGC, GVAddr, DstReg, Insts);

  const auto &SimCtx = IGC.SimCtx;
  if (SimCtx.hasModel())
    SimCtx.notifyMemUpdate(GVAddr, Value);
}

void SnippyRISCVTarget::generateWriteValueFP(
    InstructionGenerationContext &IGC, APInt Value, unsigned DstReg,
    SmallVectorImpl<MCInst> &Insts) const {
  assert(RISCV::FPR64RegClass.contains(DstReg) ||
         RISCV::FPR32RegClass.contains(DstReg) ||
         RISCV::FPR16RegClass.contains(DstReg));

  if (InitFRegsFromMemory) {
    generateWriteValueFromMemory(IGC, Value, DstReg, Insts);
    return;
  }

  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
  auto &RI = State.getRegInfo();
  auto FMVOpc = getOpcodeForGPRToFPRInstrAndPrepareValue(State.getCtx(), ST,
                                                         Value, DstReg, RI);

  // Note that there's no need to manually NaN-box the argument. FMV
  // instructions already do this for us. We could randomize them for a bit more
  // coverage, but that would significantly blow up the code size.

  auto &RP = IGC.getRegPool();
  auto ScratchReg = getNonZeroReg("scratch register for writing FP register",
                                  RI, RP, IGC.MBB, AccessMaskBit::SupportRW);

  generateWriteValueSeq(IGC, Value, ScratchReg, Insts);

  Insts.emplace_back(MCInstBuilder(FMVOpc).addReg(DstReg).addReg(ScratchReg));
}

void SnippyRISCVTarget::generateWriteValueV(
    InstructionGenerationContext &IGC, APInt Value, unsigned DstReg,
    SmallVectorImpl<MCInst> &Insts) const {
  assert(RISCV::VRRegClass.contains(DstReg));

  // TODO: currently this supports only whole register loads, we need to
  // incorporate functionality of rvvWriteValue in this function so it can be
  // used with different rvv-init-modes
  assert(RVVInitModeOpt.getValue() == RVVInitMode::Loads);

  generateWriteValueFromMemory(IGC, Value, DstReg, Insts);
}

// [Unsafe] This function expects certain RVVMode (SEW == XLEN && VL --> max)
void SnippyRISCVTarget::rvvUnsafeWriteValueUsingXReg(
    InstructionGenerationContext &IGC, APInt Value, unsigned DstReg) const {
  LLVM_DEBUG(dbgs() << "Writing to V" << (DstReg - RISCV::V0)
                    << " with a use of a slide1down sequence\n");
  auto &Ins = IGC.Ins;
  auto &MBB = IGC.MBB;
  auto &RP = IGC.getRegPool();
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  [[maybe_unused]] const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
  assert(ST.hasStdExtV());
  auto &RGC = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  const auto &InstrInfo = State.getInstrInfo();

  // Use non-reserved reg as scratch.
  auto &RI = State.getRegInfo();
  auto XScratchReg = getNonZeroReg("scratch register", RI, RP,
                                   MBB, // change getNonZeroReg
                                   AccessMaskBit::SupportRW);

  assert(RISCV::VRRegClass.contains(DstReg));
  const auto SEW = static_cast<unsigned>(RGC.getSEW(MBB));
  const auto VL = RGC.getVL(MBB);
  [[maybe_unused]] const auto VLEN = RGC.getVLEN();
  // An element is transferred through an X register, so it has to fit in one
  assert(SEW <= ST.getXLen() && VL * SEW == VLEN);
  // FIXME: We must set undef flag only when we do initialization. In all
  // other cases it's not quite right to use it. However, I expect the whole
  // this function to be a temporary solution, so it shouldn't be a big
  // problem.
  RegState RegFlags = RegState::Undef;
  for (unsigned Idx = 0; Idx < VL; ++Idx) {
    auto EltValue = Value.extractBitsAsZExtValue(SEW, Idx * SEW);
    writeValueToReg(IGC, APInt(SEW, EltValue), XScratchReg);
    getSupportInstBuilder(*this, MBB, Ins, State.getCtx(),
                          InstrInfo.get(RISCV::VSLIDE1DOWN_VX), DstReg)
        .addReg(DstReg, RegFlags)
        .addReg(XScratchReg)
        // Disable masking
        .addReg(RISCV::NoRegister);
    RegFlags = RegState::NoFlags;
  }
}

// Returns std::nullopt if no RVVMode was installed or if it didn't change
std::optional<RVVModeInfo>
SnippyRISCVTarget::rvvWriteValueUsingXRegAndGetOldMode(
    InstructionGenerationContext &IGC, APInt Value, unsigned DstReg) const {
  auto &ProgCtx = IGC.ProgCtx;
  auto &RGC = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  const auto &MBB = IGC.MBB;
  const auto &State = ProgCtx.getLLVMState();
  const auto &InstrInfo = State.getInstrInfo();

  const auto &RVVModeToRestore = RGC.getRVVModeIfActive(MBB);
  const auto &TmpRVVMode = getSEWXlenVLMaxSupportRVVMode(IGC, MBB);

  bool DidRVVModeChange =
      generateRVVModeUpdateIfNeeded(IGC, InstrInfo, TmpRVVMode);
  rvvUnsafeWriteValueUsingXReg(IGC, Value, DstReg);

  if (DidRVVModeChange)
    return RVVModeToRestore; // will be std::nullopt if no RVVMode were active
  return std::nullopt;
}

void SnippyRISCVTarget::rvvWriteValueUsingXReg(
    InstructionGenerationContext &IGC, APInt Value, unsigned DstReg) const {
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  [[maybe_unused]] const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
  const auto &InstrInfo = State.getInstrInfo();
  assert(ST.hasStdExtV());

  const auto &RVVModeToRestore =
      rvvWriteValueUsingXRegAndGetOldMode(IGC, Value, DstReg);

  if (RVVModeToRestore.has_value()) {
    const auto &MBB = IGC.MBB;
    auto &RGC = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
    assert(!RGC.getActiveRVVMode(MBB).VM &&
           "Support RVV Mode must not change the mask");
    generateVTypeChange(
        IGC, InstrInfo, *RVVModeToRestore,
        getMetadataMark(State.getCtx(), SnippyMetadata::Support));
    RGC.updateActiveRVVModeVM(&MBB, RVVModeToRestore->VM);
  }
}

void SnippyRISCVTarget::rvvWriteValueUsingLoad(
    InstructionGenerationContext &IGC, APInt Value, unsigned DstReg) const {
  LLVM_DEBUG(dbgs() << "Writing to V" << (DstReg - RISCV::V0)
                    << " with a use of load\n");
  auto &SimCtx = IGC.SimCtx;
  auto &ProgCtx = IGC.ProgCtx;
  auto &GP = ProgCtx.getOrAddGlobalsPoolFor(
      IGC.getSnippyModule(),
      "Failed to allocate global constant for RVV register value load");

  auto *GV = GP.createGV(
      Value, /* Alignment */ Value.getBitWidth() / CHAR_BIT,
      /* Linkage */ GlobalValue::InternalLinkage, /* Name */ "global",
      /* Reason */ "This is needed for updating of RVV register");

  auto GVAddr = GP.getGVAddress(GV);
  loadRegFromAddr(IGC, GVAddr, DstReg);
  if (SimCtx.hasModel())
    SimCtx.notifyMemUpdate(GVAddr, Value);
}

void SnippyRISCVTarget::rvvWriteValue(InstructionGenerationContext &IGC,
                                      APInt Value, unsigned DstReg) const {
  assert(IGC.getSubtarget<RISCVSubtarget>().hasStdExtV());
  auto RVVInitMode = RVVInitModeOpt.getValue();
  switch (RVVInitMode) {
  case RVVInitMode::Loads:
    rvvWriteValueUsingLoad(IGC, Value, DstReg);
    return;
  case RVVInitMode::Mixed:
    // Write to V0 using load only in mask mode
    if (DstReg == RISCV::V0) {
      const auto &RGC =
          IGC.ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
      if (RGC.hasActiveRVVMode(IGC.MBB) && RGC.getActiveRVVMode(IGC.MBB).VM) {
        rvvWriteValueUsingLoad(IGC, Value, RISCV::V0);
        return;
      }
    }
    LLVM_FALLTHROUGH;
  case RVVInitMode::Slides:
  case RVVInitMode::Splats:
    rvvWriteValueUsingXReg(IGC, Value, DstReg);
    return;
  }
  llvm_unreachable("Unknown RVVInitMode");
}

WithAvailability<RVVModeInfo> SnippyRISCVTarget::createRVVMode(
    const MachineBasicBlock &MBB, const SnippyProgramContext &ProgCtx,
    SelectConfigurationT SelectConfiguration) const {
  auto &RGC = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  const auto &VUInfo = RGC.getVUConfigInfo();

  unsigned DesiredOpcode =
      selectDesiredModeChangeInstruction(RVVModeChangePreferenceOpt, RGC);
  // VSETIVLI supports only reduced VL
  const bool MustUseReducedVL = (DesiredOpcode == RISCV::VSETIVLI);
  auto [NewRvvCFG, HasAvailableOpcodes] =
      std::invoke(SelectConfiguration, VUInfo, MustUseReducedVL);
  auto VL = NewRvvCFG.PrimaryCfg.VL;
  assert(!(MustUseReducedVL && VL > kMaxVLForVSETIVLI) &&
         "VSETIVLI supports only VLs up to specified maximum");

  auto ProbNoMaskMode = VUInfo.getModeChangeInfo().ProbNoMaskMode;
  auto NewVM = isOne(ProbNoMaskMode) ? std::nullopt
                                     : VUInfo.selectVM(VL, ProbNoMaskMode);

  return {RVVModeInfo{DesiredOpcode, NewVM, NewRvvCFG, &MBB},
          HasAvailableOpcodes};
}

// This function might generate VSET using RVVMode.Config or such where
// VL = VLEN (if VM = all_ones).
void SnippyRISCVTarget::generateV0MaskUpdate(
    InstructionGenerationContext &IGC, const APInt VM,
    const MCInstrInfo &InstrInfo) const {
  assert(!IGC.getRegPool().isReserved(RISCV::V0));
  const auto &MBB = IGC.MBB;
  auto &ProgCtx = IGC.ProgCtx;
  auto &RGC = ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();

  // In case of an illegal configuration, we cannot use generateRVVMaskReset
  // because it uses vmxnor.mm instruction that will throw an exception if vill
  // bit is set, so we use load
  assert(RGC.hasActiveRVVMode(MBB));
  auto VLEN = RGC.getVLEN();
  auto ELEN = RGC.getELEN();
  if (VM.isAllOnes() && RGC.getCurrentRVVCfg(MBB).isLegal(ELEN, VLEN) &&
      !RVVInitModeOpt.isSpecified()) {
    LLVM_DEBUG(dbgs() << "Resetting mask instruction for mask:"
                      << toString(VM, /* Radix */ 16,
                                  /* Signed */ false)
                      << "\n");
    // Mask elements past VL - the tail elements, are always updated with a
    // tail-agnostic policy (VMXNOR_MM guaranties result only on first VL bits)
    generateRVVMaskReset(IGC, InstrInfo, *this);
    return;
  }

  auto WidenVM = VM.zext(VLEN);
  LLVM_DEBUG(
      bool WillUseMemoryInstr =
          RVVInitModeOpt.getValue() == RVVInitMode::Mixed ||
          RVVInitModeOpt.getValue() == RVVInitMode::Loads;
      dbgs() << "Mask update using "
             << (WillUseMemoryInstr ? "memory instruction" : "slides sequence")
             << " for mask:"
             << toString(WidenVM, /* Radix */ 16, /* Signed */ false) << "\n");
  rvvWriteValue(IGC, WidenVM, RISCV::V0);
}

void SnippyRISCVTarget::generateVSETIVLI(InstructionGenerationContext &IGC,
                                         const MCInstrInfo &InstrInfo,
                                         unsigned VTYPE, unsigned VL,
                                         MDNode *MetadataMark) const {
  assert(VL <= kMaxVLForVSETIVLI);
  auto &MBB = IGC.MBB;
  auto &Ins = IGC.Ins;
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &RI = State.getRegInfo();
  auto &RP = IGC.getRegPool();
  auto &RegClass = RI.getRegClass(RISCV::GPRRegClassID);
  auto IsSupport = checkMetadata(MetadataMark, SnippyMetadata::Support);
  auto DstReg = RP.getAvailableRegister("VSETIVLI dst", RI, RegClass, MBB,
                                        IsSupport ? AccessMaskBit::SupportRW
                                                  : AccessMaskBit::PrimaryRW);
  auto MIB = getInstBuilder(MetadataMark, *this, MBB, Ins,
                            ProgCtx.getLLVMState().getCtx(),
                            InstrInfo.get(RISCV::VSETIVLI));
  MIB.addDef(DstReg).addImm(VL).addImm(VTYPE);
}

void SnippyRISCVTarget::generateVSETVLI(InstructionGenerationContext &IGC,
                                        const MCInstrInfo &InstrInfo,
                                        unsigned VTYPE, unsigned VL,
                                        MDNode *MetadataMark) const {
  auto &RP = IGC.getRegPool();
  auto &MBB = IGC.MBB;
  auto &Ins = IGC.Ins;
  auto &ProgCtx = IGC.ProgCtx;
  // TODO 1: if VL is equal to VLMAX we can use X0 if DstReg is not zero
  // TODO 2: if VL is not changed, and DST is zero, scratch VL can be zero
  const auto &RI = ProgCtx.getLLVMState().getRegInfo();
  auto &RegClass = RI.getRegClass(RISCV::GPRRegClassID);
  auto IsSupport = checkMetadata(MetadataMark, SnippyMetadata::Support);
  auto DstReg = RP.getAvailableRegister("for VSETVLI dst", RI, RegClass, MBB,
                                        IsSupport ? AccessMaskBit::SupportRW
                                                  : AccessMaskBit::PrimaryRW);
  auto ScratchRegVL =
      getNonZeroReg("for VSETVLI VL", RI, RP, MBB, AccessMaskBit::SupportRW);
  writeValueToReg(IGC, APInt(IGC.getSubtarget<RISCVSubtarget>().getXLen(), VL),
                  ScratchRegVL);
  auto MIB = getInstBuilder(MetadataMark, *this, MBB, Ins,
                            ProgCtx.getLLVMState().getCtx(),
                            InstrInfo.get(RISCV::VSETVLI));
  MIB.addDef(DstReg);
  MIB.addReg(ScratchRegVL);
  MIB.addImm(VTYPE);
}

void SnippyRISCVTarget::generateVSETVL(InstructionGenerationContext &IGC,
                                       const MCInstrInfo &InstrInfo,
                                       unsigned VTYPE, unsigned VL,
                                       MDNode *MetadataMark) const {
  // TODO 1: if VL is equal to VLMAX we can use X0 if DstReg is not zero
  // TODO 2: if VL is not changed, and DST is zero, scratch VL can be zero
  auto &MBB = IGC.MBB;
  auto &Ins = IGC.Ins;
  auto &ProgCtx = IGC.ProgCtx;
  const auto &RI = ProgCtx.getLLVMState().getRegInfo();
  auto RP = IGC.pushRegPool();
  auto IsSupport = checkMetadata(MetadataMark, SnippyMetadata::Support);
  auto DstReg = RP->getAvailableRegister(
      "for VSETVL dst", RI, RI.getRegClass(RISCV::GPRRegClassID), MBB,
      IsSupport ? AccessMaskBit::SupportRW : AccessMaskBit::PrimaryRW);
  const auto &ST = IGC.getSubtarget<RISCVSubtarget>();
  // TODO: maybe just use GPRNoX0RegClassID class?
  auto [ScratchRegVL, ScratchRegVType] = RP->getNAvailableRegisters<2>(
      "registers for VSETVL VL and VType", RI,
      RI.getRegClass(RISCV::GPRNoX0RegClassID), MBB, AccessMaskBit::SupportRW);
  writeValueToReg(IGC, APInt(ST.getXLen(), VL), ScratchRegVL);
  RP->addReserved(ScratchRegVL);
  writeValueToReg(IGC, APInt(ST.getXLen(), VTYPE), ScratchRegVType);
  auto MIB = getInstBuilder(MetadataMark, *this, MBB, Ins,
                            ProgCtx.getLLVMState().getCtx(),
                            InstrInfo.get(RISCV::VSETVL));
  MIB.addDef(DstReg);
  MIB.addReg(ScratchRegVL);
  MIB.addReg(ScratchRegVType);
}

// generates VSET{I}VL{I} without V0 update
void SnippyRISCVTarget::generateVTypeChange(InstructionGenerationContext &IGC,
                                            const MCInstrInfo &InstrInfo,
                                            const RVVModeInfo &NewRVVMode,
                                            MDNode *MetadataMark) const {
  const auto &Config = NewRVVMode.Config;
  const auto &PrimaryCfg = Config.PrimaryCfg;

  LLVM_DEBUG(dbgs() << "Emit RVV Mode Change: " << Config.toStr() << "\n");
  auto VTYPE = Config.getVTYPE();
  const auto VL = PrimaryCfg.VL;
  auto VsetOpcode = NewRVVMode.VsetOpcode;

  assert(VsetOpcode != RISCV::VSETIVLI || VL <= kMaxVLForVSETIVLI);
  switch (VsetOpcode) {
  case RISCV::VSETIVLI:
    generateVSETIVLI(IGC, InstrInfo, VTYPE, VL, MetadataMark);
    break;
  case RISCV::VSETVLI:
    generateVSETVLI(IGC, InstrInfo, VTYPE, VL, MetadataMark);
    break;
  case RISCV::VSETVL:
    generateVSETVL(IGC, InstrInfo, VTYPE, VL, MetadataMark);
    break;
  default:
    llvm_unreachable("unexpected OpcodeRequested for generateVTypeChange");
  }

  auto &RGC = IGC.ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  RGC.updateActiveRVVModeConfig(&IGC.MBB, VsetOpcode, NewRVVMode.Config);
}

void generateVXRMUpdate(InstructionGenerationContext &IGC,
                        VXRMMode RoundingMode, const MCInstrInfo &InstrInfo) {
  auto &MBB = IGC.MBB;
  const auto &Ins = IGC.Ins;
  const auto &Tgt = IGC.ProgCtx.getLLVMState().getSnippyTarget();
  getSupportInstBuilder(Tgt, MBB, Ins,
                        MBB.getParent()->getFunction().getContext(),
                        InstrInfo.get(RISCV::WriteVXRMImm))
      .addImm(static_cast<int64_t>(RoundingMode));
}

static void generateVXRMUpdateIfNeeded(InstructionGenerationContext &IGC,
                                       const RVVModeInfo &NewRVVMode,
                                       const MCInstrInfo &InstrInfo) {
  const auto &RGC =
      IGC.ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  if (!RGC.getVUConfigInfo().isVXRMUpdateNeeded())
    return;

  if (RGC.hasActiveRVVMode(IGC.MBB)) {
    const auto &PrevRVVMode = RGC.getActiveRVVMode(IGC.MBB);
    if (NewRVVMode.Config.XRM == PrevRVVMode.Config.XRM)
      return;
  }
  return generateVXRMUpdate(IGC, NewRVVMode.Config.XRM, InstrInfo);
}

void SnippyRISCVTarget::generateRVVModeUpdate(InstructionGenerationContext &IGC,
                                              const MCInstrInfo &InstrInfo,
                                              const RVVModeInfo &NewRVVMode,
                                              MDNode *MetadataMark) const {
  auto &RGC = IGC.ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  generateVXRMUpdateIfNeeded(IGC, NewRVVMode, InstrInfo);
  generateVTypeChange(IGC, InstrInfo, NewRVVMode, MetadataMark);
  RGC.updateActiveRVVModeVM(&IGC.MBB, NewRVVMode.VM);
  if (NewRVVMode.VM)
    generateV0MaskUpdate(IGC, *NewRVVMode.VM, InstrInfo);
}

// Returns false if we don't need to restore the mode that was. Always counts as
// support.
bool SnippyRISCVTarget::generateRVVModeUpdateIfNeeded(
    InstructionGenerationContext &IGC, const MCInstrInfo &InstrInfo,
    const RVVModeInfo &NewRVVMode) const {
  const auto &RGC =
      IGC.ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  const auto &MBB = IGC.MBB;

  bool HasActiveMode = RGC.hasActiveRVVMode(MBB);
  if (HasActiveMode && RGC.getActiveRVVMode(MBB) == NewRVVMode)
    return false;

  auto &Ctx = IGC.ProgCtx.getLLVMState().getCtx();
  generateRVVModeUpdate(IGC, InstrInfo, NewRVVMode,
                        getMetadataMark(Ctx, SnippyMetadata::Support));
  return HasActiveMode;
}

static void dumpRvvConfigurationInfo(StringRef FilePath,
                                     const RVVConfigurationInfo &RVVCfg) {
  if (FilePath.empty()) {
    RVVCfg.print(outs());
    return;
  }

  auto ReportFileError = [FilePath](const std::error_code &EC) {
    snippy::fatal(formatv("could not create {0} for RVV config dump: {1}",
                          FilePath, EC.message()));
  };
  // TODO: this code is a rather common pattern. Probably, it should be
  // factored-out to a separate function
  std::error_code EC;
  raw_fd_ostream OS(FilePath, EC);
  if (EC)
    ReportFileError(EC);

  RVVCfg.print(OS);

  if (OS.has_error())
    ReportFileError(OS.error());
}

static void checkThatRVVInitModeSupportsReinit(const OpcodeHistogram &Hist) {
  auto IsRVVOpcode = [](auto &&Opc) -> bool { return isRVV(Opc); };

  if (none_of(Hist.uniqueOpcodes(), IsRVVOpcode))
    return;
  // Register reinitialization uses generateWriteValueV function, which always
  // uses loads for writing to a register
  if (RVVInitModeOpt.getValue() != RVVInitMode::Loads)
    snippy::fatal("Currently reinitialization of vector registers requires "
                  "rvv-init-mode=loads. Please specify rvv-init-mode=loads");
}

static DenseSet<unsigned>
matchRVVOpcodesWithDisallowedIntersectingAccesses(const OpcodeHistogram &OpHist,
                                                  const MCInstrInfo &MCII) {
  if (!RVVDisallowIntersectingMemAccesses.isSpecified())
    return {};

  auto &OpcRegex = *RVVDisallowIntersectingMemAccesses.getValue().RegexPtr;
  DenseSet<unsigned> MatchedOpcodes;
  for (auto Opcode : make_filter_range(
           make_first_range(OpHist.topOpcodes()), [](unsigned Opc) {
             return isRVVStridedStore(Opc) || isRVVStridedSegStore(Opc) ||
                    isRVVIndexedUnorderedLoadStore(Opc) ||
                    isRVVIndexedUnorderedSegLoadStore(Opc);
           })) {
    if (OpcRegex.match(MCII.getName(Opcode)))
      MatchedOpcodes.insert(Opcode);
  }

  if (MatchedOpcodes.empty())
    snippy::warn(
        WarningName::InconsistentOptions,
        Twine("option ")
            .concat(RVVDisallowIntersectingMemAccesses.ArgStr)
            .concat(" has no effect"),
        Twine("regex '")
            .concat(RVVDisallowIntersectingMemAccesses.getValue().Str)
            .concat("' did not match any relevant opcodes from the histogram"));

  return DenseSet<unsigned>(MatchedOpcodes.begin(), MatchedOpcodes.end());
}

std::unique_ptr<TargetGenContextInterface>
SnippyRISCVTarget::createTargetContext(LLVMState &State, const Config &Cfg,
                                       const TargetSubtargetInfo *STI,
                                       const RegPoolWrapper &RP) const {
  assert(STI);
  const auto &ST = static_cast<const RISCVSubtarget &>(*STI);
  auto RISCVCfg =
      RISCVConfigurationInfo::constructConfiguration(State, Cfg, ST);
  auto RGC = std::make_unique<RISCVGeneratorContext>(
      std::move(RISCVCfg), matchRVVOpcodesWithDisallowedIntersectingAccesses(
                               Cfg.Histogram, State.getInstrInfo()));
  const auto &VUInfo = RGC->getVUConfigInfo();

  if (DumpRVVConfigurationInfo.isSpecified())
    dumpRvvConfigurationInfo(/*FilePath=*/DumpRVVConfigurationInfo.getValue(),
                             VUInfo);

  if (Cfg.DefFlowConfig.isApplyValuegramEachInstr())
    checkThatRVVInitModeSupportsReinit(Cfg.Histogram);

  return std::move(RGC);
}

std::unique_ptr<TargetConfigInterface>
SnippyRISCVTarget::createTargetConfig() const {
  return std::make_unique<RISCVConfigInterface>();
}

std::unique_ptr<SimulatorInterface>
SnippyRISCVTarget::createSimulator(llvm::snippy::DynamicLibrary &ModelLib,
                                   const SimulationConfig &Cfg,
                                   const TargetGenContextInterface *TgtGenCtx,
                                   RVMCallbackHandler *CallbackHandler,
                                   const TargetSubtargetInfo &SubTgt) const {
  const auto &Subtarget = static_cast<const RISCVSubtarget &>(SubTgt);
  unsigned VLENB = 0;
  if (Subtarget.hasStdExtV()) {
    assert(TgtGenCtx);
    const RISCVGeneratorContext *TgtCtx =
        static_cast<const RISCVGeneratorContext *>(TgtGenCtx);
    VLENB = TgtCtx->getVLEN();
  }

  auto MisalignedAccessMode = getMisalignedAccessMode();
  return createRISCVSimulator(
      ModelLib, Cfg, CallbackHandler, Subtarget, VLENB,
      !(MisalignedAccessMode == DisableMisalignedAccessMode::All));
}

const MCRegisterClass &
SnippyRISCVTarget::getRegClass(const InstructionGenerationContext &IGC,
                               unsigned OperandRegClassID, unsigned OpIndex,
                               const MCInstrDesc &InstrDesc,
                               const MCRegisterInfo &RegInfo) const {
  auto Opcode = InstrDesc.getOpcode();
  const auto &MBB = IGC.MBB;
  const auto &ProgCtx = IGC.ProgCtx;
  const auto &TgtCtx =
      ProgCtx.getTargetContext().getImpl<RISCVGeneratorContext>();
  if (!isRVV(Opcode) || !TgtCtx.hasActiveRVVMode(MBB) ||
      (OperandRegClassID != RISCV::VRRegClassID))
    return RegInfo.getRegClass(OperandRegClassID);

  auto [RegNumMult, IsFractional] =
      TgtCtx.getOperandEMUL(InstrDesc, OpIndex, MBB);
  if (IsFractional)
    RegNumMult = 1;
  // Special handling for Vector Load/Store Segment Instructions, because
  // this instructions moves subarrays.
  if ((isRVVUnitStrideSegLoadStore(Opcode) ||
       isRVVStridedSegLoadStore(Opcode) || isRVVIndexedSegLoadStore(Opcode)) &&
      OpIndex == 0 /* vector destination register group */)
    return getRVVSegLoadStoreRegClassForVd(Opcode, RegNumMult, RegInfo);

  switch (RegNumMult) {
  case 1:
    return RegInfo.getRegClass(OperandRegClassID);
  case 2:
    return RegInfo.getRegClass(RISCV::VRM2RegClassID);
  case 4:
    return RegInfo.getRegClass(RISCV::VRM4RegClassID);
  case 8:
    return RegInfo.getRegClass(RISCV::VRM8RegClassID);
  default:
    return RegInfo.getRegClass(OperandRegClassID);
  }
}

} // anonymous namespace

static SnippyTarget *getTheRISCVSnippyTarget() {
  static SnippyRISCVTarget Target;
  return &Target;
}

void InitializeRISCVSnippyTarget() {
  SnippyTarget::registerTarget(getTheRISCVSnippyTarget());
}

} // namespace snippy
} // namespace llvm
