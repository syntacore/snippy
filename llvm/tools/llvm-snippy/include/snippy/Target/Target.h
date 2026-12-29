//===-- Target.h ------------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
///
/// Classes that handle the creation of target-specific objects. This is
/// similar to Target/TargetRegistry.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_SNIPPY_TARGET_TARGET_H
#define LLVM_TOOLS_LLVM_SNIPPY_TARGET_TARGET_H

#include "TargetConfigIface.h"

#include "snippy/Config/MemoryScheme.h"
#include "snippy/Config/OpcodeHistogram.h"
#include "snippy/Config/RegisterAccess.h"
#include "snippy/PassManagerWrapper.h"
#include "snippy/Simulator/Simulator.h"
#include "snippy/Support/DiagnosticInfo.h"
#include "snippy/Support/DynLibLoader.h"
#include "snippy/Support/OpcodeGenerator.h"
#include "snippy/Support/Utils.h"

#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineModuleInfo.h"
#include "llvm/CodeGen/MachineRegionInfo.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetPassConfig.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/IR/CallingConv.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/Support/Error.h"
#include "llvm/TargetParser/Triple.h"

#include <functional>
#include <memory>
#include <tuple>
#include <vector>

namespace llvm {

class AsmPrinter;
class MCCodeEmitter;

namespace sys {
class DynamicLibrary;
} // namespace sys

namespace snippy {
class SnippyOperandGenerator;
struct SectionDesc;
struct Branchegram;
class LLVMState;
class RegPoolWrapper;
class SnippyProgramContext;
struct SelfcheckTargetConfigInterface;
class StridedImmediate;
struct SelfcheckConfig;
class CommonPolicyConfig;
class Config;
class ProgramConfig;
class PassConfig;
class Interpreter;
struct AllRegisters;
enum class LoopType;

struct OpcodesAvailability {
  // There is at least one available top level opcode
  bool TopOpcodes = false;
  // There is at least one pattern with at least one available path
  bool Patterns = false;

  explicit operator bool() const { return TopOpcodes || Patterns; }
};

struct ModeChangingContext {
  virtual ~ModeChangingContext() = default;
  virtual void print(raw_ostream &OS) const = 0;
  virtual OpcodesAvailability getOpcodesAvailability() const {
    return {/*TopOpcodes*/ true, /*Patterns*/ true};
  }
};

struct TargetGenContextInterface {
  virtual ~TargetGenContextInterface() = 0;

  template <typename ImplT> ImplT &getImpl() {
    return static_cast<ImplT &>(*this);
  }

  template <typename ImplT> const ImplT &getImpl() const {
    return static_cast<const ImplT &>(*this);
  }
};

inline TargetGenContextInterface::~TargetGenContextInterface() {}

enum class RegStorageType { XReg, FReg, VReg };

struct AddressPart {
  // Operands to update.
  SmallVector<unsigned, 2> operands;
  // Value to write.
  APInt Value;
  // Register class to pick reg from.
  // Is null if random register pick is not allowed.
  const MCRegisterClass *RegClass;
  // Default bound register. Must use it if register pick fails
  // or is not allowed (RegClass is null)
  Register FixedReg;

  // Base constructor for AddressPart.
  AddressPart(Register Reg, APInt Value)
      : Value(Value), RegClass(nullptr), FixedReg(Reg) {}

  // Constructor for AddressPart from MachineOperand. It appends operands with
  // index of given operand.
  AddressPart(const MachineOperand &Operand, APInt Value)
      : AddressPart(Operand.getReg(), Value) {
    operands.emplace_back(Operand.getParent()->getOperandNo(&Operand));
  }

