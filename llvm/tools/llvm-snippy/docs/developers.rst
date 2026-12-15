:orphan:

.. only:: builder_html

   .. contents::

Snippy Developer Guide
######################

Overview
========

Snippy follows LLVM's development conventions:

* `Contributing to LLVM <https://llvm.org/docs/Contributing.html>`_ and the
  `LLVM Developer Policy <https://llvm.org/docs/DeveloperPolicy.html>`_ for
  preparing and reviewing changes.

* `LLVM Coding Standards <https://llvm.org/docs/CodingStandards.html>`_ for
  code style.

* `LLVM Testing Infrastructure Guide
  <https://llvm.org/docs/TestingGuide.html>`_ for lit and FileCheck.

This guide covers Snippy-specific conventions.

.. _writing-yaml-lit-tests:

Writing YAML lit tests
======================

Snippy uses GoogleTest for C++ unit tests and LLVM lit for integration tests.

A YAML lit test contains a Snippy layout and test directives in YAML comments.
Lit runs the ``RUN`` commands, and `FileCheck
<https://llvm.org/docs/CommandGuide/FileCheck.html>`_ matches ``CHECK`` patterns
against diagnostics, dumps, or any output from other tools.

Apply the following rules to new tests and the parts you edit.

Test layout
-----------

* Preserve coverage and avoid unrelated reformatting.

* Put tests under the relevant feature in ``llvm/test/tools/llvm-snippy``.

* Keep input files in the separate ``Inputs`` folder.

* Use ``# COM:`` to explain what the test verifies, such as which instruction
  should be generated or why Snippy should report an error.

* Put lit directives such as ``REQUIRES`` and ``UNSUPPORTED`` at the top.
  Leave a blank line before the first ``RUN`` directive.

* Put YAML after the ``RUN`` directives and ``CHECK`` directives at the end
  by default. Move a block of ``CHECK`` directives next to the corresponding
  ``RUN`` commands if that makes the test easier to read.

* Separate independent groups of ``RUN`` directives with a blank line. Keep
  a command that writes a temporary file next to the command that checks it.

* When checks differ across runs, use descriptive `FileCheck prefixes
  <https://llvm.org/docs/CommandGuide/FileCheck.html#the-filecheck-check-prefixes-option>`_
  and share checks where possible.

Complete example:

.. code-block:: yaml

   # COM: Check that the generated snippet contains LUI.

   # RUN: llvm-snippy %s | FileCheck %s

   include:
     - ../Inputs/sections.yaml

   options:
     mtriple: riscv64
     march: rv64i
     num-instrs: 1
     dump-mf: on

   histogram:
     - [LUI, 1.0]

   # CHECK: $x{{[0-9]+}} = LUI

The included ``Inputs/sections.yaml`` file contains:

.. code-block:: yaml

   sections:
     - name:   1
       VMA:    0x210000
       SIZE:   0x100000
       LMA:    0x210000
       ACCESS: rx
     - name:   2
       VMA:    0x100000
       SIZE:   0x100000
       LMA:    0x100000
       ACCESS: rw

YAML inputs and options
-----------------------

* Keep test-specific data inline.

* Reuse existing input files without changing them if possible
  (e.g. your tests needs any section descriptions, not specific one).

* Use ``include:`` for fixed sublayouts. Paths are relative to the main layout
  by default; includes cannot nest. See :ref:`Sublayouts <_sublayouts>`.

* Pass a sublayout as a separate file on the command line if different
  ``RUN`` commands need different files.

* Put shared settings in ``options:``. Snippy reads options only from the
  first positional layout. Do not reorder layouts just to move options.

* Keep options on the command line if they vary by run or use substitutions.

* Snippy reports an error if an option is set both in YAML and on the command
  line, even through an alias or when lit adds the flag (e.g. ``-seed``).

* Do not set ``-seed`` unless the test specifically checks seed
  handling or reproducibility. Let lit supply it.

* Use ``on`` / ``off`` in YAML and ``-opt`` / ``-opt=false`` on the CLI.

Writing RUN lines
-----------------

* Use separate ``RUN`` directives instead of ``&&``. Keep each pipeline in
  a single command, using continuations if needed.

* Use ``%s`` for the test file, ``%S`` for its directory, and ``%t`` with
  distinct suffixes for temporary files that must coexist.

* The ``llvm-snippy`` substitution supplies ``-o %t``. Keep explicit ``-o``
  when naming matters or a later command uses an artifact named from that
  basename (``.elf``, ``.ld``, ``.ldargs``, etc.).

* Keep commands on one line if they fit in 80 columns, counting the
  ``# RUN:`` prefix, spaces, and any trailing ``\``.

* Use a trailing ``\`` only when the command continues on the next
  ``RUN`` line. Lit joins the lines before running them.

* Indent wrapped arguments by four extra spaces after ``# RUN:``.
  Keep each option or redirection together with its value or target.

* When wrapping a pipeline, start each utility on a new ``RUN`` line with
  the pipe that feeds it. Keep the ``FileCheck`` invocation on one line if
  it fits.

Example:

.. code-block:: yaml

   # RUN: llvm-snippy %s -o=%t -mtriple=riscv64 -march=rv64i -num-instrs=1 \
   # RUN:     -entry-point=test_code
   # RUN: llvm-objdump --disassembler-options=no-aliases \
   # RUN:     --disassemble --section=.snippy.1.rx %t.elf \
   # RUN: | FileCheck %s --check-prefix=DISASSEMBLY

   # DISASSEMBLY: lui

