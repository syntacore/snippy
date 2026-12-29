include "AArch64.td"

class SnippyFunctionPredicate<string name, MCStatement body>
    : FunctionPredicateBase<name, body>;

class SnippyFunctionPositivePredicate<string Name, list<Instruction> opcodes>
    : SnippyFunctionPredicate<
          Name, MCOpcodeSwitchStatement<
                    [MCOpcodeSwitchCase<opcodes, MCReturnStatement<TruePred>>],
                    MCReturnStatement<FalsePred>>>;

def IsLoadStoreFn
    : SnippyFunctionPositivePredicate<"isLoadStore",
                                      IsLoadStoreRegOffsetOp.ValidOpcodes>;

def IsCallOp : CheckOpcode<[BL, BLR]>;

def IsCallFn : SnippyFunctionPositivePredicate<"isCall", IsCallOp.ValidOpcodes>;

// Auto-generated list from *.td file
// Heuristic to generate:
// for CodeGenInstruction *I : Target.getInstructionsByEnumValue()
// if I from AArch64 namespace and not pseudo:
//    auto Uses = I->ImplicitUses;


def IsSPRelativeOp
    : CheckOpcode<[AUTIASPPCi, AUTIASPPCr, AUTIBSP, AUTIBSPPCi, AUTIBSPPCr,
                   PACIASP, PACIASPPC, PACIBSP, PACIBSPPC, PACNBIASPPC,
                   PACNBIBSPPC, RETAA, RETAASPPCi, RETAASPPCr, RETAB,
                   RETABSPPCi, RETABSPPCr, ERETAA, ERETAB]>;

def IsSPRelativeFn
    : SnippyFunctionPositivePredicate<"isSPRelative",
                                      IsSPRelativeOp.ValidOpcodes>;

// Unscaled-immediate (LDUR/STUR family, signed 9-bit offset, not pre/post).
def IsUnscaledMemOp
    : CheckOpcode<[LDURXi, LDURWi, LDURSWi,
                   LDURHHi, LDURSHXi, LDURSHWi,
                   LDURBBi, LDURSBXi, LDURSBWi,
                   LDURDi, LDURSi, LDURHi, LDURBi, LDURQi,
                   STURXi, STURWi, STURHHi, STURBBi,
                   STURDi, STURSi, STURHi, STURBi, STURQi]>;
def IsUnscaledMemFn
    : SnippyFunctionPositivePredicate<"isUnscaledMem",
                                      IsUnscaledMemOp.ValidOpcodes>;

// Pair load/store (LDP/STP, signed 7-bit scaled offset, not pre/post).
def IsPairMemOp
    : CheckOpcode<[LDPXi, LDPWi, LDPSWi, LDNPXi, LDNPWi,
                   LDPDi, LDPSi, LDPQi, LDNPDi, LDNPSi, LDNPQi,
                   STPXi, STPWi, STNPXi, STNPWi,
                   STPDi, STPSi, STPQi, STNPDi, STNPSi, STNPQi]>;
def IsPairMemFn
    : SnippyFunctionPositivePredicate<"isPairMem",
                                      IsPairMemOp.ValidOpcodes>;

// Floating-point operand shapes refer to explicit MachineInstr operands.
// AArch64 FP instructions never touch register bits above the accessed
// element range, so ClearsUpper defaults to false: the model keeps tracking
// whatever was previously stored in the upper part of the register.
class SnippyFPNaNOp<Instruction Op, int Bits, int Lanes,
                   list<int> InputBits, list<int> InputLanes,
                   bit GeneratesNaN = false,
                   list<int> IndexedBy = [0, 0, 0, 0],
                   int FirstLane = 0, bit ClearsUpper = false,
                   bit Mixes = false,
                   list<int> InputFirstLanes = [0, 0, 0, 0]> {
  Instruction Opcode = Op;
  int ElementBits = Bits;
  int NumLanes = Lanes;
  list<int> SourceBits = InputBits;
  list<int> SourceLanes = InputLanes;
  list<int> SourceIndices = IndexedBy;
  bit CanGenerateNaN = GeneratesNaN;
  int ResultFirstLane = FirstLane;
  bit ClearUpperBits = ClearsUpper;
  bit MixesLanes = Mixes;
  list<int> SourceFirstLanes = InputFirstLanes;
}

