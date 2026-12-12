//===-- Interpreter.cpp ------------------------------------------*- C++-*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
///
/// Class to execute binary code on a simulator and inspect the result.
///
//===----------------------------------------------------------------------===//

#include "snippy/Generator/Interpreter.h"
#include "snippy/Generator/GeneratorContext.h"
#include "snippy/Generator/GlobalsPool.h"

#include "snippy/Generator/MemoryManager.h"
#include "snippy/Support/DynLibLoader.h"
#include "snippy/Support/Options.h"
#include "snippy/Target/Target.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/DynamicLibrary.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <memory>

#define DEBUG_TYPE "snippy-interpreter"

namespace llvm {
namespace snippy {

extern cl::OptionCategory Options;

static snippy::opt<bool>
    DumpAsASCII("dump-memory-as-ascii", snippy::ModelDependent,
                cl::desc("Memory dump will be in ASCII format"),
                cl::init(false));

} // namespace snippy
} // namespace llvm

#define ARCH_PREFIX "riscv"

namespace llvm {

static std::string makeModelNameFromPartialName(StringRef PartialName) {
  return (Twine(ARCH_PREFIX) + "-" + PartialName + "-plugin.so").str();
}

} // namespace llvm

namespace llvm {
namespace snippy {

static constexpr auto BitsInByte = 8u;

namespace {
void applyMemCfgToSimCfg(const Linker &L, SimulationEnvironment &Env) {
  llvm::transform(L.sections(), std::back_inserter(Env.SimCfg.MemoryRegions),
                  [](auto &SE) {
                    auto &OutS = SE.OutputSection;
                    return SimulationConfig::Section{
                        OutS.Desc.VMA, OutS.Desc.Size, OutS.Name, OutS.Desc.M};
                  });
  llvm::transform(L.sections(), std::back_inserter(Env.Sections),
                  [](auto &SE) { return SE.OutputSection.Desc; });
}

} // namespace

std::unique_ptr<SimulatorInterface> Interpreter::createSimulatorForTarget(
    const SnippyTarget &TGT, const TargetSubtargetInfo &Subtarget,
    const SimulationConfig &SimCfg, const TargetGenContextInterface *TgtGenCtx,
    RVMCallbackHandler *CallbackHandler, std::string ModelLibrary) {
  auto Lib =
      DynamicLibrary(std::move(ModelLibrary), getModelLibraryDlopenFlags(),
                     makeModelNameFromPartialName);
  auto Sim =
      TGT.createSimulator(Lib, SimCfg, TgtGenCtx, CallbackHandler, Subtarget);
  if (!Sim)
    snippy::fatal("could not initialize simulator");
  return Sim;
}

template <typename It>
static void writeAsHex(It Beg, It End, raw_string_ostream &SS) {
  for (auto Symbol : make_range(Beg, End))
    SS << ' '
       << format_hex_no_prefix(static_cast<unsigned char>(Symbol), /*Width*/ 2);
}

static void writeSectionToFile(ArrayRef<char> Data,
                               const NamedMemoryRange &Range,
                               raw_fd_ostream &File) {
  auto *SectData = Data.data();
  if (!DumpAsASCII) {
    File.write(SectData, Data.size());
    return;
  }

  auto SectionHeader = Range.hasName() ? "Section {" + Range.name() + "}:"
                                       : "Range {" + Range.name() + "}:";
  std::string StringForSection;
  raw_string_ostream SS{StringForSection};
  SS << SectionHeader << "\n";
  // Number of digits of max address value in section in hex
  auto NumOfDigits = (Data.size() > 1)
                         ? static_cast<size_t>(std::ceil(
                               std::log10(Data.size() - 1) / std::log10(16)))
                         : 0ul;
  auto CurOffset = 0ul;
  auto LineSize = 0x10ul;
  while (CurOffset < Data.size()) {
    // This additional 2 is a ritual sacrifice for the developer of the
    // format_hex(), who have decided to consider 0x as a part of a NUMBER
    SS << format_hex(CurOffset, NumOfDigits + 2) << ": ";
    auto CurLineSize = std::min(LineSize, Data.size() - CurOffset);
    auto CurLineBeg = SectData + CurOffset;
    writeAsHex(CurLineBeg, CurLineBeg + CurLineSize, SS);
    SS << "\n";
    CurOffset += CurLineSize;
  }
  File << SS.str();
}

SimulationEnvironment Interpreter::createSimulationEnvironment(
    SnippyProgramContext &SPC, const TargetSubtargetInfo &ST, const Config &Cfg,
    TargetGenContextInterface &TgtCtx) {
  auto &State = SPC.getLLVMState();
  const auto &SnippyTGT = State.getSnippyTarget();

  bool SNTFTraceRequested = Cfg.PassCfg.TFOpts.TraceSNTFPath.has_value();
  bool IsCosimulation = Cfg.PassCfg.ModelPluginConfig.isCosimulation();

  bool NeedCallbackHandler =
      Cfg.hasTrackingMode() || SNTFTraceRequested || IsCosimulation;
  auto &L = SPC.getLinker();

  SimulationEnvironment Env;
  Env.SnippyTGT = &SnippyTGT;
  Env.ST = &ST;

  applyMemCfgToSimCfg(L, Env);

  Env.SimCfg.TraceLogPath = Cfg.PassCfg.ModelPluginConfig.ModelLogPath;
  Env.TgtGenCtx = &TgtCtx;

  Env.NeedCallbackHandler = NeedCallbackHandler;

  return Env;
}

Interpreter::Interpreter(LLVMContext &Ctx, const SimulationEnvironment &SimEnv,
                         std::unique_ptr<SimulatorInterface> Sim,
                         std::unique_ptr<RVMCallbackHandler> Handler)
    : CallbackHandler(std::move(Handler)), Simulator(std::move(Sim)),
      Env(SimEnv) {
  if (CallbackHandler)
    TransactionsObserverHandle =
        CallbackHandler->createAndSetObserver<TransactionStack>();
}

Interpreter::Interpreter(LLVMContext &Ctx, const SimulationEnvironment &Env,
                         std::unique_ptr<SimulatorInterface> Sim,
                         std::unique_ptr<RVMCallbackHandler> Handler,
                         const IRegisterState &Regs)
    : Interpreter(Ctx, Env, std::move(Sim), std::move(Handler)) {
  Simulator->setState(Regs);
}

static void readMemOrReport(const SimulatorInterface &Sim,
                            MemoryAddressType Addr,
                            MutableArrayRef<char> Data) {
  auto Err = Sim.readMem(Addr, Data);
  SNIPPY_CHECK_ERROR(Err, "failed to readMem");
}

static bool isEqualMemoryRange(const SimulatorInterface &Sim,
                               const SimulatorInterface &Another,
                               MemoryAddressType Start, uint64_t Size) {
  // The range is read piece by piece, as reading it as a whole would mean two
  // buffers as large as the whole model memory.
  constexpr size_t ChunkSize = 64 * 1024;
  std::vector<char> Chunk(ChunkSize);
  std::vector<char> AnotherChunk(ChunkSize);

  for (uint64_t Offset = 0; Offset < Size; Offset += ChunkSize) {
    auto ChunkLen = std::min<size_t>(ChunkSize, Size - Offset);
    readMemOrReport(Sim, Start + Offset,
                    MutableArrayRef<char>(Chunk).take_front(ChunkLen));
    readMemOrReport(Another, Start + Offset,
                    MutableArrayRef<char>(AnotherChunk).take_front(ChunkLen));
    if (!std::equal(Chunk.begin(), Chunk.begin() + ChunkLen,
                    AnotherChunk.begin()))
      return false;
  }

  return true;
}

bool Interpreter::compareMemory(const Interpreter &Another) const {
  return all_of(Env.SimCfg.MemoryRegions, [&](auto &Region) {
    return isEqualMemoryRange(*Simulator, *Another.Simulator, Region.Start,
                              Region.Size);
  });
}

bool Interpreter::compareRegisterStates(const Interpreter &Another) const {
  assert(Env.TgtGenCtx);
  auto RS1 = Env.SnippyTGT->createRegisterState(*Env.TgtGenCtx, *Env.ST);
  auto RS2 = Env.SnippyTGT->createRegisterState(*Env.TgtGenCtx, *Env.ST);
  Simulator->saveState(*RS1);
  Another.Simulator->saveState(*RS2);
  return *RS1 == *RS2;
}

bool Interpreter::compareStates(const Interpreter &Another,
                                bool CheckMemory) const {
  if (!compareRegisterStates(Another))
    return false;
  if (CheckMemory)
    return compareMemory(Another);
  return true;
}

void Interpreter::resetMem() {
  const auto &SimCfg = Env.SimCfg;
  std::vector<char> Zeros;
  for (auto &&Region : SimCfg.MemoryRegions) {
    Zeros.resize(Region.Size, 0);
    auto Err = Simulator->writeMem(Region.Start, Zeros);
    SNIPPY_CHECK_ERROR(Err, "failed to writeMem");
  }
}

void Interpreter::disableTransactionsTracking() {
  if (TransactionsObserverHandle)
    CallbackHandler->eraseByHandle(*TransactionsObserverHandle);
  TransactionsObserverHandle.reset();
}

void Interpreter::dumpCurrentRegState(StringRef Filename) const {
  assert(Env.TgtGenCtx);
  auto RegisterState =
      Env.SnippyTGT->createRegisterState(*Env.TgtGenCtx, *Env.ST);
  Simulator->saveState(*RegisterState);
  dumpRegs(*RegisterState, Filename);
}

void Interpreter::dumpCurrentRegStateToStream(raw_ostream &OS) const {
  assert(Env.TgtGenCtx);
  auto RegisterState =
      Env.SnippyTGT->createRegisterState(*Env.TgtGenCtx, *Env.ST);
  Simulator->saveState(*RegisterState);
  dumpRegsAsYAML(*RegisterState, OS);
}

void Interpreter::dumpSystemRegistersState(raw_ostream &OS) const {
  Simulator->dumpSystemRegistersState(OS);
}

void Interpreter::reportSimulationFatalError(StringRef PrefixMessage) const {
  std::string ErrorMessage;
  llvm::raw_string_ostream Stream(ErrorMessage);

  Stream << PrefixMessage << ":\n";
  dumpSystemRegistersState(Stream);
  dumpCurrentRegStateToStream(Stream);
  Stream.flush();

  snippy::fatal(ErrorMessage.c_str());
}

bool Interpreter::coveredByMemoryRegion(MemAddr Start, MemAddr Size,
                                        AccMask Mode) const {
  auto IsInsideOf = [&](auto &&Reg) {
    return Reg.Start <= Start && Reg.Start + Reg.Size >= Start + Size;
  };

  return llvm::any_of(Env.SimCfg.MemoryRegions, [&](const auto &Section) {
    // If Mode access rights are not included in Section access rights, then
    // this section is not suitable.
    if (!(Mode <= Section.M))
      return false;
    return IsInsideOf(Section);
  });
}

void Interpreter::resetState(const SnippyProgramContext &ProgCtx,
                             bool FullReset) {
  if (FullReset) {
    resetMem();
    Simulator->resetState(getSubTarget());
  }
  auto &Regs = ProgCtx.getInitialRegisterState(getSubTarget());
  setRegisterState(Regs);
}

void Interpreter::addInstr(const MachineInstr &MI, const LLVMState &State) {
  SmallVector<char> EncodedMI;
  const auto &SnippyTgt = State.getSnippyTarget();

  SnippyTgt.getEncodedMCInstr(&MI, State.getCodeEmitter(),
                              State.getOrCreateAsmPrinter(),
                              State.getSubtargetInfo(), EncodedMI);
  auto CurrentPC = Simulator->readPC();
  if (!coveredByMemoryRegion(CurrentPC, EncodedMI.size(), Permissions::X))
    snippy::fatal(
        "Model execution failed",
        "snippy emitted " + Twine(EncodedMI.size()) +
            " byte instruction at address 0x" +
            Twine(llvm::utohexstr(CurrentPC)) +
            " that is not fully covered by allocated sections. Probably rx "
            "section overflow. Try reducing number of instructions.");
  auto Err = Simulator->writeMem(Simulator->readPC(), EncodedMI);
  SNIPPY_CHECK_ERROR(Err, "failed to writeMem");
}

void Interpreter::dumpRegsAsYAML(const IRegisterState &Regs, raw_ostream &OS) {
  Regs.saveAsYAMLFile(OS);
}

void Interpreter::dumpRegs(const IRegisterState &Regs, StringRef YamlPath) {
  if (YamlPath.empty())
    return;

  std::error_code EC;
  raw_fd_ostream File(YamlPath, EC);
  if (EC)
    snippy::fatal(formatv("Register dump error: {0}", EC.message()));

  dumpRegsAsYAML(Regs, File);
}

void Interpreter::dumpOneRange(NamedMemoryRange Range,
                               raw_fd_ostream &File) const {
  assert(Range.isValid());
  auto [RangeBeg, RangeEnd] = Range.boundaries();
  auto Size = RangeEnd - RangeBeg;
  std::vector<char> Data(Size);
  auto Err = Simulator->readMem(RangeBeg, Data);
  SNIPPY_CHECK_ERROR(Err, "failed to readMem");
  writeSectionToFile(Data, Range, File);
  if (File.has_error())
    snippy::fatal(formatv("Memory dump error: {0}", File.error().message()));
}

std::optional<NamedMemoryRange>
Interpreter::getSectionPosition(StringRef SectionName) const {
  const auto &Sections = Env.Sections;
  auto S = std::find_if(Sections.begin(), Sections.end(),
                        [SectionName](const auto &CurSection) {
                          return CurSection.getName() == SectionName;
                        });
  if (S == Sections.end())
    return std::nullopt;
  return {NamedMemoryRange{S->VMA, S->VMA + S->Size, S->getName().str()}};
}

void Interpreter::dumpRanges(ArrayRef<NamedMemoryRange> Ranges,
                             const std::string &FileName) const {
  std::error_code EC;
  raw_fd_ostream File(FileName, EC);
  if (EC)
    snippy::fatal(formatv("Memory dump error: {0}", EC.message()));

  for (auto Range : Ranges)
    dumpOneRange(Range, File);
}

Error Interpreter::setReg(llvm::Register Reg, const APInt &NewValue) {
  auto Err = Simulator->setReg(Reg, NewValue);
  if (Err)
    return Err;
  if (!TransactionsObserverHandle)
    return Error::success();
  auto RegIdx = Env.SnippyTGT->regToIndex(Reg);
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);
  switch (Env.SnippyTGT->regToStorage(Reg)) {
  case RegStorageType::XReg:
    Transactions.xregUpdateNotification(RegIdx, NewValue.getZExtValue());
    return Error::success();
  case RegStorageType::FReg:
    Transactions.fregUpdateNotification(RegIdx, NewValue.getZExtValue());
    return Error::success();
  case RegStorageType::VReg:
    Transactions.vregUpdateNotification(
        RegIdx, {reinterpret_cast<const char *>(NewValue.getRawData()),
                 NewValue.getBitWidth() / CHAR_BIT});
    return Error::success();
  }
  llvm_unreachable("unknown storage");
}

Error Interpreter::writeSection(const SectionData &Section) {
  for (auto [MemUnitAddr, MemVal] : Section.MemMap) {
    auto Err = writeMem(MemUnitAddr + Section.Desc.VMA,
                        APInt{sizeof(MemoryUnit) * BitsInByte, MemVal});
    if (Err)
      return Err;
  }
  return Error::success();
}

Error Interpreter::initTransactionMechanism() {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);
  assert(Transactions.empty());

