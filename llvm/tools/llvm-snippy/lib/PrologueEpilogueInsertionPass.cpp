//===-- PrologueEpilogueInsertionPass.cpp -----------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "InitializePasses.h"

#include "snippy/CreatePasses.h"
#include "snippy/Generator/FunctionGeneratorPass.h"
#include "snippy/Generator/GeneratorContextPass.h"
#include "snippy/Generator/Policy.h"
#include "snippy/Generator/SMCManager.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/CodeGen/MachineFunctionPass.h"

#define DEBUG_TYPE "snippy-prologue-epilogue-insertion"
#define PASS_DESC "Snippy Prologue Epilogue Insertion"

namespace llvm {
namespace snippy {
namespace {

struct PrologueEpilogueInsertion final : public MachineFunctionPass {
public:
  static char ID;

  PrologueEpilogueInsertion() : MachineFunctionPass(ID) {}

  StringRef getPassName() const override { return PASS_DESC " Pass"; }

  bool runOnMachineFunction(MachineFunction &MF) override;

  bool insertPrologue(MachineFunction &MF, ArrayRef<MCRegister> SpilledToStack,
                      ArrayRef<MCRegister> SpilledToMem);
  bool insertEpilogue(MachineFunction &MF, ArrayRef<MCRegister> SpilledToStack,
                      ArrayRef<MCRegister> SpilledToMem);

  auto getFunctionSizeInfo(const MachineFunction &MF) const {
    auto &SGCtx = getAnalysis<GeneratorContextWrapper>().getContext();
    auto &State = SGCtx.getProgramContext().getLLVMState();
    return std::make_pair(State.getFunctionSize(MF),
                          SGCtx.getProgramContext().getOutputSectionFor(MF));
  }

  void leaveOnlyCalleeSaved(MachineFunction &MF,
                            SmallVectorImpl<MCRegister> &Res) {
    auto &SGCtx = getAnalysis<GeneratorContextWrapper>().getContext();
    auto &ProgCtx = SGCtx.getProgramContext();
    auto &State = ProgCtx.getLLVMState();
    const auto &SnippyTgt = State.getSnippyTarget();
    // Here we leave only the callee-saved registers, which should be preserved
    // in the prologue. The remaining registers (set_intersect) are caller-saved
    // and we will save them before call.

    auto CallerSaved =
        SnippyTgt.getCallerSavedRegs(MF, SnippyTgt.getCallerSavedRegGroups());
    // Works only with sorted containers.
    llvm::sort(Res);
    llvm::sort(CallerSaved);
    SmallVector<MCRegister> Result;
    auto RA = getRAFor(MF);
    auto HasRAReg = llvm::any_of(Res, [RA](auto Reg) { return Reg == RA; });
    std::set_difference(Res.begin(), Res.end(), CallerSaved.begin(),
                        CallerSaved.end(), std::back_inserter(Result));
    // RA register is a special one: it may be caller saved, but we still need
    // to leave it if it has been provided in `Res`
    // StaticStack is a special case: we need to save/restore RA conservatively
    // because it can be picked as a scratch one
    auto &FG = getAnalysis<FunctionGenerator>();
    if (HasRAReg || !FG.isRootFunction(MF))
      Result.push_back(RA);

    llvm::erase_if(Result, [&](auto &&Reg) {
      return !SnippyTgt.isRegClassSupported(Reg);
    });
    Res = std::move(Result);
  }

  MCRegister getRAFor(MachineFunction &MF) {
    return getAnalysis<FunctionGenerator>().getRAFor(MF);
  }

  auto getSpilledRegs(MachineFunction &MF) {
    auto &SGCtx = getAnalysis<GeneratorContextWrapper>().getContext();
    auto &ProgCtx = SGCtx.getProgramContext();
    auto &State = ProgCtx.getLLVMState();
    const auto &SnippyTgt = State.getSnippyTarget();
    auto &FG = getAnalysis<FunctionGenerator>();
    auto RA = getRAFor(MF);

    auto SpilledRegs = [&]() -> SmallVector<MCRegister> {
      if (MF.getName() == SMCManagerT::SMCTgtFuncName)
        return {RA};

      if (FG.isRootFunction(MF))
        return to_vector(SGCtx.getConfig().ProgramCfg.getRegsSpilledToStack());

      // Code layout may modify function code after this pass and it's
      // not enough to save only mutated registers if code layout enabled,
      // so we should follow the ABI
      if (SGCtx.getConfig().PassCfg.CodeLayout) {
        auto Regs =
            to_vector(SnippyTgt.getCalleeSavedRegs(State.getSubtargetInfo()));
        Regs.push_back(RA);
        return Regs;
      }

      auto MutatedRegs = getAllMutatedRegs(MF);
      // FIXME: Some target passes may clobber RA after spill selection.
      if (!MutatedRegs.count(RA))
        MutatedRegs.emplace(RA);
      return to_vector(MutatedRegs);
    }();

    llvm::erase_if(SpilledRegs, [&](auto &&Reg) {
      return !SnippyTgt.isRegClassSupported(Reg);
    });

    return SpilledRegs;
  }

