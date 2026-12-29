//===-- Policy.h ------------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
/// \file Header containing Generation Policy "concept"
///
/// The primary class defined in this header is GenPolicy, which serves as a
/// holder for any class or struct that meets certain requirements. We will
/// refer to these qualifying classes as "Policies." To be considered a Policy,
/// a class must implement specific free functions. For an abstract class
/// named "MyPolicy," the signatures of these functions are as follows:
///
/// 1.
/// std::optional<InstructionRequest> next(MyPolicy &);
///
/// The "next" function serves as a mechanism by which code generation functions
/// request the next InstructionRequest to fulfill. It can return std::nullopt
/// if the MyPolicy class can only generate a limited number of requests. A
/// return of std::nullopt would indicate the end of the instruction group.
///
/// 2.
/// void initialize(MyPolicy &, InstructionGenerationContext &,
///                const RequestLimit &);
///
/// The "initialize" function acts as a hook into the generation process, called
/// before generating any instructions in the group. This function allows
/// MyPolicy to perform any necessary preparations before generating the group.
/// These preparations might include initializing registers or memory, setting
/// certain control and status registers (CSRs), etc. The function takes the
/// current generation context as an argument so that MyPolicy can prepare for
/// generation using that information (e.g., which instructions were already
/// generated in the basic block or which CSRs have specific values). MyPolicy
/// might only be able to generate a finite number of InstructionRequests. For
/// this reason, the "initialize" function takes a RequestLimit argument to
/// determine how many instructions (requested size or anything else) are
/// planned to be generated using that policy and prepare the required number of
/// InstructionRequests.
///
/// 3.
/// void finalize(MyPolicy &Policy, InstructionGenerationContext &);
///
/// The "finalize" function acts as the counterpart to "initialize" and is
/// called after generating all the instructions in the group. MyPolicy can
/// perform any required finalization actions in this function.
///
/// 4.
/// bool isInseparableBundle(MyPolicy &);
///
/// The "isInseparableBundle" function indicates whether generated
/// instructions must be executed one by one (on the simulator) instead of
/// executing the entire group when generation is complete. This functionality
/// is useful for Selfcheck and other tracking modes.
///
/// 5.
/// void print(MyPolicy &, raw_ostream &);
///
/// The "print" function is used solely for debugging purposes. It prints any
/// necessary information about MyPolicy.
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_SNIPPY_GENERATOR_POLICY_H
#define LLVM_TOOLS_LLVM_SNIPPY_GENERATOR_POLICY_H

#include "snippy/Config/Config.h"
#include "snippy/Config/OpcodeHistogram.h"
#include "snippy/Config/RegisterHistogram.h"
#include "snippy/Generator/FPRNaNIdentifier.h"
#include "snippy/Generator/GenerationLimit.h"
#include "snippy/Generator/PreselectedOpInfo.h"
#include "snippy/Generator/SelfcheckInfo.h"
#include "snippy/Generator/SnippyModule.h"
#include "snippy/GeneratorUtils/LLVMState.h"
#include "snippy/Support/OpcodeGenerator.h"
#include "snippy/Support/Utils.h"
#include "llvm/Support/ExtensibleRTTI.h"

#include <functional>
#include <memory>

// FIXME: This looks very illegal and potentially breaks ODR.
// Better to just define a custom hash functor.
template <> struct std::hash<llvm::MCRegister> {
  std::size_t operator()(const llvm::MCRegister &Reg) const {
    return std::hash<unsigned>{}(Reg);
  }
};

namespace llvm {
class MachineLoopInfo;
struct fltSemantics;

namespace snippy {

class GeneratorContext;
class RegPoolWrapper;
class CallGraphState;
class MemAccessInfo;
class SnippyLoopInfo;
struct SimulatorContext;
struct SnippyFunctionMetadata;
class IAPIntSampler;
class FloatSemanticsSamplerHolder;
class FPNaNPropagationHandler;
class TopLevelMemoryAccessSampler;
namespace planning {

class RegPoolStack {
private:
  struct PopDeleter {
    RegPoolStack *Parent;
    RegPoolWrapper *Prev;
    void operator()(RegPoolWrapper *Current) const {
      delete Current;
      Parent->Current = Prev;
    }
  };

public:
  RegPoolStack(SnippyProgramContext &ProgCtx) : ProgCtx(ProgCtx) {}
  RegPoolStack(SnippyProgramContext &ProgCtx, RegPoolWrapper &RPW)
      : ProgCtx(ProgCtx), Current(&RPW) {}