  for (auto [Start, Size, Name, _] : Env.SimCfg.MemoryRegions) {
    if (Size == 0)
      continue;
    std::vector<char> Snapshot(Size);
    auto Err = Simulator->readMem(Start, Snapshot);
    if (Err)
      return Err;
    Transactions.addMemSnapshot(Start, std::move(Snapshot));
  }

  Transactions.addPCToSnapshot(Simulator->readPC());

  for (auto i = 0u;
       i < Env.SnippyTGT->getNumRegs(RegStorageType::XReg, *Env.ST); ++i) {
    auto Value = Simulator->readGPR(i);
    if (auto Err = Value.takeError())
      return Err;
    Transactions.addXRegToSnapshot(i, *Value);
  }
  for (auto i = 0u;
       i < Env.SnippyTGT->getNumRegs(RegStorageType::FReg, *Env.ST); ++i) {
    auto Value = Simulator->readFPR(i);
    if (auto Err = Value.takeError())
      return Err;
    Transactions.addFRegToSnapshot(i, *Value);
  }
  for (auto i = 0u;
       i < Env.SnippyTGT->getNumRegs(RegStorageType::VReg, *Env.ST); ++i) {
    auto Value = Simulator->readVPR(i);
    if (auto Err = Value.takeError())
      return Err;
    Transactions.addVRegToSnapshot(i, std::move(*Value));
  }
  auto CSRs = Simulator->getCSRValues();
  for (auto &&[CSR, Val] : CSRs)
    Transactions.addCSRToSnapshot(CSR, Val);
  return Error::success();
}