foreach Format = ["H", "S", "D"] in {
  defvar Bits = !cond(!eq(Format, "H"): 16, !eq(Format, "S"): 32, true: 64);
  foreach Mnemonic = ["FADD", "FSUB", "FMUL", "FNMUL", "FDIV"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Format # "rr"),
                        Bits, 1, [Bits, Bits], [1, 1], true>;
  foreach Mnemonic = ["FMAX", "FMIN", "FMAXNM", "FMINNM"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Format # "rr"),
                        Bits, 1, [Bits, Bits], [1, 1]>;
  foreach Mnemonic = ["FMADD", "FMSUB", "FNMADD", "FNMSUB"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Format # "rrr"),
                        Bits, 1, [Bits, Bits, Bits], [1, 1, 1], true>;
  foreach Mnemonic = ["FMOV", "FABS", "FNEG", "FRINTN", "FRINTP",
                       "FRINTM", "FRINTZ", "FRINTA", "FRINTX", "FRINTI"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Format # "r"),
                        Bits, 1, [Bits], [1]>;
  def : SnippyFPNaNOp<!cast<Instruction>("FSQRT" # Format # "r"),
                      Bits, 1, [Bits], [1], true>;
  def : SnippyFPNaNOp<!cast<Instruction>("FMOV" # Format # "i"),
                      Bits, 1, [], []>;
  def : SnippyFPNaNOp<!cast<Instruction>("FCSEL" # Format # "rrr"),
                      Bits, 1, [Bits, Bits], [1, 1]>;
  foreach Signedness = ["SCVTF", "UCVTF"] in
    foreach Scale = ["U", "S"] in
      foreach GPR = ["W", "X"] in
        def : SnippyFPNaNOp<!cast<Instruction>(Signedness # Scale # GPR #
                                               Format # "ri"),
                            Bits, 1, [], []>;
}

def : SnippyFPNaNOp<FCVTHSr, 16, 1, [32], [1]>;
def : SnippyFPNaNOp<FCVTHDr, 16, 1, [64], [1]>;
def : SnippyFPNaNOp<FCVTSHr, 32, 1, [16], [1]>;
def : SnippyFPNaNOp<FCVTSDr, 32, 1, [64], [1]>;
def : SnippyFPNaNOp<FCVTDHr, 64, 1, [16], [1]>;
def : SnippyFPNaNOp<FCVTDSr, 64, 1, [32], [1]>;

foreach Shape = ["v4f16", "v8f16", "v2f32", "v4f32", "v2f64"] in {
  defvar Bits = !cond(!eq(Shape, "v4f16"): 16, !eq(Shape, "v8f16"): 16,
                      !eq(Shape, "v2f64"): 64, true: 32);
  defvar Lanes = !cond(!eq(Shape, "v8f16"): 8, !eq(Shape, "v4f16"): 4,
                       !eq(Shape, "v4f32"): 4, true: 2);
  foreach Mnemonic = ["FADD", "FSUB", "FMUL", "FMULX", "FDIV", "FMLA", "FMLS",
                       "FRECPS", "FRSQRTS"] in {
    defvar Tied = !or(!eq(Mnemonic, "FMLA"), !eq(Mnemonic, "FMLS"));
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape), Bits, Lanes,
                        !if(Tied, [Bits, Bits, Bits], [Bits, Bits]),
                        !if(Tied, [Lanes, Lanes, Lanes], [Lanes, Lanes]), true>;
  }
  foreach Mnemonic = ["FMAX", "FMIN", "FMAXNM", "FMINNM", "FADDP",
                       "FMAXP", "FMINP", "FMAXNMP", "FMINNMP"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape), Bits, Lanes,
                        [Bits, Bits], [Lanes, Lanes], !eq(Mnemonic, "FADDP"),
                        [0, 0, 0, 0], 0, false,
                        !not(!or(!eq(Mnemonic, "FMAX"), !eq(Mnemonic, "FMIN"),
                                 !eq(Mnemonic, "FMAXNM"), !eq(Mnemonic, "FMINNM")))>;
  foreach Mnemonic = ["FABS", "FNEG", "FSQRT", "FRINTN", "FRINTP",
                       "FRINTM", "FRINTZ", "FRINTA", "FRINTX", "FRINTI",
                       "FRECPE", "FRSQRTE"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape), Bits, Lanes,
                        [Bits], [Lanes],
                        !or(!eq(Mnemonic, "FSQRT"), !eq(Mnemonic, "FRSQRTE"))>;
  def : SnippyFPNaNOp<!cast<Instruction>("FMOV" # Shape # "_ns"),
                      Bits, Lanes, [], []>;
  foreach Mnemonic = ["SCVTF", "UCVTF"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape),
                        Bits, Lanes, [], []>;
}

foreach Shape = ["v4i16", "v8i16", "v2i32", "v4i32", "v2i64"] in {
  defvar Bits = !cond(!eq(Shape, "v4i16"): 16, !eq(Shape, "v8i16"): 16,
                      !eq(Shape, "v2i64"): 64, true: 32);
  defvar Lanes = !cond(!eq(Shape, "v8i16"): 8, !eq(Shape, "v4i16"): 4,
                       !eq(Shape, "v4i32"): 4, true: 2);
  foreach Mnemonic = ["FMUL", "FMULX"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape # "_indexed"),
                        Bits, Lanes, [Bits, Bits], [Lanes, 1], true,
                        [0, 3, 0, 0]>;
  foreach Mnemonic = ["FMLA", "FMLS"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape # "_indexed"),
                        Bits, Lanes, [Bits, Bits, Bits], [Lanes, Lanes, 1],
                        true, [0, 0, 4, 0]>;
}

foreach Bits = [16, 32, 64] in {
  defvar Shape = "v1i" # Bits;
  foreach Mnemonic = ["FMUL", "FMULX"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape # "_indexed"),
                        Bits, 1, [Bits, Bits], [1, 1], true, [0, 3, 0, 0]>;
  foreach Mnemonic = ["FMLA", "FMLS"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape # "_indexed"),
                        Bits, 1, [Bits, Bits, Bits], [1, 1, 1], true,
                        [0, 0, 4, 0]>;
  foreach Mnemonic = ["FMULX", "FRECPS", "FRSQRTS"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Bits),
                        Bits, 1, [Bits, Bits], [1, 1], true>;
  foreach Mnemonic = ["FRECPE", "FRECPX", "FRSQRTE"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic #
                          !if(!eq(Bits, 16), "v1f16", Shape)),
                        Bits, 1, [Bits], [1], !eq(Mnemonic, "FRSQRTE")>;
  foreach Mnemonic = ["SCVTF", "UCVTF"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape),
                        Bits, 1, [], []>;
  foreach Mnemonic = ["FADDP", "FMAXP", "FMINP", "FMAXNMP", "FMINNMP"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # "v2i" # Bits # "p"),
                        Bits, 1, [Bits], [2], !eq(Mnemonic, "FADDP"),
                        [0, 0, 0, 0], 0, false, true>;
}

foreach Shape = ["v4i16v", "v8i16v", "v4i32v"] in {
  defvar Bits = !if(!eq(Shape, "v4i32v"), 32, 16);
  defvar Lanes = !if(!eq(Shape, "v8i16v"), 8, 4);
  foreach Mnemonic = ["FMAXV", "FMINV", "FMAXNMV", "FMINNMV"] in
    def : SnippyFPNaNOp<!cast<Instruction>(Mnemonic # Shape),
                        Bits, 1, [Bits], [Lanes], false,
                        [0, 0, 0, 0], 0, false, true>;
}

def : SnippyFPNaNOp<FCVTLv2i32, 64, 2, [32], [2]>;
def : SnippyFPNaNOp<FCVTLv4i32, 64, 2, [32], [2], false,
                    [0, 0, 0, 0], 0, false, false, [2, 0, 0, 0]>;
def : SnippyFPNaNOp<FCVTLv4i16, 32, 4, [16], [4]>;
def : SnippyFPNaNOp<FCVTLv8i16, 32, 4, [16], [4], false,
                    [0, 0, 0, 0], 0, false, false, [4, 0, 0, 0]>;
def : SnippyFPNaNOp<FCVTNv2i32, 32, 2, [64], [2]>;
def : SnippyFPNaNOp<FCVTNv4i32, 32, 2, [0, 64], [0, 2], false,
                    [0, 0, 0, 0], 2, false>;
def : SnippyFPNaNOp<FCVTNv4i16, 16, 4, [32], [4]>;
def : SnippyFPNaNOp<FCVTNv8i16, 16, 4, [0, 32], [0, 4], false,
                    [0, 0, 0, 0], 4, false>;
def : SnippyFPNaNOp<FCVTXNv1i64, 32, 1, [64], [1]>;
def : SnippyFPNaNOp<FCVTXNv2f32, 32, 2, [64], [2]>;
def : SnippyFPNaNOp<FCVTXNv4f32, 32, 2, [0, 64], [0, 2], false,
                    [0, 0, 0, 0], 2, false>;