  auto append() {
    auto Ret = std::unique_ptr<RegPoolWrapper, PopDeleter>(
        new RegPoolWrapper(ProgCtx.getRegisterPool()),
        PopDeleter{this, Current});
    Current = Ret.get();
    return Ret;
  }

  auto &getCurrent() {
    assert(Current);
    return *Current;
  }

private:
  SnippyProgramContext &ProgCtx;
  RegPoolWrapper *Current = nullptr;
};

class InstructionGenerationContext final {
private:
  std::unique_ptr<SimulatorContext> NullSimCtx;
  std::variant<std::monostate, const CommonPolicyConfig *,
               const DefaultPolicyConfig *, const BurstPolicyConfig *>
      Cfg;

public:
  template <typename T> void switchConfig(const T &NewCfg) { Cfg = &NewCfg; }

  void switchConfig() { Cfg = std::monostate{}; }

  template <typename T> bool hasCfg() const {
    return std::holds_alternative<const T *>(Cfg);
  }
  template <typename T> const auto &getCfg() const {
    return *std::get<const T *>(Cfg);
  }
  const auto &getCommonCfg() const {
    return *std::visit(
        [](auto &PolicyCfg) -> const CommonPolicyConfig * {
          if constexpr (std::is_same_v<std::decay_t<decltype(PolicyCfg)>,
                                       std::monostate>) {
            snippy::fatal("No configuration have been passed to IGC");
            return nullptr;
          } else if constexpr (std::is_same_v<std::decay_t<decltype(PolicyCfg)>,
                                              const CommonPolicyConfig *>) {
            assert(PolicyCfg);
            return PolicyCfg;
          } else {
            assert(PolicyCfg);
            assert(PolicyCfg->Common);
            return PolicyCfg->Common;
          }
        },
        Cfg);
  }

  MachineBasicBlock &MBB;
  MachineBasicBlock::iterator Ins;
  SnippyProgramContext &ProgCtx;

  const SimulatorContext &SimCtx;
  NaNIdentifier NaNIdent;
  // A null handler selects the existing common algorithm.
  std::unique_ptr<FPNaNPropagationHandler> FPNaNHandler;
  GenerationStatistics Stats;
  TopLevelMemoryAccessSampler *MAS = nullptr;
  SnippyFunctionMetadata *SFM = nullptr;
  MachineLoopInfo *MLI = nullptr;
  const CallGraphState *CGS = nullptr;
  MemAccessInfo *MAI = nullptr;
  const SnippyLoopInfo *SLI = nullptr;
  unsigned SizeErrorCount = 0;
  unsigned BacktrackCount = 0;

  InstructionGenerationContext(MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator Ins,
                               SnippyProgramContext &ProgCtx,
                               const SimulatorContext &SimCtx);

  InstructionGenerationContext(MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator Ins,
                               SnippyProgramContext &ProgCtx);

  InstructionGenerationContext(MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator Ins,
                               GeneratorContext &GC,
                               const SimulatorContext &SimCtx);
  InstructionGenerationContext(MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator Ins,
                               GeneratorContext &GC);
  InstructionGenerationContext(MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator Ins,
                               GeneratorContext &GC, RegPoolWrapper &RPW);

  ~InstructionGenerationContext();

  InstructionGenerationContext &append(TopLevelMemoryAccessSampler *NewMAS) {
    MAS = NewMAS;
    return *this;
  }

  InstructionGenerationContext &append(SnippyFunctionMetadata *NewSFM) {
    SFM = NewSFM;
    return *this;
  }

  InstructionGenerationContext &append(MachineLoopInfo *NewMLI) {
    MLI = NewMLI;
    return *this;
  }

  InstructionGenerationContext &append(const CallGraphState *NewCGS) {
    CGS = NewCGS;
    return *this;
  }