  // Constructor for AddressPart with MCRegisterClass initialization.
  AddressPart(const MachineOperand &Operand, APInt Value,
              const MCRegisterInfo &RI)
      : AddressPart(Operand, Value) {
    RegClass = &RI.getRegClass(
        Operand.getParent()->getDesc().operands()[operands.front()].RegClass);
  }
};

// Represents the minimal access size
using MemoryUnit = uint8_t;
using MemoryMap = std::map<MemAddr, MemoryUnit>;
// this is the future memory state that will be created
//  during snippet runtime with the call to __snippy_random
using MemInitCallGenResult = std::vector<MemoryUnit>;
using RegToValueType = DenseMap<Register, APInt>;
using AddressParts = SmallVector<AddressPart>;
using MemorySeedTy = uint32_t;
namespace planning {
class GenPolicy;
class InstructionGenerationContext;
class PreselectedOpInfo;
struct InstructionRequest;
} // namespace planning
using planning::InstructionGenerationContext;

class FPNaNPropagationHandler {
public:
  virtual ~FPNaNPropagationHandler() = default;
  virtual void process(MachineBasicBlock::iterator Begin,
                       MachineBasicBlock::iterator End,
                       InstructionGenerationContext &IGC) = 0;
};

class SnippyTarget {
public:
  SnippyTarget() = default;

  virtual void generateWriteValueSeq(InstructionGenerationContext &IGC,
                                     APInt Value, MCRegister DestReg,
                                     SmallVectorImpl<MCInst> &Insts) const = 0;

  virtual std::unique_ptr<TargetGenContextInterface>
  createTargetContext(LLVMState &State, const Config &Cfg,
                      const TargetSubtargetInfo *STI,
                      const RegPoolWrapper &RP) const = 0;

  virtual std::unique_ptr<TargetConfigInterface> createTargetConfig() const = 0;

  virtual std::unique_ptr<SimulatorInterface>
  createSimulator(llvm::snippy::DynamicLibrary &ModelLib,
                  const SimulationConfig &Cfg,
                  const TargetGenContextInterface *TgtGenCtx,
                  RVMCallbackHandler *CallbackHandler,
                  const TargetSubtargetInfo &Subtarget) const {
    errs() << "warning: the selected target does not provide a simulator\n";
    return {};
  }

  virtual const MCRegisterClass &
  getRegClass(const InstructionGenerationContext &IGC,
              unsigned OperandRegClassID, unsigned OpIndex,
              const MCInstrDesc &InstrDesc,
              const MCRegisterInfo &RegInfo) const = 0;

  virtual std::vector<MCRegister> getRegsSuitableForSP() const = 0;
  virtual std::vector<MCRegister>
  getRegsSuitableForRA(std::optional<unsigned> CallOpcode) const = 0;
  virtual void
  getImplicitDefRegs(unsigned Opcode,
                     SmallVectorImpl<MCRegister> &OutRegs) const = 0;

  virtual MCRegister getStackPointer() const = 0;
  virtual MCRegister getReturnAddress() const = 0;

  // Returns a list of string register groups whose registers can be preserved
  // as caller-saved.
  virtual std::vector<std::string> getCallerSavedRegGroups() const = 0;

  // Returns a list of string register groups whose registers can be preserved
  // as caller-saved and and are correctly computed using live analysis.
  virtual std::vector<std::string> getCallerSavedLiveRegGroups() const = 0;

  // Returns a list of registers according to the requested register groups.
  virtual std::vector<MCRegister>
  getCallerSavedRegs(const MachineFunction &MF,
                     ArrayRef<std::string> RegGroups) const = 0;

  // NOTE: this list do not include stack pointer.
  virtual std::vector<MCRegister>
  getCalleeSavedRegs(const MCSubtargetInfo &SubTgt) const = 0;

  // Registers that the subtarget does not allow to use
  virtual std::vector<MCRegister>
  getSubtargetReservedRegs(const MCSubtargetInfo &SubTgt) const {
    return {};
  }

  virtual void normalizeRegisterValues(AllRegisters &Registers,
                                       const MCSubtargetInfo &SubTgt,
                                       WarningsT &Warnings) const {}

  // Checks if the given register belongs to a supported register class.
  virtual bool isRegClassSupported(MCRegister Reg) const = 0;