void Interpreter::openTransaction() {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);

  if (Transactions.empty()) {
    auto Err = initTransactionMechanism();
    SNIPPY_CHECK_ERROR(Err, "failed to init transaction");
  }

  Transactions.push();
}

void Interpreter::commitTransaction() {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);

  assert(!Transactions.empty());

  // When a state is committed, we must propagate the current state change to
  // the open transaction (that is previous in active transactions stack).
  // Example:
  //     x = 1
  //   --- add state       , snapshot: x = 1
  //     x = 2             , snapshot: x = 1, cur state x = 2
  //   --- add state       , snapshot: x = 1, prev state x = 2, cur state is
  //                         empty
  //     x = 3             , snapshot: x = 1, prev state x = 2, cur state x = 3
  //   --- commit state    , snapshot: x = 1, cur state x = 3 (! not 2)
  //   --- discard state   , snapshot: x = 1, cur state is empty, write x = 1 in
  //                         simulator
  //   --- commit state    , empty.
  TransactionStack::AddrToDataType CurMemChange;
  TransactionStack::RegIdToValueType CurXRegsChange;
  TransactionStack::RegIdToValueType CurFRegsChange;
  TransactionStack::RegIdToValueType CurCSRChange;
  TransactionStack::VRegIdToValueType CurVRegsChange;
  auto CurPCChange = Transactions.getPC();
  if (Transactions.size() > 1) {
    CurMemChange = Transactions.getMemChangedByTransaction();
    CurXRegsChange = Transactions.getXRegsChangedByTransaction();
    CurCSRChange = Transactions.getCSRsChangedByTransaction();
    CurFRegsChange = Transactions.getFRegsChangedByTransaction();
    CurVRegsChange = Transactions.getVRegsChangedByTransaction();
  }
  Transactions.pop();

  Transactions.PCUpdateNotification(CurPCChange);
  for (auto [Addr, Data] : CurMemChange)
    Transactions.memUpdateNotification(Addr, &Data, sizeof(Data));
  for (const auto &[RegId, Value] : CurXRegsChange)
    Transactions.xregUpdateNotification(RegId, Value);
  for (const auto &[RegId, Value] : CurCSRChange)
    Transactions.csrUpdateNotification(RegId, Value);
  for (const auto &[RegId, Value] : CurFRegsChange)
    Transactions.fregUpdateNotification(RegId, Value);
  for (const auto &[RegId, Value] : CurVRegsChange) {
    assert(Value.getBitWidth() % CHAR_BIT == 0);
    Transactions.vregUpdateNotification(
        RegId, {reinterpret_cast<const char *>(Value.getRawData()),
                Value.getBitWidth() / CHAR_BIT});
  }
}

