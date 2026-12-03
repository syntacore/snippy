//===-- RegisterPool.h ------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
///
/// This class implements a pool of registers from which generator can pick. The
/// main idea is next:
///   * LocalRegPool is a pool that is associated with some entity (whole
///     application, function, basic block).
///   * RegPool is a mix of LocalRegPools that fully describes reserved
///     registers.
///   * RegPoolWrapper is a wrapper around RegPool. Its purpose is to make easy
///     interface for creating RegPool wrappers. It works like stack: on copy a
///     new instance is pushed on top, and at the end of scope its top is
///     popped.
///   * GeneratorContext and all external functions and passes must work with
///     RegPoolWrappers.
///   * RegPool from the root RegPoolWrapper can be obtained from the
///     RootRegPoolWrapper pass.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_SNIPPY_GENERATORUTILS_REGISTERPOOL_H
#define LLVM_TOOLS_LLVM_SNIPPY_GENERATORUTILS_REGISTERPOOL_H

#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include "snippy/GeneratorUtils/RegisterPoolImpl.h"
#include "snippy/Support/Error.h"
#include "snippy/Support/Utils.h"
#include "snippy/Target/Target.h"

#include <array>
#include <map>
#include <string>
#include <utility>

namespace llvm {

class MachineBasicBlock;
class MachineFunction;
class MachineLoop;
class MCRegisterClass;

} // namespace llvm

