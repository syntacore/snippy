//===-- GenerationUtils.cpp -------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "snippy/Generator/Generation.h"
#include "snippy/Config/FPUSettings.h"
#include "snippy/Config/FunctionDescriptions.h"
#include "snippy/Config/ImmediateHistogram.h"
#include "snippy/Config/Selfcheck.h"
#include "snippy/Generator/Backtrack.h"
#include "snippy/Generator/CallGraphState.h"
#include "snippy/Generator/GenerationRequest.h"
#include "snippy/Generator/GenerationUtils.h"
#include "snippy/Generator/Policy.h"
#include "snippy/Generator/SMCManager.h"
#include "snippy/Generator/SimulatorContext.h"
#include "snippy/Generator/SnippyFunctionMetadata.h"
#include "snippy/Generator/SnippyLoopInfo.h"
#include "snippy/Generator/SnippyOperandGenerator.h"
#include "snippy/Support/Options.h"

#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/MC/MCDisassembler/MCDisassembler.h"
#include "llvm/MC/MCInstPrinter.h"
#include "llvm/Support/FormatVariadic.h"

namespace llvm {
namespace snippy {
template <typename InstrItType> struct SelfcheckAnnotationInfo {
  InstrItType Inst{};
  Register DestReg;

  SelfcheckAnnotationInfo(InstrItType Inst, Register Reg)
      : Inst(Inst), DestReg(Reg) {}
};

template <typename InstrItType> struct SelfcheckFirstStoreInfo {
  InstrItType FirstStoreInstrPos;
  MemAddr Address;

  SelfcheckFirstStoreInfo(InstrItType InstrPos, MemAddr Address)
      : FirstStoreInstrPos(InstrPos), Address(Address) {}
};

template <typename InstrItType> struct SelfcheckIntermediateInfo {
  InstrItType NextInsertPos;
  SelfcheckFirstStoreInfo<InstrItType> FirstStoreInfo;
};
} // namespace snippy

template <typename InstrItType>
struct DenseMapInfo<snippy::SelfcheckAnnotationInfo<InstrItType>> {
  static inline snippy::SelfcheckAnnotationInfo<InstrItType> getEmptyKey() {
    return {InstrItType{}, ~0U};
  }
  static inline snippy::SelfcheckAnnotationInfo<InstrItType> getTombstoneKey() {
    return {InstrItType{}, ~0U - 1};
  }
  static unsigned
  getHashValue(const snippy::SelfcheckAnnotationInfo<InstrItType> &Val) {
    return Val.DestReg * 37U;
  }

