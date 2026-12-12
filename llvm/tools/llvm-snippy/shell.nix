# The dev shell definitions for nix-shell or nix develop -f shell.nix

{
  stdenvAttrPath ? "stdenv",
  withRVMI ? true,
}:

let
  scope = import ./default.nix { inherit stdenvAttrPath withRVMI; };
  # (sic)
  pkgs = scope.callPackage ({ pkgs }: pkgs) { };
in

scope.llvm-snippy.overrideAttrs (
  finalAttrs: prevAttrs: {
    src = null; # So that we don't copy sources to store.
    preCheck = ""; # Not needed for local development
    nativeBuildInputs =
      prevAttrs.nativeBuildInputs
      ++ (with pkgs; [
        # Whatever other dependencies you might want in the devshell.
        npins
      ]);
  }
)
