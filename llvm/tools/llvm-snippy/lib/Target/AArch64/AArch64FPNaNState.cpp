//===-- AArch64FPNaNState.cpp
//---------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AArch64FPNaN.h"
#include "llvm/ADT/APFloat.h"

namespace llvm::snippy {

const fltSemantics &getAArch64FPSemantics(unsigned Bits) {
  switch (Bits) {
  case 16:
    return APFloat::IEEEhalf();
  case 32:
    return APFloat::IEEEsingle();
  case 64:
    return APFloat::IEEEdouble();
  }
  llvm_unreachable("Invalid AArch64 floating-point element size");
}

unsigned AArch64FPNaNRegisterState::formatIndex(unsigned Bits) {
  switch (Bits) {
  case 16:
    return 0;
  case 32:
    return 1;
  case 64:
    return 2;
  }
  llvm_unreachable("Invalid AArch64 floating-point element size");
}

AArch64FPNaNRegisterState::AArch64FPNaNRegisterState() {
  for (auto &Format : States)
    Format.fill(FPRNaNState::POSSIBLY_NAN);
}

FPRNaNState AArch64FPNaNRegisterState::get(unsigned Bits, unsigned Lane) const {
  assert(Lane < 128 / Bits);
  return States[formatIndex(Bits)][Lane];
}

void AArch64FPNaNRegisterState::updateOverlappingViews(unsigned First,
                                                       unsigned Count) {
  for (unsigned Bits : {16u, 32u, 64u}) {
    const auto &Semantics = getAArch64FPSemantics(Bits);
    unsigned Mantissa = APFloat::semanticsPrecision(Semantics) - 1;
    APInt ExponentMask = APInt::getBitsSet(Bits, Mantissa, Bits - 1);
    APInt MantissaMask = APInt::getLowBitsSet(Bits, Mantissa);
    for (unsigned Lane = 0; Lane != 128 / Bits; ++Lane) {
      unsigned Offset = Lane * Bits;
      if (Offset >= First + Count || Offset + Bits <= First)
        continue;
      auto Mask = KnownMask.extractBits(Bits, Offset);
      auto Value = KnownBits.extractBits(Bits, Offset);
      auto State = FPRNaNState::POSSIBLY_NAN;
      if (!(Mask & ~Value & ExponentMask).isZero() ||
          (Mask & ~Value & MantissaMask) == MantissaMask)
        State = FPRNaNState::NOT_NAN;
      else if ((Mask & Value & ExponentMask) == ExponentMask &&
               !(Mask & Value & MantissaMask).isZero())
        State = FPRNaNState::DEFINITELY_NAN;
      States[formatIndex(Bits)][Lane] = State;
    }
  }
}

void AArch64FPNaNRegisterState::invalidatePending(unsigned First,
                                                  unsigned Count) {
  for (unsigned Bits : {16u, 32u, 64u})
    for (unsigned Lane = 0; Lane != 128 / Bits; ++Lane)
      if (Lane * Bits < First + Count && (Lane + 1) * Bits > First)
        Pending[formatIndex(Bits)] &= ~(1u << Lane);
}

void AArch64FPNaNRegisterState::requestOverwrite(unsigned Bits, unsigned First,
                                                 unsigned Lanes) {
  assert(First + Lanes <= 128 / Bits);
  invalidatePending(First * Bits, Lanes * Bits);
  for (unsigned Lane = First; Lane != First + Lanes; ++Lane)
    Pending[formatIndex(Bits)] |= 1u << Lane;
}

unsigned AArch64FPNaNRegisterState::getPendingMask(unsigned Bits) const {
  return Pending[formatIndex(Bits)];
}

bool AArch64FPNaNRegisterState::hasPending() const {
  return Pending[0] || Pending[1] || Pending[2];
}

void AArch64FPNaNRegisterState::invalidate(unsigned First, unsigned Count) {
  assert(Count && First + Count <= 128);
  invalidatePending(First, Count);
  KnownMask.clearBits(First, First + Count);
  updateOverlappingViews(First, Count);
}

void AArch64FPNaNRegisterState::writeKnownBits(unsigned First,
                                               const APInt &Value) {
  unsigned Count = Value.getBitWidth();
  assert(First + Count <= 128);
  invalidatePending(First, Count);
  KnownBits.insertBits(Value, First);
  KnownMask.setBits(First, First + Count);
  updateOverlappingViews(First, Count);
}

void AArch64FPNaNRegisterState::writeFloatingResult(
    unsigned Bits, unsigned FirstLane, ArrayRef<FPRNaNState> Values,
    bool ClearUpper) {
  unsigned First = FirstLane * Bits;
  unsigned End = First + Values.size() * Bits;
  invalidate(First, End - First);
  if (ClearUpper && End < 128)
    writeKnownBits(End, APInt(128 - End, 0));
  for (auto [Lane, Value] : enumerate(Values))
    States[formatIndex(Bits)][FirstLane + Lane] = Value;
}

} // namespace llvm::snippy
