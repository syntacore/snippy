"""Check unavailable models in both smoke and full-matrix runs."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
sys.path.insert(0, str(Path(__file__).resolve().parents[5] / "utils" / "lit"))
import lit.Test
from lit_matrix_format import MatrixShTest

for single_run in (False, True):
    matrix = MatrixShTest(
        seeds_per_model={"None": [1], "": [1], "spike": [1]},
        simulators_allowed=False,
        single_run=single_run,
    )
    for requirement in ("riscv-snippy-model-spike", "riscv-snippy-model-whisper"):
        result = matrix._build_configs(matrix._classify(requirement), False, set())
        assert result.code == lit.Test.UNSUPPORTED
    assert not matrix._build_configs(
        matrix._classify("riscv-snippy-model-any"), False, set()
    )
    assert not matrix._build_configs(None, True, set())
    assert [c.model for c in matrix._build_configs(None, False, set())] == ["None"]

    enabled = MatrixShTest(
        seeds_per_model={"None": [1], "spike": [1, 2]}, single_run=single_run
    )
    configs = enabled._build_configs(
        enabled._classify("riscv-snippy-model-spike"), False, set()
    )
    assert [c.seed for c in configs] == ([1] if single_run else [1, 2])
