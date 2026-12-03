//===-- RegisterPool.cpp ----------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "snippy/GeneratorUtils/RegisterPool.h"
#include "snippy/GeneratorUtils/LLVMState.h"
#include "snippy/GeneratorUtils/RegisterPoolImpl.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/Debug.h"

#include <functional>

#define DEBUG_TYPE "snippy-regpool"

namespace llvm {
namespace snippy {

namespace {

template <typename T, typename U, typename F>
T invokeWithCast(F &&Func, U LHS, U RHS) {
  return std::invoke(Func, static_cast<T>(LHS), static_cast<T>(RHS));
}

template <typename CompT, typename T, typename F>
void invokeWithCastAndAssign(T &LHS, T RHS, F &&Func) {
  LHS = static_cast<T>(invokeWithCast<CompT>(Func, LHS, RHS));
}

bool checkAccessMask(AccessMaskBit Mask, AccessMaskBit ToCheck) {
  return invokeWithCast<unsigned>(std::bit_and<unsigned>(), Mask, ToCheck);
}

void addToAccessMask(AccessMaskBit &Mask, AccessMaskBit ToAdd) {
  invokeWithCastAndAssign<unsigned>(Mask, ToAdd, std::bit_or<unsigned>());
}

auto accessMaskToStr(AccessMaskBit Mask) {
#ifdef LLVM_SNIPPY_ACCESS_MASK_DESC
#error LLVM_SNIPPY_ACCESS_MASK_DESC is already defined
#endif
#define LLVM_SNIPPY_ACCESS_MASK_DESC(KEY, VALUE)                               \
  case AccessMaskBit::KEY:                                                     \
    return #KEY;

  switch (Mask) {
    LLVM_SNIPPY_ACCESS_MASKS_BASIC
    LLVM_SNIPPY_ACCESS_MASK_DESC(None, 0b0000)
#undef LLVM_SNIPPY_ACCESS_MASK_DESC
  }

  return "Invalid";
}

} // namespace

bool LocalRegPool::isReserved(unsigned Reg, AccessMaskBit AccessMask) const {
  return Reserved.count(Reg) && checkAccessMask(Reserved.at(Reg), AccessMask);
}

void LocalRegPool::addReserved(unsigned Reg, AccessMaskBit AccessMask) {
  auto Entry = Reserved.try_emplace(Reg, AccessMask);
  // Amend access mask restriction if entry exists.
  if (!Entry.second)
    addToAccessMask(Entry.first->second, AccessMask);
}

unsigned LocalRegPool::getAvailableRegister(const Twine &Desc,
                                            const MCRegisterInfo &RI,
                                            const MCRegisterClass &RegClass,
                                            AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::getOne(Desc, RI, *this, RegClass, AccessMask);
}

std::vector<unsigned> LocalRegPool::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, unsigned NumRegs,
    AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get(Desc, RI, *this, NumRegs, RegClass,
                                    AccessMask);
}

void LocalRegPool::print(raw_ostream &OS) const {
  for (auto [Reg, Access] : Reserved)
    OS << Reg << ":" << accessMaskToStr(Access) << " ";
  OS << "\n";
}

bool RegPool::isReserved(unsigned Reg, AccessMaskBit AccessMask) const {
  return ReservedForApp.isReserved(Reg, AccessMask);
}

bool RegPool::isReservedForMF(unsigned Reg, const MachineFunction &MF,
                              AccessMaskBit AccessMask) const {
  auto Pos = ReservedForFunction.find(&MF);
  auto End = ReservedForFunction.end();
  return Pos != End && Pos->second.isReserved(Reg, AccessMask);
}

bool RegPool::isReservedForML(unsigned Reg, const MachineLoop &ML,
                              AccessMaskBit AccessMask) const {
  return any_of(ML.blocks(), [this, Reg, AccessMask](auto *MBB) {
    return isReservedForMBB(Reg, *MBB, AccessMask);
  });
}

bool RegPool::isReservedForMBB(unsigned Reg, const MachineBasicBlock &MBB,
                               AccessMaskBit AccessMask) const {
  auto Pos = ReservedForBlock.find(&MBB);
  auto End = ReservedForBlock.end();
  return Pos != End && Pos->second.isReserved(Reg, AccessMask);
}

bool RegPool::isReserved(unsigned Reg, const MachineFunction &MF,
                         AccessMaskBit AccessMask) const {
  return isReserved(Reg, AccessMask) || isReservedForMF(Reg, MF, AccessMask);
}

bool RegPool::isReserved(unsigned Reg, const MachineLoop &ML,
                         AccessMaskBit AccessMask) const {
  const auto *MF = (*ML.block_begin())->getParent();
  return isReserved(Reg, *MF, AccessMask) ||
         isReservedForML(Reg, ML, AccessMask);
}

bool RegPool::isReserved(unsigned Reg, const MachineBasicBlock &MBB,
                         AccessMaskBit AccessMask) const {
  const auto *MF = MBB.getParent();
  return isReserved(Reg, *MF, AccessMask) ||
         isReservedForMBB(Reg, MBB, AccessMask);
}

void RegPool::addReserved(unsigned Reg, AccessMaskBit AccessMask) {
  ReservedForApp.addReserved(Reg, AccessMask);
  LLVM_DEBUG(
      dbgs() << "Reserved reg [" << Reg << "] for app with access mask "
             << (checkAccessMask(AccessMask, AccessMaskBit::R) ? "R" : "")
             << (checkAccessMask(AccessMask, AccessMaskBit::W) ? "W" : "")
             << "\n");
}

void RegPool::addReserved(unsigned Reg, const MachineFunction &MF,
                          AccessMaskBit AccessMask) {
  ReservedForFunction[&MF].addReserved(Reg, AccessMask);
  LLVM_DEBUG(
      dbgs() << "Reserved reg [" << Reg << "] for MF '" << MF.getName()
             << "' with access mask "
             << (checkAccessMask(AccessMask, AccessMaskBit::R) ? "R" : "")
             << (checkAccessMask(AccessMask, AccessMaskBit::W) ? "W" : "")
             << "\n");
}

void RegPool::addReserved(unsigned Reg, const MachineLoop &ML,
                          AccessMaskBit AccessMask) {
  for_each(ML.blocks(), [this, Reg, AccessMask](auto *MBB) {
    addReserved(Reg, *MBB, AccessMask);
  });
  LLVM_DEBUG(
      dbgs() << "Reserved reg [" << Reg << "] for ML with access mask "
             << (checkAccessMask(AccessMask, AccessMaskBit::R) ? "R" : "")
             << (checkAccessMask(AccessMask, AccessMaskBit::W) ? "W" : "")
             << "\n");
}

void RegPool::addReserved(unsigned Reg, const MachineBasicBlock &MBB,
                          AccessMaskBit AccessMask) {
  ReservedForBlock[&MBB].addReserved(Reg, AccessMask);
  LLVM_DEBUG(
      dbgs() << "Reserved reg [" << Reg << "] for MBB '" << MBB.getFullName()
             << "' with access mask "
             << (checkAccessMask(AccessMask, AccessMaskBit::R) ? "R" : "")
             << (checkAccessMask(AccessMask, AccessMaskBit::W) ? "W" : "")
             << "\n");
}

unsigned RegPoolWrapper::getAvailableRegister(const Twine &Desc,
                                              const MCRegisterInfo &RI,
                                              const MCRegisterClass &RegClass,
                                              const MachineBasicBlock &MBB,
                                              AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::getOne(Desc, RI, *this, RegClass, MBB,
                                       AccessMask);
}

unsigned RegPoolWrapper::getAvailableRegister(const Twine &Desc,
                                              const MCRegisterInfo &RI,
                                              const MCRegisterClass &RegClass,
                                              const MachineLoop &ML,
                                              AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::getOne(Desc, RI, *this, RegClass, ML,
                                       AccessMask);
}

std::vector<unsigned> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, const MachineLoop &ML, unsigned NumRegs,
    AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get(Desc, RI, *this, NumRegs, RegClass, ML,
                                    AccessMask);
}