  InstructionGenerationContext &append(MemAccessInfo *NewMAI) {
    MAI = NewMAI;
    return *this;
  }

  InstructionGenerationContext &append(const SnippyLoopInfo *NewSLI) {
    SLI = NewSLI;
    return *this;
  }

  SnippyModule &getSnippyModule() {
    auto &M = *MBB.getParent()->getFunction().getParent();
    return SnippyModule::fromModule(M);
  }
  auto pushRegPool() { return RPS.append(); }

  auto &getRegPool() { return RPS.getCurrent(); }

  const TargetSubtargetInfo &getSubtargetImpl() const {
    return MBB.getParent()->getSubtarget();
  }

  template <typename SubtargetType> const SubtargetType &getSubtarget() const {
    return static_cast<const SubtargetType &>(getSubtargetImpl());
  }

  IAPIntSampler &
  getOrCreateFloatOverwriteValueSampler(const fltSemantics &Semantics);

  auto &getMemoryAccessSampler() {
    assert(MAS && "memory access sampler is not provided");
    return *MAS;
  }

private:
  LLVMState &getLLVMStateImpl() const;
  RegPoolStack RPS;
  std::unique_ptr<FloatSemanticsSamplerHolder> FloatOverwriteSamplers;
};

struct InstructionRequest final {
  unsigned Opcode;
  // Typically instructions have very limited number of operands
  SmallVector<PreselectedOpInfo, 8> Preselected;
  MDNode *MetadataMark = nullptr;

  InstructionRequest() = default;

  InstructionRequest(unsigned Opcode, ArrayRef<PreselectedOpInfo> Preselected,
                     MDNode *MetadataMark = nullptr)
      : Opcode(Opcode), Preselected(Preselected), MetadataMark(MetadataMark) {}

  InstructionRequest(InstructionRequest &&) noexcept = default;
  InstructionRequest &operator=(InstructionRequest &&) noexcept = default;
  InstructionRequest(const InstructionRequest &) = default;
  InstructionRequest &operator=(const InstructionRequest &) = default;
};

static_assert(std::is_nothrow_move_constructible_v<InstructionRequest>);
static_assert(std::is_nothrow_move_assignable_v<InstructionRequest>);

namespace detail {
struct EmptyFinalizeMixin {
  void finalize(InstructionGenerationContext &) {}
};
} // namespace detail

// Filters out mode switch instructions, as they are handled separately
inline OpcodeFilterType getDefaultFilter(const SnippyTarget &Tgt) {
  return [&](unsigned Opc) { return !Tgt.isModeSwitchInstr(Opc); };
}

// This policy is used to insert mode changing instructions and provide context
// for other policies that follow it.
class ModeChangingInstPolicy final : public detail::EmptyFinalizeMixin {
  // We store here opcode filter to use it in other policies
  // (instruction groups) that follow this policy.
  //
  // -- ModeChangingInstPolicy --
  // |
  // | Other Policies (some opcodes are filtered out)
  // |
  // -- another ModeChangingInstPolicy --
  // | ...
  //
  std::shared_ptr<const ModeChangingContext> MCC;
  OpcodeFilterType OpcodeFilter;
  MDNode *MetadataMark = nullptr;

  ModeChangingInstPolicy(std::pair<std::shared_ptr<const ModeChangingContext>,
                                   OpcodeFilterType> &&Ctx,
                         MDNode *MetadataMark)
      : MCC(std::move(Ctx.first)), OpcodeFilter(std::move(Ctx.second)),
        MetadataMark(MetadataMark) {}

public:
  static ModeChangingInstPolicy create(const SnippyProgramContext &ProgCtx,
                                       const MachineBasicBlock &MBB,
                                       MDNode *MetadataMark) {
    const auto &Tgt = ProgCtx.getLLVMState().getSnippyTarget();
    return ModeChangingInstPolicy(
        Tgt.selectModeChangeAndGetFilter(ProgCtx, MBB, MetadataMark),
        MetadataMark);
  }