namespace llvm {
namespace snippy {

class RootRegPoolWrapper;
class SnippyProgramContext;

namespace detail {
template <typename T>
constexpr auto ConvertibleToConstMBBPtr =
    std::is_convertible_v<T, const MachineBasicBlock *>;
} // namespace detail

class LocalRegPool final {
  std::map<unsigned, AccessMaskBit> Reserved;

public:
  // Check if register is reserved in current pool.
  bool isReserved(unsigned Reg,
                  AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Append current reserved set.
  void addReserved(unsigned Reg, AccessMaskBit AccessMask = AccessMaskBit::RW);

  // FIXME: this should be removed and all `get...Available...` methods should
  // be only in RegPoolWrapper class

  // Pick N random non-reserved registers in specified register class with
  // required access mask.
  std::vector<unsigned>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass, unsigned NumRegs,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Pick N random non-reserved registers in specified register class with
  // required access mask and filter.
  template <typename Pred>
  std::vector<unsigned>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass, Pred Filter,
                         unsigned NumRegs,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Pick random non-reserved register in specified register class with required
  // access mask.
  unsigned
  getAvailableRegister(const Twine &Desc, const MCRegisterInfo &RI,
                       const MCRegisterClass &RegClass,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Pick random non-reserved register in specified register class with required
  // access mask and filter.
  template <typename Pred>
  unsigned
  getAvailableRegister(const Twine &Desc, const MCRegisterInfo &RI,
                       const MCRegisterClass &RegClass, Pred Filter,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Pick random non-reserved register from register set with required access
  // mask and filter.
  template <typename Pred>
  unsigned
  getAvailableRegister(const Twine &Desc, Pred Filter,
                       ArrayRef<MCRegister> RegisterSet,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  void print(raw_ostream &OS) const;

  LocalRegPool splitToUnits(const SnippyTarget &SnippyTgt,
                            const MCRegisterInfo &RI) const {
    LocalRegPool SplitUnits;

    for (auto &&[Reg, ReservationMode] : Reserved) {
      SmallVector<Register> PhRegs;
      SnippyTgt.getPhysRegsFromUnit(Reg, RI, PhRegs);
      for (auto &&PhReg : PhRegs) {
        SplitUnits.addReserved(PhReg, ReservationMode);
      }
    }

    return SplitUnits;
  }

  LLVM_DUMP_METHOD void dump() const { print(dbgs()); }
};

class RegPool {
  std::map<const MachineFunction *, LocalRegPool, MIRComp> ReservedForFunction;
  std::map<const MachineBasicBlock *, LocalRegPool, MIRComp> ReservedForBlock;
  LocalRegPool ReservedForApp;

  // Check if register is reserved for a specified function.
  bool isReservedForMF(unsigned Reg, const MachineFunction &MF,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Check if register is reserved for a specified loop.
  bool isReservedForML(unsigned Reg, const MachineLoop &ML,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Check if register is reserved for a specified block.
  bool isReservedForMBB(unsigned Reg, const MachineBasicBlock &MBB,
                        AccessMaskBit AccessMask = AccessMaskBit::RW) const;

public:
  // Check if register is reserved for app.
  bool isReserved(unsigned Reg,
                  AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Check if register is reserved for a specified function and all parents.
  bool isReserved(unsigned Reg, const MachineFunction &MF,
                  AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Check if register is reserved for a specified loop and all parents.
  bool isReserved(unsigned Reg, const MachineLoop &ML,
                  AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Check if register is reserved for a specified block and all parents.
  bool isReserved(unsigned Reg, const MachineBasicBlock &MBB,
                  AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Check if register is reserved for a specified range of blocks and all
  // parents.
  template <typename R>
  std::enable_if_t<
      detail::ConvertibleToConstMBBPtr<decltype(*std::declval<R>().begin())>,
      bool>
  isReserved(unsigned Reg, R &&MBBs,
             AccessMaskBit AccessMask = AccessMaskBit::RW) const {
    return any_of(MBBs,
                  [=](auto *MBB) { return isReserved(Reg, *MBB, AccessMask); });
  }

  // Append reserved set application-wide.
  void addReserved(unsigned Reg, AccessMaskBit AccessMask = AccessMaskBit::RW);
  // Append reserved set for a function.
  void addReserved(unsigned Reg, const MachineFunction &MF,
                   AccessMaskBit AccessMask = AccessMaskBit::RW);
  // Append reserved set for a loop.
  void addReserved(unsigned Reg, const MachineLoop &ML,
                   AccessMaskBit AccessMask = AccessMaskBit::RW);
  // Append reserved set for a block.
  void addReserved(unsigned Reg, const MachineBasicBlock &MBB,
                   AccessMaskBit AccessMask = AccessMaskBit::RW);

  void print(raw_ostream &OS) const {
    OS << "App RegPool: ";
    OS.indent(2);
    ReservedForApp.print(OS);
    OS << "MF RegPools:\n";
    for (auto &[MF, LRP] : ReservedForFunction) {
      OS.indent(2);
      OS << "[" << MF->getName() << "]: ";
      LRP.print(OS);
    }
    OS << "MBB RegPools:\n";
    for (auto &[MBB, LRP] : ReservedForBlock) {
      OS.indent(2);
      OS << "[" << MBB->getFullName() << "]: ";
      LRP.print(OS);
    }
  }

  LLVM_DUMP_METHOD void dump() const { print(dbgs()); }

  RegPool splitToUnits(const SnippyTarget &SnippyTgt,
                       const MCRegisterInfo &RI) const {
    RegPool SplittedUnits;
    SplittedUnits.ReservedForApp = ReservedForApp.splitToUnits(SnippyTgt, RI);
    auto SplitRegMap = [&](const auto &From, auto &To) {
      transform(From, std::inserter(To, To.end()),
                [&](auto &El) ->
                typename std::remove_reference_t<decltype(To)>::value_type {
                  return {El.first, El.second.splitToUnits(SnippyTgt, RI)};
                });
    };

    SplitRegMap(ReservedForFunction, SplittedUnits.ReservedForFunction);
    SplitRegMap(ReservedForBlock, SplittedUnits.ReservedForBlock);

    return SplittedUnits;
  }
};

class RegPoolWrapper final {
  const SnippyTarget &SnippyTgt;
  const MCRegisterInfo &RegInfo;
  std::vector<RegPool> &Pools;

public:
  RegPoolWrapper(const SnippyTarget &SnippyTgt, const MCRegisterInfo &RegInfo,
                 std::vector<RegPool> &Pools)
      : SnippyTgt(SnippyTgt), RegInfo(RegInfo), Pools(Pools) {
    Pools.emplace_back();
  }

  struct CreateRoot {};

  RegPoolWrapper(CreateRoot, const SnippyTarget &SnippyTgt,
                 const MCRegisterInfo &RegInfo, std::vector<RegPool> &Pools)
      : SnippyTgt(SnippyTgt), RegInfo(RegInfo), Pools(Pools) {
    assert(Pools.size() == 1);
  }

  RegPoolWrapper(const RegPoolWrapper &Other) = delete;
  RegPoolWrapper(RegPoolWrapper &&Other) = delete;

  RegPoolWrapper &operator=(const RegPoolWrapper &Other) = delete;
  RegPoolWrapper &operator=(RegPoolWrapper &&Other) = delete;

  // Create and push new wrapper
  RegPoolWrapper push() { return {SnippyTgt, RegInfo, Pools}; }

  // Pop wrapper on delete
  ~RegPoolWrapper() noexcept {
    if (Pools.size() > 1)
      Pools.pop_back();
  }

  void reset() { Pools.back() = RegPool{}; }

  void getPhysRegsFromUnit(Register RegUnit,
                           SmallVectorImpl<Register> &OutPhysRegs) const {
    SnippyTgt.getPhysRegsFromUnit(RegUnit, RegInfo, OutPhysRegs);
  }

  template <typename... ArgsTys>
  bool isReserved(unsigned Reg, ArgsTys &&...Args) const {
    // Only physical registers can be reserved.
    // Therefore, we must identify the physical register
    // of this alias and check it.
    return any_of(Pools, [&](auto &Pool) {
      SmallVector<Register> PhysRegs;
      getPhysRegsFromUnit(Reg, PhysRegs);
      return any_of(PhysRegs, [&](auto PhReg) {
        return Pool.isReserved(PhReg, std::forward<ArgsTys>(Args)...);
      });
    });
  }

  template <typename... ArgsTys>
  void addReserved(unsigned Reg, ArgsTys &&...Args) {
    assert(Register::isPhysicalRegister(Reg) &&
           "Only physical registers can be reserved. If you want to reserve a "
           "multiple register, then you must first divide it into physical "
           "registers and then reserve each of them.");
    DEBUG_WITH_TYPE("snippy-regpool",
                    (dbgs() << "Reserving: " << RegInfo.getName(Reg)
                            << "\nBefore reservation: ",
                     dump()));

    SmallVector<Register> PhRegs;
    getPhysRegsFromUnit(Reg, PhRegs);
    for (auto &&PhReg : PhRegs)
      Pools.back().addReserved(PhReg, std::forward<ArgsTys>(Args)...);

    DEBUG_WITH_TYPE("snippy-regpool",
                    (dbgs() << "After reservation: ", dump()));
  }

  template <typename... IsReservedTys>
  unsigned getNumAvailable(const MCRegisterClass &RegClass,
                           IsReservedTys &&...Args) const;

  template <typename Pred, typename... IsReservedTys,
            std::enable_if_t<std::is_invocable_v<Pred, Register>, bool> = true>
  unsigned getNumAvailable(const MCRegisterClass &RegClass, Pred Filter,
                           IsReservedTys &&...Args) const;

  template <typename... IsReservedTys>
  unsigned getNumAvailableInSet(ArrayRef<MCRegister> RegisterSet,
                                IsReservedTys &&...Args) const;

  unsigned
  getAvailableRegister(const Twine &Desc, const MCRegisterInfo &RI,
                       const MCRegisterClass &RegClass,
                       const MachineBasicBlock &MBB,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  unsigned
  getAvailableRegister(const Twine &Desc, const MCRegisterInfo &RI,
                       const MCRegisterClass &RegClass, const MachineLoop &ML,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <typename Pred>
  unsigned
  getAvailableRegister(const Twine &Desc, const MCRegisterInfo &RI,
                       const MCRegisterClass &RegClass, Pred Filter,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <typename Pred>
  unsigned
  getAvailableRegister(const Twine &Desc, Pred Filter,
                       ArrayRef<MCRegister> RegisterSet,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <typename Pred>
  unsigned
  getAvailableRegister(const Twine &Desc, const MCRegisterInfo &RI,
                       const MCRegisterClass &RegClass,
                       const MachineBasicBlock &MBB, Pred Filter,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <typename Pred>
  unsigned
  getAvailableRegister(const Twine &Desc, const MCRegisterInfo &RI,
                       const MCRegisterClass &RegClass, const MachineLoop &ML,
                       Pred Filter,
                       AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  std::vector<unsigned>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass, unsigned NumRegs,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <typename Pred>
  std::vector<unsigned>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass, Pred Filter,
                         unsigned NumRegs,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  std::vector<unsigned>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass, const MachineLoop &ML,
                         unsigned NumRegs,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  std::vector<unsigned>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass,
                         const MachineBasicBlock &MBB, unsigned NumRegs,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <size_t N>
  std::array<unsigned, N>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass, const MachineLoop &ML,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <size_t N>
  std::array<unsigned, N>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass,
                         const MachineBasicBlock &MBB,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <typename Pred>
  std::vector<unsigned>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass, const MachineLoop &ML,
                         unsigned NumRegs, Pred Filter,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Pick N random non-reserved registers in specified register class in a range
  // of blocks with required access mask and filter.
  template <typename R, typename Pred>
  std::vector<unsigned>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass, R &&MBBs,
                         unsigned NumRegs, Pred Filter,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <typename Pred>
  std::vector<unsigned>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass,
                         const MachineBasicBlock &MBB, unsigned NumRegs,
                         Pred Filter,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <size_t N, typename Pred>
  std::array<unsigned, N>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass, const MachineLoop &ML,
                         Pred Filter,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  template <size_t N, typename Pred>
  std::array<unsigned, N>
  getNAvailableRegisters(const Twine &Desc, const MCRegisterInfo &RI,
                         const MCRegisterClass &RegClass,
                         const MachineBasicBlock &MBB, Pred Filter,
                         AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  std::vector<unsigned>
  getAllAvailableRegisters(const MCRegisterClass &RegClass,
                           const MachineLoop &ML,
                           AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  std::vector<unsigned>
  getAllAvailableRegisters(const MCRegisterClass &RegClass,
                           const MachineBasicBlock &MBB,
                           AccessMaskBit AccessMask = AccessMaskBit::RW) const;

  // Helps to create an error message when isReserved(Reg, Access) == true.
  std::string
  describeReservedAccess(MCRegister Reg, AccessMaskBit Access,
                         const MachineBasicBlock *MBB = nullptr) const;

  template <typename Container>
  void dropReservedRegisters(Container &Regs, AccessMaskBit AccessMask) const {
    llvm::erase_if(Regs,
                   [&](MCRegister Reg) { return isReserved(Reg, AccessMask); });
  }

  void print(raw_ostream &OS) const {
    OS << "RegPoolWrapper's pools:\n";
    for (auto &&[Idx, Value] : enumerate(Pools)) {
      OS << "[" << Idx << "]:\n";
      Value.print(OS);
    }
  }

  LLVM_DUMP_METHOD void dump() const { print(dbgs()); }
};

template <typename... IsReservedTys>
unsigned RegPoolWrapper::getNumAvailable(const MCRegisterClass &RegClass,
                                         IsReservedTys &&...Args) const {
  return std::count_if(RegClass.begin(), RegClass.end(), [&](auto Reg) {
    return !isReserved(Reg, std::forward<IsReservedTys>(Args)...);
  });
}

template <typename Pred, typename... IsReservedTys,
          std::enable_if_t<std::is_invocable_v<Pred, Register>, bool>>
unsigned RegPoolWrapper::getNumAvailable(const MCRegisterClass &RegClass,
                                         Pred Filter,
                                         IsReservedTys &&...Args) const {
  return std::count_if(RegClass.begin(), RegClass.end(), [&](auto Reg) {
    return !(isReserved(Reg, std::forward<IsReservedTys>(Args)...) ||
             std::invoke(Filter, Reg));
  });
}

template <typename... IsReservedTys>
unsigned RegPoolWrapper::getNumAvailableInSet(ArrayRef<MCRegister> Registers,
                                              IsReservedTys &&...Args) const {
  return std::count_if(
      Registers.begin(), Registers.end(), [&Args..., this](auto Reg) {
        const auto *Pool = this; // silence erroneous warning
        return !Pool->isReserved(Reg, std::forward<IsReservedTys>(Args)...);
      });
}

template <typename Pred>
unsigned RegPoolWrapper::getAvailableRegister(const Twine &Desc,
                                              const MCRegisterInfo &RI,
                                              const MCRegisterClass &RegClass,
                                              Pred Filter,
                                              AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::getOne(Desc, RI, *this, Filter, RegClass,
                                       AccessMask);
}

template <typename Pred>
unsigned RegPoolWrapper::getAvailableRegister(const Twine &Desc, Pred Filter,
                                              ArrayRef<MCRegister> RegisterSet,
                                              AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::getOne(Desc, *this, Filter, RegisterSet,
                                       AccessMask);
}

template <typename Pred>
unsigned RegPoolWrapper::getAvailableRegister(const Twine &Desc,
                                              const MCRegisterInfo &RI,
                                              const MCRegisterClass &RegClass,
                                              const MachineBasicBlock &MBB,
                                              Pred Filter,
                                              AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::getOne(Desc, RI, *this, Filter, RegClass, MBB,
                                       AccessMask);
}

template <typename Pred>
unsigned RegPoolWrapper::getAvailableRegister(const Twine &Desc,
                                              const MCRegisterInfo &RI,
                                              const MCRegisterClass &RegClass,
                                              const MachineLoop &ML,
                                              Pred Filter,
                                              AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::getOne(Desc, RI, *this, Filter, RegClass, ML,
                                       AccessMask);
}

template <typename Pred>
std::vector<unsigned> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, const MachineBasicBlock &MBB,
    unsigned NumRegs, Pred Filter, AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get(Desc, RI, *this, Filter, NumRegs, RegClass,
                                    MBB, AccessMask);
}

template <typename Pred>
std::vector<unsigned> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, Pred Filter, unsigned NumRegs,
    AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get(Desc, RI, *this, Filter, NumRegs, RegClass,
                                    AccessMask);
}

template <typename Pred>
std::vector<unsigned> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, const MachineLoop &ML, unsigned NumRegs,
    Pred Filter, AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get(Desc, RI, *this, Filter, NumRegs, RegClass,
                                    ML, AccessMask);
}

template <size_t N>
std::array<unsigned, N> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, const MachineBasicBlock &MBB,
    AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get<N>(Desc, RI, *this, RegClass, MBB,
                                       AccessMask);
}

template <size_t N>
std::array<unsigned, N> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, const MachineLoop &ML,
    AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get<N>(Desc, RI, *this, RegClass, ML,
                                       AccessMask);
}

template <size_t N, typename Pred>
std::array<unsigned, N> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, const MachineBasicBlock &MBB, Pred Filter,
    AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get<N>(Desc, RI, *this, std::move(Filter),
                                       RegClass, MBB, AccessMask);
}

template <size_t N, typename Pred>
std::array<unsigned, N> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, const MachineLoop &ML, Pred Filter,
    AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get<N>(Desc, RI, *this, std::move(Filter),
                                       RegClass, ML, AccessMask);
}

template <typename R, typename Pred>
std::vector<unsigned> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, R &&MBBs, unsigned NumRegs, Pred Filter,
    AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get(Desc, RI, *this, Filter, NumRegs, RegClass,
                                    MBBs, AccessMask);
}

} // namespace snippy
} // namespace llvm
#endif // LLVM_TOOLS_LLVM_SNIPPY_GENERATORUTILS_REGISTERPOOL_H