  virtual void generateSpillToStack(
      InstructionGenerationContext &IGC, MCRegister Reg, MCRegister SP,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const = 0;

  virtual void generateReloadFromStack(
      InstructionGenerationContext &IGC, MCRegister Reg, MCRegister SP,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const = 0;

  virtual void generatePopNoReload(InstructionGenerationContext &IGC,
                                   MCRegister Reg) const = 0;

  virtual unsigned getRegBitWidth(MCRegister Reg,
                                  InstructionGenerationContext &IGC) const = 0;

  virtual unsigned getCSRBitWidth(unsigned CSR,
                                  InstructionGenerationContext &IGC) const = 0;

  virtual MCRegister regIndexToMCReg(InstructionGenerationContext &IGC,
                                     unsigned RegIdx,
                                     RegStorageType Storage) const = 0;

  virtual RegStorageType regToStorage(Register Reg) const = 0;

  virtual unsigned regToIndex(Register Reg) const = 0;

  virtual unsigned getNumRegs(RegStorageType Storage,
                              const TargetSubtargetInfo &SubTgt) const = 0;

  // Returns size of stack slot for Reg.
  virtual unsigned
  getSpillSizeInBytes(MCRegister Reg, SnippyProgramContext &ProgCtx,
                      const TargetSubtargetInfo &SubTgt) const = 0;

  // Returns minimum address alignment that can be used to generate register
  // spill.
  virtual unsigned getSpillAlignmentInBytes(MCRegister Reg,
                                            const LLVMState &State) const = 0;

  struct CLMBBAddrSelectParams {
    Align MinAlignment;
  };

  /// Get basic block address selection params for use with code layout.
  virtual CLMBBAddrSelectParams
  getCLMBBAddrSelectParams(const TargetSubtargetInfo &IGC) const = 0;

  // Find register by name, std::nullopt if not found.
  virtual std::optional<unsigned>
  findRegisterByName(const StringRef RegName) const {
    return std::nullopt;
  }

  // default behavior is enabled
  virtual bool checkOpcodeSupported(int Opcode,
                                    const MCSubtargetInfo &SI) const {
    return true;
  }

  // Check whether the instruction is allowed in “operands‑reinitialization”.
  // Using these instructions in this configuration is a fatal error.
  virtual Error
  checkOperandsReinitializationForbidden(unsigned Opcode) const = 0;

  // Check whether reinitializing instruction operands is supported.
  // Specifying these instructions in 'operands-reinitialization' is only a
  // warning.
  virtual Error checkOperandsReinitializationSupported(
      unsigned Opcode, const MCInstrInfo &InstrInfo) const = 0;

  // pseudo instructions are disallowed by default
  virtual bool isPseudoAllowed(unsigned Opcode) const { return false; }

  // Returns the SnippyTarget for the given triple or nullptr if the target
  // does not exist.
  static const SnippyTarget *lookup(Triple TT);

  // Returns the default (unspecialized) SnippyTarget.
  static const SnippyTarget &getDefault();

  // Registers a target. Not thread safe.
  static void registerTarget(SnippyTarget *T);

  virtual void checkInstrTargetDependency(const OpcodeHistogram &H,
                                          const OpcodeCache &OpCC,
                                          const ProgramConfig &ProgramCfg,
                                          const PassConfig &PassCfg) const = 0;
  virtual void checkTrackingRestrictions(const OpcodeHistogram &H) const = 0;

  virtual bool isModeSwitchInstr(unsigned Opcode) const = 0;

  virtual bool
  needToGenerateModeSwitches(const SnippyProgramContext &ProgCtx) const = 0;

  virtual bool
  modeSwitchIsSupport(const SnippyProgramContext &ProgCtx) const = 0;

  virtual double
  getModeSwitchProbability(const SnippyProgramContext &ProgCtx) const = 0;

  virtual std::pair<std::shared_ptr<const ModeChangingContext>,
                    OpcodeFilterType>
  selectModeChangeAndGetFilter(const SnippyProgramContext &ProgCtx,
                               const MachineBasicBlock &MBB,
                               MDNode *MetadataMark) const = 0;

  virtual std::pair<std::shared_ptr<const ModeChangingContext>,
                    OpcodeFilterType>
  selectModeChangeWithAvailableOpcodesAndGetFilter(
      const SnippyProgramContext &ProgCtx, const MachineBasicBlock &MBB,
      MDNode *MetadataMark) const = 0;

  virtual void generateModeChange(const ModeChangingContext &MCC,
                                  InstructionGenerationContext &IGC,
                                  MDNode *MetadataMark) const = 0;

  // Get all registers that need to be self-checked.
  // Returned registers are always physical.
  virtual std::vector<Register>
  getRegsForSelfcheck(const MachineInstr &MI,
                      InstructionGenerationContext &IGC) const = 0;

  virtual std::unique_ptr<SelfcheckTargetConfigInterface>
  createSelfcheckTargetConfig() const = 0;

  virtual std::string
  validateSelfcheckConfig(const SelfcheckConfig &SelfcheckCfg,
                          const OpcodeHistogram &Histogram) const = 0;

  virtual std::unique_ptr<IRegisterState>
  createRegisterState(const TargetGenContextInterface &TgtGenCtx,
                      const TargetSubtargetInfo &ST) const = 0;

  virtual std::string getDefaultLastInstr() const = 0;

  virtual void generateRegsInit(InstructionGenerationContext &IGC,
                                const IRegisterState &R) const = 0;

  // Returns the number of available floating point registers in the program.
  virtual unsigned getFPRegsCount(const TargetSubtargetInfo &ST) const = 0;

  virtual void generateCustomInst(
      const MCInstrDesc &InstrDesc,
      planning::InstructionGenerationContext &InstrGenCtx,
      ArrayRef<planning::PreselectedOpInfo> Preselected) const = 0;

  virtual bool requiresCustomGeneration(const MCInstrDesc &InstrDesc) const = 0;

  // If non-null is returned, the generator is used by pregenerateOperands
  // instead of the default pregenerateOperandsImpl.
  // Return nullptr to use the previous generation path.
  virtual std::unique_ptr<SnippyOperandGenerator>
  createOperandGenerator(planning::InstructionGenerationContext &IGC,
                         const MCInstrDesc &InstrDesc) const = 0;

  // Pack of functions that should be used to lower snippy-internal opcodes to
  // real opcodes.
  // After lowering, no additional work with generated instructions is expected.
  virtual bool needsLowering(const MCInstrDesc &InstrDesc) const = 0;
  virtual void lowerInstruction(InstructionGenerationContext &IGC,
                                MachineInstr &MI) const = 0;

  virtual bool
  canBeGeneratedAsCommonInstr(const MCInstrDesc &InstrDesc) const = 0;

  virtual MCRegister
  getTmpRegisterForCheckSumSelfcheck(InstructionGenerationContext &IGC,
                                     const RegPoolWrapper &RP) const = 0;

  virtual bool canHoldCheckSum(MCRegister Reg) const = 0;

  virtual void generateRegMove(MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator Ins,
                               LLVMContext &Context,
                               const MCInstrInfo &InstrInfo, MCRegister SrcReg,
                               MCRegister DstReg) const = 0;

  // Generate sequence of XORs to compute checksum of SrcRegs.
  // Note that AccReg must not be one (or a sub-register) of SrcRegs.
  // When OverwriteAcc=false, Acc becomes the first value (seed) for
  // the checksum.
  virtual void
  generateCheckSumForSelfcheck(InstructionGenerationContext &IGC,
                               MCRegister AccReg, bool OverwriteAcc,
                               ArrayRef<MCRegister> SrcRegs) const = 0;

  // Compare AccReg with RefReg and trap if they differ.
  virtual void
  generateCheckForCheckSumSelfcheck(InstructionGenerationContext &IGC,
                                    MCRegister AccReg,
                                    MCRegister RefReg) const = 0;

  // If BytesToWrite is zero, the whole register will be stored.
  virtual void storeRegToAddr(InstructionGenerationContext &IGC, uint64_t Addr,
                              MCRegister Reg,
                              unsigned BytesToWrite = 0) const = 0;

  virtual void storeValueToAddr(InstructionGenerationContext &IGC,
                                uint64_t Addr, APInt Value) const = 0;

  virtual bool isFloatingPoint(MCRegister Reg) const = 0;

  virtual bool isFloatingPoint(const MCInstrDesc &InstrDesc) const = 0;

  // Special handling for memory-related immediates (offsets, etc.)
  virtual MachineOperand generateMemoryRelatedImmediate(
      const MCInstrDesc &InstrDesc, unsigned OperandIdx,
      const StridedImmediate &StridedImm, const SnippyProgramContext &ProgCtx,
      const CommonPolicyConfig &Cfg,
      ArrayRef<planning::PreselectedOpInfo> PregeneratedOperands,
      MemAddr Addr) const = 0;

  virtual MachineOperand
  generateTargetOperand(const MCInstrDesc &InstrDesc, unsigned OperandIdx,
                        const StridedImmediate &StridedImm,
                        const SnippyProgramContext &ProgCtx,
                        const CommonPolicyConfig &Cfg) const = 0;

  virtual bool canProduceNaN(const MCInstrDesc &InstrDesc) const = 0;

  // Use the common scalar algorithm unless the target provides a handler.
  virtual std::unique_ptr<FPNaNPropagationHandler>
  createFPNaNPropagationHandler() const {
    return nullptr;
  }

  // Checks if there is an MCRegister associated with the provided `Reg` that
  // can be marked as NaN. Returns an optional pair containing the associated
  // MCRegister and its class if the associated register is NaN-markable.
  // Returns nullopt if no such register exists.
  virtual std::optional<std::pair<MCRegister, const MCRegisterClass *>>
  tryGetNaNRegisterAndClass(InstructionGenerationContext &InstrGenCtx,
                            MCRegister Reg) const = 0;

  // Get target-specific access mask requirements for operand in instruction.
  // Returns AccessMaskBit::None if no such.
  virtual AccessMaskBit
  getCustomAccessMaskForOperand(const MCInstrDesc &InstrDesc,
                                unsigned Operand) const {
    return AccessMaskBit::None;
  }

  virtual size_t getNumImmOperands(const MCInstrDesc &InstrDesc) const = 0;

  virtual unsigned getTransformSequenceLength(InstructionGenerationContext &IGC,
                                              APInt OldValue, APInt NewValue,
                                              MCRegister Register) const = 0;

  virtual void transformValueInReg(InstructionGenerationContext &IGC,
                                   APInt OldValue, APInt NewValue,
                                   MCRegister Register) const = 0;

  // Places value [ BaseAddr + Stride * IndexReg ] in Register
  virtual void loadEffectiveAddressInReg(InstructionGenerationContext &IGC,
                                         MCRegister Register, uint64_t BaseAddr,
                                         uint64_t Stride,
                                         MCRegister IndexReg) const = 0;

  virtual unsigned getMaxInstrSize() const = 0;

  virtual std::set<unsigned>
  getPossibleInstrsSize(const TargetSubtargetInfo &STI) const = 0;

  virtual bool isMultipleReg(Register Reg, const MCRegisterInfo &RI) const = 0;

  virtual bool isPhysRegClass(unsigned RegClassID,
                              const MCRegisterInfo &RI) const = 0;

  virtual Register getFirstPhysReg(Register Reg,
                                   const MCRegisterInfo &RI) const = 0;

  virtual void
  getSubregsInclusive(Register Reg, const MCRegisterInfo &RI,
                      SmallVectorImpl<Register> &OutPhysRegs) const = 0;

  virtual void
  getPhysRegsFromUnit(Register RegUnit, const MCRegisterInfo &RI,
                      SmallVectorImpl<Register> &OutPhysRegs) const = 0;

  // This function is different from getPhysRegsFromUnit in that
  // it returns physical registers without overlaps.
  // 1. If RegUnit is already a physical register, we will return it.
  // 2. If RegUnit is part of a physical register, we will return that part.
  // 3. Otherwise, we will return the physical register referenced by this
  // alias.
  virtual void
  getPhysRegsWithoutOverlaps(Register RegUnit, const MCRegisterInfo &RI,
                             SmallVectorImpl<Register> &OutPhysRegs) const = 0;

  virtual unsigned getMaxBranchDstMod(unsigned Opcode) const = 0;

  virtual bool mayBeScheduled(const MachineInstr &MI) const = 0;

  // May return nullptr if branch does not point to basic block.
  virtual MachineBasicBlock *
  getBranchDestination(const MachineInstr &Branch) const = 0;

  virtual MachineBasicBlock *
  generateBranch(InstructionGenerationContext &IGC,
                 const MCInstrDesc &InstrDesc,
                 MachineBasicBlock *Dst = nullptr) const = 0;

  // Insert indirect jump to TBB by opcode.
  virtual MachineInstr &insertIndirectJump(InstructionGenerationContext &IGC,
                                           MachineBasicBlock &TBB,
                                           unsigned Opcode) const = 0;

  virtual void insertFallbackBranch(MachineBasicBlock &From,
                                    MachineBasicBlock &To,
                                    const LLVMState &State) const = 0;

  virtual bool replaceBranchDest(MachineInstr &Branch,
                                 MachineBasicBlock &NewDestMBB) const = 0;
  virtual bool replaceBranchDest(MachineInstr &Branch,
                                 MachineBasicBlock::iterator To) const = 0;

  virtual bool replaceBranchDest(MachineBasicBlock &BranchMBB,
                                 MachineBasicBlock &OldDestMBB,
                                 MachineBasicBlock &NewDestMBB) const = 0;

  virtual void
  generateCallToMemInitRoutine(InstructionGenerationContext &IGC,
                               size_t SectionStart, size_t SectionSize,
                               MemorySeedTy Seed,
                               const Function &ExternalGFunc) const = 0;

  virtual MemInitCallGenResult getSectionStateAfterMemInitRoutine(
      SnippyProgramContext &ProgCtx, const TargetSubtargetInfo &STI,
      size_t SectionSize, MemorySeedTy Seed) const = 0;

  virtual void
  generateRandomGenFunction(InstructionGenerationContext &IGC) const = 0;

  virtual unsigned getRandomGenFunctionMaxSize() const = 0;

  virtual std::vector<unsigned>
  getRegListForMemCpyForSMC(InstructionGenerationContext &IGC) const = 0;

  virtual void generateMemCpyForSMC(MachineFunction &MF,
                                    SnippyProgramContext &ProgCtx) const = 0;

  // FIXME: use more appropriate data structure for addresses
  virtual void generateMemorytInitializationAtAddresses(
      InstructionGenerationContext &IGC,
      const std::map<MemAddr, uint8_t> &Addresses) const = 0;

  virtual MachineInstr *generateFinalInst(InstructionGenerationContext &IGC,
                                          unsigned LastInstrOpc) const = 0;

  virtual MachineInstr *
  generateMemoryBarrier(InstructionGenerationContext &IGC) const = 0;

  /// \param NodeId CallGraphState::Node::getId() if the callee is part of
  /// snippy's call graph or 0 otherwise.
  virtual MachineInstr *
  generateCall(InstructionGenerationContext &IGC, const Function &Target,
               MDNode *MetadataMark, std::optional<unsigned> Opcode,
               MCRegister RA, unsigned CalleeNodeId = 0) const = 0;

  virtual MachineInstr *generateTailCall(InstructionGenerationContext &IGC,
                                         const Function &Target) const = 0;

  virtual MachineInstr *generateReturn(InstructionGenerationContext &IGC,
                                       MCRegister RA) const = 0;

  virtual MachineInstr *
  generateNop(InstructionGenerationContext &IGC) const = 0;

  virtual void addTargetSpecificPasses(PassManagerWrapper &PM) const = 0;
  virtual void addTargetLegalizationPasses(PassManagerWrapper &PM) const = 0;

  virtual void initializeTargetPasses() const = 0;

  virtual bool is64Bit(const TargetMachine &TM) const = 0;

  virtual bool isDivOpcode(unsigned Opcode) const { return false; }

  virtual bool isSelfcheckAllowed(const SnippyProgramContext &ProgCtx,
                                  const SelfcheckConfig &SelfcheckCfg,
                                  const MachineInstr &MI) const = 0;

  virtual bool isAtomicMemInstr(const MCInstrDesc &InstrDesc) const = 0;

  virtual bool isVectorInstr(const MCInstrDesc &InstrDesc) const = 0;

  virtual Error
  hasMandatoryTargetFeaturesForSMC(const MCSubtargetInfo &SI) const = 0;

  virtual bool isUnsupportedForSMC(const MCInstrDesc &InstrDesc) const = 0;

  virtual unsigned countAddrsToGenerate(unsigned Opcode) const = 0;

  virtual std::pair<AddressParts, MemAddresses>
  breakDownAddr(InstructionGenerationContext &IGC, AddressInfo AddrInfo,
                const MCInstrDesc &InstrDesc,
                SmallVectorImpl<planning::PreselectedOpInfo> &Preselected,
                unsigned AddrIdx,
                std::optional<MemAddr> MainPart = std::nullopt) const = 0;

  virtual unsigned
  getWriteValueSequenceLength(InstructionGenerationContext &IGC, APInt Value,
                              MCRegister Register) const = 0;

  virtual void writeValueToReg(InstructionGenerationContext &IGC, APInt Value,
                               unsigned DstReg) const = 0;

  virtual void writeValueToCSR(InstructionGenerationContext &IGC, APInt Value,
                               unsigned DstReg) const = 0;

  virtual void copyRegToReg(InstructionGenerationContext &IGC, MCRegister Rs,
                            MCRegister Rd) const = 0;

  virtual void swapRegs(InstructionGenerationContext &IGC, MCRegister First,
                        MCRegister Second) const = 0;

  virtual MachineInstr *loadSymbolAddress(InstructionGenerationContext &IGC,
                                          unsigned DestReg,
                                          const GlobalValue *Target) const = 0;

  virtual void loadRegFromAddr(
      InstructionGenerationContext &IGC, uint64_t Addr, MCRegister Reg,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const = 0;

  virtual void loadRegFromAddrInReg(
      InstructionGenerationContext &IGC, MCRegister AddrReg, MCRegister Reg,
      SnippyMetadata MetadataMark = SnippyMetadata::Support) const = 0;

  // Preselect (access size) operand that directly affects address selection
  virtual void preselectAccessSizeOperand(
      InstructionGenerationContext &IGC, const MCInstrDesc &InstrDesc,
      SmallVectorImpl<planning::PreselectedOpInfo> &Preselected) const = 0;

  // Choose the parameters used to sample the memory scheme for a particular
  // opcode in the context of \ref MBB and \ref ProgCtx.
  virtual AddressGenInfo selectAddrGenInfoForInstr(
      const SnippyProgramContext &ProgCtx, unsigned Opcode,
      const MachineBasicBlock &MBB,
      ArrayRef<planning::PreselectedOpInfo> Preselected = {}) const = 0;

  virtual void
  getSelectionOperandsOrder(InstructionGenerationContext &IGC,
                            const MCInstrDesc &InstrDesc,
                            SmallVectorImpl<unsigned> &Indices) const = 0;

  virtual void
  excludeFromMemRegsForInstr(const MCInstrDesc &Instr, const MCRegisterInfo &RI,
                             SmallVectorImpl<Register> &Regs,
                             std::optional<MemAddr> Addr = std::nullopt,
                             const CommonPolicyConfig *Cfg = nullptr) const = 0;

  // FIXME: basically, we should need only MCRegisterClass, but now
  // MCRegisterClass for RISCV does not fully express available regs.
  virtual void excludeRegsForOperand(
      InstructionGenerationContext &IGC, const MCRegisterClass &RC,
      const MCInstrDesc &InstrDesc, unsigned OpIndex,
      ArrayRef<planning::PreselectedOpInfo> PregeneratedOperands,
      SmallVectorImpl<Register> &Result) const = 0;

  virtual void includeRegs(unsigned Opcode, const MCRegisterClass &RC,
                           SmallVectorImpl<Register> &Result) const = 0;

  virtual SmallVector<unsigned>
  getImmutableRegs(const MCRegisterClass &MCRegClass) const = 0;

  // Loop overhead in instructions
  // NOTE: may be in future in should return overhead size in bytes
  virtual unsigned getLoopOverhead() const = 0;

  virtual const MCRegisterClass &
  getMCRegClassForBranch(SnippyProgramContext &ProgCtx,
                         const MachineInstr &Instr) const = 0;

  virtual MachineInstr &
  updateLoopBranch(MachineInstr &Branch, const MCInstrDesc &InstrDesc,
                   ArrayRef<Register> ReservedRegs) const = 0;

  virtual unsigned
  getNumRegsForLoopBranch(const MCInstrDesc &BranchDesc) const = 0;

  virtual unsigned getInstrSize(const MachineInstr &Inst,
                                LLVMState &State) const = 0;

  struct LoopCounterInitResult final {
    std::optional<SnippyDiagnosticInfo> InitValueDiag;
    std::optional<SnippyDiagnosticInfo> StrideValueDiag;
    APInt MinCounterVal;
    APInt StrideVal;
  };

  virtual LoopCounterInitResult
  insertLoopInit(InstructionGenerationContext &IGC, MachineInstr &Branch,
                 const Branchegram &Branches, ArrayRef<Register> ReservedRegs,
                 unsigned NIter) const = 0;

  virtual LoopType getLoopType(MachineInstr &Branch) const = 0;

  struct LoopCounterInsertionResult final {
    std::optional<SnippyDiagnosticInfo> Diag;
    unsigned NIter;
    APInt MinCounterVal;
  };

  virtual LoopCounterInsertionResult
  insertLoopCounter(InstructionGenerationContext &IGC, MachineInstr &MI,
                    ArrayRef<Register> ReservedRegs, unsigned NIter,
                    RegToValueType &ExitingValues,
                    const LoopCounterInitResult &CounterInitInfo) const = 0;

  virtual ~SnippyTarget();

  virtual void getEncodedMCInstr(const MachineInstr *MI,
                                 const MCCodeEmitter &MCCE, AsmPrinter &AP,
                                 const MCSubtargetInfo &STI,
                                 SmallVector<char> &OutBuf) const = 0;

  virtual const TargetRegisterClass &getAddrRegClass() const = 0;

  virtual unsigned getAddrRegLen(const TargetMachine &TM) const = 0;

  virtual bool canUseInBurstMode(const MCInstrDesc &InstrDesc) const = 0;
  virtual bool shouldPreselectOperandInBurstMode(const MCInstrDesc &InstrDesc,
                                                 unsigned OpIdx) const = 0;

  virtual bool canInitializeOperand(const MCInstrDesc &InstrDesc,
                                    unsigned OpIndex,
                                    const LLVMState &State) const = 0;

  virtual StridedImmediate
  getImmOffsetRangeForMemAccessInst(const MCInstrDesc &InstrDesc) const = 0;

  virtual unsigned
  getImmOffsetAlignmentForMemAccessInst(const MCInstrDesc &InstrDesc) const = 0;

  // Translates opcodes from user-provided in histogram to ones used by snippy
  // internally. Returns an alias opcode if the given opcode should be treated
  // as another. Otherwise, returns the original opcode
  virtual unsigned getInternalOpcode(unsigned Opc) const = 0;

  // Translates internal opcodes used by snippy back to the user-provided
  // opcodes from histogram. If the internal opcode corresponds to an alias,
  // returns the original user opcode. Otherwise, returns the same opcode.
  virtual unsigned getOriginalOpcode(unsigned InternalOpc) const = 0;

  virtual bool isCall(unsigned Opcode) const = 0;
  virtual bool isSPRelative(unsigned Opcode) const = 0;

  virtual void
  allocateMemoryInitializationRegs(InstructionGenerationContext &IGC,
                                   bool FollowCallingConvention) const = 0;

  virtual std::vector<OpcodeHistogramEntry>
  getPolicyOverrides(const SnippyProgramContext &ProgCtx,
                     const MachineBasicBlock &MBB) const = 0;

  // Registers that should be valid while calling an external function
  virtual std::vector<MCRegister> getGlobalStateRegs() const = 0;

  virtual void
  appendTraceSNTFConverter(Observer *Obs, const LLVMState &State,

                           Interpreter &I, const PassConfig &PassCfg,
                           const SnippyProgramContext &ProgCtx) const = 0;

  virtual std::unique_ptr<AsmPrinter>
  createAsmPrinter(TargetMachine &TM,
                   std::unique_ptr<MCStreamer> Streamer) const = 0;
  virtual MachineBasicBlock::iterator
  insertJumpThroughRelocation(InstructionGenerationContext &IGC,
                              uint64_t Addr) const = 0;

  virtual MachineBasicBlock::iterator
  generateJump(MachineBasicBlock &MBB, MachineBasicBlock::iterator Ins,
               MachineBasicBlock &TBB, LLVMState &State) const = 0;
  virtual bool fitsCondBranch(uint64_t Distance) const = 0;

  virtual bool fitsUncondBranch(uint64_t Distance) const = 0;

  // Add any additional target-dependent flags to provide additional information
  // to asm printer.
  virtual void addAsmPrinterFlags(MachineInstr &MI) const = 0;

private:
  virtual bool matchesArch(Triple::ArchType Arch) const = 0;
};

// Check that SnippyTarget contains only vtable pointer
static_assert(sizeof(SnippyTarget) == sizeof(void *),
              "SnippyTarget must be stateless");

inline const llvm::MachineOperand &getDividerOp(const MachineInstr &MI) {
  return MI.getOperand(2);
}

} // namespace snippy
} // namespace llvm
#endif // LLVM_TOOLS_LLVM_SNIPPY_TARGET_TARGET_H
