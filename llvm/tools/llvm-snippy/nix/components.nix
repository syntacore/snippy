{
  lib,
  sources,
  self, # This is the scope fixpoint.
  withRVMI ? true,
  ...
}:

let
  inherit (self) callPackage;
in

# Avoid fetching model scopes for generation-only builds.
(import ./scope.nix { inherit callPackage withRVMI; }) // lib.mergeAttrsList (
  lib.map (path: import path { inherit callPackage; }) (lib.optionals withRVMI [
    (/. + (builtins.unsafeDiscardStringContext sources.rvmi) + "/nix/scope.nix")
    (/. + (builtins.unsafeDiscardStringContext sources.riscv-isa-sim) + "/nix/scope.nix")
    (/. + (builtins.unsafeDiscardStringContext sources.whisper) + "/nix/scope.nix")
  ])
)