std::vector<unsigned> RegPoolWrapper::getNAvailableRegisters(
    const Twine &Desc, const MCRegisterInfo &RI,
    const MCRegisterClass &RegClass, const MachineBasicBlock &MBB,
    unsigned NumRegs, AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::get(Desc, RI, *this, NumRegs, RegClass, MBB,
                                    AccessMask);
}

std::vector<unsigned>
RegPoolWrapper::getAllAvailableRegisters(const MCRegisterClass &RegClass,
                                         const MachineLoop &ML,
                                         AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::getAll(*this, RegClass, ML, AccessMask);
}

std::vector<unsigned>
RegPoolWrapper::getAllAvailableRegisters(const MCRegisterClass &RegClass,
                                         const MachineBasicBlock &MBB,
                                         AccessMaskBit AccessMask) const {
  return AvailableRegisterImpl::getAll(*this, RegClass, MBB, AccessMask);
}

std::string
RegPoolWrapper::describeReservedAccess(MCRegister Reg, AccessMaskBit Access,
                                       const MachineBasicBlock *MBB) const {
  auto IsBlocked = [&](AccessMaskBit Bit) {
    return (Access & Bit) != AccessMaskBit::None &&
           (MBB ? isReserved(Reg, *MBB, Bit) : isReserved(Reg, Bit));
  };
  auto Describe = [](bool Read, bool Write) -> StringRef {
    if (Read && Write)
      return "reads and writes";
    if (Read)
      return "reads";
    if (Write)
      return "writes";
    return "";
  };
  auto Primary = Describe(IsBlocked(AccessMaskBit::PrimaryR),
                          IsBlocked(AccessMaskBit::PrimaryW));
  auto Support = Describe(IsBlocked(AccessMaskBit::SupportR),
                          IsBlocked(AccessMaskBit::SupportW));
  assert((!Primary.empty() || !Support.empty()) && "Expected reserved access");

  std::string Message;
  raw_string_ostream OS(Message);
  OS << "register " << RegInfo.getName(Reg) << " is reserved for ";
  if (Primary == Support) {
    OS << Primary;
  } else {
    if (!Primary.empty())
      OS << "primary " << Primary;
    if (!Primary.empty() && !Support.empty())
      OS << " and ";
    if (!Support.empty())
      OS << "support " << Support;
  }
  return Message;
}

} // namespace snippy
} // namespace llvm