void Interpreter::discardTransaction() {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);

  assert(!Transactions.empty());

  auto Err = Simulator->setPC(getPCBeforeTransaction());
  SNIPPY_CHECK_ERROR(Err, "failed to setPC");
  for (auto [Addr, Value] : getMemBeforeTransaction()) {
    Err = Simulator->writeMem(
        Addr, APInt(sizeof(Value) * CHAR_BIT, Value, /* signed */ true));
    SNIPPY_CHECK_ERROR(Err, "failed to writeMem");
  }
  for (auto [RegID, Value] : getXRegsBeforeTransaction()) {
    Err = Simulator->setGPR(RegID, Value);
    SNIPPY_CHECK_ERROR(Err, "failed to setGPR");
  }
  for (auto [RegID, Value] : getCSRsBeforeTransaction()) {
    Err = Simulator->setCSR(RegID, Value);
    SNIPPY_CHECK_ERROR(Err, "failed to setCSR");
  }
  for (auto [RegID, Value] : getFRegsBeforeTransaction()) {
    Err = Simulator->setFPR(RegID, Value);
    SNIPPY_CHECK_ERROR(Err, "failed to setFPR");
  }
  for (auto [RegID, Value] : getVRegsBeforeTransaction()) {
    Err = Simulator->setVPR(RegID, Value);
    SNIPPY_CHECK_ERROR(Err, "failed to setVPR");
  }

  Transactions.clearLastTransaction();
}