  static bool isEqual(const snippy::SelfcheckAnnotationInfo<InstrItType> &LHS,
                      const snippy::SelfcheckAnnotationInfo<InstrItType> &RHS) {
    return LHS.DestReg == RHS.DestReg;
  }
};

namespace snippy {

#define DEBUG_TYPE "instruction generation"

extern cl::OptionCategory Options;

static snippy::opt<bool>
    GenerateInsertionPointHints("generate-insertion-point-hints",
                                cl::desc("Generate hint instructions in places "
                                         "where it's safe to mutate snippet"),
                                cl::Hidden, cl::init(false));
static snippy::opt<unsigned>
    BTThreshold("bt-threshold",
                cl::desc("the maximal number of back-tracking events"),
                cl::Hidden, cl::init(10000));

static snippy::opt<unsigned> SizeErrorThreshold(
    "size-error-threshold",
    cl::desc("the maximal number of attempts to generate code fitting size"),
    cl::Hidden, cl::init(5));

static void generateInsertionPointHint(
    planning::InstructionGenerationContext &InstrGenCtx) {
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();
  SnippyTgt.generateNop(InstrGenCtx);
}

enum class GenerationStatus {
  Ok,
  BacktrackingFailed,
  InterpretFailed,
  SizeFailed,
};

static bool preInterpretBacktracking(const MachineInstr &MI, LLVMState &State,
                                     Backtrack &BT) {
  if (!BT.isInstrValid(MI, State.getSnippyTarget()))
    return false;
  // TODO: maybe there will be another one way for back-tracking?
  return true;
}

template <typename InstrIt>
GenerationStatus interpretInstrs(InstrIt Begin, InstrIt End, LLVMState &State,
                                 const SimulatorContext &SimCtx) {
  auto &I = SimCtx.getInterpreter();
  assert(SimCtx.hasTrackingMode());

  for (auto &MI : iterator_range(Begin, End)) {
    if (SimCtx.BT && !preInterpretBacktracking(MI, State, *SimCtx.BT))
      return GenerationStatus::BacktrackingFailed;
    I.addInstr(MI, State);
    if (I.step() != ExecutionResult::Success)
      return GenerationStatus::InterpretFailed;
  }
  return GenerationStatus::Ok;
}

// TODO: We need other ways of this function implemetation
template <typename InstrIt>
std::vector<InstrIt> collectSelfcheckCandidates(
    InstrIt Begin, InstrIt End, const CommonPolicyConfig &CommonCfg,
    SnippyProgramContext &ProgCtx,
    AsOneGenerator<bool, true, false> &SelfcheckPeriodTracker) {
  const auto &ST = ProgCtx.getLLVMState().getSnippyTarget();
  std::vector<InstrIt> FilteredCandidates;
  std::copy_if(Begin, End, std::back_inserter(FilteredCandidates),
               [](const auto &MI) {
                 return !checkMetadata(MI, SnippyMetadata::Support);
               });
  std::vector<InstrIt> Candidates;

  for (auto &PrimInstrIt : FilteredCandidates) {
    if (!SelfcheckPeriodTracker())
      continue;
    assert(CommonCfg.TrackCfg.Selfcheck);
    if (ST.isSelfcheckAllowed(ProgCtx, *CommonCfg.TrackCfg.Selfcheck,
                              *PrimInstrIt))
      Candidates.push_back(PrimInstrIt);
  }
  return Candidates;
}

static void storeRefValue(InstructionGenerationContext &InstrGenCtx,
                          MemAddr Addr, APInt Val) {
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  // TODO: this should not be here
  if (InstrGenCtx.getCommonCfg().TrackCfg.Selfcheck->Mode ==
      SelfcheckMode::Memory) {
    ProgCtx.getMemoryManager().writeValueToWriteOnlyAddr(Val, Addr);
    return;
  }
  ProgCtx.getLLVMState().getSnippyTarget().storeValueToAddr(InstrGenCtx, Addr,
                                                            Val);
}

static void selfcheckOverflowGuard(const SectionDesc &SelfcheckSection,
                                   unsigned long long SCAddress) {
  if (SCAddress >= SelfcheckSection.VMA + SelfcheckSection.Size)
    snippy::fatal("Selfcheck section overflow. Try to provide "
                  "\"selfcheck\" section description in layout file");
}
// Returns iterator to the first inserted instruction. So [returned It;
// InsertPos) contains inserted instructions.
// Register pool is taken by value as we'll do some local reservations on top
// of the existing register pool. All changes made must be canceled at the
// function exit.
SelfcheckIntermediateInfo<MachineBasicBlock::iterator>
storeRefAndActualValueForSelfcheck(
    Register DestReg, planning::InstructionGenerationContext &InstrGenCtx) {
  auto InsertPos = InstrGenCtx.Ins;
  auto &SimCtx = InstrGenCtx.SimCtx;
  assert(SimCtx.SCI);
  assert(SimCtx.SCI->CurrentAddress);
  auto &SCAddress = *SimCtx.SCI->CurrentAddress;
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  const auto &ST = ProgCtx.getLLVMState().getSnippyTarget();
  auto &I = SimCtx.getInterpreter();
  auto MaybeRegValue = I.readReg(DestReg);

  auto RegValue =
      SNIPPY_UNWRAP_EXPECTED(MaybeRegValue, "failed to read dst reg");

  assert(InstrGenCtx.MBB.begin() != InsertPos);
  auto FirstInserted = std::prev(InsertPos);

  ST.storeRegToAddr(InstrGenCtx, SCAddress, DestReg);
  SelfcheckFirstStoreInfo<MachineBasicBlock::iterator> FirstStoreInfo{
      std::prev(InsertPos), SCAddress};
  SCAddress += ProgramConfig::getSCStride();
  auto &SelfcheckSection = ProgCtx.getSelfcheckSection();
  selfcheckOverflowGuard(SelfcheckSection, SCAddress);
  storeRefValue(InstrGenCtx, SCAddress, RegValue);
  SCAddress += ProgramConfig::getSCStride();
  selfcheckOverflowGuard(SelfcheckSection, SCAddress);

  return {std::next(FirstInserted), FirstStoreInfo};
}

template <typename CheckRegsRangeT>
static void generateRegisterBasedSelfcheckRoutine(
    CheckRegsRangeT SelfcheckRegsRange,
    planning::InstructionGenerationContext &InstrGenCtx) {
  if (!range_size(SelfcheckRegsRange))
    return;

  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &ST = State.getSnippyTarget();
  auto RP = InstrGenCtx.pushRegPool();

  // Ins never moves and marks the end of the routine
  const auto InsPoint = InstrGenCtx.Ins;
  assert(InstrGenCtx.MBB.begin() != InsPoint &&
         "Selfcheck is expected to follow the instructions it checks");

  const auto RoutineStart = std::prev(InsPoint);

  SmallVector<MCRegister> RegsToCheck;
  RegsToCheck.reserve(SelfcheckRegsRange.size());
  transform(SelfcheckRegsRange, std::back_inserter(RegsToCheck),
            [](const auto &Def) { return Def.DestReg; });

  // Reg that holds the computed check-sum. Checked registers are not needed
  // afterwards, so one of them can seed the check-sum.
  const auto *InitialAccIt = find_if(
      RegsToCheck, [&ST](MCRegister Reg) { return ST.canHoldCheckSum(Reg); });
  const bool HasInitAcc = (InitialAccIt != RegsToCheck.end());

  MCRegister AccReg;
  if (HasInitAcc) {
    AccReg = *InitialAccIt;
    // Remove seed register from the list
    RegsToCheck.erase(InitialAccIt);
  } else {
    // Checked registers are reserved so that the scratch does not overlap them
    auto TmpRP = InstrGenCtx.pushRegPool();
    for (auto Reg : RegsToCheck)
      TmpRP->addReserved(Reg);
    AccReg = ST.getTmpRegisterForCheckSumSelfcheck(InstrGenCtx, *TmpRP);
  }
  RP->addReserved(AccReg);

  assert(none_of(RegsToCheck,
                 [&](MCRegister Reg) {
                   return State.getRegInfo().regsOverlap(AccReg, Reg);
                 }) &&
         "AccReg must not intersect RegsToCheck");

  if (!RegsToCheck.empty())
    ST.generateCheckSumForSelfcheck(InstrGenCtx, AccReg,
                                    /*OverrideDst=*/!HasInitAcc, RegsToCheck);

  // Reg that will hold the reference check-sum
  auto TmpReg = ST.getTmpRegisterForCheckSumSelfcheck(InstrGenCtx, *RP);
  RP->addReserved(TmpReg);

  auto &I = InstrGenCtx.SimCtx.getInterpreter();
  auto InterpretEmittedSince = [&](MachineBasicBlock::iterator Mark,
                                   MachineBasicBlock::iterator End) {
    if (!I.executeChainOfInstrs(State, std::next(Mark), End))
      I.reportSimulationFatalError(
          "Failed to execute chain of instructions in tracking mode");
  };

  InterpretEmittedSince(RoutineStart, InsPoint);
  auto RefValue =
      SNIPPY_UNWRAP_EXPECTED(I.readReg(AccReg), "failed to read Acc Reg");

  const auto CheckStart = std::prev(InsPoint);
  ST.writeValueToReg(InstrGenCtx, RefValue, TmpReg);
  ST.generateCheckForCheckSumSelfcheck(InstrGenCtx, TmpReg, AccReg);
  InterpretEmittedSince(CheckStart, std::prev(InsPoint));
}

template <typename CheckRegsRangeT>
static void generateMemoryBasedSelfcheckRoutine(
    CheckRegsRangeT SelfcheckRegsRange,
    planning::InstructionGenerationContext &InstrGenCtx) {
  if (!range_size(SelfcheckRegsRange))
    return;

  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  auto ItEnd = InstrGenCtx.Ins;
  const auto &ST = State.getSnippyTarget();
  auto &SimCtx = InstrGenCtx.SimCtx;
  // Insert self-check instructions after current batch of instructions. This
  // allows the result of the primary instruction to be first postprocessed,
  // and then stored.
  // For example, this is useful in cases when it is known that the result of
  // the primary instructions is an undefined value which mustn't be committed
  // to memory.
  // We'll insert selfcheck for registers in reverse order starting from the
  // last recently used register. Each insertion will happen right before the
  // previous one. This simplifies registers reservation as we don't have (and
  // shouldn't) 'unreserve' mechanism for a given register. Small example:
  //   Definitions to be selfchecked:
  //     r1 = ...
  //     r2 = ...
  //     r3 = ...
  //     some possible postprocessing
  //   After selfcheck insertion:
  //     r1 = ...
  //     r2 = ...
  //     r3 = ...
  //     some possible postprocessing
  //     r1 selfcheck  <---- inserted third, support instructions cannot use r2
  //                         and r3.
  //     r2 selfcheck  <---- inserted second, support instructions cannot use
  //                         r3, but can use r1.
  //     r3 selfcheck  <---- inserted first, support instruction can use r1, r2.

  using DefT = std::decay_t<decltype(*SelfcheckRegsRange.begin())>;
  auto InsPoint = ItEnd;
  auto RP = InstrGenCtx.pushRegPool();
  std::vector<
      std::pair<decltype(DefT::Inst), SelfcheckFirstStoreInfo<decltype(ItEnd)>>>
      StoresInfo;

  for (const auto &Def : SelfcheckRegsRange) {
    SmallVector<Register> DefRegs;
    ST.getPhysRegsWithoutOverlaps(Def.DestReg, State.getRegInfo(), DefRegs);
    for (auto Reg : DefRegs) {
      RP->addReserved(Reg);

      auto SelfcheckInterInfo =
          storeRefAndActualValueForSelfcheck(Reg, InstrGenCtx);
      InsPoint = InstrGenCtx.Ins = SelfcheckInterInfo.NextInsertPos;
      // Collect information about first generated selfcheck store for a primary
      // instr
      StoresInfo.emplace_back(Def.Inst, SelfcheckInterInfo.FirstStoreInfo);
    }
  }
  InstrGenCtx.Ins = ItEnd;

  // Add collected information about generated selfcheck stores for selfcheck
  // annotation. Distances are only final once every insertion is done.
  for (const auto &[Inst, StoreInfo] : StoresInfo)
    InstrGenCtx.getSnippyModule()
        .getOrAddResult<SelfcheckMap>()
        .addToSelfcheckMap(
            StoreInfo.Address,
            std::distance(Inst, std::next(StoreInfo.FirstStoreInstrPos)));

  auto &I = SimCtx.getInterpreter();
  if (!I.executeChainOfInstrs(State, InsPoint, ItEnd))
    I.reportSimulationFatalError(
        "Failed to execute chain of instructions in tracking mode");
}

struct GenerationResult {
  GenerationStatus Status;
  GenerationStatistics Stats;
};

static const auto &getAvailableFloatSemantics() {
  // (TODO): Some further work should be done to select the correct semantics
  // from MCRegister. For now snippy supports only IEEE formats.
  static const auto AvailableSemantics = std::array<const fltSemantics *, 3>{
      &APFloat::IEEEhalf(), &APFloat::IEEEsingle(), &APFloat::IEEEdouble()};
  return AvailableSemantics;
}

static Expected<const fltSemantics &>
getFloatSemanticsForRegClass(const MCRegisterClass &MCRegClass) {
  auto RegWidth = MCRegClass.getSizeInBits();
  assert(RegWidth);
  auto &AvailableSemantics = getAvailableFloatSemantics();
  auto Found =
      llvm::find_if(AvailableSemantics, [&](const fltSemantics *Semantics) {
        return RegWidth == APFloat::getSizeInBits(*Semantics);
      });
  if (Found == AvailableSemantics.end())
    return createStringError(inconvertibleErrorCode(),
                             "No float semantics available for register class");
  auto *Sem = *Found;
  assert(Sem);
  return *Sem;
}

static void
overwriteFPRegValue(planning::InstructionGenerationContext &InstrGenCtx,
                    MCRegister Reg, const MCRegisterClass &MCRegClass) {
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  const auto &Tgt = ProgCtx.getLLVMState().getSnippyTarget();
  assert(Tgt.isFloatingPoint(Reg));

  auto MaybeSelectedSemantics = getFloatSemanticsForRegClass(MCRegClass);
  auto &SelectedSemantics = SNIPPY_UNWRAP_EXPECTED(
      MaybeSelectedSemantics, "failed to get float semantics");

  Expected<APIntWithSign> ValueToWriteOrErr =
      InstrGenCtx.getOrCreateFloatOverwriteValueSampler(SelectedSemantics)
          .sample();

  auto ValueToWrite =
      SNIPPY_UNWRAP_EXPECTED(ValueToWriteOrErr, "faled to sample value").Value;
  assert(ValueToWriteOrErr->Value.getBitWidth() ==
         APFloat::semanticsSizeInBits(SelectedSemantics));

  auto RP = InstrGenCtx.pushRegPool();
  Tgt.writeValueToReg(InstrGenCtx, ValueToWrite, Reg);

  APFloat SupportVal(SelectedSemantics, ValueToWrite);
  auto RegState =
      SupportVal.isNaN() ? FPRNaNState::DEFINITELY_NAN : FPRNaNState::NOT_NAN;
  InstrGenCtx.NaNIdent.markRegisterWithNaNState(Reg, MCRegClass, RegState);
}

static bool isDestinationRegister(const MachineOperand &Op) {
  return Op.isReg() && Op.isDef();
}

static bool hasDestinationRegister(const MachineInstr &MI) {
  if (!MI.getNumDefs())
    return false;
  auto Defs = MI.defs();
  return llvm::find_if(Defs, isDestinationRegister) != Defs.end();
}

static const MachineOperand &getDestinationOperand(const MachineInstr &MI) {
  assert(MI.getNumDefs());
  auto Found = llvm::find_if(MI.defs(), isDestinationRegister);
  assert(Found != MI.defs().end() && "MI has no destination registers");
  return *Found;
}

static const MCRegisterClass &getRegClassForDestReg(const MachineInstr &MI,
                                                    const MCRegisterInfo &RI) {
  auto &Operand = getDestinationOperand(MI);
  auto OperandId = Operand.getOperandNo();
  assert(OperandId < MI.getNumOperands() && "Operand index is out of range");

  auto &OperandInfo = MI.getDesc().operands()[OperandId];
  return RI.getRegClass(OperandInfo.RegClass);
}

static MCRegister getFirstDestinationRegister(const MachineInstr &MI) {
  auto &Operand = getDestinationOperand(MI);
  return Operand.getReg().asMCReg();
}

static MCRegister getDestinationRegister(const MachineInstr &MI) {
  assert(MI.getNumDefs() == 1);
  return getFirstDestinationRegister(MI);
}

static auto getInputRegisters(const MachineInstr &MI) {
  return llvm::make_filter_range(
      MI.operands(), [](auto &Op) { return Op.isReg() && Op.isUse(); });
}

static bool anyOfInputOperandsIsPotentiallyNaN(
    const MachineInstr &MI,
    const planning::InstructionGenerationContext &InstrGenCtx) {
  auto InputRegisters = getInputRegisters(MI);
  return llvm::any_of(InputRegisters, [&](auto &Op) {
    return InstrGenCtx.NaNIdent.isPotentiallyNaN(Op.getReg().asMCReg());
  });
}

static bool allInputOperandsArePotentialNaNs(
    const MachineInstr &MI,
    const planning::InstructionGenerationContext &InstrGenCtx) {
  auto InputRegisters = getInputRegisters(MI);
  return llvm::all_of(InputRegisters, [&](auto &Op) {
    return InstrGenCtx.NaNIdent.isPotentiallyNaN(Op.getReg().asMCReg());
  });
}

static bool hasFRegDestination(const MachineInstr &MI,
                               const SnippyTarget &Tgt) {
  if (!MI.getNumOperands())
    return false;
  return hasDestinationRegister(MI) &&
         Tgt.isFloatingPoint(getDestinationRegister(MI));
}

static bool isNaNThresholdReached(const FPUSettings &FPUConfig,
                                  NaNIdentifier &NaNIdent,
                                  const MCRegisterClass &RegClass) {
  assert(FPUConfig.isNaNRatioSet());

  auto NaNRatio = FPUConfig.Overwrite.NaNRatio.value();
  auto NaNRegsCount =
      NaNIdent.getNaNStateRegistersCount(RegClass, FPRNaNState::DEFINITELY_NAN);
  auto CurrRatio = static_cast<double>(NaNRegsCount) / RegClass.getNumRegs();
  return CurrRatio >= NaNRatio;
}

static bool shouldRewriteRegValue(
    const MachineInstr &MI,
    const planning::InstructionGenerationContext &InstrGenCtx) {
  auto &Cfg = InstrGenCtx.getCommonCfg();
  auto &OverwriteCfg = Cfg.FPUConfig.Overwrite;
  switch (OverwriteCfg.Mode) {
  case FloatOverwriteMode::IF_ALL_OPERANDS:
    return allInputOperandsArePotentialNaNs(MI, InstrGenCtx);
  case FloatOverwriteMode::IF_ANY_OPERAND:
    return anyOfInputOperandsIsPotentiallyNaN(MI, InstrGenCtx);
  case FloatOverwriteMode::IF_MODEL_DETECTED_NAN: {
    auto &SimCtx = InstrGenCtx.SimCtx;
    assert(SimCtx.hasTrackingMode());
    auto Reg = getDestinationRegister(MI);
    auto &ProgCtx = InstrGenCtx.ProgCtx;
    auto &RI = ProgCtx.getLLVMState().getRegInfo();
    auto MaybeSelectedSemantics =
        getFloatSemanticsForRegClass(getRegClassForDestReg(MI, RI));
    auto &SelectedSemantics = SNIPPY_UNWRAP_EXPECTED(
        MaybeSelectedSemantics, "cannot check if register is NaN");
    auto &I = SimCtx.getInterpreter();
    auto MaybeRegVal = I.readReg(Reg);
    APFloat Val(SelectedSemantics,
                SNIPPY_UNWRAP_EXPECTED(MaybeRegVal, "failed to readReg"));
    return Val.isNaN();
  }
  case FloatOverwriteMode::DISABLED:
    return false;
  }
  llvm_unreachable("Unknown float overwrite heuristic");
}

template <typename InstrIt>
static void
controlNaNPropagation(InstrIt Begin, InstrIt End,
                      planning::InstructionGenerationContext &InstrGenCtx) {
  if (Begin == End)
    return;

  auto &SimCtx = InstrGenCtx.SimCtx;
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  auto &NaNIdent = InstrGenCtx.NaNIdent;
  auto &FPUConfig = InstrGenCtx.getCommonCfg().FPUConfig;
  auto &Tgt = State.getSnippyTarget();
  auto &Handler = InstrGenCtx.FPNaNHandler;
  if (Handler) {
    auto Last = std::prev(End);
    Handler->process(Begin, End, InstrGenCtx);
    if (SimCtx.hasTrackingMode() &&
        interpretInstrs(++Last, End, State, SimCtx) != GenerationStatus::Ok)
      snippy::fatal("Internal error",
                    "Failed to execute float overwrite on model");
    return;
  }
  auto Filtered =
      llvm::make_filter_range(llvm::make_range(Begin, End), [&](auto &MI) {
        return (MI.getNumDefs() == 1) && hasFRegDestination(MI, Tgt);
      });

  const auto &RI = ProgCtx.getLLVMState().getRegInfo();
  // Here we add register classes whose registers will be unnaned
  SmallPtrSet<const MCRegisterClass *, 3> RegClassesToUnNaN;
  llvm::for_each(Filtered, [&](auto &MI) {
    auto DestReg = getDestinationRegister(MI);
    auto &RegClass = getRegClassForDestReg(MI, RI);
    // Marking a register as a possible NaN only if it has not been marked as a
    // definitely NaN before
    if ((Tgt.canProduceNaN(MI.getDesc()) ||
         anyOfInputOperandsIsPotentiallyNaN(MI, InstrGenCtx)) &&
        !NaNIdent.isDefinitelyNaN(DestReg)) {
      NaNIdent.markRegisterWithNaNState(DestReg, RegClass,
                                        FPRNaNState::POSSIBLY_NAN);
    }

    if (shouldRewriteRegValue(MI, InstrGenCtx)) {
      RegClassesToUnNaN.insert(&RegClass);
      // Marking the rewritable register as NaN
      NaNIdent.markRegisterWithNaNState(DestReg, RegClass,
                                        FPRNaNState::DEFINITELY_NAN);
    }
    // If it is possible to mark the register associated with DestReg as NaN,
    // add its class to the storage for future unnaning
    if (FPUConfig.isNaNRatioSet())
      if (auto UnNaNOpt = Tgt.tryGetNaNRegisterAndClass(InstrGenCtx, DestReg)) {
        auto [Reg, RegClassToUnNaN] = UnNaNOpt.value();
        assert(RegClassToUnNaN);
        assert(RegClassToUnNaN->contains(Reg));
        NaNIdent.markRegisterWithNaNState(Reg, *RegClassToUnNaN,
                                          FPRNaNState::DEFINITELY_NAN);
        RegClassesToUnNaN.insert(RegClassToUnNaN);
      }
  });
  auto Beg = std::prev(End);
  for (const auto *RegClass : RegClassesToUnNaN) {
    assert(RegClass);
    auto ShouldRewrite =
        FPUConfig.isNaNRatioSet()
            ? isNaNThresholdReached(FPUConfig, NaNIdent, *RegClass)
            : true;
    if (ShouldRewrite)
      for (auto &&Reg :
           NaNIdent.getRegsInState(*RegClass, FPRNaNState::DEFINITELY_NAN))
        overwriteFPRegValue(InstrGenCtx, Reg, *RegClass);
  }
  if (!SimCtx.hasTrackingMode())
    return;
  if (interpretInstrs(++Beg, End, State, SimCtx) != GenerationStatus::Ok)
    snippy::fatal("Internal error",
                  "Failed to execute float overwrite on model");
}

static void printInstructions(raw_ostream &OS,
                              MachineBasicBlock::iterator ItBegin,
                              MachineBasicBlock::iterator ItEnd) {
  std::for_each(ItBegin, ItEnd, [&](const MachineInstr &MI) { MI.print(OS); });
}

static void rollbackGeneratedInstructions(MachineBasicBlock &MBB,
                                          MachineBasicBlock::iterator ItBegin,
                                          MachineBasicBlock::iterator ItEnd) {
  LLVM_DEBUG({
    dbgs() << "Generated instructions: \n";
    printInstructions(dbgs(), ItBegin, ItEnd);
    dbgs() << "are not valid. Regeneration...\n";
  });
  MBB.erase(ItBegin, ItEnd);
}

static GenerationResult checkGeneratedInstructionsSize(
    MachineBasicBlock::iterator ItBegin,
    planning::InstructionGenerationContext &InstrGenCtx,
    const planning::RequestLimit &Limit, GenerationStatistics Stats) {
  if (Limit.isSizeLimit() &&
      Stats.GeneratedSize > Limit.getSizeLeft(InstrGenCtx.Stats)) {
    rollbackGeneratedInstructions(InstrGenCtx.MBB, ItBegin, InstrGenCtx.Ins);
    return {GenerationStatus::SizeFailed, {}};
  }

  return {GenerationStatus::Ok, Stats};
}

static GenerationResult prepareGeneratedInstructions(
    MachineBasicBlock::iterator ItBegin,
    planning::InstructionGenerationContext &InstrGenCtx,
    const planning::RequestLimit &Limit) {
  auto ItEnd = InstrGenCtx.Ins;

  LLVM_DEBUG({
    dbgs() << "Handling generated instructions:\n";
    if (ItBegin == ItEnd)
      dbgs() << "[empty]\n";
    else
      printInstructions(dbgs(), ItBegin, ItEnd);
  });

  auto &State = InstrGenCtx.ProgCtx.getLLVMState();
  auto GeneratedCodeSize = State.getCodeBlockSize(ItBegin, ItEnd);
  auto PrimaryInstrCount = countPrimaryInstructions(ItBegin, ItEnd);
  return checkGeneratedInstructionsSize(ItBegin, InstrGenCtx, Limit,
                                        {PrimaryInstrCount, GeneratedCodeSize});
}

static GenerationResult finalizeGeneratedInstructions(
    MachineBasicBlock::iterator ItBegin,
    planning::InstructionGenerationContext &InstrGenCtx,
    const planning::RequestLimit &Limit, GenerationStatistics Stats) {
  auto ItEnd = InstrGenCtx.Ins;
  auto &SimCtx = InstrGenCtx.SimCtx;
  controlNaNPropagation(ItBegin, ItEnd, InstrGenCtx);

  if (!SimCtx.hasTrackingMode() || !SimCtx.SCI)
    return {GenerationStatus::Ok, Stats};

  if (Stats.NumOfPrimaryInstrs == 0) {
    LLVM_DEBUG(dbgs() << "Ignoring selfcheck for a support instruction\n";);
    return {GenerationStatus::Ok, Stats};
  }
  assert(!InstrGenCtx.Stats.UnableToFitAnymore &&
         "There is no room left for selfcheck");
  assert(SimCtx.SCI);

  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  // Collect instructions that can and should be selfchecked.
  auto SelfcheckCandidates =
      collectSelfcheckCandidates(ItBegin, ItEnd, InstrGenCtx.getCommonCfg(),
                                 ProgCtx, SimCtx.SCI->PeriodTracker);

  // Collect def registers from the candidates.
  // Use SetVector as we want to preserve order of insertion.
  SetVector<SelfcheckAnnotationInfo<MachineBasicBlock::iterator>> OpsToCheck;
  const auto &ST = State.getSnippyTarget();
  const auto &SelfcheckCfg = InstrGenCtx.getCommonCfg().TrackCfg.Selfcheck;
  // Reverse traversal as we need to sort definitions by their last use.
  for (auto Inst : reverse(SelfcheckCandidates)) {
    auto Regs = ST.getRegsForSelfcheck(*Inst, InstrGenCtx);
    for (auto &Reg : Regs)
      OpsToCheck.insert({Inst, Reg});
  }

  if (SelfcheckCfg->isCheckSumSelfcheckModeEnabled())
    generateRegisterBasedSelfcheckRoutine(OpsToCheck, InstrGenCtx);
  else
    generateMemoryBasedSelfcheckRoutine(OpsToCheck, InstrGenCtx);

  // Check size requirements after selfcheck addition.
  Stats.GeneratedSize = State.getCodeBlockSize(ItBegin, ItEnd);
  return checkGeneratedInstructionsSize(ItBegin, InstrGenCtx, Limit, Stats);
}

static GenerationResult
handleGeneratedInstructions(MachineBasicBlock::iterator ItBegin,
                            planning::InstructionGenerationContext &InstrGenCtx,
                            const planning::RequestLimit &Limit) {
  auto Result = prepareGeneratedInstructions(ItBegin, InstrGenCtx, Limit);
  if (Result.Status != GenerationStatus::Ok)
    return Result;

  auto &SimCtx = InstrGenCtx.SimCtx;
  if (SimCtx.hasTrackingMode()) {
    auto ItEnd = InstrGenCtx.Ins;
    auto &State = InstrGenCtx.ProgCtx.getLLVMState();
    auto Status = interpretInstrs(ItBegin, ItEnd, State, SimCtx);
    if (Status == GenerationStatus::BacktrackingFailed) {
      rollbackGeneratedInstructions(InstrGenCtx.MBB, ItBegin, ItEnd);
      return {Status, {}};
    }
    if (Status == GenerationStatus::InterpretFailed)
      return {Status, {0, Result.Stats.GeneratedSize}};
  }

  return finalizeGeneratedInstructions(ItBegin, InstrGenCtx, Limit,
                                       Result.Stats);
}

static MachineOperand createRegAsOperand(Register Reg, unsigned Flags,
                                         unsigned SubReg = 0) {
  assert((Flags & 0x1) == 0 && "0x1 is not a RegState flag");
  return MachineOperand::CreateReg(
      Reg, Flags & static_cast<unsigned>(RegState::Define),
      Flags & static_cast<unsigned>(RegState::Implicit),
      Flags & static_cast<unsigned>(RegState::Kill),
      Flags & static_cast<unsigned>(RegState::Dead),
      Flags & static_cast<unsigned>(RegState::Undef),
      Flags & static_cast<unsigned>(RegState::EarlyClobber), SubReg,
      Flags & static_cast<unsigned>(RegState::Debug),
      Flags & static_cast<unsigned>(RegState::InternalRead),
      Flags & static_cast<unsigned>(RegState::Renamable));
}

static MachineOperand pregenerateOneOperand(
    InstructionGenerationContext &InstrGenCtx, const MCInstrDesc &InstrDesc,
    const planning::PreselectedOpInfo &Preselected, unsigned OpIndex,
    ArrayRef<planning::PreselectedOpInfo> PregeneratedOperands,
    std::optional<MemAddr> AccessAddress) {
  auto &RP = InstrGenCtx.getRegPool();
  auto &MBB = InstrGenCtx.MBB;
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  const auto &State = ProgCtx.getLLVMState();
  const auto &RegInfo = State.getRegInfo();
  const auto &SnippyTgt = State.getSnippyTarget();
  auto &RegGen = ProgCtx.getRegGen();
  const auto &Cfg = InstrGenCtx.getCommonCfg();
  auto Opcode = InstrDesc.getOpcode();
  auto Operand = InstrDesc.operands()[OpIndex];
  auto OpType = Operand.OperandType;
  auto OperandRegClassID = Operand.RegClass;

  // An operand that carries a register class and is not a memory operand is a
  // register operand, even when its target-defined OperandType is not
  // OPERAND_REGISTER (e.g. the RVV mask operand uses OPERAND_VMASK). Treat it
  // as a register so that masked RVV instructions select V0/NoRegister instead
  // of being misrouted into the immediate-generation path.
  bool IsRegisterOperand =
      OpType == MCOI::OperandType::OPERAND_REGISTER ||
      (OperandRegClassID >= 0 && OpType != MCOI::OperandType::OPERAND_MEMORY);

  if (IsRegisterOperand) {
    assert(OperandRegClassID != -1);
    Register Reg;
    if (Preselected.isTiedTo()) {
      assert(PregeneratedOperands[Preselected.getTiedTo()].isReg());
      Reg = PregeneratedOperands[Preselected.getTiedTo()].getReg();
    } else if (Preselected.isReg()) {
      Reg = Preselected.getReg();
      if (SnippyTgt.isPhysRegClass(OperandRegClassID, RegInfo))
        Reg = SnippyTgt.getFirstPhysReg(Reg, RegInfo);
    } else {
      const auto &RegClass = SnippyTgt.getRegClass(
          InstrGenCtx, OperandRegClassID, OpIndex, InstrDesc, RegInfo);
      SmallVector<Register> Exclude;
      SmallVector<Register> Include;
      SnippyTgt.excludeRegsForOperand(InstrGenCtx, RegClass, InstrDesc, OpIndex,
                                      PregeneratedOperands, Exclude);
      SnippyTgt.includeRegs(Opcode, RegClass, Include);
      bool IsDst =
          Preselected.getFlags() & static_cast<unsigned>(RegState::Define);
      AccessMaskBit Mask = IsDst ? AccessMaskBit::W : AccessMaskBit::R;

      auto CustomMask =
          SnippyTgt.getCustomAccessMaskForOperand(InstrDesc, OpIndex);
      // TODO: add checks that target-specific and generic restrictions are
      // not conflicting.
      if (CustomMask != AccessMaskBit::None)
        Mask = CustomMask;
      auto ExpectedReg =
          RegGen.generate(RegClass, OperandRegClassID, RegInfo, RP, MBB,
                          SnippyTgt, Exclude, Include, Mask);
      if (auto Err = ExpectedReg.takeError())
        snippy::fatal(std::move(Err));
      Reg = *ExpectedReg;
      if (SnippyTgt.isPhysRegClass(OperandRegClassID, RegInfo))
        Reg = SnippyTgt.getFirstPhysReg(Reg, RegInfo);
    }
    return createRegAsOperand(Reg, Preselected.getFlags());
  }

  if (OpType == MCOI::OperandType::OPERAND_MEMORY) {
    // FIXME: we expect memory operands to be registers
    assert(OperandRegClassID != -1);
    Register Reg;
    if (Preselected.isTiedTo())
      Reg = PregeneratedOperands[Preselected.getTiedTo()].getReg();
    else if (Preselected.isReg())
      Reg = Preselected.getReg();
    else {
      SmallVector<Register> Exclude;
      SnippyTgt.excludeFromMemRegsForInstr(InstrDesc, RegInfo, Exclude,
                                           AccessAddress, &Cfg);

      const auto &RegClass = RegInfo.getRegClass(OperandRegClassID);
      auto ExpectedReg = RegGen.generate(RegClass, OperandRegClassID, RegInfo,
                                         RP, MBB, SnippyTgt, Exclude);
      if (auto Err = ExpectedReg.takeError())
        snippy::fatal(std::move(Err));
      Reg = *ExpectedReg;
      if (SnippyTgt.isPhysRegClass(OperandRegClassID, RegInfo))
        Reg = SnippyTgt.getFirstPhysReg(Reg, RegInfo);
    }
    return createRegAsOperand(Reg, Preselected.getFlags());
  }

  if (OpType >= MCOI::OperandType::OPERAND_FIRST_TARGET ||
      OpType == MCOI::OperandType::OPERAND_IMMEDIATE) {
    assert(Preselected.isUnset() || Preselected.isImm());
    StridedImmediate StridedImm;
    if (Preselected.isImm())
      StridedImm = Preselected.getImm();
    if (StridedImm.isInitialized() &&
        StridedImm.getMin() == StridedImm.getMax())
      return MachineOperand::CreateImm(StridedImm.getMax());

    if (SnippyTgt.countAddrsToGenerate(Opcode) > 0 &&
        InstrDesc.operands()[OpIndex].RegClass == -1) {
      assert(AccessAddress.has_value());
      // We assume that other operands have already been pregenerated.
      return SnippyTgt.generateMemoryRelatedImmediate(
          InstrDesc, OpIndex, StridedImm, ProgCtx, Cfg, PregeneratedOperands,
          *AccessAddress);
    }
    return SnippyTgt.generateTargetOperand(InstrDesc, OpIndex, StridedImm,
                                           ProgCtx, Cfg);
  }

  llvm_unreachable("this operand type unsupported");
}

using AddressInfoForInstr = std::pair<AddressInfo, AddressGenInfo>;

// We accept `Preselected` by reference to avoid unnecessary copying. It's
// elements will be changed to the generated ones if they were empty in the
// initial vector.
static SmallVector<MachineOperand, 8> pregenerateOperandsImpl(
    InstructionGenerationContext &InstrGenCtx, const MCInstrDesc &InstrDesc,
    SmallVectorImpl<planning::PreselectedOpInfo> &Preselected,
    const SmallVectorImpl<AddressInfoForInstr> &AddressesInfo) {
  SmallVector<MachineOperand, 8> PregeneratedOperands;
  assert(InstrDesc.getNumOperands() == Preselected.size());

  auto AccessAddress = [&]() -> std::optional<MemAddr> {
    if (AddressesInfo.empty())
      return std::nullopt;
    // For now support only one memory operand per instruction
    assert(AddressesInfo.size() == 1);
    return std::get<0>(AddressesInfo.front()).Address;
  }();

  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &Tgt = State.getSnippyTarget();
  SmallVector<unsigned> Indices;
  Tgt.getSelectionOperandsOrder(InstrGenCtx, InstrDesc, Indices);
  for (auto Index : Indices) {
    auto &PreselOpInfo = Preselected[Index];
    auto Op = pregenerateOneOperand(InstrGenCtx, InstrDesc, PreselOpInfo, Index,
                                    Preselected, AccessAddress);
    auto OpOrErr = planning::PreselectedOpInfo::fromOperand(Op);
    assert(!OpOrErr.takeError());
    PreselOpInfo = *OpOrErr;
    PregeneratedOperands.push_back(Op);
  }

  // We need to reorder the operands in index order.
  reorder(PregeneratedOperands, Indices);
  return PregeneratedOperands;
}

static SmallVector<MachineOperand, 8>
pregenerateOperands(InstructionGenerationContext &InstrGenCtx,
                    const MCInstrDesc &InstrDesc,
                    SmallVectorImpl<planning::PreselectedOpInfo> &Preselected,
                    const SmallVectorImpl<AddressInfoForInstr> &AddressesInfo) {
  auto &RP = InstrGenCtx.getRegPool();
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &Tgt = State.getSnippyTarget();
  const auto &RI = State.getRegInfo();

  // Initialized registers must not be overwritten during other instruction
  // preparation.
  llvm::for_each(Preselected, [&](const auto &Op) {
    if (!Op.isReg())
      return;
    SmallVector<Register> PhysRegs;
    Tgt.getPhysRegsFromUnit(Op.getReg(), RI, PhysRegs);
    llvm::for_each(PhysRegs, [&RP](auto SimpleReg) {
      RP.addReserved(SimpleReg, AccessMaskBit::W);
    });
  });

  if (auto Gen = Tgt.createOperandGenerator(InstrGenCtx, InstrDesc)) {
    // TODO: forward AddressesInfo into SnippyOperandGenerator
    Gen->generateOperands(Preselected);
    const auto &Generated = Gen->getGeneratedOperands();
    return SmallVector<MachineOperand, 8>(Generated.begin(), Generated.end());
  }

  return pregenerateOperandsImpl(InstrGenCtx, InstrDesc, Preselected,
                                 AddressesInfo);
}

static auto stringifyRequestStatus(GenerationStatus Status) {
  switch (Status) {
  case GenerationStatus::Ok:
    return "ok";
  case GenerationStatus::BacktrackingFailed:
    return "backtrack_failure";
  case GenerationStatus::InterpretFailed:
    return "interpret_failure";
  case GenerationStatus::SizeFailed:
    return "size_failure";
  }
  llvm_unreachable("unkown GenerationStatus");
}

[[maybe_unused]] static void
printInterpretResult(raw_ostream &OS, const Twine &Prefix,
                     const GenerationResult &TheResult) {
  OS << Prefix << "InterpretResult={ ";
  TheResult.Stats.print(OS);
  OS << ", RequestStatus: " << stringifyRequestStatus(TheResult.Status) << " }";
}

static GenerationResult
generateNopsToSizeLimit(const planning::RequestLimit &Limit,
                        planning::InstructionGenerationContext &InstrGenCtx) {
  assert(Limit.isSizeLimit());

  auto &MBB = InstrGenCtx.MBB;
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  auto &SnpTgt = State.getSnippyTarget();
  auto ItBegin = InstrGenCtx.Ins == MBB.begin() ? InstrGenCtx.Ins
                                                : std::prev(InstrGenCtx.Ins);

  // assume nop size is the lowest possible instruction size
  size_t NopSize =
      *SnpTgt.getPossibleInstrsSize(InstrGenCtx.getSubtargetImpl()).begin();
  size_t GeneratedNopsSize = 0;

  while (Limit.getSizeLeft(InstrGenCtx.Stats) >=
         (GeneratedNopsSize + NopSize)) {
    [[maybe_unused]] auto *MI = SnpTgt.generateNop(InstrGenCtx);
    assert(MI && "Nop generation failed");

    assert(NopSize == SnpTgt.getInstrSize(*MI, State));
    GeneratedNopsSize += NopSize;
  }

  InstrGenCtx.Stats.UnableToFitAnymore = true;

  assert(InstrGenCtx.Ins != MBB.begin());
  if (ItBegin != InstrGenCtx.Ins) {
    ItBegin++;
  }
  return handleGeneratedInstructions(ItBegin, InstrGenCtx, Limit);
}

static AddressInfoForInstr chooseAddrInfoForInstr(
    const MCInstrDesc &MIDesc, InstructionGenerationContext &IGC,
    const MachineLoop *ML, const SnippyLoopInfo *SLI,
    SmallVectorImpl<planning::PreselectedOpInfo> &Preselected) {
  assert(!ML || SLI);
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  auto &MS = IGC.getMemoryAccessSampler();
  const auto &SnippyTgt = State.getSnippyTarget();
  auto Opcode = MIDesc.getOpcode();

  SnippyTgt.preselectAccessSizeOperand(IGC, MIDesc, Preselected);
  auto AddrGenInfo = SnippyTgt.selectAddrGenInfoForInstr(ProgCtx, Opcode,
                                                         IGC.MBB, Preselected);

  auto ChosenAccess = MS.chooseAccess(AddrGenInfo);
  if (!ChosenAccess) {
    const auto &OpCC = ProgCtx.getOpcodeCache();
    snippy::fatal(formatv("Cannot sample memory access for instruction \"{0}\"",
                          OpCC.name(Opcode)),
                  Twine("\n").concat(toString(ChosenAccess.takeError())));
  }

  auto AddrInfo = ChosenAccess->randomAddress(AddrGenInfo);

  assert(AddrInfo.MaxOffset >= 0);
  assert(AddrInfo.MinOffset <= 0);
  return {AddrInfo, AddrGenInfo};
}

SmallVector<unsigned, 4> pickRecentDefs(MachineInstr &MI,
                                        ArrayRef<unsigned> Regs,
                                        unsigned RegCountLimit,
                                        unsigned InstrLimit) {
  SmallVector<unsigned, 4> Picked;
  MachineInstr *CurMI = MI.getPrevNode();
  DenseSet<unsigned> PickedSet;
  for (auto i = 0u; i < InstrLimit && CurMI && Picked.size() < RegCountLimit;
       ++i) {
    for (auto &Op : CurMI->defs()) {
      auto OpReg = Op.getReg();
      if (PickedSet.count(OpReg))
        continue;
      if (std::none_of(Regs.begin(), Regs.end(),
                       [OpReg](auto &Reg) { return Reg == OpReg; }))
        continue;
      PickedSet.insert(OpReg);
      Picked.emplace_back(OpReg);
    }
    CurMI = CurMI->getPrevNode();
  }

  return Picked;
}

static unsigned chooseAddressRegister(InstructionGenerationContext &IGC,
                                      MachineInstr &MI, const AddressPart &AP) {
  auto &RP = IGC.getRegPool();
  auto &SimCtx = IGC.SimCtx;
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();
  const auto &RI = State.getRegInfo();

  if (AP.RegClass == nullptr)
    // It is not allowed to pick another register if RegClass is null.
    return AP.FixedReg;

  auto AllRegisters =
      RP.getAllAvailableRegisters(*AP.RegClass, *MI.getParent());
  SmallVector<Register> Exclude;
  SnippyTgt.excludeFromMemRegsForInstr(MI.getDesc(), RI, Exclude);

  erase_if(AllRegisters, [&](Register Reg) {
    SmallVector<Register> PhysRegs;
    SnippyTgt.getPhysRegsFromUnit(Reg, RI, PhysRegs);
    assert(PhysRegs.size() == 1);
    return is_contained(Exclude, PhysRegs.front());
  });

  if (AllRegisters.empty())
    // Sometimes all registers may happen to be reserved (Even AP.FixedReg).
    // In that case register is left as is.
    return AP.FixedReg;

  auto PickedRegisters =
      pickRecentDefs(MI, AllRegisters, 4 /* Register pick limit */,
                     20 /* Instruction search depth limit */);
  if (PickedRegisters.empty())
    // No recent defs of available registers found.
    return AP.FixedReg;

  // Find Register among PickedRegisters with minimal value transform
  // cost.
  auto &I = SimCtx.getInterpreter();
  auto AddrValue = AP.Value;

  auto GetMatCost = [&](auto Reg) {
    auto MaybeReg = I.readReg(Reg);
    return SnippyTgt.getTransformSequenceLength(
        IGC, SNIPPY_UNWRAP_EXPECTED(MaybeReg, "failed to readReg"), AddrValue,
        Reg);
  };
  auto ChosenRegIt =
      std::min_element(PickedRegisters.begin(), PickedRegisters.end(),
                       [&GetMatCost](auto &Lhs, auto &Rhs) {
                         return GetMatCost(Lhs) < GetMatCost(Rhs);
                       });
  assert(ChosenRegIt != PickedRegisters.end());
  auto ChosenReg = *ChosenRegIt;

  // Update corresponding MI operands with picked register.
  for (auto &OpIdx : AP.operands) {
    auto &Op = MI.getOperand(OpIdx);
    assert(Op.isReg() && "Operand is not register");
    Op.setReg(ChosenReg);
  }

  return ChosenReg;
}

static void postprocessMemoryOperands(
    MachineInstr &MI, planning::InstructionGenerationContext &IGC,
    const SmallVectorImpl<AddressInfoForInstr> &AddressesInfo) {
  auto *MAI = IGC.MAI;
  auto *MLI = IGC.MLI;
  auto &SimCtx = IGC.SimCtx;
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();
  auto Opcode = MI.getOpcode();
  auto NumAddrsToGen = SnippyTgt.countAddrsToGenerate(Opcode);
  assert(AddressesInfo.size() == NumAddrsToGen);

  auto *MBB = MI.getParent();
  [[maybe_unused]] const auto *SLI = IGC.SLI;
  [[maybe_unused]] auto *ML = MLI ? MLI->getLoopFor(MBB) : nullptr;
  assert(!ML || SLI);

  for (size_t i = 0; i < NumAddrsToGen; ++i) {
    const auto &[AddrInfo, AddrGenInfo] = AddressesInfo[i];

    const auto &InstrDesc = MI.getDesc();
    SmallVector<planning::PreselectedOpInfo> Operands;
    if (auto Err = planning::getPreselectedForInstr(MI.operands(), Operands))
      snippy::fatal("While postprocessing memory operands",
                    toString(std::move(Err)));
    auto &&[RegToValue, ChosenAddresses] =
        SnippyTgt.breakDownAddr(IGC, AddrInfo, InstrDesc, Operands, i);

    auto AccessSize = AddrInfo.AccessSize;
    for (unsigned j = 0; j < AddrGenInfo.NumElements; ++j) {
      if (MAI)
        addMemAccessToDump(ChosenAddresses, *MAI, AccessSize);

      for_each(ChosenAddresses,
               [Stride = AddrInfo.MinStride](auto &Val) { Val += Stride; });
    }

    auto OldIns = IGC.Ins;
    IGC.Ins = MI.getIterator();
    // FIXME:
    // We get an AddressPart from breakDownAddr, where AP.RegClass != nullptr.
    // This means that even if we have already selected the register for the
    // address, we are selecting it again in chooseAddressRegister. Why is
    // that?
    auto &RP = IGC.getRegPool();
    for (auto &AP : RegToValue) {
      if (SimCtx.hasTrackingMode() && IGC.getCommonCfg().TrackCfg.AddressVH)
        AP.FixedReg = chooseAddressRegister(IGC, MI, AP);
      // Address registers must not be overwritten during other memory
      // operands preparation.
      RP.addReserved(AP.FixedReg);
    }
    for (auto &AP : RegToValue) {
      MCRegister Reg = AP.FixedReg;
      if (SimCtx.hasTrackingMode() && IGC.getCommonCfg().TrackCfg.AddressVH) {
        auto &I = SimCtx.getInterpreter();
        auto MaybeReg = I.readReg(Reg);
        SnippyTgt.transformValueInReg(
            IGC, SNIPPY_UNWRAP_EXPECTED(MaybeReg, "failed to readReg"),
            AP.Value, Reg);
      } else {
        SnippyTgt.writeValueToReg(IGC, AP.Value, Reg);
      }
    }
    IGC.Ins = OldIns;
  }
}

MachineInstr *generateCall(unsigned OpCode,
                           planning::InstructionGenerationContext &InstrGenCtx,
                           MDNode *MetadataMark) {
  auto &MBB = InstrGenCtx.MBB;
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();
  if (!InstrGenCtx.CGS)
    return nullptr;
  auto &CGS = *InstrGenCtx.CGS;
  auto *Node = CGS.getNode(&(MBB.getParent()->getFunction()));
  if (!Node)
    return nullptr;
  auto CalleeCount = Node->callees().size();
  if (!CalleeCount)
    return nullptr;
  auto CalleeIdx = RandEngine::genInRangeExclusive(CalleeCount);
  auto *CalleeNode = std::next(Node->callees().begin(), CalleeIdx)->Dest;
  assert(CalleeNode);

  auto &CallTarget = *RandEngine::selectFromContainer(CalleeNode->functions());
  assert(CallTarget.hasName());
  auto CalleeOverrideRA = CalleeNode->returnAddress();
  auto RA = CalleeOverrideRA ? *CalleeOverrideRA : ProgCtx.getReturnAddress();
  auto &RP = InstrGenCtx.getRegPool();
  auto SpillRA = RP.isReserved(RA, MBB);
  auto RealStackPointer = ProgCtx.getStackPointer();
  if (SpillRA)
    SnippyTgt.generateSpillToStack(InstrGenCtx, RA, RealStackPointer);

  auto *Call = SnippyTgt.generateCall(
      InstrGenCtx, CallTarget, MetadataMark, OpCode, RA,
      CalleeNode->isExternal() ? 0 : CalleeNode->getId());
  assert(Call);
  if (CalleeNode->isExternal())
    addSnippyMetadata(*Call, *MBB.getParent(), State.getCtx(),
                      SnippyMetadata::ExternalCall);
  if (SpillRA)
    SnippyTgt.generateReloadFromStack(InstrGenCtx, RA, RealStackPointer);

  Node->markAsCommitted(CalleeNode);
  return Call;
}

static bool
isPostprocessNeeded(const MCInstrDesc &InstrDesc,
                    ArrayRef<planning::PreselectedOpInfo> Preselected,
                    InstructionGenerationContext &IGC) {
  // 1. If any information about operands is provided from the caller, we
  //    won't do any postprocessing.
  if (!IGC.hasCfg<DefaultPolicyConfig>() ||
      !IGC.getCfg<DefaultPolicyConfig>().isApplyValuegramEachInstr())
    return Preselected.empty();
  // 2. In the case of the option -valuegram-operands-regs, we do partial
  //    initialization in the case of memory instructions. We initialize only
  //    those registers that are not memory addresses and still need a
  //    postprocess to specify addresses.
  // 3. In case -riscv-init-fregs-from-memory we initialize all memory
  //    operands and do not need a postprocess.
  return llvm::any_of(Preselected, [](const auto &Op) { return Op.isUnset(); });
}

static MachineInstr *
randomInstruction(const MCInstrDesc &InstrDesc,
                  ArrayRef<planning::PreselectedOpInfo> PreselectedIn,
                  planning::InstructionGenerationContext &InstrGenCtx,
                  MDNode *MetadataMark) {
  auto &MBB = InstrGenCtx.MBB;
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();

  auto MIB =
      getInstBuilder(MetadataMark, SnippyTgt, MBB, InstrGenCtx.Ins,
                     MBB.getParent()->getFunction().getContext(), InstrDesc);
  bool DoPostprocess =
      isPostprocessNeeded(InstrDesc, PreselectedIn, InstrGenCtx);

  auto NumDefs = InstrDesc.getNumDefs();
  auto TotalNum = InstrDesc.getNumOperands();

  SmallVector<planning::PreselectedOpInfo> Preselected(TotalNum);
  if (!PreselectedIn.empty())
    copy(PreselectedIn, Preselected.begin());
  assert(Preselected.size() == TotalNum);
  for (auto &&[OpIdx, OpInfo] : enumerate(Preselected)) {
    OpInfo.setFlags(
        OpInfo.getFlags() |
        (OpIdx < NumDefs ? static_cast<unsigned>(RegState::Define) : 0));
    auto TiedTo = InstrDesc.getOperandConstraint(OpIdx, MCOI::TIED_TO);
    if (TiedTo >= 0)
      OpInfo.setTiedTo(TiedTo);
  }

  SmallVector<AddressInfoForInstr, 1> AddressesInfo;
  if (DoPostprocess) {
    const auto *SLI = InstrGenCtx.SLI;
    const auto *MLI = InstrGenCtx.MLI;
    const auto *ML = MLI ? MLI->getLoopFor(&InstrGenCtx.MBB) : nullptr;
    assert(!ML || SLI);
    auto NumAddrsToGen = SnippyTgt.countAddrsToGenerate(InstrDesc.getOpcode());
    for (unsigned I = 0; I < NumAddrsToGen; ++I) {
      AddressesInfo.push_back(
          chooseAddrInfoForInstr(InstrDesc, InstrGenCtx, ML, SLI, Preselected));
    }
  }

  auto RP = InstrGenCtx.pushRegPool();
  auto PregeneratedOperands =
      pregenerateOperands(InstrGenCtx, InstrDesc, Preselected, AddressesInfo);
  for (auto &Op : PregeneratedOperands)
    MIB.add(Op);

  if (DoPostprocess)
    postprocessMemoryOperands(*MIB, InstrGenCtx, AddressesInfo);
  return MIB;
}

static void spillPseudoInstImplicitReg(MachineInstr &MI, Register Reg,
                                       InstructionGenerationContext &IGC) {
  auto &ProgCtx = IGC.ProgCtx;
  auto &SnpTgt = ProgCtx.getLLVMState().getSnippyTarget();
  [[maybe_unused]] auto *MBBPtr = MI.getParent();
  assert(MBBPtr);
  auto RealStackPointer = ProgCtx.getStackPointer();

  auto OldIns = IGC.Ins;

  // FIXME: This code can be unsuitable for some platforms
  auto SpillPoint = MachineBasicBlock::iterator(MI);
  IGC.Ins = SpillPoint;
  SnpTgt.generateSpillToStack(IGC, Reg, RealStackPointer);

  auto ReloadPoint = std::next(MachineBasicBlock::iterator(MI));
  IGC.Ins = ReloadPoint;
  SnpTgt.generateReloadFromStack(IGC, Reg, RealStackPointer);
  IGC.Ins = OldIns;
}

static void spillPseudoInstImplicitRegs(
    MachineInstr &MI, planning::InstructionGenerationContext &InstrGenCtx) {
  auto &&ImplicitRegsOps = make_filter_range(
      MI.operands(), [](auto &&Op) { return Op.isReg() && Op.isImplicit(); });

  for (auto &Op : ImplicitRegsOps) {
    auto Reg = Op.getReg();
    if (InstrGenCtx.getRegPool().isReserved(Reg, *MI.getParent()))
      spillPseudoInstImplicitReg(MI, Reg, InstrGenCtx);
  }
}

static void
generateRealInstruction(const MCInstrDesc &InstrDesc,
                        planning::InstructionGenerationContext &InstrGenCtx,
                        SmallVector<planning::PreselectedOpInfo> Preselected,
                        MDNode *MetadataMark = nullptr) {
  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  auto Opc = InstrDesc.getOpcode();
  const auto &SnippyTgt = State.getSnippyTarget();

  assert(!InstrDesc.isBranch() &&
         "All branch instructions expected to be generated separately");
  if (SnippyTgt.requiresCustomGeneration(InstrDesc)) {
    SnippyTgt.generateCustomInst(InstrDesc, InstrGenCtx,
                                 std::move(Preselected));
    return;
  }

  auto *MI = (SnippyTgt.isCall(Opc))
                 ? generateCall(Opc, InstrGenCtx, MetadataMark)
                 : randomInstruction(InstrDesc, std::move(Preselected),
                                     InstrGenCtx, MetadataMark);

  if (!MI || !MI->isPseudo())
    return;

  spillPseudoInstImplicitRegs(*MI, InstrGenCtx);
}

static void
generateInstruction(const MCInstrDesc &InstrDesc,
                    planning::InstructionGenerationContext &InstrGenCtx,
                    SmallVector<planning::PreselectedOpInfo> Preselected,
                    MDNode *MetadataMark) {

  generateRealInstruction(InstrDesc, InstrGenCtx, std::move(Preselected),
                          MetadataMark);
}

MachineBasicBlock *findNextBlockOnModel(MachineBasicBlock &MBB,
                                        LLVMState &State,
                                        const SimulatorContext &SimCtx) {
  const auto &SnippyTgt = State.getSnippyTarget();
  auto &I = SimCtx.getInterpreter();
  auto PC = I.getPC();
  for (auto &Branch : MBB.terminators()) {
    assert(Branch.isBranch());
    if (Branch.isUnconditionalBranch())
      return SnippyTgt.getBranchDestination(Branch);

    if (Branch.isIndirectBranch()) {
      // We only support indirect branches that jump to the next basic block.
      assert(MBB.getNextNode() == SnippyTgt.getBranchDestination(Branch));
      return SnippyTgt.getBranchDestination(Branch);
    }

    assert(Branch.isConditionalBranch());
    I.addInstr(Branch, State);

    if (I.step() != ExecutionResult::Success)
      I.reportSimulationFatalError(
          "Fail to execute generated instruction in tracking mode");

    if (I.getPC() == PC)
      // pc + 0. Conditional branch is taken (Asm printer replaces BB's label
      // with zero because the actual offset is still unknown).
      return SnippyTgt.getBranchDestination(Branch);
  }

  return MBB.getNextNode();
}

MachineBasicBlock *
findNextBlock(MachineBasicBlock *MBB,
              const std::set<MachineBasicBlock *, MIRComp> &NotVisited,
              const MachineLoop *ML, LLVMState &State,
              const SimulatorContext &SimCtx) {
  if (SimCtx.hasTrackingMode() && MBB) {
    // In selfcheck/backtracking mode we go to exit block of the loop right
    // after the latch block.
    if (ML && ML->getLoopLatch() == MBB)
      return ML->getExitBlock();
    return findNextBlockOnModel(*MBB, State, SimCtx);
  }
  // When we're not tracking execution on the model or worrying about BBs
  // order, we can pick up any BB that we haven't processed yet.
  if (NotVisited.empty())
    return nullptr;
  return *NotVisited.begin();
}

template <typename RegsSnapshotTy>
static void writeRegsSnapshot(RegsSnapshotTy RegsSnapshot,
                              MachineBasicBlock &MBB, RegStorageType Storage,
                              GeneratorContext &GC) {
  auto &ProgCtx = GC.getProgramContext();
  const auto &SnippyTgt = ProgCtx.getLLVMState().getSnippyTarget();
  InstructionGenerationContext IGC(MBB, MBB.getFirstTerminator(), GC);
  auto RP = IGC.pushRegPool();
  for (auto &&[RegIdx, Value] : RegsSnapshot) {
    auto Reg = SnippyTgt.regIndexToMCReg(IGC, RegIdx, Storage);
    // FIXME: we expect that writeValueToReg won't corrupt other registers of
    // the same class even if they were not reserved. Also we expect that
    // writing to FP/V register may use only non-reserved GPR registers.
    SnippyTgt.writeValueToReg(IGC,
                              toAPInt(Value, SnippyTgt.getRegBitWidth(Reg, IGC),
                                      /* ImplicitTrunc */ true),
                              Reg);
  }
}

static void
writeCSRsSnapshot(const TransactionStack::RegIdToValueType &RegsSnapshot,
                  MachineBasicBlock &MBB, GeneratorContext &GC) {
  auto &ProgCtx = GC.getProgramContext();
  const auto &SnippyTgt = ProgCtx.getLLVMState().getSnippyTarget();
  InstructionGenerationContext IGC(MBB, MBB.getFirstTerminator(), GC);
  auto RP = IGC.pushRegPool();
  for (auto &&[CSR, Value] : RegsSnapshot) {
    SnippyTgt.writeValueToCSR(IGC,
                              toAPInt(Value, SnippyTgt.getCSRBitWidth(CSR, IGC),
                                      /* ImplicitTrunc */ true),
                              CSR);
  }
}

GenerationStatistics generateCompensationCode(MachineBasicBlock &MBB,
                                              GeneratorContext &GC,
                                              const SimulatorContext &SimCtx) {
  assert(SimCtx.hasTrackingMode());

  InstructionGenerationContext IGC{MBB, MBB.getFirstTerminator(), GC};
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();

  auto &I = SimCtx.getInterpreter();
  auto MemSnapshot = I.getMemBeforeTransaction();
  auto FRegsSnapshot = I.getFRegsBeforeTransaction();
  auto VRegsSnapshot = I.getVRegsBeforeTransaction();
  auto CSRSnapshot = I.getCSRsBeforeTransaction();
  // Restoring memory requires GPR registers to prepare address and value to
  // write, so we need know which registers were changed. We cannot do it in
  // the current opened transaction as we'll mess up exiting from the loop
  // state. So, open a new one.
  I.openTransaction();
  if (!MemSnapshot.empty()) {
    assert(ProgCtx.hasStackSection());
    auto StackSec = ProgCtx.getStackSection();
    std::optional<SectionDesc> SelfcheckSec = std::nullopt;
    if (ProgCtx.hasSelfcheckSections())
      SelfcheckSec = ProgCtx.getSelfcheckSection();
    auto RP = IGC.pushRegPool();
    for (auto [Addr, Data] : MemSnapshot) {
      assert(StackSec.Size > 0 && "Stack section cannot have zero size");
      // Skip stack and selfcheck memory. None of them can be rolled back.
      if (std::clamp<size_t>(Addr, StackSec.VMA,
                             StackSec.VMA + StackSec.Size) == Addr ||
          (SelfcheckSec &&
           std::clamp<size_t>(Addr, SelfcheckSec->VMA,
                              SelfcheckSec->VMA + SelfcheckSec->Size) == Addr))
        continue;
      SnippyTgt.storeValueToAddr(
          IGC, Addr,
          {sizeof(Data) * CHAR_BIT, static_cast<unsigned char>(Data)});
    }
  }

  writeRegsSnapshot(FRegsSnapshot, MBB, RegStorageType::FReg, GC);
  writeRegsSnapshot(VRegsSnapshot, MBB, RegStorageType::VReg, GC);
  writeCSRsSnapshot(CSRSnapshot, MBB, GC);

  // Execute inserted instructions to get a change made by the opened
  // transaction.
  if (snippy::interpretInstrs(MBB.begin(), MBB.getFirstTerminator(), State,
                              SimCtx) != GenerationStatus::Ok)
    snippy::fatal("Inserted compensation code is incorrect");

  // We have two active transactions for which compensation code for GPRs must
  // be inserted at this point. The most inner one is a transaction opened in
  // the latch block to restore the memory state. And the previous transaction
  // is the main transaction opened at the loop header.
  // For example let's say that we have a simple loop:
  //   Preheader
  //      | ______
  //      |/      \
  //      v       |
  //   Header     |
  //      |       |
  //      v     Latch
  //   Exiting    ^
  //      |\______/
  //      v
  //    Exit
  //
  // We opened the first transaction right before Header to keep the state
  // change to be able to insert compensation code in the latch block. Now
  // let's take a more detailed look at Latch. When we entered Latch we know
  // which registers and memory we need to roll-back. To roll-back memory, FP
  // and V registers we need additional X registers to form addresses,
  // intermediate values and so on. Let's say in the loop body we have only
  // three instructions:
  //   Header:
  //      addi x1, x0, 0x10
  //      addi x2, x0, 0x1
  //      sd x2, 0(x1)    <---- writes 0x1 at addr 0x10.
  //      beq ...
  // Then in Latch we need to restore memory at addr 0x10 with value that was
  // before the store. Our transactions mechanism allows tracking previous
  // values and for example it'll be 0x5. Then we should insert the following
  // code:
  //   Latch block:
  //      addi xA, x0, 0x10
  //      addi xB, x0, 0x5
  //      sd xB, 0(xA)
  // In this example xA and xB are randomly chosen registers. As you can see,
  // we've restored memory and now should restore registers: x1, x2 ... and
  // xA, xB. Though, xA and xB haven't been tracked in transactions as they
  // were not executed. Let's execute them than.
  //    Latch block:
  //      addi xA, x0, 0x10
  //      addi xB, x0, 0x5
  //      sd xB, 0(xA)
  //       <----------- interpretation of the three instructions above
  // Know we know the whole set of X registers to restore and can insert
  // compensation code:
  //    Latch block:
  //      addi xA, x0, 0x10
  //      addi xB, x0, 0x5
  //      sd xB, 0(xA)
  //       <----------- interpretation of the three instructions above
  //      addi xA, x0, some prev value
  //      addi xB, x0, some prev value
  //      addi x1, x0, some prev value
  //      addi x2, x0, some prev value
  // Latch block is ready and we can go to the exit block and commit the
  // transaction, right? Well, not exactly. The state must match the one at
  // loop exit, but interpretation in the latch block added xA and xB to the
  // transaction with wrong values (0x10 and ox5). The solution is to hide
  // interpretation in Latch to one more transaction that we can simply
  // discard. Then final logic in Latch is the following:
  //    Latch block:
  //       <----------- open transaction to allow interpreting instruction in
  //       Latch
  //      addi xA, x0, 0x10
  //      addi xB, x0, 0x5
  //      sd xB, 0(xA)
  //       <----------- interpretation of the three instructions above to
  //       collect X regs to restore
  //      addi xA, x0, some prev value
  //      addi xB, x0, some prev value
  //       <----------- x regs changed in the last transaction restored,
  //       discard the transaction
  //       <----------- drop the trasnaction (commit the empty one)
  //      addi x1, x0, some prev value
  //      addi x2, x0, some prev value
  //       <----------- x regs changed in the main transaction (opened right
  //       before Header) restored
  //
  // It may not be the most optimal solution, but generic enough and rather
  // simple. To minimize compensation code we can do simple analyzes to track
  // that we can re-use x1 and don't use xA at all. Also it's possible that
  // we'll restore some registers twice. All these mentioned might be the
  // field for futher improvements.
  auto XRegsCompCode = I.getXRegsBeforeTransaction();
  I.discardTransaction();
  I.commitTransaction();
  auto XRegsLoopBody = I.getXRegsBeforeTransaction();
  auto WholeXRegsSnapshot =
      concat<decltype(XRegsCompCode)::value_type>(XRegsCompCode, XRegsLoopBody);
  writeRegsSnapshot(WholeXRegsSnapshot, MBB, RegStorageType::XReg, GC);

  return GenerationStatistics(
      0, State.getCodeBlockSize(MBB.begin(), MBB.getFirstTerminator()));
}

static void finalizeFunction(MachineFunction &MF,
                             planning::FunctionRequest &Request,
                             const GenerationStatistics &MFStats,
                             GeneratorContext &GC,
                             const SimulatorContext &SimCtx,
                             const CallGraphState *CGS, MemAccessInfo *MAI) {
  auto &ProgCtx = GC.getProgramContext();
  auto &State = ProgCtx.getLLVMState();
  auto &MBB = MF.back();
  auto &PassCfg = GC.getConfig().PassCfg;
  StringRef LastInstr = PassCfg.InstrsGenerationConfig.LastInstr;
  bool NopLastInstr = LastInstr.empty();
  planning::InstructionGenerationContext InstrGenCtx{MBB, MF.back().end(), GC,
                                                     SimCtx};
  auto RP = InstrGenCtx.pushRegPool();
  auto &SnippyTgt = State.getSnippyTarget();
  std::optional<MCRegister> OverrideRA{};
  if (CallGraphState::Node * FN; CGS && (FN = CGS->getNode(&MF.getFunction())))
    OverrideRA = FN->returnAddress();
  auto RA = OverrideRA ? *OverrideRA : ProgCtx.getReturnAddress();
  // Secondary functions always return.
  if (!CGS || !CGS->isRootFunction(MF)) {
    const auto &RP = ProgCtx.getRegisterPoolView();
    if (RP.isReserved(RA, AccessMaskBit::SupportR)) {
      snippy::fatal(State.getCtx(), "Cannot generate function return",
                    "return address " +
                        RP.describeReservedAccess(RA, AccessMaskBit::SupportR) +
                        ". Use --redefine-ra to choose another register.");
    }
    SnippyTgt.generateReturn(InstrGenCtx, RA);
    return;
  }

  // Root functions are connected via tail calls.
  if (!CGS->isExitFunction(MF)) {
    SnippyTgt.generateTailCall(InstrGenCtx, *CGS->nextRootFunction(MF));
    return;
  }

  auto *ExitSym =
      MF.getContext().getOrCreateSymbol(Linker::getExitSymbolName());

  // User may ask for last instruction to be return.
  if (PassCfg.InstrsGenerationConfig.useRetAsLastInstr()) {
    // The exit epilogue moves the return target to architectural RA when
    // restoring external SP would otherwise clobber it. Secondary returns
    // above continue to use the configured RA register.
    if (ProgCtx.hasExternalStack() && RA == SnippyTgt.getStackPointer())
      RA = SnippyTgt.getReturnAddress();
    SnippyTgt.generateReturn(InstrGenCtx, RA)->setPreInstrSymbol(MF, ExitSym);
    return;
  }

  // Or to generate nop
  if (NopLastInstr) {
    State.getSnippyTarget().generateNop(InstrGenCtx);
    MBB.back().setPostInstrSymbol(MF, ExitSym);
    return;
  }
  for (auto &&FinalReq : Request.getFinalGenReqs(MFStats)) {
    assert((!FinalReq.limit().isNumLimit() || FinalReq.limit().getLimit()) &&
           "FinalReq is empty!");
    InstrGenCtx.append(MAI);
    snippy::generate(FinalReq, InstrGenCtx);
  }

  // Mark last generated instruction as support one.
  setAsSupportInstr(*(--MBB.getFirstTerminator()), State.getCtx());
  MBB.back().setPreInstrSymbol(MF, ExitSym);
}

static void
processGenerationResult(const planning::RequestLimit &Limit,
                        planning::InstructionGenerationContext &InstrGenCtx,
                        const GenerationResult &IntRes) {
  LLVM_DEBUG(printInterpretResult(dbgs(), "", IntRes); dbgs() << "\n\n");
  auto &SimCtx = InstrGenCtx.SimCtx;
  auto &BacktrackCount = InstrGenCtx.BacktrackCount;
  auto &SizeErrorCount = InstrGenCtx.SizeErrorCount;
  switch (IntRes.Status) {
  case GenerationStatus::InterpretFailed: {
    SimCtx.getInterpreter().reportSimulationFatalError(
        "Fail to execute generated instruction in tracking mode\n");
  }
  case GenerationStatus::BacktrackingFailed: {
    ++BacktrackCount;
    if (BacktrackCount < BTThreshold)
      return;
    snippy::fatal("Back-tracking events threshold is exceeded");
  }
  case GenerationStatus::SizeFailed: {
    ++SizeErrorCount;
    if (SizeErrorCount < SizeErrorThreshold)
      return;

    // We have size error too many times, let's generate nops up to size
    // limit
    auto GenRes = generateNopsToSizeLimit(Limit, InstrGenCtx);
    if (GenRes.Status != GenerationStatus::Ok)
      snippy::fatal("Nop generation during block fill by size failed");
    InstrGenCtx.Stats.merge(GenRes.Stats);
    return;
  }
  case GenerationStatus::Ok:
    InstrGenCtx.Stats.merge(IntRes.Stats);
    return;
  }
}

MachineBasicBlock::iterator processGeneratedInstructions(
    MachineBasicBlock::iterator ItBegin,
    planning::InstructionGenerationContext &InstrGenCtx,
    const planning::RequestLimit &Limit) {
  auto ItEnd = InstrGenCtx.Ins;
  auto Result =
      handleGeneratedInstructions(std::next(ItBegin), InstrGenCtx, Limit);
  processGenerationResult(Limit, InstrGenCtx, Result);
  return std::prev(ItEnd);
}

static void
processGeneratedBundle(MachineBasicBlock::iterator ItBegin,
                       planning::InstructionGenerationContext &InstrGenCtx,
                       const planning::RequestLimit &Limit) {
  auto Result = prepareGeneratedInstructions(ItBegin, InstrGenCtx, Limit);
  if (Result.Status == GenerationStatus::Ok) {
    Result = finalizeGeneratedInstructions(ItBegin, InstrGenCtx, Limit,
                                           Result.Stats);
  }
  processGenerationResult(Limit, InstrGenCtx, Result);
}

template <typename T>
static void printDebugBrief(raw_ostream &OS, const Twine &Brief,
                            const T &Entity, int Indent = 0) {
  OS.indent(Indent) << Brief << ": ";
  Entity.print(OS);
  OS << "\n";
}

#define SNIPPY_DEBUG_BRIEF(...) LLVM_DEBUG(printDebugBrief(dbgs(), __VA_ARGS__))

void generate(planning::FunctionRequest &FunctionGenRequest,
              MachineFunction &MF, GeneratorContext &GC,
              const SimulatorContext &SimCtx, MachineLoopInfo *MLI,
              const CallGraphState *CGS, MemAccessInfo *MAI,
              const SnippyLoopInfo *SLI, SnippyFunctionMetadata *SFM) {
  GenerationStatistics CurrMFGenStats;
  SNIPPY_DEBUG_BRIEF("request for function", FunctionGenRequest);
  std::set<MachineBasicBlock *, MIRComp> NotVisited;
  std::transform(MF.begin(), MF.end(),
                 std::inserter(NotVisited, NotVisited.begin()),
                 [](auto &MBB) { return &MBB; });
  auto *MBB = &MF.front();
  auto &ProgCtx = GC.getProgramContext();
  auto &State = ProgCtx.getLLVMState();
  if (SimCtx.hasTrackingMode()) {
    // Explicitly prepare interpreter PC.
    assert(SimCtx.Runner);
    auto &I = SimCtx.Runner->getPrimaryInterpreter();
    auto StartPC = GC.getProgramContext().getLinker().getStartPC();
    assert(StartPC);
    auto Err = I.setPC(*StartPC);
    if (Err)
      snippy::fatal(State.getCtx(),
                    "failed to set PC register for tracking mode",
                    std::move(Err));
  }
  while (!NotVisited.empty()) {
    assert(MBB);
    NotVisited.erase(MBB);

    auto &BBReq = FunctionGenRequest.at(MBB);

    MachineLoop *ML = nullptr;
    // We need to know loops structure in selfcheck mode.
    if (SimCtx.hasTrackingMode()) {
      assert(MLI && "Machine Loop Info must be available here");
      ML = MLI->getLoopFor(MBB);
    }

    if (ML && ML->getHeader() == MBB) {
      // Remember the current state (open transaction) before loop body
      // execution.
      assert(SimCtx.hasTrackingMode());
      auto &I = SimCtx.getInterpreter();
      I.openTransaction();
    }

    if (ML && ML->getLoopLatch() == MBB) {
      // Loop latch is unconditional block that jumps to the loop header (by
      // our special canonicalization when selfcheck is enabled). As we expect
      // that each loop iteration will do the same, insert compensation code
      // in the latch block.
      assert(BBReq.isLimitReached(GenerationStatistics{}) &&
             "Latch block for compensation code cannot be requested to "
             "generate primary instructions");
      CurrMFGenStats.merge(generateCompensationCode(*MBB, GC, SimCtx));
    } else {
      SNIPPY_DEBUG_BRIEF("request for reachable BasicBlock", BBReq);

      planning::InstructionGenerationContext InstrGenCtx{*MBB, MBB->begin(), GC,
                                                         SimCtx};
      auto RP = InstrGenCtx.pushRegPool();
      InstrGenCtx.append(MLI).append(CGS).append(MAI).append(SLI).append(SFM);
      snippy::generate(BBReq, InstrGenCtx);
      CurrMFGenStats.merge(InstrGenCtx.Stats);
    }
    SNIPPY_DEBUG_BRIEF("Function codegen", CurrMFGenStats);

    if (SimCtx.hasTrackingMode() && MBB == &MF.back()) {
      // The model has executed blocks from entry till exit. All other blocks
      // are dead and we'll handle then in the next loop below.
      break;
    }

    MBB = findNextBlock(MBB, NotVisited, ML, State, SimCtx);
    if (!ML || ML->getExitBlock() != MBB)
      continue;

    auto &I = SimCtx.getInterpreter();
    // We are in exit block, it means that the loop was generated and we can
    // commit the transaction.
    I.commitTransaction();
    // Set expected values for registers that participate in the loop exit
    // condition (we execute only the first iteration of the loop). See
    // addIncomingValues/getIncomingValues description for additional details.
    assert(SLI);
    for (const auto &[Reg, Value] : SLI->getIncomingValues(MBB)) {
      auto Err = I.setReg(Reg, Value);
      SNIPPY_CHECK_ERROR(Err, "failed to intialize register for loop exit");
    }
  }

  LLVM_DEBUG(
      dbgs() << "Instructions generation with enabled tracking on model: "
             << NotVisited.size() << " basic block are dead.\n");

  assert((NotVisited.empty() || SimCtx.hasTrackingMode()) &&
         "At this point some basic block might not be visited only when model "
         "controls generation routine.");

  if (SimCtx.hasTrackingMode()) {
    // Model must not be used further as it finished execution.
    SimCtx.disableTrackingMode();
    auto &I = SimCtx.getInterpreter();
    I.disableTransactionsTracking();
  }

  MBB = findNextBlock(nullptr, NotVisited, nullptr, State, SimCtx);
  while (!FunctionGenRequest.isLimitReached(CurrMFGenStats)) {
    assert(MBB);
    assert(!NotVisited.empty() &&
           "There are no more block to insert instructions.");
    NotVisited.erase(MBB);

    auto &BBReq = FunctionGenRequest.at(MBB);
    SNIPPY_DEBUG_BRIEF("request for dead BasicBlock", BBReq);

    planning::InstructionGenerationContext InstrGenCtx{*MBB, MBB->begin(), GC,
                                                       SimCtx};
    InstrGenCtx.append(CGS).append(MAI).append(SFM);
    auto RP = InstrGenCtx.pushRegPool();
    snippy::generate(BBReq, InstrGenCtx);

    CurrMFGenStats.merge(InstrGenCtx.Stats);
    SNIPPY_DEBUG_BRIEF("Function codegen", CurrMFGenStats);
    MBB = findNextBlock(nullptr, NotVisited, nullptr, State, SimCtx);
  }

  finalizeFunction(MF, FunctionGenRequest, CurrMFGenStats, GC, SimCtx, CGS,
                   MAI);
}

static void
generateBundleInstruction(const planning::InstructionRequest &IR,
                          planning::InstructionGenerationContext &InstrGenCtx,
                          const planning::RequestLimit &Limit) {
  auto &MBB = InstrGenCtx.MBB;
  auto &State = InstrGenCtx.ProgCtx.getLLVMState();
  auto &SimCtx = InstrGenCtx.SimCtx;
  auto Status = GenerationStatus::BacktrackingFailed;
  while (Status == GenerationStatus::BacktrackingFailed) {
    auto ItPrev = MBB.empty() ? MBB.begin() : std::prev(InstrGenCtx.Ins);
    generateInstruction(State.getInstrInfo().get(IR.Opcode), InstrGenCtx,
                        to_vector(IR.Preselected), IR.MetadataMark);
    if (!SimCtx.hasTrackingMode())
      return;
    auto ItBegin = std::next(ItPrev);
    Status = interpretInstrs(ItBegin, InstrGenCtx.Ins, State, SimCtx);
    if (Status == GenerationStatus::BacktrackingFailed)
      rollbackGeneratedInstructions(MBB, ItBegin, InstrGenCtx.Ins);
    processGenerationResult(Limit, InstrGenCtx, {Status, {}});
  }
}

void generate(const planning::InstructionGroupRequest &IG,
              planning::InstructionGenerationContext &InstrGenCtx) {
  LLVM_DEBUG(dbgs() << "Generating IG:\n");
  LLVM_DEBUG(IG.print(dbgs(), 2));
  LLVM_DEBUG(dbgs() << "  IsInseparableBundle: "
                    << (IG.isInseparableBundle() ? "true\n" : "false\n"));

  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &InstrInfo = ProgCtx.getLLVMState().getInstrInfo();
  auto &MBB = InstrGenCtx.MBB;
  auto OldStats = InstrGenCtx.Stats;
  InstrGenCtx.Stats = GenerationStatistics();
  if (GenerateInsertionPointHints)
    generateInsertionPointHint(InstrGenCtx);

  // Instructions are stored in a list and new ones are placed just before
  // InstrGenCtx.Ins
  auto ItBegin = MBB.empty() ? MBB.begin() : std::prev(InstrGenCtx.Ins);

  // Braces are here to destroy things when needed
  {
    // We must push a new pool for any policy that reserves registers.
    // When it is destroyed, the previous pool is restored.
    auto RP = InstrGenCtx.pushRegPool();
    // Instructions can be generated during initialization which is called by
    // InstrGroupGenerationRAIIWrapper
    planning::InstrGroupGenerationRAIIWrapper InitAndFinish(IG, InstrGenCtx);

    ItBegin = processGeneratedInstructions(ItBegin, InstrGenCtx, IG.limit());

    if (IG.limit().isReached(InstrGenCtx.Stats)) {
      LLVM_DEBUG(dbgs() << formatv("IG limit [{0}] reached after policy "
                                   "initialization, exiting.\n\n",
                                   IG.limit().getAsString()));
      InstrGenCtx.Stats.merge(OldStats);
      return;
    }

    planning::InstrRequestRange Range(IG, InstrGenCtx.Stats);
    for (auto &&IR : Range) {
      if (IG.isInseparableBundle()) {
        generateBundleInstruction(IR, InstrGenCtx, IG.limit());
        continue;
      }
      generateInstruction(InstrInfo.get(IR.Opcode), InstrGenCtx,
                          std::move(IR.Preselected), IR.MetadataMark);
      ItBegin = processGeneratedInstructions(ItBegin, InstrGenCtx, IG.limit());
      if (GenerateInsertionPointHints && !IR.MetadataMark)
        generateInsertionPointHint(InstrGenCtx);
    }
  }
  // Instructions of a bundle are executed on the model one by one, but
  // then must be processed all at once.
  if (IG.isInseparableBundle())
    processGeneratedBundle(std::next(ItBegin), InstrGenCtx, IG.limit());
  if (!IG.isLimitReached(InstrGenCtx.Stats)) {
    auto &Ctx = ProgCtx.getLLVMState().getCtx();
    snippy::fatal(Ctx, "Generation failure",
                  "No more instructions to request but group limit still "
                  "hasn't been reached.");
  }
  InstrGenCtx.Stats.merge(OldStats);
}

void interpretMBBInstrs(LLVMState &State, const SimulatorContext &SimCtx,
                        MachineBasicBlock::const_iterator BeginInterpretIter,
                        MachineBasicBlock::const_iterator EndInterpretIter) {
  auto Res = snippy::interpretInstrs(BeginInterpretIter, EndInterpretIter,
                                     State, SimCtx);
  if (Res != GenerationStatus::Ok)
    snippy::fatal(State.getCtx(), "instruction interpretation error",
                  "Interpretation failed on instructions inserted before "
                  "main instructions generation routine.");
}

GenerationStatistics
generate(planning::BasicBlockRequest &BB,
         planning::InstructionGenerationContext &InstrGenCtx) {
  for (const auto &SG : BB) {
    if (SG.hasModeChange())
      generate(SG.createModeChangeIG(), InstrGenCtx);
    for (const auto &IG : SG)
      generate(IG, InstrGenCtx);
  }

  auto &ProgCtx = InstrGenCtx.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  auto &SimCtx = InstrGenCtx.SimCtx;
  const auto *MBB = BB.getMBB();
  // In the register block we start interpretation from the beginning
  // In other blocks we begin from a pre-established iterator (Ins)
  if (SimCtx.hasTrackingMode()) {
    if (auto *SFM = InstrGenCtx.SFM; !SFM || SFM->RegsInitBlock == MBB)
      interpretMBBInstrs(State, SimCtx, MBB->begin(),
                         MBB->getFirstTerminator());
    else if (SFM->MemInitBlock != MBB)
      interpretMBBInstrs(State, SimCtx, InstrGenCtx.Ins,
                         MBB->getFirstTerminator());
  }
  return InstrGenCtx.Stats;
}
} // namespace snippy
} // namespace llvm