  static ModeChangingInstPolicy
  createWithAvailableOpcodes(const SnippyProgramContext &ProgCtx,
                             const MachineBasicBlock &MBB,
                             MDNode *MetadataMark) {
    const auto &Tgt = ProgCtx.getLLVMState().getSnippyTarget();
    return ModeChangingInstPolicy(
        Tgt.selectModeChangeWithAvailableOpcodesAndGetFilter(ProgCtx, MBB,
                                                             MetadataMark),
        MetadataMark);
  }

  bool isSupport() const {
    return checkMetadata(MetadataMark, SnippyMetadata::Support);
  }

  std::optional<InstructionRequest> next() { return std::nullopt; }

  void initialize(InstructionGenerationContext &InstrGenCtx,
                  const RequestLimit &Limit);

  bool isInseparableBundle() const { return false; }

  const OpcodeFilterType &getOpcodeFilter() const {
    assert(OpcodeFilter && "Opcode filter is not created.");
    return OpcodeFilter;
  }

  OpcodesAvailability getOpcodesAvailability() const {
    assert(MCC);
    return MCC->getOpcodesAvailability();
  }

  void print(raw_ostream &OS) const {
    assert(MCC);
    MCC->print(OS);
  }
};

class DefaultGenPolicy final : public detail::EmptyFinalizeMixin {
  OpcGenHolder OpcGen;
  DefaultPolicyConfig Cfg;

public:
  DefaultGenPolicy(const DefaultGenPolicy &Other) : Cfg(Other.Cfg) {
    assert(Other.OpcGen);
    OpcGen = Other.OpcGen->copy();
  }

  DefaultGenPolicy(DefaultGenPolicy &&) = default;

  DefaultGenPolicy(GeneratorContext &GenCtx, OpcodeFilterType Filter = {});

  DefaultGenPolicy &operator=(const DefaultGenPolicy &Other) {
    DefaultGenPolicy Tmp = Other;
    std::swap(*this, Tmp);
    return *this;
  }

  DefaultGenPolicy &operator=(DefaultGenPolicy &&) = default;

  std::optional<InstructionRequest> next();

  void initialize(InstructionGenerationContext &InstrGenCtx,
                  const RequestLimit &Limit);

  bool isInseparableBundle() const { return false; }

  void print(raw_ostream &OS) const { OS << "Default Generation Policy\n"; }
};

class PatternGenPolicy final : public detail::EmptyFinalizeMixin {
  OpcGenHolder OpcGen;
  DefaultPolicyConfig Cfg;
  OpcodeHistogram Histogram;
  std::vector<InstructionRequest> Instructions;
  unsigned Idx = 0;

public:
  std::optional<InstructionRequest> next() {
    if (Idx < Instructions.size())
      return Instructions[Idx++];
    return std::nullopt;
  }

  PatternGenPolicy(const PatternGenPolicy &Other)
      : Cfg(Other.Cfg), Histogram(Other.Histogram),
        Instructions(Other.Instructions), Idx(Other.Idx) {
    assert(Other.OpcGen);
    OpcGen = Other.OpcGen->copy();
  }

  PatternGenPolicy(PatternGenPolicy &&) = default;

  PatternGenPolicy(GeneratorContext &GenCtx, OpcodeHistogram Histogram,
                   OpcodeFilterType Filter = {});

  PatternGenPolicy &operator=(const PatternGenPolicy &Other) {
    PatternGenPolicy Tmp = Other;
    std::swap(*this, Tmp);
    return *this;
  }

  PatternGenPolicy &operator=(PatternGenPolicy &&) = default;

  void initialize(InstructionGenerationContext &InstrGenCtx,
                  const RequestLimit &Limit);

  // FIXME: It should be `true` here. But due to the problem described in
  // initialize, it won't work right now. It needs to be fixed.
  bool isInseparableBundle() const { return false; }

  void print(raw_ostream &OS) const { OS << "Pattern Generation Policy\n"; }
};

class BurstGenPolicy final : public detail::EmptyFinalizeMixin {
  OpcodeHistogram ModeCompatibleOpcodes;
  std::vector<InstructionRequest> Instructions;
  const BurstPolicyConfig *Cfg;
  unsigned Idx = 0;

public:
  std::optional<InstructionRequest> next() {
    if (Idx < Instructions.size())
      return Instructions[Idx++];
    return std::nullopt;
  }