TransactionStack::AddrToDataType Interpreter::getMemBeforeTransaction() const {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);

  assert(!Transactions.empty());
  return Transactions.getMemBeforeTransaction();
}

TransactionStack::RegIdToValueType
Interpreter::getXRegsBeforeTransaction() const {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);

  assert(!Transactions.empty());
  return Transactions.getXRegsBeforeTransaction();
}

TransactionStack::RegIdToValueType
Interpreter::getCSRsBeforeTransaction() const {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);

  assert(!Transactions.empty());
  return Transactions.getCSRsBeforeTransaction();
}

TransactionStack::RegIdToValueType
Interpreter::getFRegsBeforeTransaction() const {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);

  assert(!Transactions.empty());
  return Transactions.getFRegsBeforeTransaction();
}

TransactionStack::VRegIdToValueType
Interpreter::getVRegsBeforeTransaction() const {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);

  assert(!Transactions.empty());
  return Transactions.getVRegsBeforeTransaction();
}

ProgramCounterType Interpreter::getPCBeforeTransaction() const {
  auto &Transactions =
      CallbackHandler->getObserverByHandle(*TransactionsObserverHandle);

  assert(!Transactions.empty());
  return Transactions.getPCBeforeTransaction();
}

} // namespace snippy
} // namespace llvm
