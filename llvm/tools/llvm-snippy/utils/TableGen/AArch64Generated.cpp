//===- AArch64Generated.cpp------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "Common/CodeGenTarget.h"
#include "Common/PredicateExpander.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/CodeGenTypes/MachineValueType.h"
#include "llvm/TableGen/Error.h"
#include "llvm/TableGen/Record.h"
#include "llvm/TableGen/SetTheory.h"
#include "llvm/TableGen/TableGenBackend.h"

namespace llvm {
namespace snippy {
namespace {

class SnippyPredicateExpander : public PredicateExpander {
  StringRef ClassPrefix;

  SnippyPredicateExpander(const PredicateExpander &) = delete;
  SnippyPredicateExpander &operator=(const PredicateExpander &) = delete;

public:
  explicit SnippyPredicateExpander(StringRef Target, unsigned Indent = 1)
      : PredicateExpander(Target, Indent) {}

  void expandOpcodeSwitchStatement(raw_ostream &OS,
                                   ArrayRef<const Record *> Cases,
                                   const Record *Default) {
    std::string Buffer;
    raw_string_ostream SS(Buffer);

    SS << "switch(Opcode) {\n";
    for (const Record *Rec : Cases) {
      expandOpcodeSwitchCase(SS, Rec);
      SS << '\n';
    }

    SS << Indent << "default:\n";

    ++Indent;
    SS << Indent;
    expandStatement(SS, Default);
    SS << '\n' << Indent << "} // end of switch-stmt";
    OS << Buffer;
  }
  void expandFunction(raw_ostream &OS, const Record *Rec) {
    const auto &Name = Rec->getValueAsString("FunctionName");
    OS << "inline bool " + Name + "(unsigned Opcode) {\n";
    // TODO: add prologue and refactor
    Rec = Rec->getValueAsDef("Body");
    if (Rec->isSubClassOf("MCOpcodeSwitchStatement")) {
      expandOpcodeSwitchStatement(OS, Rec->getValueAsListOfDefs("Cases"),
                                  Rec->getValueAsDef("DefaultCase"));
    } else {
      // expandReturnStatement(OS, Rec->getValueAsDef("Pred"));
      llvm_unreachable("Snippy Expander does not support sduch function");
    }
    OS << "\n}\n";
  }
};

class SnippyAArch64Emitter {
  raw_ostream &OS;
  const RecordKeeper &Records;

  static constexpr const char *AArch64Namespace = "AArch64";

public:
  SnippyAArch64Emitter(raw_ostream &OS, const RecordKeeper &Records)
      : OS(OS), Records(Records) {}

  static bool hasFloatingPointType(const Init *Value) {
    if (const auto *Def = dyn_cast<DefInit>(Value)) {
      const auto *R = Def->getDef();
      if (!R->isSubClassOf("ValueType"))
        return false;
      return llvm::getValueType(R).isFloatingPoint();
    }
    if (const auto *List = dyn_cast<ListInit>(Value))
      return llvm::any_of(List->getElements(), hasFloatingPointType);
    if (const auto *Dag = dyn_cast<DagInit>(Value))
      return hasFloatingPointType(Dag->getOperator()) ||
             llvm::any_of(Dag->getArgs(), hasFloatingPointType);
    return false;
  }

  void emitFloatingPointFunctions() {
    CodeGenTarget Target(Records);
    OS << "inline bool isFloatingPointInstruction(unsigned Opcode) {\n"
          "  switch (Opcode) {\n";
    for (const auto *I : Target.getInstructions()) {
      if (I->Namespace != AArch64Namespace || I->isPseudo)
        continue;
      const auto *R = I->TheDef;
      bool FPResult = R->isSubClassOf("BaseSingleOperandFPData") ||
                      R->isSubClassOf("BaseTwoOperandFPData") ||
                      R->isSubClassOf("BaseThreeOperandFPData") ||
                      R->isSubClassOf("BaseFPConversion") ||
                      R->isSubClassOf("BaseIntegerToFP") ||
                      R->isSubClassOf("BaseIntegerToFPUnscaled") ||
                      R->isSubClassOf("BaseUnscaledConversion") ||
                      R->isSubClassOf("BaseFPCondSelect") ||
                      R->isSubClassOf("BaseFPMoveImmediate");
      bool OtherFP = R->isSubClassOf("BaseUnscaledConversionToHigh") ||
                     R->isSubClassOf("BaseUnscaledConversionFromHigh") ||
                     R->isSubClassOf("BaseFPToInteger") ||
                     R->isSubClassOf("BaseFPToIntegerUnscaled") ||
                     R->isSubClassOf("BaseOneOperandFPComparison") ||
                     R->isSubClassOf("BaseTwoOperandFPComparison") ||
                     R->isSubClassOf("BaseFPCondComparison");
      bool Other = OtherFP || R->getValueAsBit("mayRaiseFPException") ||
                   hasFloatingPointType(R->getValueInit("Pattern"));
      if (FPResult || Other)
        OS << "  case AArch64::" << R->getName() << ":\n";
    }
    OS << "    return true;\n  default: return false;\n  }\n}\n";
  }