  BurstGenPolicy(SnippyProgramContext &ProgCtx, const BurstPolicyConfig &Cfg,
                 unsigned BurstGroupID, OpcodeFilterType Filter = {});

  void initialize(InstructionGenerationContext &InstrGenCtx,
                  const RequestLimit &Limit);

  void print(raw_ostream &OS) const {
    OS << "Burst Generation Policy: { ModeCompatibleOpcodes:";
    for (auto [Opc, Prob] : ModeCompatibleOpcodes.topOpcodes()) {
      OS << formatv(" {0}({1:P})", Opc, Prob);
    }
    OS << " }\n";
  }

  bool isInseparableBundle() const { return true; }
};

class SMCGenPolicy final : public detail::EmptyFinalizeMixin {
  GeneratorContext &GC;
  const Function &SMCCopyFunc;
  const Function &SMCTgtFunc;
  unsigned OverwritersNum;

public:
  SMCGenPolicy(SnippyProgramContext &ProgCtx, GeneratorContext &GC,
               const Function &SMCCopyFunc, const Function &SMCTgtFunc,
               unsigned OverwritersNum);

  void initialize(InstructionGenerationContext &InstrGenCtx,
                  const RequestLimit &Limit);

  std::optional<InstructionRequest> next() { return std::nullopt; }

  void print(raw_ostream &OS) const { OS << "SMC Generation Policy\n"; }

  bool isInseparableBundle() const { return true; }
};

class FinalInstPolicy final : public detail::EmptyFinalizeMixin {
  unsigned Opcode;
  const CommonPolicyConfig *Cfg;
  bool WasUsed = false;

public:
  FinalInstPolicy(const CommonPolicyConfig &Cfg, unsigned Opc)
      : Opcode(Opc), Cfg(&Cfg) {}

  bool isInseparableBundle() const { return true; }

  std::optional<InstructionRequest> next() {
    if (WasUsed)
      return std::nullopt;
    WasUsed = true;
    return InstructionRequest{Opcode, {}};
  }

  void initialize(InstructionGenerationContext &InstrGenCtx,
                  const RequestLimit &Limit) const {
    InstrGenCtx.switchConfig(*Cfg);
  }

  void print(raw_ostream &OS) const {
    OS << "Final Instruction Policy (" << Opcode << ")\n";
  }
};

template <typename PolicyTy>
std::optional<InstructionRequest> next(PolicyTy &Policy) {
  return Policy.next();
}

template <typename PolicyTy>
void initialize(PolicyTy &Policy, InstructionGenerationContext &InstrGenCtx,
                const RequestLimit &Limit) {
  Policy.initialize(InstrGenCtx, Limit);
}

template <typename PolicyTy>
void finalize(PolicyTy &Policy, InstructionGenerationContext &InstrGenCtx) {
  Policy.finalize(InstrGenCtx);
}

template <typename PolicyTy> bool isInseparableBundle(PolicyTy &Policy) {
  return Policy.isInseparableBundle();
}

template <typename PolicyTy> void print(PolicyTy &Pol, raw_ostream &OS) {
  Pol.print(OS);
}

///\class GenPolicy
///
/// A holder for any PolicyTy that meets the requirements described above.
/// Movable, copyable, has value semantics.
class GenPolicy final {
  struct Concept : public RTTIExtends<Concept, RTTIRoot> {
    virtual ~Concept() = default;
    virtual std::unique_ptr<Concept> copy() const = 0;
    virtual std::optional<InstructionRequest> next() = 0;
    virtual void initialize(InstructionGenerationContext &InstrGenCtx,
                            const RequestLimit &Limit) = 0;
    virtual void finalize(InstructionGenerationContext &InstrGenCtx) = 0;
    virtual bool isInseparableBundle() const = 0;
    virtual void print(raw_ostream &OS) const = 0;

    // LLVM RTTI
    static inline char ID;
  };