  void generateStackInitialization(InstructionGenerationContext &IGC);
  void generateStackTermination(InstructionGenerationContext &IGC);
  void generateEntryInitialization(InstructionGenerationContext &IGC,
                                   ArrayRef<MCRegister> SpilledToMem,
                                   bool CanReadRAABI);
  void generateExitTermination(InstructionGenerationContext &IGC,
                               RegPoolWrapper &RP, bool CanWriteRAABI);

  std::pair<MachineBasicBlock *, MachineBasicBlock::iterator>
  findPlaceForPrologue(MachineFunction &MF);
  std::pair<MachineBasicBlock *, MachineBasicBlock::iterator>
  findPlaceForEpilogue(MachineFunction &MF);

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addRequired<GeneratorContextWrapper>();
    AU.addRequired<FunctionGenerator>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }
};

char PrologueEpilogueInsertion::ID = 0;

} // namespace
} // namespace snippy
} // namespace llvm

using llvm::callDefaultCtor;
using llvm::PassInfo;
using llvm::PassRegistry;
using llvm::snippy::PrologueEpilogueInsertion;

INITIALIZE_PASS(PrologueEpilogueInsertion, DEBUG_TYPE, PASS_DESC, false, false)

namespace llvm {

MachineFunctionPass *createPrologueEpilogueInsertionPass() {
  return new PrologueEpilogueInsertion();
}

namespace snippy {

std::pair<MachineBasicBlock *, MachineBasicBlock::iterator>
PrologueEpilogueInsertion::findPlaceForPrologue(MachineFunction &MF) {
  return std::make_pair(&MF.front(), MF.front().begin());
}

std::pair<MachineBasicBlock *, MachineBasicBlock::iterator>
PrologueEpilogueInsertion::findPlaceForEpilogue(MachineFunction &MF) {
  auto &MBB = MF.back();

  // FIXME: we need to insert epilogue right before last instruction
  // generated by snippy. For now we know that it is single instruction
  // in the end of last basic block and that it is not required to be
  // terminator.
  auto InsertPos = MBB.empty() ? MBB.end() : std::prev(MBB.end());
  return std::make_pair(&MBB, InsertPos);
}

static MCRegister getRegisterForPreservedSPSpill(SnippyProgramContext &ProgCtx,
                                                 MachineBasicBlock &MBB) {
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();
  // If external stack is specified, we can use target-default stack pointer as
  // auxillary, because it is already initialized
  if (ProgCtx.hasExternalStack())
    return SnippyTgt.getStackPointer();

  const auto &RP = ProgCtx.getRegisterPoolView();
  const auto &SPRegs = SnippyTgt.getRegsSuitableForSP();
  return RP.getAvailableRegister(
      "suitable for SP scratch register for preserved reg spill",
      /* Filter */ [](unsigned Reg) { return false; }, SPRegs);
}

static void setupStackPointer(InstructionGenerationContext &IGC,
                              MCRegister AuxReg) {
  auto &ProgCtx = IGC.ProgCtx;
  const auto &ProgramCfg = IGC.getCommonCfg().ProgramCfg;
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();
  auto TargetStackPointer = SnippyTgt.getStackPointer();

  if (ProgCtx.hasExternalStack()) {
    if (AuxReg != TargetStackPointer) // If we use external stack and redefine
                                      // stack pointer register in snippet, we
                                      // need to initialize redefined stack
                                      // pointer with the value in external one
      SnippyTgt.copyRegToReg(IGC, TargetStackPointer, AuxReg);
    return;
  }

  // Stack pointer is considered live on entry.
  IGC.MBB.addLiveIn(AuxReg);

  // Initialize stack.
  // This requires two steps:
  // 1 - save current stack pointer state to top of stack.
  // 2 - set stack pointer to point to next stack slot.
  auto SPSpillSize =
      SnippyTgt.getSpillSizeInBytes(AuxReg, ProgCtx, IGC.getSubtargetImpl());
  auto Addr = ProgCtx.getStackTop() - SPSpillSize;
  assert(Addr % SPSpillSize == 0u && "Stack section must be properly aligned");

  if (!ProgramCfg.isRegSpilledToMem(AuxReg) && ProgramCfg.FollowTargetABI)
    SnippyTgt.storeRegToAddr(IGC, Addr, AuxReg);
  auto SPInitValue = Addr;
  SnippyTgt.writeValueToReg(
      IGC,
      APInt(SnippyTgt.getAddrRegLen(State.getTargetMachine()), SPInitValue),
      AuxReg);
}

static void restoreStackPointer(InstructionGenerationContext &IGC,
                                MCRegister AuxReg) {

  auto &ProgCtx = IGC.ProgCtx;
  const auto &ProgramCfg = IGC.getCommonCfg().ProgramCfg;
  const auto &SnippyTgt = ProgCtx.getLLVMState().getSnippyTarget();
  auto TargetStackPointer = SnippyTgt.getStackPointer();

  if (ProgCtx.hasExternalStack()) {
    if (AuxReg != TargetStackPointer) // Like during stack initialization,
                                      // both `external-stack` and
                                      // `redefine-sp` are specified, copying
                                      // stack pointer value to target-default
                                      // stack pointer is necessary on exit
      SnippyTgt.copyRegToReg(IGC, AuxReg, TargetStackPointer);
    return;
  }

  if (!ProgramCfg.FollowTargetABI) {
    assert(!ProgCtx.shouldSpillStackPointer());
    return;
  }

  // Restore stack pointer state.
  auto SPSpillSize =
      SnippyTgt.getSpillSizeInBytes(AuxReg, ProgCtx, IGC.getSubtargetImpl());
  auto Addr = ProgCtx.getStackTop() - SPSpillSize;
  SnippyTgt.loadRegFromAddr(IGC, Addr, AuxReg);
}

void PrologueEpilogueInsertion::generateStackInitialization(
    InstructionGenerationContext &IGC) {
  auto &ProgCtx = IGC.ProgCtx;

  if (ProgCtx.getConfig().StaticStack) {
    ProgCtx.getStaticStack().setSPAddrGlobal(ProgCtx.getStackTop());
    return;
  }
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();

  auto RealStackPointer = ProgCtx.getStackPointer();

  // If honor-target-abi is specified and register, chosen for stack pointer
  // redefinition, is preserved, we:
  // 1. choose auxiliary register, relatively to which we spill this redefined
  // stack pointer
  // 2. initialize stack with auxiliary register as stack pointer
  // 3. spill "preserved stack pointer" relatively to auxiliary register
  // 4. copy contents of auxiliary register to "preserved stack pointer"
  auto AuxReg = RealStackPointer;
  if (ProgCtx.shouldSpillStackPointer())
    AuxReg = getRegisterForPreservedSPSpill(ProgCtx, IGC.MBB);

  setupStackPointer(IGC, AuxReg);

  // Spilling of preserved register, chosen for stack pointer role
  if (ProgCtx.shouldSpillStackPointer()) {
    IGC.MBB.addLiveIn(RealStackPointer);
    SnippyTgt.generateSpillToStack(IGC, RealStackPointer, AuxReg,
                                   SnippyMetadata::Prologue);
  }

  if (RealStackPointer != AuxReg)
    SnippyTgt.copyRegToReg(IGC, AuxReg, RealStackPointer);
}

void PrologueEpilogueInsertion::generateStackTermination(
    InstructionGenerationContext &IGC) {
  auto &ProgCtx = IGC.ProgCtx;
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();
  auto RealStackPointer = ProgCtx.getStackPointer();
  auto &MBB = IGC.MBB;

  // If honor-target-abi is specified and chosen stack pointer is preserved
  // we:
  // 1. choose auxiliary register to generate reload of preserved stack
  // pointer relative to it
  // 3. copy stack pointer value to this auxiliary register
  // 4. reload preserved stack pointer relatively to auxiliary register
  auto AuxReg = RealStackPointer;
  if (ProgCtx.shouldSpillStackPointer()) {
    AuxReg = getRegisterForPreservedSPSpill(ProgCtx, MBB);
    SnippyTgt.copyRegToReg(IGC, RealStackPointer, AuxReg);
    SnippyTgt.generateReloadFromStack(IGC, RealStackPointer, AuxReg);
  }

  restoreStackPointer(IGC, AuxReg);
}

static void generateSpillToMem(InstructionGenerationContext &IGC,
                               ArrayRef<MCRegister> SpilledToMem) {
  if (SpilledToMem.empty())
    return;
  auto &MBB = IGC.MBB;
  auto RP = IGC.pushRegPool();
  auto &ProgCtx = IGC.ProgCtx;
  if (!ProgCtx.hasProgramStateSaveSpace())
    snippy::fatal(
        "Cannot save global program state: no utility section in layout");
  auto &SaveLocs = ProgCtx.getProgramStateSaveSpace();
  llvm::for_each(SpilledToMem, [&](auto Reg) { RP->addReserved(Reg); });
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();
  llvm::for_each(SpilledToMem, [&](auto Reg) {
    MBB.addLiveIn(Reg);
    auto Addr = SaveLocs.getSaveLocation(Reg).Global;
    SnippyTgt.storeRegToAddr(IGC, Addr, Reg);
  });
}

void PrologueEpilogueInsertion::generateEntryInitialization(
    InstructionGenerationContext &IGC, ArrayRef<MCRegister> SpilledToMem,
    bool CanReadRAABI) {
  // Utility spills may allocate scratch registers before the incoming ABI
  // values have been captured. Protect external SP until stack initialization
  // consumes it, and incoming RA until its copy consumes it. Release these
  // reservations afterward so the ABI registers can be reused as scratch.
  // If the selected RA is ABI SP, copying RA first would overwrite incoming SP;
  // keep both inputs protected until the deferred copy or swap consumes them.

  auto &ProgCtx = IGC.ProgCtx;
  const auto &SnippyTgt = ProgCtx.getLLVMState().getSnippyTarget();
  auto RA = getRAFor(*IGC.MBB.getParent());
  auto RAABI = SnippyTgt.getReturnAddress();
  auto SPABI = SnippyTgt.getStackPointer();
  bool CopyRA = RA != RAABI && CanReadRAABI;
  auto EntryRP = IGC.pushRegPool();
  if (ProgCtx.hasExternalStack()) {
    // Incoming SP remains live until stack initialization captures it.
    EntryRP->addReserved(SPABI);
    IGC.MBB.addLiveIn(SPABI);
  }
  if (!CopyRA || !ProgCtx.hasExternalStack() || RA != SPABI) {
    if (CopyRA) {
      // Protect the source only while copying it. Later initialization may
      // reuse RAABI as scratch once the incoming return address is in RA.
      auto CopyRP = IGC.pushRegPool();
      CopyRP->addReserved(RAABI);
      IGC.MBB.addLiveIn(RAABI);
      SnippyTgt.copyRegToReg(IGC, RAABI, RA);
    }
    generateSpillToMem(IGC, SpilledToMem);
    generateStackInitialization(IGC);
    return;
  }

  // Both incoming values must survive until the external stack has been
  // captured. In particular, copying RA first would destroy incoming SP.
  EntryRP->addReserved(RAABI);
  IGC.MBB.addLiveIn(RAABI);
  generateSpillToMem(IGC, SpilledToMem);
  if (ProgCtx.getStackPointer() == RAABI) {
    // The swap also initializes internal SP; do not initialize it again.
    SnippyTgt.swapRegs(IGC, RAABI, SPABI);
    return;
  }

  generateStackInitialization(IGC);
  SnippyTgt.copyRegToReg(IGC, RAABI, RA);
}

void PrologueEpilogueInsertion::generateExitTermination(
    InstructionGenerationContext &IGC, RegPoolWrapper &RP, bool CanWriteRAABI) {
  auto &ProgCtx = IGC.ProgCtx;
  const auto &SnippyTgt = ProgCtx.getLLVMState().getSnippyTarget();
  const auto &PassCfg =
      getAnalysis<GeneratorContextWrapper>().getContext().getConfig().PassCfg;
  if (!ProgCtx.hasExternalStack() ||
      getRAFor(*IGC.MBB.getParent()) != SnippyTgt.getStackPointer() ||
      !PassCfg.InstrsGenerationConfig.useRetAsLastInstr()) {
    generateStackTermination(IGC);
    return;
  }

  // Move the return target to architectural RA before restoring external SP.
  // Reserve it in the caller's pool so subsequent memory reloads cannot use it
  // as scratch after this helper returns.
  auto RAABI = SnippyTgt.getReturnAddress();
  RP.addReserved(RAABI);
  if (ProgCtx.getStackPointer() == RAABI) {
    // Restoring SP and moving RA form a cycle, just as on entry.
    SnippyTgt.swapRegs(IGC, RAABI, SnippyTgt.getStackPointer());
    return;
  }

  // A hard write reservation keeps incoming RA in its original register.
  if (CanWriteRAABI)
    SnippyTgt.copyRegToReg(IGC, SnippyTgt.getStackPointer(), RAABI);
  generateStackTermination(IGC);
}

bool PrologueEpilogueInsertion::insertPrologue(
    MachineFunction &MF, ArrayRef<MCRegister> SpilledToStack,
    ArrayRef<MCRegister> SpilledToMem) {
  auto &SGCtx = getAnalysis<GeneratorContextWrapper>().getContext();
  auto &FG = getAnalysis<FunctionGenerator>();
  auto &ProgCtx = SGCtx.getProgramContext();
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();

  bool IsEntry = FG.isEntryFunction(MF);

  // Only Entry function out of all root functions has prologue.
  if (!IsEntry && FG.isRootFunction(MF))
    return false;

  auto &&[MBB, Ins] = findPlaceForPrologue(MF);

  InstructionGenerationContext InstrGenCtx{*MBB, Ins, SGCtx};
  // Check hard reservations before reserving spills against scratch use.
  bool CanReadRAABI = !ProgCtx.getRegisterPoolView().isReserved(
      SnippyTgt.getReturnAddress(), AccessMaskBit::SupportR);
  auto RP = InstrGenCtx.pushRegPool();

  // Forbid spilled registers to be potentially used as scratch registers
  // for address forming.
  for (auto SpillReg : SpilledToStack)
    RP->addReserved(SpillReg);
  if (IsEntry)
    generateEntryInitialization(InstrGenCtx, SpilledToMem, CanReadRAABI);

  bool StaticStack = ProgCtx.getConfig().StaticStack;
  if (StaticStack) {
    auto &StaticStackCtx = ProgCtx.getStaticStack();
    StaticStackCtx.reset();
    StaticStackCtx.setSPAddrLocal(StaticStackCtx.getSPAddrGlobal());
  }
  auto SP = SGCtx.getProgramContext().getStackPointer();
  // Spill requested registers. Also mark them as live-in.
  for (auto SpillReg : SpilledToStack) {
    MBB->addLiveIn(SpillReg);
    SnippyTgt.generateSpillToStack(InstrGenCtx, SpillReg, SP,
                                   SnippyMetadata::Prologue);
  }
  if (StaticStack)
    ProgCtx.getStaticStack().passSPAddr();

  if (!IsEntry)
    return true;
  auto &SM = InstrGenCtx.getSnippyModule();
  SM.getOrAddResult<ObjectMetadata>().EntryPrologueInstrCnt +=
      std::distance(MBB->begin(), Ins);
  if (SGCtx.getConfig().PassCfg.CodeLayout)
    return true;
  // For entry also check that function still fits assigned section
  // after prologue insertion
  auto &&[FSize, SectionInfo] = getFunctionSizeInfo(MF);
  auto PrologueSize = State.getCodeBlockSize(MBB->begin(), Ins);

  // Do not report error here if function doesn't fit even without prologue.
  // That error would be displayed further in FunctionDistributePass.
  if (FSize <= SectionInfo.Size || FSize - PrologueSize > SectionInfo.Size)
    return true;

  std::string Message;
  llvm::raw_string_ostream OS{Message};
  OS << "Function '" << MF.getName() << "' won't fit into assigned section '"
     << SectionInfo.getName() << "' of size " << SectionInfo.Size
     << " after prologue insertion\n";
  OS << "Total function size: " << FSize << "; Prologue size: " << PrologueSize;
  snippy::fatal(StringRef(Message));
}

bool PrologueEpilogueInsertion::insertEpilogue(
    MachineFunction &MF, ArrayRef<MCRegister> SpilledToStack,
    ArrayRef<MCRegister> SpilledToMem) {
  auto &SGCtx = getAnalysis<GeneratorContextWrapper>().getContext();
  auto &FG = getAnalysis<FunctionGenerator>();
  auto &ProgCtx = SGCtx.getProgramContext();
  auto &State = ProgCtx.getLLVMState();
  const auto &SnippyTgt = State.getSnippyTarget();

  bool IsExit = FG.isExitFunction(MF);

  // Only Exit function out of all root functions has epilogue.
  if (!IsExit && FG.isRootFunction(MF))
    return false;

  auto &&[MBB, Ins] = findPlaceForEpilogue(MF);
  InstructionGenerationContext InstrGenCtx{*MBB, Ins, SGCtx};
  bool CanWriteRAABI = !ProgCtx.getRegisterPoolView().isReserved(
      SnippyTgt.getReturnAddress(), AccessMaskBit::SupportW);
  auto RP = InstrGenCtx.pushRegPool();
  // Forbid spilled registers to be potentially used as scratch registers
  // for address forming.
  for (auto SpillReg : SpilledToStack)
    RP->addReserved(SpillReg);

  bool BBWasEmptyBeforeEpilogueInsertion = MBB->empty();
  auto Prev = BBWasEmptyBeforeEpilogueInsertion ? MBB->end() : std::prev(Ins);

  // Reload spilled registers. Reverse order because of a stack.
  llvm::for_each(llvm::reverse(SpilledToStack), [&](auto Reg) {
    SnippyTgt.generateReloadFromStack(
        InstrGenCtx, Reg, SGCtx.getProgramContext().getStackPointer(),
        SnippyMetadata::Epilogue);
  });

  if (IsExit && !ProgCtx.getConfig().StaticStack)
    generateExitTermination(InstrGenCtx, *RP, CanWriteRAABI);

  if (IsExit && !SpilledToMem.empty()) {
    // Reload order is indifferent when loading from memory.
    auto &ProgCtx = SGCtx.getProgramContext();
    if (!ProgCtx.hasProgramStateSaveSpace())
      snippy::fatal(
          "Cannot save global program state: no utility section in layout");
    auto &SaveLocs = ProgCtx.getProgramStateSaveSpace();
    llvm::for_each(SpilledToMem, [&](auto Reg) {
      auto Addr = SaveLocs.getSaveLocation(Reg).Global;
      SnippyTgt.loadRegFromAddr(InstrGenCtx, Addr, Reg,
                                SnippyMetadata::Epilogue);
    });
  }

  auto FirstInserted =
      BBWasEmptyBeforeEpilogueInsertion ? MBB->begin() : std::next(Prev);
  if (!IsExit)
    return true;
  auto &SM = InstrGenCtx.getSnippyModule();
  SM.getOrAddResult<ObjectMetadata>().EntryEpilogueInstrCnt =
      std::distance(FirstInserted, MBB->end());
  if (SGCtx.getConfig().PassCfg.CodeLayout)
    return true;
  // For exit also check that function still fits assigned section
  // after epilogue insertion
  auto &&[FSize, SectionInfo] = getFunctionSizeInfo(MF);
  auto EpilogueSize = State.getCodeBlockSize(FirstInserted, MBB->end());

  // Do not report error here if function doesn't fit even without epilogue.
  // That error would be displayed further in FunctionDistributePass.
  if (FSize <= SectionInfo.Size || FSize - EpilogueSize > SectionInfo.Size)
    return true;

  std::string Message;
  llvm::raw_string_ostream OS{Message};
  OS << "Function '" << MF.getName() << "' won't fit into assigned section '"
     << SectionInfo.getName() << "' of size " << SectionInfo.Size
     << " after epilogue insertion\n";
  OS << "Total function size: " << FSize << "; Epilogue size: " << EpilogueSize;
  snippy::fatal(StringRef(Message));
}

bool PrologueEpilogueInsertion::runOnMachineFunction(MachineFunction &MF) {
  auto &SGCtx = getAnalysis<GeneratorContextWrapper>().getContext();

  if (!SGCtx.getProgramContext().stackEnabled())
    return false;

  auto SpilledToStack = getSpilledRegs(MF);
  // When we have compiled stack, we spill caller-saved registers before calls.
  if (SGCtx.getProgramContext().getConfig().StaticStack)
    leaveOnlyCalleeSaved(MF, SpilledToStack);
  // Ignore function-local SMC reservations when filtering spills.
  const auto &RP = SGCtx.getProgramContext().getRegisterPoolView();
  RP.dropReservedRegisters(SpilledToStack, AccessMaskBit::SupportRW);
  auto SpilledToMem = SGCtx.getConfig().ProgramCfg.getRegsSpilledToMem();
  auto PrologueInserted = insertPrologue(MF, SpilledToStack, SpilledToMem);
  auto EpilogueInserted = insertEpilogue(MF, SpilledToStack, SpilledToMem);

  return PrologueInserted || EpilogueInserted;
}

} // namespace snippy
} // namespace llvm