Checking output
---------------

* Prefer using ``-dump-mf`` to check generated instructions. In rare cases it's
  necessary to use ``llvm-objdump`` or ``llvm-readelf`` to read ELF contents.

* Pipe stdout directly to ``FileCheck`` with ``|``. Use ``|&`` when the
  check needs stderr, for example when checking an error diagnostic.

* Check a text file directly with ``FileCheck %s --input-file=%t.suffix``.

* Avoid using ``cat``. However, it can be useful to share captured variables across
  different files. In the example below, ``START_PC`` is captured from the register
  dump and then matched against the Spike execution.

  .. code-block:: yaml

     # REQUIRES: riscv-snippy-model-spike

     # RUN: llvm-snippy %s -dump-initial-registers-yaml=%t.regs.yaml \
     # RUN:     -trace-log=%t.log
     # RUN: cat %t.regs.yaml %t.log | FileCheck %s

     # CHECK: - [ PC, 0x[[START_PC:[0-9a-f]{16}]] ]
     # CHECK: 0x[[START_PC]] (0x

* For expected failures, use ``not llvm-snippy`` and check the specific
  diagnostic.

* Match enough of the instruction to identify the opcode and registers
  unambiguously. For example, use additional ``,`` at the end of ``= ADD $x1,``
  to avoid matching ``= ADD $x10``.

* Don't add FileCheck debugging flags such as ``--dump-input=always``.

Example of a register dump check:

.. code-block:: yaml

   # REQUIRES: riscv-snippy-model-any

   # COM: Check that the initial register dump contains a zero X0 value.

   # RUN: llvm-snippy %s -dump-initial-registers-yaml=%t.regs.yaml
   # RUN: FileCheck %s --input-file=%t.regs.yaml

   # CHECK: registers:
   # CHECK-NEXT: - [ X0, 0x0000000000000000 ]

Example of a diagnostic check:

.. code-block:: yaml

   # COM: Check that unknown layout options are rejected.

   # RUN: not llvm-snippy %s |& FileCheck %s

   options:
     mtriple: riscv64
     my-unknown-option: on

   # CHECK: error: Unknown option "my-unknown-option" was specified in YAML

Models, seeds, and validation
-----------------------------

Snippy is a randomized snippy generator so we try testing it properly on several
``-seed`` and ``-model-plugin`` values. Special matrix runner
(llvm/test/tools/llvm-snippy/lit_matrix_format.py) is used to handle this selection.
This is why it is generally not advised specifying these options by-hand.

**Model selection:**

Use at most one model selector in ``REQUIRES``. Naming two simulators this
way is a conflict.

* No selector: the full matrix runs both with all enabled simulators and without one.
  Use this for model-independent tests.

* ``REQUIRES: riscv-snippy-model-any``: simulators only. Add
  ``UNSUPPORTED: riscv-snippy-model-<name>`` for each simulator to exclude it.

* ``REQUIRES: riscv-snippy-model-<name>``: one simulator.

* ``REQUIRES: riscv-snippy-model-None``: no simulator.

* ``REQUIRES: skip-snippy-model-mixin``: select models explicitly with
  Snippy's ``--model-plugin`` option, for example to compare two simulators.
  Check that the required models are available. Lit still sets the seed.

* Do not override lit's model with ``--model-plugin``. Replace explicit model
  options with a selector only if it preserves each run's model. For example,
  if every run uses ``--model-plugin=spike``, use:

  .. code-block:: yaml

     # REQUIRES: riscv-snippy-model-spike

     # RUN: llvm-snippy %s

* Require ``riscv-snippy-model-callbacks`` if the test needs simulator
  callbacks.

**Seeds:**

* Constrain the layout and histogram so the test exercises the intended case
  across seeds. The same seed can produce different code across Snippy
  versions.

* Let lit choose the seed unless the test specifically checks seed handling
  or reproducibility.


Running lit tests
=================

Use ``llvm-lit`` from your configured LLVM build after building Snippy and the
LLVM test tools. Pass one or more test files or directories. From the repository
root, assuming the build directory is ``build``:

.. code-block:: sh

   build/bin/llvm-lit llvm/test/tools/llvm-snippy

See ``llvm-lit --help`` or the `lit command guide
<https://llvm.org/docs/CommandGuide/lit.html>`_ for standard lit options.

By default, lit runs one configuration per supported test. To enable the
Snippy seed matrix, set at least one of these lit parameters:

* ``-Dsnippy-seeds-num-None=N`` for runs without a simulator or when a test
  selects its own models with ``skip-snippy-model-mixin``.

* ``-Dsnippy-seeds-num-spike=N`` for Spike.

* ``-Dsnippy-seeds-num-whisper=N`` for Whisper.

In matrix mode, unspecified counts default to five.

You can pass lit parameters directly or put them in ``LIT_OPTS``. For example,
run a single test with one seed per model and one without a simulator:

.. code-block:: sh

   LIT_OPTS="-Dsnippy-seeds-num-None=1 -Dsnippy-seeds-num-spike=1 \
     -Dsnippy-seeds-num-whisper=1" build/bin/llvm-lit -v \
     llvm/test/tools/llvm-snippy/elf/elf-extension.yaml