  void emitNaNInstructionInfo() {
    CodeGenTarget Target(Records);
    SmallPtrSet<const Record *, 32> Seen;
    OS << "inline const AArch64FPInstructionInfo *"
          "getFPNaNInstructionInfo(unsigned Opcode) {\n"
          "  switch (Opcode) {\n";
    for (const auto *R : Records.getAllDerivedDefinitions("SnippyFPNaNOp")) {
      const auto *Op = R->getValueAsDef("Opcode");
      if (!Seen.insert(Op).second)
        PrintFatalError(R->getLoc(), "Duplicate floating-point operand shape");
      const auto &Inst = Target.getInstruction(Op);
      auto Bits = R->getValueAsListOfInts("SourceBits");
      auto Lanes = R->getValueAsListOfInts("SourceLanes");
      auto Indices = R->getValueAsListOfInts("SourceIndices");
      auto FirstLanes = R->getValueAsListOfInts("SourceFirstLanes");
      if (Bits.size() != Lanes.size() || Bits.size() > 4 ||
          Indices.size() != 4 || FirstLanes.size() != 4)
        PrintFatalError(R->getLoc(), "Invalid floating-point operand shape");
      auto ElementBits = R->getValueAsInt("ElementBits");
      auto NumLanes = R->getValueAsInt("NumLanes");
      auto FirstLane = R->getValueAsInt("ResultFirstLane");
      auto ValidBits = [](int64_t Width) {
        return Width == 16 || Width == 32 || Width == 64;
      };
      if (!ValidBits(ElementBits) || NumLanes <= 0 || FirstLane < 0 ||
          (FirstLane + NumLanes) * ElementBits > 128 ||
          Inst.Operands.NumDefs != 1)
        PrintFatalError(R->getLoc(), "Invalid floating-point result shape");
      for (unsigned I = 0; I != Bits.size(); ++I) {
        if (!Bits[I] && !Lanes[I])
          continue;
        if (!ValidBits(Bits[I]) || Lanes[I] <= 0 || FirstLanes[I] < 0 ||
            (FirstLanes[I] + Lanes[I]) * Bits[I] > 128 ||
            I + 1 >= Inst.Operands.size() || Indices[I] < 0 ||
            static_cast<uint64_t>(Indices[I]) >= Inst.Operands.size())
          PrintFatalError(R->getLoc(), "Invalid floating-point source shape");
      }
      OS << "  case AArch64::" << Op->getName() << ": {\n"
         << "    static const AArch64FPInstructionInfo Info = {"
         << R->getValueAsInt("ElementBits") << ", "
         << R->getValueAsInt("NumLanes") << ", {{";
      for (unsigned I = 0; I != 4; ++I) {
        if (I)
          OS << ", ";
        OS << "{" << (I < Bits.size() ? Bits[I] : 0) << ", "
           << (I < Lanes.size() ? Lanes[I] : 0) << ", " << Indices[I] << ", "
           << FirstLanes[I] << "}";
      }
      OS << "}}, " << R->getValueAsBit("CanGenerateNaN") << ", "
         << R->getValueAsInt("ResultFirstLane") << ", "
         << R->getValueAsBit("ClearUpperBits") << ", "
         << R->getValueAsBit("MixesLanes") << "};\n"
         << "    return &Info;\n  }\n";
    }
    OS << "  default: return nullptr;\n  }\n}\n";
  }

  void emitLoadStoreFunction() {
    auto Opts = Records.getAllDerivedDefinitions("SnippyFunctionPredicate");
    SnippyPredicateExpander Expander(AArch64Namespace);
    for (auto *R : Opts)
      Expander.expandFunction(OS, R);
  }
  void getExpandedRegs(const Record *CSRSet, SetTheory &RegBank,
                       std::vector<const Record *> &Regs) {
    const SetTheory::RecVec *SaveRegs = RegBank.expand(CSRSet);
    assert(SaveRegs && "Cannot expand CalleeSavedRegs instance");
    Regs.insert(Regs.end(), SaveRegs->begin(), SaveRegs->end());

    if (const DagInit *OPDag =
            dyn_cast<DagInit>(CSRSet->getValueInit("OtherPreserved"))) {
      SetTheory::RecSet OPSet;
      const auto &OPArray = OPSet.getArrayRef();
      Regs.insert(Regs.end(), OPArray.begin(), OPArray.end());
    }
  }
  void emitCalleeSavedReglists() {
    auto CSRSets = Records.getAllDerivedDefinitions("CalleeSavedRegs");
    SetTheory RegBank;
    RegBank.addFieldExpander("CalleeSavedRegs", "SaveList");
    for (const Record *CSRSet : CSRSets) {
      std::string Name = CSRSet->getName().str();

      std::vector<const Record *> AllRegs;
      getExpandedRegs(CSRSet, RegBank, AllRegs);

      OS << "inline std::vector<MCRegister> get" << Name << "AsVector() {\n";
      OS << "  return {\n";

      for (size_t i = 0; i < AllRegs.size(); ++i) {
        OS << "    ";
        if (AllRegs[i]->getValue("Namespace"))
          OS << AllRegs[i]->getValueAsString("Namespace") << "::";
        OS << AllRegs[i]->getName();
        if (i != AllRegs.size() - 1)
          OS << ",";
        OS << "\n";
      }

      OS << "  };\n";
      OS << "}\n\n";
    }
  }
};

} // namespace

bool emitAArch64Generated(raw_ostream &OS, const RecordKeeper &Records) {
  SnippyAArch64Emitter Emitter(OS, Records);

  emitSourceFileHeader("Snippy AArch64 Generated", OS, Records);

  OS << "namespace llvm {\n";
  OS << "namespace snippy {\n";

  Emitter.emitLoadStoreFunction();
  Emitter.emitFloatingPointFunctions();
  Emitter.emitNaNInstructionInfo();
  Emitter.emitCalleeSavedReglists();
  OS << "}\n}\n";

  return false;
}

} // namespace snippy
} // namespace llvm