  template <typename PolicyTy>
  class Model final : public RTTIExtends<Model<PolicyTy>, Concept> {
    PolicyTy Data;
    static_assert(std::is_copy_constructible_v<std::decay_t<PolicyTy>>,
                  "Policy should be copy constructible.");

  public:
    // LLVM RTTI
    static inline char ID;

    Model(PolicyTy Pol) : Data(std::move(Pol)) {}

    std::unique_ptr<Concept> copy() const override {
      return std::make_unique<Model>(Data);
    }

    std::optional<InstructionRequest> next() override {
      return planning::next(Data);
    }

    void initialize(InstructionGenerationContext &InstrGenCtx,
                    const RequestLimit &Limit) override {
      planning::initialize(Data, InstrGenCtx, Limit);
    }

    void finalize(InstructionGenerationContext &InstrGenCtx) override {
      planning::finalize(Data, InstrGenCtx);
    }

    bool isInseparableBundle() const override {
      return planning::isInseparableBundle(Data);
    }

    const PolicyTy *getDataPtr() const { return &Data; }

    void print(raw_ostream &OS) const override { planning::print(Data, OS); }
  };

  template <typename PolicyTy> Model(PolicyTy) -> Model<PolicyTy>;

  std::unique_ptr<Concept> Impl;

public:
  template <typename PolicyTy>
  GenPolicy(PolicyTy Pol)
      : Impl(std::make_unique<Model<PolicyTy>>(std::move(Pol))) {}

  GenPolicy(const GenPolicy &Other) : Impl(Other.Impl->copy()) {}

  GenPolicy(GenPolicy &&Other) = default;

  GenPolicy &operator=(const GenPolicy &Other) {
    GenPolicy Tmp = Other;
    std::swap(*this, Tmp);
    return *this;
  }

  GenPolicy &operator=(GenPolicy &&Other) = default;

  friend std::optional<InstructionRequest> next(const GenPolicy &Pol);

  friend void initialize(const GenPolicy &Pol,
                         InstructionGenerationContext &InstrGenCtx,
                         const RequestLimit &Limit);

  friend void finalize(const GenPolicy &Pol,
                       InstructionGenerationContext &InstrGenCtx);

  friend bool isInseparableBundle(const GenPolicy &Pol);

  // Same as llvm::dyn_cast. Returns nullptr if the cast fails.
  template <typename PolicyTy> const PolicyTy *as() const {
    assert(Impl.get());
    if (auto *Derived = dyn_cast<Model<PolicyTy>>(Impl.get()))
      return Derived->getDataPtr();
    return nullptr;
  }

  friend void print(const GenPolicy &Pol, raw_ostream &OS);
};

inline std::optional<InstructionRequest> next(const GenPolicy &Pol) {
  return Pol.Impl->next();
}

inline void initialize(const GenPolicy &Pol,
                       InstructionGenerationContext &InstrGenCtx,
                       const RequestLimit &Limit) {
  return Pol.Impl->initialize(InstrGenCtx, Limit);
}

inline void finalize(const GenPolicy &Pol,
                     InstructionGenerationContext &InstrGenCtx) {
  return Pol.Impl->finalize(InstrGenCtx);
}
inline bool isInseparableBundle(const GenPolicy &Pol) {
  return Pol.Impl->isInseparableBundle();
}

inline void print(const GenPolicy &Pol, raw_ostream &OS) {
  Pol.Impl->print(OS);
}

GenPolicy createGenPolicy(GeneratorContext &GenCtx,
                          OpcodeFilterType Filter = {});

template <typename OperandsTy>
Error getPreselectedForInstr(const OperandsTy &Operands,
                             SmallVectorImpl<PreselectedOpInfo> &Preselected) {
  Preselected.clear();
  Preselected.reserve(range_size(Operands));
  for (auto &Operand : Operands) {
    auto OpOrErr = PreselectedOpInfo::fromOperand(Operand);
    if (auto Err = OpOrErr.takeError())
      return Err;
    Preselected.push_back(std::move(*OpOrErr));
  }
  return Error::success();
}
} // namespace planning
} // namespace snippy
} // namespace llvm
#endif // LLVM_TOOLS_LLVM_SNIPPY_GENERATOR_POLICY_H
