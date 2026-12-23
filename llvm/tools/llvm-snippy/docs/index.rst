.. only:: builder_html or builder_simplepdf

  .. |nbsp| unicode:: 0xA0
     :trim:

  .. contents::

.. rst-class:: break_before

Snippy Documentation (|release|)
################################

Overview
========

LLVM-snippy is a random test generator (RTG) based on LLVM. It currently
supports RISC-V and AArch64 (experimental) but can potentially support any target.

LLVM-snippy generates snippets |nbsp| -- |nbsp| sequences of randomly selected
machine instructions with randomly selected registers, immediates, and other
attributes that you configure via `histograms <#histogram>`__ and organize via
`sections <#sections>`__.

.. only:: builder_html

   See the :doc:`developers` for contribution and test-writing conventions.

.. important::

   The examples in this guide are currently for RISC-V only, even for
   the features that are target-independent. We will be adding more
   examples once more targets become available.

.. _`_disclaimers_on_versioning`:

Disclaimers on Versioning
-------------------------

LLVM-snippy versioning works as follows:

-  Settings that are compatible with one minor version are always
   compatible with any other minor version. For example, any configuration
   that works in 1.3, will work in 1.7, and any newer 1.x version.

-  The same snippy version with the configuration that has the same seed
   value for one platform works for any other platform. For example, any
   configuration for snippy 1.7 and ``seed=42`` will generate the same
   snippet on Ubuntu and CentOS.

-  Different snippy versions for the same seed value do not generate the
   same snippet. For example, the same configuration with ``seed=42`` will
   generate different snippets for snippy 1.3 and 1.7.

.. important::

   No ISG is a ready-to-use verification solution. Implementing any
   solution requires additional work.

.. _`_input`:

Input
-----

You run snippy using one or more YAML configuration files you
provide. In the configuration file(s), you specify:

-  Memory sections available for read, read/write, and read/execute access

-  Histogram of instruction probabilities

-  Memory access

-  Branches

-  Options

-  Initial state

If you run snippy with more than one YAML file, it concatenates all
specified and included files and parses it as a single YAML document.
As snippy`s configuration consists of several top-level YAML keys, each of
them must not appear more than once across all input files.

.. note::

  You can print the resulting "preprocessed" configuration using the ``-E`` option.

.. _`_output`:

Output
------

The snippy output includes:

-  An ``.elf`` file with a generated snippet. The file name is specified via the
   ``-o`` option. Default is the name of your configuration file with the ".elf"
   suffix appended. For more information, see `Type of Output .elf File`_.

-  An optional execution trace of the generated snippet. The trace is only
   generated if a simulator model was provided. You can specify the file
   to output trace with the ``-trace-log`` option. Default is ``stdout``.

-  A `generated linker script`_ file. The file name
   equals the name of the generated ELF file with the ".elf" suffix
   replaced with ".ld". It is required, for example, for `global constants`_.

-  An optional `selfcheck annotation file`_.
   The file name matches the name of the generated ELF file,
   but with the ".elf" suffix replaced by ".selfcheck.yaml".

-  Dump of the registers state after execution. To produce the register
   state, use the ``--dump-registers-yaml`` option. See
   `Final Registers State <#final-registers-state>`__.

-  Dump of the registers state before execution. To produce the
   register state, use the ``--dump-initial-registers-yaml`` option.
   See `Dumping Initial
   Registers State <#dumping-initial-registers-state>`__.

Processor Models
----------------

Snippy supports the following processor models:

+-----------------+-----------------+
| generic-rv32    | generic-rv64    |
+-----------------+-----------------+


Running Snippy
==============

You run snippy using one of the following as arguments:

-  A single YAML file. This approach is preferred. You specify all
   configuration details in one file and use it as a single argument to
   run snippy on without having to provide numerous settings via the
   command line.

-  Two or more YAML files. When running, snippy merges the data from the
   files together and uses the resulting configuration as the layout for
   your output snippet.

You can see all available snippy parameters and options in the embedded
help. To open it, run:

::

   llvm-snippy --help

To run snippy:

1. Create one or more configuration files with all required data in
   the snippy root directory. The mandatory keys of a snippy
   configuration are `sections <#sections>`__ and
   `histogram <#histogram>`__.

2. `Add the "options" key with the options to run snippy on <#adding-options>`__.

3. Run the configuration file(s):

   ::

      llvm-snippy <config>.yaml

   where ``<config>`` is the name of the configuration file you created.
   If you have more than one configuration file you want to run, list
   them as follows:

   ::

      llvm-snippy <config1>.yaml <config2>.yaml <config3>.yaml

4. If necessary, `print the output <#printing-snippy-output>`__.

.. _`_adding_options`:

Adding Options
--------------

Specify `options <#options>`__ to run snippy on in the
configuration file(s) under the ``options`` key. Though the ``options``
key is not mandatory, if you decide to add them, the preferred approach
is to have them all in one place.

Alternatively, you can specify the options via the command line when
running snippy, though it is a less-preferred approach. As with several
configuration files, if you provide several command-line options, snippy
then combines them and adds them to the resulting configuration. For example:

::

   llvm-snippy <options_part1> <file1>.yaml <options_part2> <file2>.yaml

.. important::

   The syntax of specifying options in a YAML file and in the command
   line is different. Since the preferred approach is to provide options
   via a configuration file, all examples in this guide present the
   respective format. However, for some options, the guide provides
   examples of both approaches.

For the details on the options and how you can specify them, refer to
the `respective section <#options>`__ of this guide.

.. _`_limitations`:

Limitations
~~~~~~~~~~~

-  You cannot specify the same option in the command line and in YAML.
   Specifying an option via a YAML file is preferred.

-  You cannot specify an option more than once in a YAML file.

.. _`_printing_snippy_output`:

Printing Snippy Output
~~~~~~~~~~~~~~~~~~~~~~

If you want to verify that everything is correct and the way you want it to
be, you can dump the resulting snippy configuration after it is
pre-processed using the following command-line option:

::

   llvm-snippy <config1>.yaml <config2>.yaml <config3>.yaml -E

.. _`_yaml_layout`:

YAML Layout
===========

.. important::

   As described in the `Running Snippy <#running-snippy>`__ chapter,
   the configuration you run through snippy can consist of one or more
   YAML files. For clarity, in the further chapters of this guide, we
   use the term **(configuration) layout** to describe the resulting
   layout of the configuration, regardless of whether you provide it via
   one or several YAML files.

The configuration layout must have the following mandatory keys:

-  `sections <#sections>`__ with at least one RX section and one RW
   section.

-  `histogram <#histogram>`__ with at least one instruction.

You can specify the keys directly or via includes, but all keys of the
configuration must be unique. For the details on includes, refer to
`Sublayouts <#sublayouts>`__.

.. _`_layout_example`:

Layout Example
--------------

Following is an example of a configuration layout that contains:

-  Mandatory ``sections`` and ``histogram`` keys

-  Optional ``options`` key

.. code:: yaml

   sections:
       - name:      1
         VMA:       0x10000
         SIZE:      0x10000
         LMA:       0x10000
         ACCESS:    rx
         PHDR:      'header1'
       - name:      2
         VMA:       0x20000
         SIZE:      0x200
         LMA:       0x20000
         ACCESS:    rw
         PHDR:      'header2'

   histogram:
       - [ADD, 1.0]
       - [ADDI, 1.0]
       - [SUB, 1.0]
       - [SRA, 1.0]
       - [SRAI, 1.0]
       - [SRL, 1.0]
       - [SRLI, 1.0]
       - [SLL, 1.0]
       - [SLLI, 1.0]
       - [AND, 1.0]
       - [ANDI, 1.0]
       - [OR, 1.0]
       - [ORI, 1.0]
       - [XOR, 1.0]
       - [XORI, 1.0]
       - [LW, 10.0]
       - [SW, 10.0]

   options:
       mtriple: "riscv64"
       mcpu: generic-rv64
       march: "rv64ifc_zifencei"
       trace-log: trace.log
       model-plugin: spike

You may try ``layout-example.yaml`` from examples on GitHub or from the ``yml/`` and
``share/examples/`` folders of this release, and disassemble to see the
generated snippet.

::

   llvm-snippy --num-instrs=1000 --seed=1 yml/layout-example.yaml \
      -o layout-example-1000.elf
   objdump -d layout-example-1000.elf >& layout-example-1000.dis

As set by the ``rx`` and ``rw`` access parameters of ``sections``, snippy will
write the code to section ``1``, and loads/stores will go to/from section
``2``.

Always specify the seed for reproducibility. If you do not, snippy will
show you which one was used.

In this example, ``options`` are:

.. _`-mtriple`:

**-mtriple**

Target architecture specification, mandatory. Snippy is potentially
multi-target. In future releases, snippy will support a number of architecture
specifications (x86, ARM, etc).

The syntax of triple matches the one used in LLVM.
For more information, see:

*  `LLVM Language Reference Manual
   <https://llvm.org/docs/LangRef.html#target-triple>`_
*  `LLVM User Guide for RISC-V Target - Base ISAs
   <https://llvm.org/docs/RISCVUsage.html#base-isas>`_


**-mcpu**

CPU model. If empty, snippy auto-detects it.

**-march**

The *ISA string* that specifies the architecture for which to generate code.
The value must be in lowercase.
See the `Supported Architectures`_ section for more information.

Alternatively, instead of ``march``, you can use the
``mattr`` option: in the case of the example above,
it is ``+f,+c,+zifencei``.

**-mattr**

Indicates which attributes to include (``+``) or exclude (``-``). For example:

-  If you want to exclude RISC-V atomics, use ``-mattr=-a``.

-  If you want to include RISC-V vector instructions (the V extension), use ``-mattr=+v``.


**-model-plugin**

Hardware model plugin you want to use. Available values:

-  ``None`` (default) |nbsp| -- |nbsp| Disables snippet execution on
   a model.
-  ``spike``, ``<PATH>/riscv-spike-plugin.so``, or
   ``riscv-spike-plugin.so`` (preferred).
-  ``whisper``, ``<PATH>/riscv-whisper-plugin.so``, or
   ``riscv-whisper-plugin.so`` (preferred).

Where ``<PATH>`` is the parent directory of the llvm-snippy executable.

.. _`-num-instrs`:

**-num-instrs**

Number of instructions to generate. The resulting
snippet contains more instructions due to the
supporting ones.

To generate a full section, use the
``-num-instrs=all`` option |nbsp| -- |nbsp| it fills the executable
section with instructions and generates them until
the target executable section is full.

::

   llvm-snippy --num-instrs=all --seed=1 layout-example.yaml \
      -o layout-example-all.elf
   objdump -d layout-example-all.elf >& layout-example-all.dis

.. important::
  You cannot use this mode with the following features:

  -  Branches

  -  Self-check

  -  Burst mode

  -  Histogram Patterns

**-seed**

Seed for instruction generation. If you do not
provide this option, snippy picks a random value.

Snippy considers programs with the same options and
seeds as equal within the same version.

**-trace-log**
Execution trace: standard output (stdout) is
redirected to the ``snippy.trace`` file.

Redirection is shell-dependent and optional. If not
redirected, a console output is provided. Trace format
depends on the model plugin you use. For more details,
refer to `Execution Log <#execution-log>`__. The
execution trace is omitted if no-model is specified.


You can find various layout example files in the ``./yml`` directory and
use them as templates for your configurations.

.. _`_top_level_layout_keys`:

Top-Level Layout Keys
---------------------

Top-level keys provide all configuration parameters for your snippy run.

Although you can run snippy on more than one YAML file, you cannot
divide the same top-level key into more than one YAML file or have the
same top-level key in several files. For example, if you provide the
``sections`` configuration in more than one file, snippy will only take
the configuration from the first file in the run, and will ignore any
other mentions of ``sections``.

Top-level keys cover the following YAML configurations:

-  `Basic configuration <#basic-configuration>`__

-  `Memory configuration <#memory-configuration>`__

-  `Advanced configuration <#advanced-configuration>`__

You select the keys depending on how complex you want your YAML
configuration for snippy to be.

.. _`_sublayouts`:

Sublayouts
----------

You can also use sublayouts with the ``include`` key in your YAML
configuration file or via the command line. For example:

.. code:: yaml

   include:
   - sublayout-sections.yaml

   options:
     mtriple: riscv64
     mcpu: generic-rv64
     march: "rv64g"
     num-instrs: 1000

   histogram:
     - [FMUL_D, 1.0]

All keys of the configuration must be unique. Therefore, you need to
verify that your sublayouts do not duplicate the keys you provide otherwise.
For example, if you provide ``sections`` and ``histogram`` in a "main"
configuration file, you cannot have the same keys in any sublayout files
that you use with this configuration.

Snippy adds a relative path to the "main" layout to all its includes. To
add an extra directory to look for include files in, use the
``--layout-include-dir`` option. You can specify this option more than
once for different directories.

.. important::

   If you use the same opcode more than once in ``histogram``, the
   program displays a warning but does not stop processing. In such
   a case, snippy takes the required relative weight from the last
   mentioned place (i.e., from the last sublayout file that contains
   this opcode).

   If you use the same ``section`` more than once or if they intersect,
   the program reports an error and stops the processing.

.. _`_contents_of_sublayouts`:

Contents of Sublayouts
~~~~~~~~~~~~~~~~~~~~~~

A sublayout file can include:

-  Both ``sections`` and ``histogram``.

   .. container:: formalpara-title

      **Example of layout-toplevel.yaml:**

   ::

      include:
        - sublayout-hist.yaml
        - sublayout-sections.yaml

-  Only ``sections``.

   .. container:: formalpara-title

      **Example of sublayout-sections.yaml:**

   ::

      sections:
        - name:      1
          VMA:       0x210000
          SIZE:      0x100000
          LMA:       0x210000
          ACCESS:    rx
        - name:      2
          VMA:       0x100000
          SIZE:      0x100000
          LMA:       0x100000
          ACCESS:    rw

-  Only ``histogram``.

   .. container:: formalpara-title

      **Example of sublayout-hist.yaml:**

   ::

      histogram:
          - [ADD, 1.0]
          - [ADDI, 1.0]
          - [SUB, 1.0]
          - [SRA, 1.0]
          - [SRAI, 1.0]
          - [SRL, 1.0]
          - [SRLI, 1.0]
          - [SLL, 1.0]
          - [SLLI, 1.0]
          - [AND, 1.0]
          - [ANDI, 1.0]
          - [OR, 1.0]
          - [ORI, 1.0]
          - [XOR, 1.0]
          - [XORI, 1.0]
          - [LW, 10.0]
          - [SW, 10.0]

.. _`_running_snippy_with_sublayouts`:

Running Snippy with Sublayouts
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. note::

   For presentation purposes, the step below assumes that:

   1. The name of the main layout file you provide is ``main.yaml``.

   2. The ``main.yaml`` file contains all necessary options, so you
      do not need to provide them via the command line.

   3. You want to use ``memory.yaml`` that comes with the snippy package
      as a sublayout for the memory scheme.

In the snippy root directory, run:

::

   ./llvm-snippy main.yaml ./yml/memory.yaml

.. _`_basic_configuration`:

Basic Configuration
===================

The mandatory keys of a basic configuration for snippy are
`sections <#sections>`__ and `histogram <#histogram>`__.
Additionally, as a part of your basic configuration for snippy, you can
provide details for `immediate histograms <#immediate-histograms>`__
and `FPU <#fpu-configuration>`__.

.. _`_sections`:

Sections
--------

The ``sections`` key provides a list of sections for the output file
with the following details for each entry:

-  ``name`` |nbsp| -- |nbsp| Section number (in previous versions ``no``, currently disabled)

-  ``VMA`` |nbsp| -- |nbsp| Virtual memory address

-  ``SIZE`` |nbsp| -- |nbsp| Section size

-  ``LMA`` |nbsp| -- |nbsp| Load memory address

-  ``ACCESS`` |nbsp| -- |nbsp| Access type indication (``r``, ``rx``, ``rw``, ``rwx``)

   Each RW section uses a default memory scheme (aligned): each
   entire section is addressed aligned with the subtarget information.

   You can use different memory access schemes for different sections
   within a single layout |nbsp| -- |nbsp| in this case, you need to provide additional
   memory schemes. For the details, refer to `Memory
   Scheme <#memory-scheme>`__.

   If present, snippy places the code in the executable sections.

   .. important::

      In future releases, RWX will be used for self-modifying code
      (SMC). We **strongly recommend** switching to RW + RX for all
      non-SMC cases.

-  ``PHDR`` (optional) |nbsp| -- |nbsp| Program header you assign to the current
   section. Program headers (or segments) describe how the program must
   be loaded into memory and help distinguish between sections (for
   example, sections with the same access type).

   You can provide the value for ``PHDR`` in two ways:

   -  Manually for each section in the layout.

   -  Using the ``-enable-phdrs-definition`` setting. If you set it to
      ``true``, snippy defines all program headers that are used by
      the sections in the layout in the linker script.

      Regardless of how you provide the ``PHDR`` values, snippy outputs
      them into the resulting ELF file with the respective section
      information.

Histogram
---------

The ``histogram`` key specifies a list of opcodes that snippy
should generate and their relative weights (floating-point numbers).
A simple example of histogram:

.. code:: yaml

   histogram:
     - [ADDI, 1.0]
     - [LUI, 1.0]

Opcode mnemonics accepted by snippy may differ from the generally adopted ones.
In addition, snippy may introduce additional mnemonics (pseudoinstructions)
when these allow implementation of certain features or
improve the usability.
For details, refer to the following sections:

-  `Opcodes for Specific Architecture`_
-  `RISC-V Opcode Support Details`_

The ``histogram`` key supports regexes, for example:

.. code:: yaml

   histogram:
     - ["ADDI?", 1.0]
     - ["VSSEG.*E32_V", 1.0]
     - ["(VSSE16_V)|(VSSE32_V)", 1.0]
     - ["VSSE.*", 2.0]

..

   .. admonition:: Regex details

      When regex is used, snippy works
      *as if* all matching opcodes are present in the histogram,
      and their weights are the same as the regular expression weight.
      For example, the following two histograms are equivalent:

         .. code:: yaml

            histogram:
               ...
               - ["(VSSE16_V)|(VSSE32_V)", 5.5]
               ...

         .. code:: yaml

            histogram:
               ...
               - [VSSE16_V, 5.5]
               - [VSSE32_V, 5.5]
               ...

      If the same opcode matches several regexes,
      only the first match is in effect. Let’s consider the following example:

         .. code:: yaml

            histogram:
               ...
               - ["(VSSE16_V)|(VSSE32_V)", 0.1]
               - ["VSSE[0-9]+_V", 5.0]
               ...

         For the generic 64-bit RISC-V processor with V extension,
         the first regex textually matches two opcodes
         (``VSSE16_V`` and ``VSSE32_V``),
         and the second one matches four opcodes
         (``VSSE16_V``, ``VSSE32_V``, ``VSSE64_V`` and ``VSSE8_V``).
         However snippy works *as if* the second regex matches only
         ``VSSE64_V`` and ``VSSE8_V``, because ``VSSE16_V`` and ``VSSE32_V``
         already matched the first regex.
         The equivalent histogram:

         .. code:: yaml

            histogram:
               ...
               - [VSSE16_V, 0.1]
               - [VSSE32_V, 0.1]
               - [VSSE64_V, 5.0]
               - [VSSE8_V, 5.0]
               ...

In addition to opcodes, you can use *patterns* in the histogram. For example:

.. code:: yaml

   histogram:
     - [pattern: PatternName1, 1.0]
     - [pattern: PatternName2, 2.0]
     # Other opcodes
     - [ADDI, 1.0]
     - [LUI, 1.0]

A *pattern* expands to a sequence of machine instructions.
Patterns are explained in detail in the `Histogram Patterns`_ section.

.. _`histogram-patterns`:

Histogram Patterns
------------------
When used in a histogram, patterns are expanded into a sequence
of machine instructions.
Informally speaking, patterns provide means to generate
code that performs a specific, complex action,
adding a bit of randomization to taste,
and insert that code into the resulting snippet as a single, indivisable block.

Patterns are defined under the top-level ``histogram-patterns`` YAML key.

**Syntax of pattern definition:**

.. code:: yaml

   histogram-patterns:
      - <pattern-name>: <pattern-expression>
      - ...

**Basic definitions:**

-  The *pattern* is a named *pattern-expression*.

-  The *pattern-expression* is a valid sequence of *pattern-operands*
   and *pattern-operators* on them.

-  The available *pattern-operators* are described in the subsections below.

-  The *pattern-operand* is one of:

   -  a mnemonic of an opcode (note the `pattern opcode restrictions`_),
   -  a *pattern-name*, a name of some other, previously defined *pattern*,
   -  any valid *pattern-expression*, optionally enclosed in parentheses
      ``()``.

   The *pattern-operand* may also contain an optional *weight*.
   The weight is enclosed in square brackets ``[]`` and treated as a
   floating-point number.

   .. note::
      The default value of weight is 1.0.

The following example defines a pattern and then uses it in a histogram:

.. code:: yaml

   histogram-patterns:
      - LoadStore: "LD * SD"

   histogram:
      - [ADD, 1.0]
      - [SUB, 1.0]
      - [pattern: LoadStore, 1.0]

Pattern Operators
~~~~~~~~~~~~~~~~~

``|`` - The Probabilistic OR Pattern Operator
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Syntax:**
   *pattern-operand* |nbsp| |nbsp| ``|`` |nbsp| |nbsp| *pattern-operand*

The Probabilistic OR operator
performs random selection of either the left or right *pattern-operand*
according to their relative weights.

   .. admonition:: Example

      "``DIV | MUL``" expands to either ``DIV`` or ``MUL``,
      with equal probability.

Explicit weighting allows changing the relative probability.

   .. admonition:: Example of weighted operands in ``|``

      "``ADD [2.0] | SUB``" expands to either ``ADD`` or ``SUB``,
      with the probability of getting ``ADD`` being twice as high as ``SUB``.

``*`` - The Cartesian Product Pattern Operator
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Syntax:**
   *pattern-operand* |nbsp| |nbsp| ``*`` |nbsp| |nbsp| *pattern-operand*

The Cartesian Product operator
treats the left and right *pattern-operands* as sets of elements.
It operates *as if* a Cartesian product operator was applied to these sets,
producing an intermediate set of pairs, and then
one pair is randomly selected from the intermediate set.
The selected pair is what the operator expands to.

   .. admonition:: Simplest example

      "``ADD * SUB``" expands to the ``(ADD, SUB)`` code sequence.
      This is an example of generating a simple linear indivisible
      sequence of instructions.

   .. admonition:: Example

      "``(ADD | SUB) * (LD | SD)``" works *as if it were producing*
      the intermediate set of all possible two-instruction sequences,
      in which an opcode from the left OR expression
      is followed by an opcode from the right OR:

         ``{ (ADD, LD), (ADD, SD), (SUB, LD), (SUB, SD) }``

      One of these two-instruction sequences is then randomly selected
      for code generation.

When an operand is an expression or pattern that
contains a Probabilistic OR operator,
the weights of Probabilistic OR operands affect the result.

   .. admonition:: Example of using ``|`` with weighted operands

      "``(ADD [2.0] | SUB) * LD``" has the ``(ADD [2.0] | SUB)``
      Probabilistic OR expression as a left operand of ``*``.
      It is considered as a set of three elements ``{ADD, ADD, SUB}``,
      where ``ADD`` occurs twice because its weight is
      twice as big as weight of ``SUB``.
      The right operand of ``*`` is a set of one element ``{ LD }``.

      So the intermediate set of two-instruction sequences looks as follows:

         ``{ (ADD, LD), (ADD, LD), (SUB, LD) }``

      One of these sequences is then randomly selected for code generation.
      If pattern is expanded multiple times, then
      ``(ADD, LD)`` will be emitted twice as often as ``(SUB, LD)``.

The operand weights, if present, do not affect the result itself
(i.e. they do not affect how snippy selects a result from the
intermediate set), but they do determine the *result’s weight*.
The *result’s weight* is set to the product of the input operand weights.

The *result’s weight* only matters if the result is then used in
Probabilistic OR. It influences the random selection performed by Probabilistic OR.

   .. admonition:: Example of using weighted result of ``*`` in ``|``

      .. code:: yaml

         histogram-patterns:
         - P1: "ADD [2.0] * SUB [1.5]"
         - P2: "MUL [3.0] | P1 [4.0]"

      P2 expands to "``MUL [3.0] | (ADD * SUB) [12.0]``",
      where "12.0" is obtained as the product of weights from
      the *definition* of pattern P1 (2.0 * 1.5 = 3.0) which is then
      multiplied by the weight from *the use* of P1 (4.0) in P2,
      which finally gives 12.0.

      If used in a histogram, P2 would expand to
      either a single ``MUL`` or the ``(ADD, SUB)`` sequence.
      The former is 4 times less likely to be generated than the latter.

``^`` - The Repetition Pattern Operator
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Syntax:**
   *pattern-operand* |nbsp| |nbsp| ``^`` |nbsp| |nbsp| *integer-or-range*

The right operand should be an *integer* number or a colon-separated *range*
of two integers, enclosed in square brackets.
The following restrictions should be met:

- all numbers should be at least ``1``,
  except the the first number in *range*, which is also allowed to be ``0``,

- the second number in range should be greater or equal than the first one.

When the right operand is an integer ``N``, the operator works *as if* ``(N-1)``
repetitions of the Cartesian Product (``*``) were applied to the left operand.

   .. admonition:: Example

      "``ADD ^ 3``" is equivalent to an expression containing
      two Cartesian product operators "``(ADD * ADD * ADD)``",
      which expands to three consecutive ``ADD`` instructions.

When the right operand is a range, the difference is that
an integer ``N`` is first randomly selected from the range ``[L:M]``.
*This happens each time when the pattern is expanded.*
Then operator proceeds as described in the paragraph above,
except the case when selected ``N`` is ``0``:
if this happens, the ``^`` expression expands to nothing.

   .. admonition:: Example with range

      "``ADD ^ [2 : 3]``" is equivalent to either
      "``(ADD * ADD)``" or "``(ADD * ADD * ADD)``",
      and expands to either two or three consecutive ``ADD`` instructions.

   .. admonition:: Example with randomly disappearing hint instruction

      "``NTL_P1 ^ [0 : 1] * LD``" expands to either
      hint instruction and then load "``{NTL_P1, LD}``" or single load "``LD``".
      Approximately 50% of expansions would not have a hint.

Pattern-Expression Evaluation Order
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

During the evaluation of *pattern-expressions*,
sub-expressions are evaluated in order of their *precedence*.
A *pattern-operator* of higher precedence is evaluated before
a *pattern-operator* of lower precedence.

Operators of equal precedence are evaluated from left to right.

Parentheses can be used to change the evaluation order.

.. list-table::
   :header-rows: 1

   *  - Operator
      - Precedence
      - Priority
   *  - ``^``
      - 3
      - Highest
   *  - ``*``
      - 2
      -
   *  - ``|``
      - 1
      - Lowest

.. admonition:: Examples

   *  "``C | A * B``" |nbsp| -- |nbsp| the evaluation order is:
      first "``*``", then "``|``", i.e. *as if* the following parentheses
      are applied: "``C | (A * B)``".

   *  "``A * B | C``" |nbsp| -- |nbsp| the evaluation order is
      the same as in the previous example:
      first "``*``", then "``|``", i.e. "``(A * B) | C``".

   *  "``A * (B | C) * D``" |nbsp| -- |nbsp| the evaluation order is:
      first "``|``", then left-side "``*``", then right-side "``*``",
      i.e. "``(A * (B | C)) * D``".

   *  "``A * B | C ^ D``" |nbsp| -- |nbsp| the evaluation order is:
      first "``^``", then "``*``", then "``|``", i.e. "``(A * B) | (C ^ D)``".

Special Considerations
~~~~~~~~~~~~~~~~~~~~~~

Inactive Features
^^^^^^^^^^^^^^^^^

During pattern expansion,
an indivisible sequence of primary instructions is generated.
Thus, snippy never inserts **ancillary** instructions into these sequences.
Therefore:

.. important::

   The features that emit ancillary instructions,
   like `NaN Overwriting`_ and `Address Hazard Mode`_,
   are inactive in patterns.

Patterns are designed to generate instruction sequences
with as much user control as possible, including
how those sequences are randomized. Therefore:

.. note::

   The code blocks generated from patterns are
   insensitive to `Random scheduling`_.

Incompatible Features and Restrictions
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

.. important::

   Patterns are currently incompatible with the
   `-valuegram-operands-regs`_ option.

.. _`pattern opcode restrictions`:

.. important::

   The branch instructions cannot be used in patterns.

.. important::

   For vector patterns, at least one compatible RVV configuration must exist
   in `riscv-vector-unit`. See `Reachable Vector Configurations
   <#reachable-vector-configurations>`__ for details.


Possibility of Incomplete Pattern Expansion
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

The number of primary instructions to generate
is globally set via the `-num-instrs`_ option.
Exceeding this limit is an error.

On the other hand, an indivisible sequence of primary instructions is produced
during pattern expansion. The number of instructions generated depends on
the template definition and how Snippy randomizes it during generation.
Snippy does not evaluate it in advance.

Therefore, it is possible that
the code generated during pattern expansion
may exceed the global limit set via ``-num-instrs``,
which would lead to an error.

.. warning::

   In order to prevent the error described above,
   snippy stops code generation once the instruction limit is reached.
   As a result, the most recent expansion of pattern in the snippet
   may be incomplete.

Redefining Main Histogram
^^^^^^^^^^^^^^^^^^^^^^^^^

This feature is intended mostly for debugging and testing purposes,
but we hope the reader will find it useful for something else.
It allows replacing the contents of the main `Histogram`_
with a single pattern.

**CLI syntax:** ``--define-main-histogram=<pattern-name>``

Example:

   .. code:: yaml

      histogram-patterns:
         - LoadStore: "LD * SD"
      histogram:
         - [ADD, 1.0]
         - [SUB, 1.0]
         - [pattern: LoadStore, 1.0]

   By default, the mix of "``ADD``", "``SUB``", and "``(LD, SD)``" pairs
   is generated. If ``--define-main-histogram=LoadStore`` is provided,
   then the snippet will contain only "``(LD, SD)``" pairs.

Pattern Example with Explanation
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Lets look at a simple example of defining histogram patterns:

.. code:: yaml

    histogram-patterns:
      - AddMul: "ADD * MUL | ADD | MUL"
      - LoadStore: "LD * SD | SD * LD"
      - MultiHistogram: "AddMul ^ 2 | LoadStore * LUI"

In the example above:

-  The ``AddMul`` pattern can produce one of the following:

   - The "``ADD``, ``MUL``" sequence:

      .. code:: asm

         ADD r1, r2, r3
         MUL r4, r5, r6

   - Single ADD:

      .. code:: asm

         ADD r1, r2, r3

   - Single MUL:

      .. code:: asm

         MUL r1, r2, r3

-  Similarly, the ``LoadStore`` pattern can produce one of two sequences:

   - "``LD``, ``SD``":

      .. code:: asm

         LD r1, [r2]
         SD r3, [r4]

   - "``SD``, ``LD``":

      .. code:: asm

         SD r1, [r2]
         LD r3, [r4]

-  The ``MultiHistogram`` is defined using the two previous histograms
   and results in either two expansions of ``AddMul``, or
   the code emitted by ``LoadStore`` with an appended ``LUI`` instruction.
   Now it can be used in the main histogram like this:

   .. code:: yaml

      histogram:
      - [pattern: MultiHistogram, 1.0]

``histogram-patterns`` can also be given as a map, where ``patterns`` holds
the pattern definitions and one or more optional keys configure how the
patterns are generated. Currently the only such key is
``base-register-groups`` (see `_base_register_groups`_ for details), which
associates a set of base-register groups with the opcodes used inside the
patterns.

The ``base-register-groups`` of ``histogram-patterns`` lets you split the
opcodes used inside the patterns into groups. Opcodes from different groups are
never bound to the same base register, so each group can have its own base
register (and thus be served by a distinct memory scheme):

.. code:: yaml

   histogram-patterns:
     base-register-groups:
       - [CBO_INVAL, SW]
       - [LW]
     patterns:
       - Mixed: "CBO_INVAL * LW * SW | CBO_INVAL * SW"

Here ``CBO_INVAL`` and ``SW`` share a base-register group, while ``LW`` gets its
own, so ``LW`` can never use a base register bound to ``CBO_INVAL``/``SW`` (and
vice-versa). Opcodes used inside the patterns that are not listed in any
explicit group are merged into a single implicit group, just like for the burst
``base-register-groups``.

.. _`_immediate_histograms`:

Immediate Histograms
--------------------

In your layout, use the ``imm-hist`` key to specify which immediate
values to use for instructions and their probability. For example, you
can use it to generate load-from-load sequences.

You can specify:

-  General immediate histograms. For example:

   .. code:: yaml

      imm-hist:
        - [-1, 1.0]
        - [2, 1.0]
        - [3, 1.0]

-  Immediate histograms for each opcode or opcode regex pattern. For
   example:

   .. code:: yaml

      imm-hist:
        opcodes:
          - "ADDI":
            - [1, 1.0]
            - [2, 1.0]
          - "ADDI?":
            - [3, 1.0]
          - ".+": uniform

   This example generates ADDI that matches the first
   ``"ADDI"`` regex, even though it also matches the next two
   entries (``"ADDI?"`` and ``".+"``), as it is the first one in the
   configuration that matches this particular opcode. This way, ADDI’s
   immediates with this configuration can only be either 1 or 2.

You can find sample layouts that include the ``imm-hist`` key for different
configurations in the ``./yml`` directory.

::

   ./llvm-snippy ./yml/layout-example.yaml -seed=1 ./yml/imm-hist.yaml

.. important::

   When using an immediate histogram with memory instructions, note that constant registers
   (such as x0 on RISC-V) will not be used as the base address register.

Opcodes for Specific Architecture
---------------------------------

To obtain the opcodes available for a certain architecture machine
description, use the ``--list-opcode-names`` CLI option:

   .. admonition:: Example for RISC-V

      .. code:: shell

         ./llvm-snippy -mtriple=riscv64 -mcpu=generic-rv64 \
            -march=rv64i --list-opcode-names

For information about possible arguments of ``-mtriple``,
i.e. supported *target-triples*,
please see the description of the `-mtriple`_ option.

The list of supported arguments of ``-mcpu``,
i.e. *processor-models*,
can be found in the `Processor Models`_ section.

For supported arguments of ``--march``,
i.e. *isa-strings*,
please see `Supported Architectures`_.

.. _`_fpu_configuration`:

FPU Configuration
-----------------

You can control settings for floating point unit (FPU) using the
``fpu-config`` key in your layout.


NaN Overwriting
~~~~~~~~~~~~~~~

By default, code generated by snippy makes most of the floating-point
values "at flight" to be NaNs due to randomization. That makes most of
the floating point operations very similar: their operands are very
likely to be a NaN value.

The NaN Overwriting feature is intended to reduce the number of NaNs thereby
increasing the diversity of floating-point operations results.

.. important::

   **RISC-V:** Currently, the NaN Overwriting feature
   does not track NaN values in vector registers and does not overwrite them,
   and thus it cannot control the results of Vector Floating-Point Instructions.

The settings for this feature are specified under the
``fpu-config.overwrite`` key. These settings define:

-  When NaN overwriting should happen (the ``mode`` and ``nan-rewrite-ratio`` keys),
-  What values should be used to overwrite NaNs
   (``range``, ``ieee-single.valuegram``, ``ieee-double.valuegram``)


See an example below (you can use it as a template for your own configuration).

.. container:: formalpara-title

   **./yml/fpu-config.yaml:**

.. code:: yaml

   fpu-config:
     overwrite:
       range:
         min: -9223372036854775808
         max: 9223372036854775807
         weight: 1.0
         rounding-mode: rup
       ieee-single:
         valuegram:
           - [0x7f800000, 1.0]
           - [0x80000000, 1.0]
           - type: bitrange
             min: 0x7f800000
             max: 0x80000000
             weight: 1.0
       ieee-double:
         valuegram:
           - [0x7ff8000000000000, 1.0]
           - [0x8000000000000000, 1.0]
           - type: bitrange
             min: 0x7ff8000000000000
             max: 0x8000000000000000
       mode: if-any-operand

where you define the ``overwrite`` settings by the following:

-  ``range``

   -  ``min``, ``max``, ``weight`` |nbsp| -- |nbsp| Specific range of the values to
      use. ``weight`` is optional and ``1.0`` by default.

   -  ``rounding-mode`` |nbsp| -- |nbsp| FPU rounding directions according to the IEEE
      standard. You can use both abbreviated options and their aliases:

      -  ``rup`` |nbsp| -- |nbsp| ``toward-positive``

      -  ``rdn`` |nbsp| -- |nbsp| ``toward-negative``

      -  ``rtz`` |nbsp| -- |nbsp| ``toward-zero``

      -  ``rne`` |nbsp| -- |nbsp| ``nearest-ties-to-even``

      -  ``rmm`` |nbsp| -- |nbsp| ``nearest-ties-to-away``

-  ``valuegram`` for ``ieee-single`` (single precision), ``ieee-double``
   (double precision), ``ieee-half`` (half precision, for ``zfh`` only).
   For the details on valuegrams, refer to the `Value Histogram
   (Valuegram) <#value-histogram-valuegram>`__ chapter.

-  ``mode`` |nbsp| -- |nbsp| Heuristic that determines which register is a NaN and must
   be overwritten. The following options are available:

   -  ``if-all-operands`` |nbsp| -- |nbsp| A register is considered a NaN if all of its
      input registers are potentially NaNs.

   -  ``if-any-operand`` |nbsp| -- |nbsp| A register is considered a NaN if any of its
      input registers are potentially NaNs.

   -  ``if-model-detected-nan`` |nbsp| -- |nbsp| The model plugin detected this
      register to be a NaN.

   -  ``disabled`` |nbsp| -- |nbsp| ``overwrite`` is disabled.

-  ``nan-rewrite-ratio`` |nbsp| -- |nbsp| Sets the proportion of allowed
   NaN values among all values in registers
   (proportions are tracked separately for each register class).
   This key is optional, default value is 0.

   Value 0 means that snippy does not allow NaNs in registers;
   snippy overwrites them immediately upon detection.
   Non-zero values extend the lifetime of NaNs, which increases the probability
   of "nontrivial" results of floating-point operations. For example, if
   ``nan-rewrite-ratio`` is 0.25, NaN overwriting happens if snippy
   detects that 8 or more registers (either single, double or half precision)
   contain NaNs (8 / 32 = 0.25).

   Normally, NaN overwriting is performed as soon as excessive NaNs are detected.
   However, there are special cases when NaN overwriting is delayed:

   *  When `Burst Mode`_ is used.
      Since burst groups cannot contain ancillary instructions *by definition*,
      the ancillary instructions that perform NaN overwriting can be inserted
      only after the complete group.

   *  When `Histogram Patterns`_ are used.
      The code generated from Cartesian products (``*``)
      and from Repetitions (``^``) is like burst groups,
      i.e. the produced sequences of primary instructions are indivisible.
      Therefore, NaN overwriting can happen only after these sequences.


.. _`_memory_configuration`:

Memory Configuration
====================

Memory configuration provides extensive features for describing the way
you want memory to be accessed, and includes keys for:

-  `Memory scheme <#memory-scheme>`__

-  `Burst mode <#burst-mode>`__


.. _memory-scheme:

Memory Scheme
-------------

A memory scheme is a mechanism that describes which memory addresses the
snippet can access. You provide the memory scheme in one of the
configuration files. Use the ``access-*`` keys (for example,
``access-ranges``, ``access-evictions``, ``access-addresses``) in your
YAML file to provide a memory scheme for your configuration. You can
also `combine your memory scheme into
groups <#memory-scheme-groups>`__.

You can use the files in ``./yml`` as templates for your memory scheme.
For example, use the ``memory-aligned.yaml`` file as an example of an
aligned access.

.. important::

   If you do not provide a memory scheme option, snippy generates memory
   accesses anywhere in an RW section specified by the layout.

.. _`_selecting_applicable_memory_schemes`:

Selecting Applicable Memory Schemes
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Snippy selects the applicable memory schemes to use based on the following
information that you provide:

-  Maximum size in bytes of each memory access |nbsp| -- |nbsp| how much you
   need the instruction to load (``access-size``).

   For example, a memory scheme has the access size set to ``2``, and
   you provide the following:

   -  ``LB`` (load, byte) |nbsp| -- |nbsp| Access size 1 byte

   -  ``LH`` (load, half-word) |nbsp| -- |nbsp| Access size 2 bytes

   -  ``LW`` (load, word) |nbsp| -- |nbsp| Access size 4 bytes

   -  ``LD`` (load, double word) |nbsp| -- |nbsp| Access size 8 bytes

   In this case, only the ``LB`` and ``LH`` instructions can use
   addresses from this memory scheme.

   For more details on the rules of vector instructions, refer to `RVV
   Instructions in Memory
   Schemes <#rvv-instructions-in-memory-schemes>`__.

-  Alignment. Although alignment is not a parameter of memory schemes, you
   must consider it when the instruction requires (for example,
   with ``riscv-disable-misaligned-access`` set to ``true``). In this
   case, addresses that are not aligned at least on the instruction
   access size will not be used.


.. _`_rvv_instructions_in_memory_schemes`:

RVV Instructions in Memory Schemes
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Vector instructions operate on a group of elements simultaneously.

Snippy supports the following memory-related vector instructions:

-  `Strided Load/Store <#strided-loadstore>`__

-  `Unit-Stride Load/Store <#unit-stride-loadstore>`__

-  `Indexed Load/Store (ordered and unordered) <#indexed-loadstore>`__

-  Whole Register Load/Store

Unit-stride, strided, and indexed instructions also support `segment
instructions <#segment-loadstore>`__.

For the details on different types of instructions, refer to the
`official RVV
specification <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#78-vector-loadstore-segment-instructions>`__.
Additionally,
`here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#72-vector-loadstore-addressing-modes>`__
you can find a description of how addressing works for all types of
instructions mentioned in this chapter.

.. important::

   RISC-V vector store instructions are able to perform several writes into
   the same memory location.
   When this happens, it leads to non-reproducible results in memory,
   which is usually undesirable.
   Snippy has a feature that prevents intersection of addresses
   in such instructions, see the
   `Avoiding Unordered Memory Accesses to the Same Addresses`_ section.

.. _strided-loadstore:

Strided Load/Store
^^^^^^^^^^^^^^^^^^

For the strided load/store instructions, snippy can use any memory
schemes that are applicable to the element the instruction works on. In
this case, snippy uses the algorithm described in `Selecting Applicable
Memory Schemes <#selecting-applicable-memory-schemes>`__ as for any
basic scalar instructions.

Snippy does not guarantee that a stride larger than the element size will
be chosen, even a stride equal to zero is possible by default. See
`Memory Strides <#memory-strides>`__ for details and to learn how to override this behavior.

For more details on strided instructions, refer
`here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#75-vector-strided-instructions>`__.

.. _unit-stride-loadstore:

Unit-Stride Load/Store
^^^^^^^^^^^^^^^^^^^^^^

Vector unit-stride operations access elements stored contiguously in
memory starting from the base effective address.

Thus, if VL is set to ``2`` and misaligned accesses are disabled,
instruction ``vle32.v`` (element size is 4 bytes) can access memory at
the following addresses: ``[0-3, 4-7]`` or ``[4-7, 8-11]``, etc.

Currently, snippy treats such memory accesses as one: if a unit-stride
instruction works on 4 elements with the size of ``4`` each, the
resulting access size is considered ``16`` (4x4). Then, snippy selects
the memory schemes that allow such access along with the rest of the
algorithm described in `Selecting Applicable Memory
Schemes <#selecting-applicable-memory-schemes>`__ with the alignment of
one element (``4``, not ``16``).

For more details on unit-stride instructions, refer
`here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#74-vector-unit-stride-instructions>`__.

.. _indexed-loadstore:

Indexed Load/Store
^^^^^^^^^^^^^^^^^^

Vector indexed operations add the contents of each element of the vector
offset operand to the base effective address to obtain the effective
address of each element. Any memory scheme that suits the restrictions
of an individual element of this instruction can be selected based on
the algorithm described in `Selecting Applicable Memory Schemes <#selecting-applicable-memory-schemes>`__.

For example, the base address is ``4``, and the selected scheme allows
accesses ``0``, ``2``, ``4``, ``6``, ``8``. Snippy tries to generate
offsets so that the base address + the offset equal ``0``, ``2``, ``4``,
``6``, ``8``. This way, for example, with the base address of ``4``, the
following offsets are applicable: ``-4``, ``-2``, ``0``, ``2``, etc.

.. note::

   Snippy does not guarantee that all offsets will differ.

For more details on indexed instructions, refer
`here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#76-vector-indexed-instructions>`__.

.. _`_segment_loadstore`:

Segment Load/Store
^^^^^^^^^^^^^^^^^^

Segment instructions only change the access size: in this case, snippy
selects the instruction based on the access size that depends on the
segment.

For more details on the segment instructions, refer
`here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#78-vector-loadstore-segment-instructions>`__.

.. _`_memory_strides`:

Memory Strides
~~~~~~~~~~~~~~

Snippy uses memory strides to increase the test randomization.

In the basic process, snippy:

1. Selects a memory scheme based on the information you specify. See
   more in `Selecting Applicable Memory
   Schemes <#selecting-applicable-memory-schemes>`__.

2. Generates a strided instruction |nbsp| -- |nbsp| an instruction that can navigate
   through the selected memory scheme with the stride you specify. Such
   instructions simultaneously access not one address, but several.

Use ``memory.yaml`` for a reference on a memory scheme with strides:

.. container:: formalpara-title

   **memory.yaml (example):**

::

   access-ranges:
       - start: 0x80002000
         size: 0x1000
         stride: 16
         first-offset: 1
         last-offset: 2
         max-past-last-offset: 2
         access-size: 4
         weight: 1
       - start: 0x80008000
         size: 0x1000
         stride: 8
         first-offset: 1
         last-offset: 2
         max-past-last-offset: 4
         weight: 2

where:

-  ``start`` |nbsp| -- |nbsp| Section start address

-  ``size`` |nbsp| -- |nbsp| Section size

-  ``stride`` |nbsp| -- |nbsp| Stride size

-  ``first-offset`` |nbsp| -- |nbsp| Number of the first available bit in a stride, which access can start from

-  ``last-offset`` |nbsp| -- |nbsp| Number of the last available bit in a stride, which access can start from

-  ``max-past-last-offset`` |nbsp| -- |nbsp| Maximum number of bits after ``last-offset`` that can be accessed (optional).

-  ``access-size`` |nbsp| -- |nbsp| Access size (optional). If it is specified,
   then this range can only be used for accesses not exceeding ``access-size`` bytes per memory access.


-  ``weight`` |nbsp| -- |nbsp| Optional value, relative probability of this access range. If you omit it, snippy considers it as ``1``.

If a stride’s memory scheme is supplied, then the address is calculated
as:

 **start + stride * rand(0 .. size/stride) + rand(first-offset .. last-offset)**

This formula shows which addresses can be generated as operands of memory instructions,
but it does not take into account how many bytes the instruction accesses. By default,
the instruction can access any number of bytes as long as ``start + size`` of ``access-ranges`` is not exceeded.

To regulate all bytes that are accessed, there are two optional fields, ``access-size``
and ``max-past-last-offset``. The first ensures that this memory scheme is not used for
instructions with an access size greater than ``access-size``. The second allows you to control
how far access can exceed ``last-offset``, the offset of the last byte to which access is allowed is
``last-offset`` + ``max-past-last-offset``. This way you can generate accesses of ``access-size`` bytes without
accessing bytes after ``last-offset`` + ``max-past-last-offset``.

.. note::
   To be able to start accessing memory from the byte with ``last-offset``,
   the parameter ``max-past-last-offset`` must be greater than or equal to 1.

.. note::

   Setting ``max-past-last-offset`` greater than ``access-size`` is pointless,
   because access will never exceed ``access-size`` anyway.

.. important::

   No matter how large the ``max-past-last-offset`` and ``access-size`` values are,
   the start of access must always be in the interval [``first-offset``, ``last-offset``].

See the memory scheme examples for different offsets in the example below. Here,
the bytes that can be accessed are indicated in red. The yellow color indicates the bytes accessed by the memory instruction.

.. _mem-scheme-image:

.. figure:: ./_static/snippy-mem.png
   :alt: Memory scheme
   :scale: 80%

   Memory scheme


Address examples:

+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|  **start**    |    **end**      |    **stride**   | **first-offset** |  **last-offset**  | **max-past-last-offset**  |       **addr = start + k * stride + [first-offset, ... last-offset]**                |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |        8        |        0         |        0          |          \-               | [0, 1024), [8, 1024), [16, 1024), [24, 1024), [32, 1024), ...                        |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |        8        |        1         |        1          |          \-               | [1, 1024), [9, 1024), [17, 1024), [25, 1024), [33, 1024), ...                        |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |        8        |        1         |        2          |          \-               | [1, 1024), [2, 1024), [9, 1024), [10, 1024), [17, 1024), [18, 1024), ...             |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |        4        |        0         |        2          |          \-               | [0, 1024), [1, 1024), [2, 1024), [4, 1024), [5, 1024), [6, 1024), ...                |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |        8        |        0         |        0          |           2               | [0, 1], [8, 9], [16, 17], ...                                                        |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |        8        |        0         |        1          |           2               | [0, 2], [1, 2], [8, 10], [9, 10], ...                                                |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |        4        |        0         |        1          |           3               | [0, 3], [1, 3], [4, 7], [5, 7], ...                                                  |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |        4        |        0         |        0          |          10               | [0, 9], [4, 13], [8, 17], ...                                                        |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |        4        |        1         |        2          |           5               | [1, 6], [2, 6], [5, 10], [6, 10], ...                                                |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |      1000       |        7         |        8          |          \-               | [7, 1024), [8, 1024), [1007, 1024), [1008, 1024)                                     |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+
|     0         |     1024        |      1000       |        7         |        8          |          100              | [7, 107], [8, 107], [1007, 1024), [1008, 1024)                                       |
+---------------+-----------------+-----------------+------------------+-------------------+---------------------------+--------------------------------------------------------------------------------------+



Memory Eviction
~~~~~~~~~~~~~~~

Use ``eviction.yaml`` for a reference on a memory eviction scheme:

.. container:: formalpara-title

   **eviction.yaml (example):**

::

   access-evictions:
       - mask:  0x003c0000
         fixed: 0x80000c81
         weight: 2
       - mask:  0x04000000
         fixed: 0x000000ff
         weight: 3

where:

-  ``mask`` |nbsp| -- |nbsp| Bits that can be changed

-  ``fixed`` |nbsp| -- |nbsp| Fixed bits


-  ``weight`` |nbsp| -- |nbsp| Optional value, relative probability of this access range. If you omit it, snippy considers it as ``1``.

See how memory eviction works:

.. figure:: ./_static/addrscheme.png
   :alt: Memory eviction

   Memory eviction scheme

.. _`_addresses_enumeration_scheme`:

Addresses Enumeration Scheme
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use this memory scheme to specify individual addresses. Each address can
have multiple parameters.

.. container:: formalpara-title

   **addresses-memory-mode.yaml (example):**

::

   access-addresses:
     - ordered: true
       plain:
         - addr: 0x80002001
           access-size: 8
         - addr: 0x80000000
     - ordered: true
       plain:
         - addr: 0x80001234
         - addr: 0x80000000
           access-size: 4
     - ordered: true
       weight: 3
       plain:
         - addr: 0x80000300

where:

-  ``ordered``:

   -  ``true`` |nbsp| -- |nbsp| Snippy takes all addresses in order (default).

   -  ``false`` |nbsp| -- |nbsp| Snippy selects a random address.

-  ``weight`` |nbsp| -- |nbsp| Optional value. If you omit it, snippy considers it as
   ``1``.


-  ``addr`` |nbsp| -- |nbsp| Address value (required).

-  ``access-size`` |nbsp| -- |nbsp| Access size (optional).

   .. note::

      ``access-size`` is supported for negative schemes only. For
      compatibility, you can pass it in positive memory schemes as well,
      but it has no effect.

-  ``plain`` |nbsp| -- |nbsp| Plain scheme mode. In this key, you specify addresses to
   use.

   ``plain`` is used for ordinary non-grouped memory accesses. Addresses
   you specify in the ``burst`` mode are used when generating burst
   groups.

Negative Memory Scheme
~~~~~~~~~~~~~~~~~~~~~~

Negative memory scheme is an optional entry in the memory scheme list.
The format of this entry is similar to `Addresses Enumeration
Scheme <#addresses-enumeration-scheme>`__.

A negative memory scheme tells snippy to not generate any memory
accesses to the specified memory locations. Use it in combination with
"positive" memory schemes. "Positive" schemes define possible memory
accesses, while "negative" schemes apply restrictions to those
accesses.

.. note::

   Unlike the ``access-addresses`` entry, a negative memory scheme
   cannot have an ``ordered`` field.

.. container:: formalpara-title

   **addresses-memory-mode.yaml (example):**

::

   restricted-addresses:
       - plain:
             - addr: 0x80002000
               access-size: 128
             - addr: 0x80003F00
               access-size: 200
             - addr: 0x80004000
               access-size: 400
             - addr: 0x80201000
               access-size: 600

where:

-  ``addr`` |nbsp| -- |nbsp| Address value (required).

-  ``access-size`` |nbsp| -- |nbsp| Access size (optional). If you do not provide a
   value, the default is 16 bytes.

.. _`_memory_scheme_adjustments`:

Memory Scheme Adjustments
~~~~~~~~~~~~~~~~~~~~~~~~~

Use the ``--riscv-disable-misaligned-access`` option to disable
generation of misaligned loads/stores. This option works even if the memory
scheme you select allows such loads/stores.

You can override this setting for a particular access range. To do so, use the
``misaligned-access`` key in the definition of an access range. It takes
priority over ``--riscv-disable-misaligned-access``.

.. code:: yaml

   options:
     mtriple: riscv64
     num-instrs: 100
     riscv-disable-misaligned-access: true

   sections:
     - name:      1
       VMA:       0x80000000
       SIZE:      0x400000
       LMA:       0x80000000
       ACCESS:    rx

   access-ranges:
       - start: 0x80070000
         size: 0x40
         stride: 64
         first-offset: 0
         last-offset: 63
         misaligned-access: true
       - start: 0x80080000
         size: 0x40
         stride: 64
         first-offset: 0
         last-offset: 63

   histogram:
      - [LW, 1.0]
      - [SW, 1.0]

.. _`_memory_initialization`:

Memory Initialization
~~~~~~~~~~~~~~~~~~~~~

Use the ``-init-memory=`` option to initialize memory. Along with it,
you must also provide the ``-init-regs-in-elf`` option.

Possible values of ``-init-memory=`` are:

-  ``no`` |nbsp| -- |nbsp| Use this setting to not initialize memory. The RW sections
   will be marked as ``NOLOAD``.

   .. container:: formalpara-title

      **Example:**

   ::

      ./llvm-snippy -mtriple=riscv64 \
          ./yml/layout-shorter.yaml \
          -num-instrs=100 -seed=0 --init-memory=no \
          --init-regs-in-elf --trace-log=log \
          -o layout.elf

-  ``full`` |nbsp| -- |nbsp| Use this setting to initialize all RW sections in the
   layout with random values.

   You can set up a special seed for memory initialization with the
   ``--memory-seed=`` option to get the same snippet with differently
   initialized memory.

   .. container:: formalpara-title

      **Example:**

   ::

      ./llvm-snippy -mtriple=riscv64 \
          ./yml/layout.yaml \
          -num-instrs=100 -seed=0 --memory-seed=1 --init-memory=full \
          --init-regs-in-elf --trace-log=log \
          -o layout.elf

-  ``full-with-addresses`` |nbsp| -- |nbsp| Use this setting to add sections
   initialized with the addresses you specify here to the output ``.elf``
   file.

-  ``runtime`` |nbsp| -- |nbsp| Use this setting to enable the initialization function.
   The RW sections will be marked as ``NOLOAD`` and the initialization
   function will be called in runtime to initialize the data section.

   .. container:: formalpara-title

      **Example:**

   ::

      ./llvm-snippy -mtriple=riscv64 \
          ./yml/layout-shorter.yaml \
          -num-instrs=100 -seed=0 --init-memory=runtime \
          --init-regs-in-elf --trace-log=log \
          -o layout.elf

   .. note::

      This option might considerably slow down the generation process.
      Due to the size of the RW memory regions, execution of such initialization
      function might take a significant amount of time on an SW model.
      Since the output of such a function is deterministic (given that we
      know the seed value), llvm-snippy can deduce the values produced
      by such a function quite easily and fast.

      To make test generation (but **not** test execution) faster, use
      the ``--skip-memory-runtime-init`` option. It will skip the
      memory-randomization function execution and just pre-initialize
      the internal memory representation as if this function was called.
      Then test generation proceeds as usual.

      .. container:: formalpara-title

         **Example:**

      ::

         ./llvm-snippy -mtriple=riscv64 \
             ./yml/layout-shorter.yaml -model-plugin=<model> \
             -num-instrs=100 -seed=0 --init-memory=runtime \
             --skip-memory-runtime-init --init-regs-in-elf \
             --trace-log=log -o layout.elf

-  ``loads`` |nbsp| -- |nbsp| This setting is similar to ``runtime``, but it only
   initializes the addresses that were accessed in the program.

   .. note::

      You can use this setting with both ``--memory-seed=`` and
      ``--skip-memory-runtime-init`` options.

   .. container:: formalpara-title

      **Example:**

   ::

      ./llvm-snippy -mtriple=riscv64 \
          ./yml/layout-shorter.yaml -model-plugin=<model> \
          -num-instrs=100 -seed=1 --init-regs-in-elf \
          --init-memory=loads -o layout.elf \
          --skip-memory-runtime-init -memory-seed=2 -trace-log=log

-  ``loads-with-addresses`` |nbsp| -- |nbsp| This setting is similar to ``loads``, but
   it only initializes legal addresses from the scheme.

-  ``ascii-file`` |nbsp| -- |nbsp| Use this setting to initialize memory as an ASCII
   file. Then, use it along with the ``--init-memory-file`` option to
   initialize memory in the format snippy uses to dump memory sections.
   For more details, refer to the
   `chapter <#initializing-memory-from-results-of-another-snippet>`__
   that follows.

Initializing Memory from Results of Another Snippet
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

You can generate a snippet with memory initialized with the results of a
previously executed snippet. To do this, you need to specify the
following parameters:

-  ``--init-memory=ascii-file`` |nbsp| -- |nbsp| Flag that initializes memory as an
   ASCII file.

-  ``--init-memory-file`` - File with the ASCII data from the previous
   memory dump that you want to use in this run. The data in this file
   is based on memory dumps with the ```--dump-memory-as-ascii``
   option <#dumping-memory-sections-as-ascii>`__. See the following
   examples:

   -  Standard dump:

      ::

         Section <section_name>:
         0x0:  11 11 11 11 11 11 11 11 11 11 11 11 11 11 11 11
         0x10: 22 22 22 22 22 33 33 33 33 33 33 33 33 33 33 33

   -  Dump with arbitrary number of bytes per line. In this case, the
      address from the beginning of the section at the line start must
      be correct:

      ::

         Section <section_name>:
         0x0: Bf 00 11 6f 07
         0x5: bf 11 49 aa 55 77 91 02 01 10
         0xf: 8F
         0x10: 11 11 11 11 11 11 11 11 11 11 11 11 11 11 11 11

.. important::

   The data provided by dumping a specific memory range is currently not
   supported for ASCII initialization. For the details, refer to the
   `Dumping Memory Sections <#dumping-memory-sections>`__ section of
   this guide.

Memory Scheme Groups
~~~~~~~~~~~~~~~~~~~~

Use the ``access-groups`` key to combine memory schemes into groups. All
the child keys of a subgroup included in a group must be of different
types.

The following is an example of a memory scheme group configuration:

.. code:: yaml

   access-groups:
     - weight: 10
       access-ranges:
          - start: 0x80002000
            size: 0x1000
            stride: 16
            first-offset: 1
            last-offset: 2
            weight: 3
       access-evictions:
         - mask:  0x003c0000
           fixed: 0x80000000
           weight: 2
         - mask:  0x000be000
           fixed: 0x80001000
           weight: 2
         - mask:  0x003d0000
           fixed: 0xFF000000
           weight: 2
     - weight: 5
       access-ranges:
          - start: 0x80002000
            size: 0x1000
            stride: 16
            first-offset: 1
            last-offset: 2
            weight: 2
       access-addresses:
          - ordered: true
            plain:
              - addr: 0x80200000
              - addr: 0x80201234
              - addr: 0x802020BC
           weight: 2
          - ordered: false
            plain:
              - addr: 0x80200000
              - addr: 0x80201234
              - addr: 0x802020BC
           weight: 1
   access-ranges:
     - start: 0x80002000
       size: 0x1000
       stride: 16
       first-offset: 1
       last-offset: 2
       weight: 4
     - start: 0x80002000
       size: 0x1000
       stride: 16
       first-offset: 1
       last-offset: 2
       weight: 4

**Example:**

::

   ./llvm-snippy ./yml/layout-accgroups.yaml \
      ./yml/memory-accgroups.yaml -seed=1

Dumping Memory Access Scheme
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

You can dump the used addresses and reuse them in later runs as the address
scheme.

To dump the applied "positive" memory access scheme (namely, all
individually used addresses), use the
``--dump-memory-accesses[=<filename>]`` option.

Example for collecting addresses:

::

   ./llvm-snippy ./yml/layout-accgroups.yaml \
      ./yml/memory-accgroups.yaml -seed=1 \
      --dump-memory-accesses=acc.yaml --num-instrs=1000

To dump the applied "negative" memory access scheme (namely, all
individually used addresses), use the
``--dump-memory-accesses-restricted[=<filename>]`` option. You can
then use it as a `negative memory
scheme <#negative-memory-scheme>`__ for future generator runs.

.. note::

   You can omit specifying the file name. In this case, the program uses
   the console output.

.. _`_dumping_memory_sections`:

Dumping Memory Sections
~~~~~~~~~~~~~~~~~~~~~~~

After executing the snippy code, you can dump multiple sections and/or
their accesses using the ``-dump-memory-section`` option. Additionally,
use the ``-memory-section-file=<path>`` option to specify the directory
where you want to dump the section.

You can use the ``-dump-memory-section`` option to:

-  Dump a memory section after its interpretation. For example:

   ::

      ./llvm-snippy -mtriple=riscv64 ./yml/layout.yaml \
         --dump-memory-section=

   In this case, snippy dumps all ``rw`` sections, including the
   ancillary ones (for example, ``selfcheck`` and ``stack``).

-  Dump specific sections with the ``rw`` access. For example:

   ::

      ./llvm-snippy -mtriple=riscv64 ./yml/layout.yaml \
         --dump-memory-section=name,3,{rw}

   In this case, snippy dumps only the ``3`` and/or ``name`` sections if
   they are ``rw``.

-  Dump a specific memory range. It creates a record in the output
   memory section file for this range of memory. The range records
   from the state of the model after execution, so the content of the
   sections memory output depends on the model implementation.

   You specify the start and end of the required range in the format of
   ``{start-end}``. For example:

   ::

      ./llvm-snippy -mtriple=riscv64 ./yml/layout.yaml \
         --dump-memory-section={0x300F000-0x300f030}

   .. note::

      Currently, you cannot use this format with files used for
      `initializing memory from results of another
      snippet <#initializing-memory-from-results-of-another-snippet>`__.

.. _`_dumping_memory_sections_as_ascii`:

Dumping Memory Sections as ASCII
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

With the ``-dump-memory-section`` option described above, you can also
use the ``-dump-memory-as-ascii`` option. This dumps the specified
sections as ASCII symbols. For example:

-  ::

      Section {2}:
      0x00000:  00 00 16 cb 00 2c 00 0b 58 2c 2d f6 00 60 01 0b
      0x00010:  c0 62 cf 22 05 4c 00 1d dd ed 13 2d 46 1d 85 e0

-  ::

      Range {0x300F000-0x300f030}
      0:  00 00 16 cb 00 2c 00 0b 58 2c 2d f6 00 60 01 0b
      10: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
      20: 00 00 16 cb 00 2c 00 0b 58 2c 2d f6 00 60 01 0b

.. _`_dumping_memory_access_scheme_for_burst_groups`:

Dumping Memory Access Scheme for Burst Groups
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

When generating addresses for burst groups, snippy operates not on
single addresses, but on ranges of legal addresses. Snippy
collects ranges used in burst groups and generates range-like schemes
on the output.

An example for collecting addresses:

::

   ./llvm-snippy -mtriple=riscv64 ./yml/layout.yaml \
       ./yml/eviction.yaml -model-plugin=spike -num-instrs=100 -seed=0 \
       --trace-log=log --dump-memory-accesses=acc.yaml \
       -Wno-error=non-reproducible-execution \
       -o layout.elf

.. container:: formalpara-title

   **acc.yaml**

::

   access-addresses:
     - ordered: true
       burst:
           - addr: 0x80002000
             size: 72
             stride: 8
             access-size: 8
           - addr: 0x80004001
             size: 26
             stride: 2
             access-size: 4

You can then combine the generated ``access-addresses`` scheme for the
burst mode as a usual `addresses enumeration
scheme <#addresses-enumeration-scheme>`__:

.. container:: formalpara-title

   **acc.yaml**

::

   access-addresses:
     - ordered: true
       plain:
         - addr: 0x80002001
           access-size: 8
         - addr: 0x80000000
       burst:
           - addr: 0x80002000
             size: 72
             stride: 8
             access-size: 8
           - addr: 0x80004001
             size: 26
             stride: 2
             access-size: 4

.. important::

   If ``ordered`` is set to ``true``, snippy tries to use the provided
   ranges for burst groups from the access-addresses scheme one by one,
   and report a warning if it cannot use the current range of
   addresses for the burst group under generation. When multiple memory
   schemes are passed, any appropriate scheme is selected.

.. _`burst groups`:

Burst Mode
----------

Burst Mode allows you to combine specified instructions into several
groups of a specific size in the generated snippet.

The sequences of primary instructions produced in Burst Mode are indivisible,
i.e., snippy never inserts ancillary instructions into these sequences.
That is why the features that emit ancillary instructions,
such as `NaN Overwriting`_ and `Address Hazard Mode`_,
are inactive within burst groups.

To manage the burst mode, provide burst mode attributes in your layout
in the ``burst`` key, which you can add:

-  Directly in the configuration file.

-  As a sublayout of the configuration file, for example, using the
   ``.yml/burstdesc.yaml`` file.

.. important::

   Currently, RISC-V VSET instructions, calls, and branches cannot be
   generated within a burst group. If an unsupported opcode is specified in the
   custom burst group, it will be generated outside this group.

.. important::

   For vector burst groups, at least one compatible RVV configuration must exist
   in `riscv-vector-unit`. See `Reachable Vector Configurations
   <#reachable-vector-configurations>`__ for details.

Following is an example of the ``burst`` key:

.. code:: yaml

   burst:
     mode: custom
     min-size: 10
     max-size: 30
     groupings:
       - [ FENCE, LW ]
       - [ SW ]

where:

-  ``mode`` |nbsp| -- |nbsp| Sets the grouping mode. Available values are:

   -  ``load`` |nbsp| -- |nbsp| Issues load groups.

   -  ``store`` |nbsp| -- |nbsp| Issues store groups.

   -  ``load-store`` |nbsp| -- |nbsp| Issues loads and stores as separate groups.

   -  ``mixed`` |nbsp| -- |nbsp| Issues groups with mixed loads and stores in one
      group.

   -  ``basic`` |nbsp| -- |nbsp| Equivalent to no burst.

   -  ``custom`` |nbsp| -- |nbsp| Sets a custom grouping configuration. This mode allows
      you to randomly combine different types of opcodes into groups (for
      example, all loads and one store in one group, and all other
      stores and fences in another group).

-  ``min-size`` and ``max-size`` set the number of instructions in a burst group.
   There is no restriction on the maximum size.

-  | ``groupings`` |nbsp| -- |nbsp| Specifies the burst more precisely (for the
     ``custom`` mode only).

   .. note::

      You can have an unlimited number of burst groups and opcodes in
      each group.

The example above specifies two burst groups:

1. ``LW`` and ``FENCE`` instructions

2. ``SW`` instructions

Based on these settings, snippy will generate separate permuted groups
(some groups of LWs and FENCEs, and some groups of SWs) optionally separated by other
instructions.

.. note::

   The burst config determines which opcodes are generated within burst groups.
   However, it does not prohibit the use of these opcodes outside burst groups.
   Although llvm-snippy attempts to generate burst-config opcodes only within burst groups, there is no guarantee.
   Depending on the config complexity, the llvm-snippy version, and the seed, certain
   opcodes may bypass the burst group construction, resulting in the generation of standalone primary instructions.
   This is normal behavior and not a bug.

.. note::

   Burst groups are insensitive to `Random scheduling`_.
   Burst Mode uses its own randomization machinery
   and produces bursts of primary instructions that should not be
   mixed with ancillary instructions.

You can then have the result of the generation dumped. For more details,
see `Dumping Memory Access Scheme <#dumping-memory-access-scheme>`__.

For example:

::

   ./llvm-snippy -mtriple=riscv64 -mcpu=generic-rv64 \
      ./yml/layout.yaml ./yml/memory.yaml -model-plugin=None \
      -num-instrs=50 -seed=0 ./yml/burst-store.yaml -o layout.elf

.. _`_base_register_groups`:

Base Register Groups
~~~~~~~~~~~~~~~~~~~~

You can specify opcodes of memory-access instructions that share
a common register for loading the base address. A base-register
group can be defined as shown in the example below:

.. code:: yaml

   burst:
     mode: custom
     min-size: 10
     max-size: 30
     groupings:
       - [ SW, LW, SD, LD ]
     base-register-groups:
       - [SW, SD]
       - [LW, LD]

In the example, we define two base-register groups: stores and loads.
This prevents an instruction in one group from using the base registers
assigned to the other group (and vice-versa).

.. important::

   All opcodes that appear in the histogram but are not assigned to any
   base-register group are placed in a single implicit group. Opcodes
   in this implicit group cannot share registers with any opcodes that
   belong to an explicit base-register group.



Advanced Configuration
======================

Advanced configuration includes keys for:

-  `Register Reservation Config`_

-  `Basic block layout <#basic-block-layout>`__

-  `Branchegrams <#control-flow-branchegrams>`__

-  `Call graph <#call-graph>`__

-  `SMC blocks <#smc-blocks>`__


-  `Random scheduling pass <#random-scheduling>`__

.. _register-reservation:

Register Reservation Config
---------------------------
To control which registers can be read or modified by the generated program
you can specify the ``register-reservation`` top-level YAML key.

.. note::

   The use of the `-reserved-regs-list`_ option is also possible but discouraged
   because it reserves registers only for use in primary instructions.

This ``register-reservation`` key contains a sequence of register-to-access maps.
Example:

.. code:: yaml

  register-reservation:
    # Reserved for all reads and writes
    - X1: [RW]
    # Same
    - X2: [R, W]
    # Reserved for all writes but can still be read
    - X3: [W]

Each specified register maps to a sequence of access bits. Available options
here are:

- **R** -- Reserves registers for all reads
- **W** -- Reserves registers for all writes
- **RW** == **R & W** -- Reserves registers for all reads and writes [#exception]_
- **SR** -- Soft-reserves register for read, cannot be read by primary instruction but can be read by ancillary)
- **SW** -- Soft-reserves register for write, cannot be written by primary instruction but can be modified by ancillary)
- **SRW** == **SR & SW**-- Soft-reserves register for reads and writes, that is, no primary instructions can access it

Registers reserved for reads or writes (**R**, **W** or **RW**) are never saved
or restored within the snippet prologues. A callee-saved register
reserved for reads is then also reserved for writes in this mode.
Global-state registers that cannot be saved for external calls are also reserved
for writes, so their entry values remain available to the callees.

You can also leave access bits sequence empty which means register is not
reserved at all (default):

.. code:: yaml

   register-reservation:
     - X1: [] # has no effect (can be removed)

.. [#exception] The Stack Pointer register can still be used for stack access even
   if it is reserved as RW, but no other instruction will read or modify it.
   Without this config, snippy will not modify the Stack Pointer but can generate
   reads from it in primary instructions.

.. note::
  Throughout this manual, *primary instructions* are instructions from
  histogram (randomly generated), while *ancillary instructions* are generated
  to support primary instructions. For example, instructions that perform
  address materialization (needed to emit loads from memory) are the
  *ancillary* ones. Ditto instructions that initialize registers emitted when
  the ``-init-regs-in-elf`` option is specified.

Consider an example where we want to reserve registers X10 and X11 for reads
and modification by primary instructions:

.. _soft-reserve-x1011:

.. code:: yaml

   register-reservation:
     - X10: [SR, SW]
     - X11: [SRW] # same because SRW is alias to SR and SW

As mentioned above, the `-reserved-regs-list`_ option
does not prevent a register from being read and modified by ancillary instructions
(i.e. it performs "soft" reservation of registers). Therefore adding register to
``--reserved-regs-list`` is the same as adding it to the ``register-reservation``
config with **SRW**. So the previous :ref:`example <soft-reserve-x1011>` is
equivalent to adding the ``-reserved-regs-list=X10,X11`` option. And every
``-reserved-regs-list`` option in snippy is internally converted to the
``register-reservation`` config with all mentioned registers reserved as **SRW**.

.. warning::

   It is forbidden to use both the ``register-reservation`` config and
   the ``-reserved-regs-list`` option at the same time.

You can also use regex to reserve registers (snippy uses whole-word matching).
The following soft-reserves X10-X17 registers for writes and reserves X1-X4 for
all types of accesses:

.. code:: yaml

  register-reservation:
     - "X[1234]": [SW]
     - "X1[0-7]": [R, W]

Note here that register that was matched by a regex will not be re-matched by
the latter regex. For example:

.. code:: yaml

  register-reservation:
    - X10: [W]
    - "X1[0-7]": [RW] # Also matches X10

Here **X10** is reserved as **W** by the first entry of the sequence and the
second regex (that matches it) has no effect on it. So in this program **X10**
CAN be read by both primary and ancillary instructions.

Snippy can implicitly reserve some registers by default:

- **RISC-V:** The Stack Pointer register **X2** is reserved as RW if both ``-honor-target-abi`` and
  ``external-stack`` options are enabled. Otherwise snippy could generate reads
  of stack pointer in arithmetic operations from histogram making the program
  execution depend on stack location, which is non-reproducible
  if external stack is used.

Register names are described in the `Register Naming`_ section.

Register Naming
~~~~~~~~~~~~~~~

RISC-V Floating-point Registers (F, D, Zfh extensions)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

RISC-V floating-point registers should be specified using the following syntax:
``<register-name>_<precision>``. *register-name* is the name of one of 32
floating-point registers (``F0`` ... ``F31``), *precision* is a letter, as specified in the RISC-V Instruction Set:

* ``F`` -- Single precision (32 bit registers)

* ``D`` -- Double precision (64 bit registers)

* ``H`` -- Half precision (16 bit registers)

For example, to refer to the ``F4`` register, use one of the following names:
``F4_F``, ``F4_D``, ``F4_H``. ``F4_D`` denotes the whole 64-bit register, ``F4_F``
-- the lower half of the same register (32 bits out of 64), and ``F4_H`` -- the lower
quarter of the same register (16 bits out of 64).

.. note::
   Reserving a floating-point register for one precision results in reserving the same register for all precisions.

Example:

.. code:: shell

   ~/snippy-oss/bin/./llvm-snippy examples/layout-calls.yaml -seed=1 \
      -reserved-regs-list=F4_D,F5_D

RISC-V Vector Registers (V extension)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

In snippy’s RISC-V backend, vector registers are named ``V0`` - ``V31``,
and you reserve them by their names.

The V extension in the RISC-V architecture allows you to configure the
vector unit so that vector registers get grouped when executing certain
instructions. For the details on vector register grouping, refer
`here <https://github.com/riscvarchive/riscv-v-spec/blob/master/v-spec.adoc#342-vector-register-grouping-vlmul20>`__.

.. note::
   Even if you reserve only one register from the vector group, the whole register group is reserved for the respective instructions.

Basic Block Layout
------------------

Use the ``code-layout`` key in your layout to configure a specific range
of addresses for basic blocks to be put in.

Via ``code-layout``, you provide memory address ranges where you want
basic blocks to be replaced by the linker in the generated snippet. All
the basic blocks in the generated snippet are then randomly placed in
memory addresses that correspond to these ranges. Configuration of the
``code-layout`` schemes is similar to the configuration of
``access-ranges`` in `memory schemes <#memory-scheme>`__.

Address ranges can reference memory from different RX sections. For
example, it makes possible code distribution between different RX
sections.

An example of ``code-layout``:

.. code:: yaml

   code-layout:
     ranges:
       - start: 0x10000
         size: 0x2000
         stride: 0x20
         first-offset: 0
         last-offset: 0
       - start: 0x13000
         size: 0x2000
         stride: 0x20
         first-offset: 0
         last-offset: 0

where:

-  ``start`` |nbsp| -- |nbsp| Section start address.

-  ``size`` |nbsp| -- |nbsp| Section size.

-  ``stride`` |nbsp| -- |nbsp| Stride size.

-  ``first-offset`` |nbsp| -- |nbsp| Number of the first available bit in a stride.

-  ``last-offset`` |nbsp| -- |nbsp| Number of the last available bit in a stride.


Control Flow (Branchegrams)
---------------------------

A branchegram |nbsp| -- |nbsp| the ``branches`` key of the configuration |nbsp| -- |nbsp| provides
branches and loops for your generated snippet. You can see an example of
this key in the ``layout-branches.yaml`` file in the ``./yml``
directory.

If you specify ``branches`` in the histogram, permutation is on by
default, even if no branchegram is used. You can request any number of
branches when permutation is on. To switch it off, use the
``permutation`` field in the branchegram:

.. code:: yaml

   branches:
     permutation: off
   ...

How to Add Branchegrams
~~~~~~~~~~~~~~~~~~~~~~~

-  Include a branchegram YAML file in your snippy layout:

   .. code:: yaml

      include:
        - branchegram.yaml
      ...

-  Add the ``branches`` key along with the ``sections``, ``histogram``,
   and other keys in your configuration file(s).

.. _`_generating_loops`:

Generating Loops
~~~~~~~~~~~~~~~~

Use the ``loop-ratio`` field in ``branches`` to set up the probability
of whether snippy will generate a loop when generating a branch.

.. important::

   With ``permutation`` on and off in branchegrams, snippy no longer
   supports the ``permutate-cf`` option.

.. container:: formalpara-title

   **branchegram.yaml (example)**

.. code:: yaml

   branches:
     alignment: 32   # in bytes, 1 by default
     loop-ratio: 0.5 # loop/all branches probability, 0.5 by default
     number-of-loop-iterations:
         min: 2  # 4 by default
         max: 32 # 4 by default
     max-depth:
       if: 500 # unlimited by default
       loop: 4 # 4 by default
     distance:
       blocks:
         min: 1  # 0 by default
         max: 20 # by default calculated, depending on max branch distance
       pc:
         min: 0  # 0 by default
         max: 120 # by default calculated, depending on max branch distance

**Example:**

::

   ./llvm-snippy ./yml/layout-example.yaml ./yml/branchegram.yaml \
      -seed=1 -num-instrs=1000

.. note::

   You can provide the distance both in blocks and in PC.

   The PC distance currently only works for the loops without nesting.
   If you specify PC distance restrictions, and a nested loop is
   generated, you will get an error.

.. _`_consecutive_loops`:

Consecutive Loops
~~~~~~~~~~~~~~~~~

Use the ``consecutive-loops`` field in ``branches`` to enable generation
of consecutive loops.

This field is optional. If you do not explicitly add it and specify its
value, it defaults to ``0``, which means the feature is disabled.

To enable consecutive loops in ``branches``:

.. code:: yaml

   branches:
     consecutive-loops: <N>
     loop-ratio: 1
     max-depth:
       loop: 1

where:

-  ``<N>`` is a value greater than zero. This sets up the generation of
   a chain of up to N + 1 consecutive loops.

   Alternatively, you can use the ``all`` value. In this case, snippy
   generates all blocks as a chain of consecutive loops, except for the
   pre-header with register initialization and the terminating block.

-  ``loop-ratio`` and ``max-depth`` are ``1`` (mandatory).

.. important::

   You can only enable consecutive loops for single-block loops. This
   way, you must either omit min/max block distance, or set it to ``0``.

By default, a group of consecutive loops is initialized in the common
pre-header. If you want only the counter for the first loop to be
initialized in the pre-header, use the ``--init-cons-loop-in-prev-loop``
setting. In this case, the counter for the second loop is initialized in
the body of the first loop, and so on.

.. note::
   **RISC-V:** If the `RISC-V C extension`_ is
   enabled, then compressed instructions are used for the
   instructions with loop counters.

Following is an example of using the ``--init-cons-loop-in-prev-loop``
setting:

::

   ./llvm-snippy -mtriple=riscv64 -march=rv64imafdc_zba_zbb_zbc_zbs \
   ./yml/layout-branches-chaining.yaml ./yml/memory-aligned.yaml \
   -model-plugin=./riscv-sail-plugin.so -num-instrs=500 -seed=0 \
   -init-memory=full-with-addresses --init-cons-loop-in-prev-loop \
   -Wno-error=non-reproducible-execution \
   --trace-log trace.log

The result of such a configuration looks similar to the following:

::

   [731] [M]: 0x00000000002106EA (0xFE038BE3) beq t2, zero, 8182 // end of prev loop
   [732] [M]: 0x00000000002106EE (0xA809) c.j 9 // go immediately to next loop, no pre-header
   [733] [M]: 0x0000000000210700 (0x1BFD) c.addi s7, 63
   [734] [M]: 0x0000000000210702 (0x4F0D) c.li t5, 3
   [735] [M]: 0x0000000000210704 (0x4A85) c.li s5, 1
   [736] [M]: 0x0000000000210706 (0xFF4BFDE3) bgeu s7, s4, 8186 // next loop latch

If you do not use ``--init-cons-loop-in-prev-loop``, you might encounter
issues with available registers. Without a pre-header, all IVs must be
generated in the common pre-header, and all registers for all IVs must
be reserved. Due to this, you might get an error as everything will be
reserved.

.. _`_random_values_for_initializing_loop_counters`:

Random Values for Initializing Loop Counters
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use the ``random-init`` field in the ``loop-counters`` key in
branchegrams to initialize the loop counter register with random values
from a specified range or the default one.

You need to explicitly enable ``random-init`` in your configuration. If
you disable it or omit it in the configuration, the register values are
considered ``0``.

For example, you can provide the following configuration:

.. code:: yaml

   branches:
     loop-counters:
       random-init:
         enabled: on
         min: 10
         max: 100

where:

-  ``enabled`` indicates whether initialization with random values is
   enabled. To disable, either set ``enabled`` to ``off`` or omit this
   key.

-  ``min`` and ``max`` specify the range of random values. With
   ``random-init`` enabled, you can provide:

   -  Specific values for both ``min`` and ``max``.

   -  None of them. In this case, ``min`` is set to ``0``, and ``max``
      is the maximum possible value for this register.

   -  Only ``min``. In this case, ``max`` is the maximum possible value
      for this register.

   -  Only ``max``. In this case, ``min`` is ``0``.

.. _`_loops_with_counters_spilled_onto_stack`:

Loops with Counters Spilled onto Stack
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Turn on the ``place-on-stack`` option in the ``loop-counters`` key to
enable generation of loops with counters spilled onto stack. It
guarantees using the stack for all loop registers |nbsp| -- |nbsp| 1 or 2, depending on
the histogram. To turn the option on, explicitly add:

.. code:: yaml

   branches:
     loop-counters:
       place-on-stack: on

The option is not set by default. However, in `tracking modes`_, snippy always
places loop counters on the stack, and turning the option off explicitly is
an error. See `Loops in Tracking Modes`_.

Tracking Modes
~~~~~~~~~~~~~~

In **tracking modes**, snippy executes each generated instruction on the
model plugin during generation and uses the resulting state to
generate the following instructions.

.. important::
   All tracking modes require a model plugin.

The tracking modes are:

-  `Self-check`_.

-  `Address Hazard Mode`_.

-  Backtracking (the ``--backtrack`` option).

-  The ``if-model-detected-nan`` mode of `NaN Overwriting`_.

Tracking modes can be combined with each other.


Snippy reports an error if a tracking mode is used together with:

-  Call instructions in the histogram.

-  `SMC Blocks`_.

-  ``LR`` and ``SC`` instructions in the same histogram.


Initial State in Tracking Modes
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Snippy generates code based on the state of the model plugin. Therefore, in
all tracking modes, the generated code is valid only if the snippet starts
from the same state as the model plugin:

-  Use the ``--init-regs-in-elf`` option, so the initial register values
   are the same in the model and in the snippet.
   Otherwise, the environment must set the registers to these values before
   running the snippet. See `Dumping Initial Registers State`_ and
   `Loading Initial Registers State`_.

-  If the snippet loads values from memory, initialize it.
   See `Memory Initialization`_.

Loops in Tracking Modes
^^^^^^^^^^^^^^^^^^^^^^^

Tracking modes support loops, including loops with floating-point and
vector instructions.

While generating a loop in a tracking mode, snippy executes its body on the
model plugin only once. That is why all iterations must yield identical side
effects. To achieve that, snippy inserts ancillary code at the end of each
iteration. This code restores the registers, CSRs, and memory modified by the
loop body to their values at the loop entry. The ``stack`` and ``selfcheck``
sections are not restored. This ancillary code is called
**Loop Compensation Code**.

Requirements:

-  The layout must contain the ``stack`` section. Loop counters are always
   placed on the stack.

-  The ``branches.loop-counters.place-on-stack`` option must not be
   turned off explicitly. See `Loops with Counters Spilled onto Stack`_.

.. warning::

   The Loop Compensation Code increases the size of the snippet.


.. _`_restricting_compressed_instructions_for_loop_counters`:

Restricting Compressed Instructions for Loop Counters
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use ``--riscv-loop-control-logic-compression=`` to restrict force
compression of instructions for loop counters. The options include:

-  ``on`` – To use compressed instruction as much as possible.

-  ``off`` – To avoid using compressed instruction as much as possible.

-  ``random`` – Compression can be any.

RISC-V Branch Range Limitations
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

RISC-V branches have limited range depending on the instruction format:

-  **Compressed instructions** (C extension): ±256 B range

-  **Uncompressed instructions**: ±4 KiB range

Snippy automatically detects when a generated branch cannot reach its destination
within the instruction range limitation. When such a situation occurs, snippy extends
the reach by inserting proxy indirect jumps immediately after the branch and redirecting the branch destination to them.

.. important::

   If you consider this automatic behavior unacceptable for your use case, it is your
   responsibility to ensure that any generated branch can reach its destination. You can do this by limiting code section size.


Dumping Control Flow Graphs
~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use the following options to manage how the control flow graph is
dumped:

-  ``--dump-cfg`` – Enables dumping the control flow graph in the
   ``.dot`` format.

-  ``--view-cfg`` – Enables dumping the control flow graph in the
   ``.dot`` format and launching the ``.dot`` file viewer.

-  ``--cfg-basename=<filename>`` – Sets the base name of the file to
   dump the control flow graph to. By default, snippy dumps the
   generated control flow graph to the current working directory.

::

   ./llvm-snippy ./yml/layout-example.yaml ./yml/branchegram.yaml \
                 -seed=1 -num-instrs=10 --dump-cfg
   dot -Tpng SnippyFunction-cfg-dump.dot > dump.png

.. _`_call_graph`:

Call Graph
----------

Snippy uses call graphs to keep the instructions in a correct order. To
generate a call instruction, you need to specify instructions that the
llvm target considers to be "call" instructions. For example, for RISC-V
it is JAL and JALR.

.. important::

   The type of the generated call might differ from the one specified in
   the histogram. It is a limitation of the current implementation and
   will be improved in the future releases.

.. _generated-call-graph:

Generated Call Graph
~~~~~~~~~~~~~~~~~~~~

For snippy to generate a call graph, you can either use a specific
configuration file with all its properties (for the details, refer to
the `External Call Graph <#external-call-graph>`__ chapter), or have it
generated randomly. In this case, snippy executes calls among the
generated functions according to this randomly generated call graph.

Use the following settings to configure a call graph generation:

-  ``--function-number=(int)`` |nbsp| -- |nbsp| Number of generated functions used as
   nodes to construct a call graph.

-  ``--function-layers=(int)`` |nbsp| -- |nbsp| Maximum depth of the call graph.

-  ``--num-instr-ancil=(int)`` |nbsp| -- |nbsp| Number of instructions in ancillary
   functions (while the number of instructions in the main/entry
   function is specified by ``-num-instrs``).

-  ``--randomize-ra (bool)`` |nbsp| -- |nbsp| Randomizes the register used for storing
   return addresses in call instructions instead of using the one specified by ``redefine-ra``.
   This option only affects anicllary functions. False by default.

-  ``--call-graph-density=(int)`` |nbsp| -- |nbsp| Density of connections inside a call
   graph. Passing ``0`` will not generate any connections at all.

-  ``--call-graph-force-connect (bool)`` |nbsp| -- |nbsp| Indicates whether you want
   each generated function to be potentially reachable. This way, if you
   set it to ``true``, every node of the call graph that doesn’t get a
   path from the graph top (entry function) during random generation is
   forcefully connected to form a path.

-  ``--call-graph-dump-filename (string)`` |nbsp| -- |nbsp| Specifies the file in the
   \*.dot format to which you want snippy to dump the generated call
   graph topology.

Following is the expected format of a call graph layout file:

.. container:: formalpara-title

   **layout-calls.yml**

::

   function-layers: <int>
   function-number: <int>
   num-instr-ancil: <int>
   randomize-ra: <bool>

Following is an example of settings for a call graph:

::

   ./llvm-snippy ./yml/layout-calls.yaml --function-layers=4 \
        --function-number=16 -num-instrs=1000 -seed=0 \
       ./yml/memory-aligned.yaml -o calls.elf

See the resulting graph:

.. figure:: ./_static/call_graph.png
   :alt: Call graph

   Resulting call graph

.. _`_external_call_graph`:

External Call Graph
~~~~~~~~~~~~~~~~~~~

You can specify a call graph in contrast to snippy randomly generating
it. See example:

.. figure:: ./_static/snippy-cg.png
   :alt: Call graph
   :align: center
   :scale: 50%

   External call graph

In this graph, you can link an external ``fun3`` function. This function
must be able to clean up all register and memory side effects, namely
the ones that are visible to snippy through the specified sections in
the layout. Other side effects are allowed.

To specify a call graph:

-  Add the ``call-graph`` key to your configuration file(s).

-  Alternatively, use a predefined YAML file in the command line. For
   example:

   ::

      ./llvm-snippy ./yml/layout-calls.yaml --function-layers=4 \
          --function-number=16 -num-instrs=1000 -seed=0 \
          ./yml/cg-predefined.yaml -call-graph-dump-format=yaml \
          -call-graph-dump-filename=cg.yaml

   where:

   -  ``layout-calls.yaml`` |nbsp| -- |nbsp| A sample layout file you can find
      in the ``./yml`` directory.

   -  ``function-layers`` |nbsp| -- |nbsp| The number of layers in the graph.

   -  ``cg-predefined.yaml`` |nbsp| -- |nbsp| A sample layout file used as the graph
      description.

   -  ``call-graph-dump-filename`` |nbsp| -- |nbsp| The destination where to save the
      graph dump.

   -  ``call-graph-dump-format`` |nbsp| -- |nbsp| The format of the graph dump.

An example of the ``call-graph`` key:

.. code:: yaml

   call-graph:
     entry-point: SnippyFunction
     function-list:
       - name: SnippyFunction
         callees:
           - fun1
           - fun2
           - fun3
       - name: fun1
         callees:
           - fun2
         randomize-ra: true
       - name: fun2
         callees:
           - fun3
       - name: fun3
         external: true

where:

-  ``name`` |nbsp| -- |nbsp| Name of the function. It is a required field.

-  ``callees`` |nbsp| -- |nbsp| List of functions called by this function. Empty by default.

-  ``external`` |nbsp| -- |nbsp| If set to ``true``, the function is considered external
   and will be emitted as a weak symbol. False by default.

-  ``randomize-ra`` |nbsp| -- |nbsp| If set to ``true``, specifies that this function
   should use a randomized register for storing the return address instead of the one
   specified by ``redefine-ra``. False by default.

The generated snippet includes a part of the trace:

::

   ...
   core   0: 0x0000000000211d32 (0x00000097) auipc   ra, 0x0
   core   0: 3 0x0000000000211d32 (0x00000097) x1  0x0000000000211d32
   core   0: 0x0000000000211d36 (0x064080e7) jalr    ra, ra, 100
   core   0: 3 0x0000000000211d36 (0x064080e7) x1  0x0000000000211d3a
   core   0: 0x0000000000211d96 (0x00008082) ret
   ...

where ``jalr`` is ``fun3`` |nbsp| -- |nbsp| a weak symbol in the snippet (a stub for
the model) to which you want to link the user function.

SMC Blocks
----------

Add the ``smcgram`` key to your layout to configure self-modifying code
(SMC) blocks.

SMC blocks overwrite basic blocks based on the following configuration:

.. code:: yaml

   smcgram:
     smc-tgt-blocks: 0.5
     smc-overwriters:
       min: 1
       max: 1
     smc-mode: immediate

where:

-  ``smc-tgt-blocks`` |nbsp| -- |nbsp| Ratio relative to the total number of target
   basic blocks that can be overwritten by SMC blocks. By default, it is
   ``0.5``.

-  ``smc-overwriters`` |nbsp| -- |nbsp| The ``min`` to ``max`` range for the number of
   times the generated overwriting routine occurs in a random basic
   block.

-  ``smc-mode`` |nbsp| -- |nbsp| Defines when and how often the overwritten basic
   blocks are triggered. In the current implementation, the only
   possible mode is ``immediate`` |nbsp| -- |nbsp| basic blocks will be executed right
   after they are overwritten.


Random Scheduling
-----------------

Use the ``random-scheduling`` feature to apply a random scheduling pass
for the generated code. It reorders instructions according to a topology
sort of data dependency graph for each basic block of each function.

Random scheduling does not change the behavior of the generated program.

To enable ``random-scheduling``, use one of the following approaches:

-  Using the ``scheduling`` top-level key (preferred):

   .. code:: yaml

      scheduling:
        enabled: true

-  Using the ``random-scheduling`` key in ``options`` (outdated, but
   still supported):

   .. code:: yaml

      options:
        random-scheduling: true

-  Via snippy command line:

   ::

      -random-scheduling

Limitations
~~~~~~~~~~~

Snippy does not allow random scheduling for some instructions.
The reasons for this may vary.
There are instructions whose relocation could
cause changes in program behavior, which is prohibited.
For some opcodes, rescheduling is not implemented yet.

When snippy encounters instructions for which rescheduling is disallowed,
it splits the basic block into regions consisting of
either only allowed instructions
or only disallowed instructions.
It then reschedules instructions in the former regions,
keeping the latter ones untouched.

.. note::

   Due to technical limitations, rescheduling of very small regions
   (smaller than 4 instructions) is not performed.

Snippy does not allow rescheduling for the following instructions:

-  Branches and calls
-  Barriers/fences
-  Floating point ops
-  Traps/software interrupts
-  The last instruction in the last basic block of ``EntryFunction``
-  **RISC-V targets only**:

   -  All vector opcodes, including ``VSET*``
   -  ``EBREAK``, ``ECALL``
   -  ``FENCE``, ``FENCE_I``, ``SFENCE_VMA``
   -  ``UNIMP``, ``WFI``

.. note::

   Random scheduling does not affect `burst groups`_.
   This is intentional. Burst Mode uses its own randomization machinery
   and produces bursts of primary instructions which should not be
   mixed with ancillary instructions.

.. note::

   Random scheduling does not affect the code produced by `Histogram Patterns`_,
   because patterns are designed to generate instruction sequences
   with as much user control as possible, including
   how those sequences are randomized.

Configuring Max Size of Scheduling Region
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The larger the size of the basic code block,
the longer it takes to randomize it,
with the time growing considerably faster than linearly.
That is why random scheduling of large basic blocks is expensive.

To avoid slowdowns, snippy observes the size of each basic block and,
if its size exceeds certain limit,
splits the block into smaller regions of code.
Then snippy reschedules instructions within these regions,
which is faster than rescheduling the entire basic block.

The default limit (max size) is ``131072`` instructions.
The ``scheduling.max-region-size`` key allows you to set an arbitrary limit.
Example:

.. code:: yaml

   scheduling:
      enabled: true
      max-region-size: 20000

.. _`_options`:

Options
=======

As described in the `Running Snippy <#running-snippy>`__ chapter, you
can specify the options for your configuration either in the
configuration YAML file(s) or in the command line. The preferred
approach is to do it via a YAML file, so the examples in the guide have
the respective format.

You provide options via the ``options`` top-level key in configuration
file(s) or as includes (`sublayouts <#sublayouts>`__). If you specify
the same option in more than one YAML file, and then pass both files in
your snippy run, the options do not merge, and the first YAML file that
you pass takes precedence.

At the same time, the options you provide via the configuration files
have priority over the ones in the includes. The options you provide via
includes will be merged, and their number and the order in which you
pass them does not matter.

See the chapters that follow for details.

.. _`_specifying_options_in_yaml_files`:

Specifying Options in YAML Files
--------------------------------

.. note::

   This approach is preferred.

To specify options in the configuration YAML file(s), list them in the
``options`` key. You can use the ``options`` key in the following layout
files as examples or templates:

-  ``layout-example.yaml``

-  ``layout-accgroups.yaml``

For example, in ``layout-example.yaml``, the ``options`` key looks as
follows:

.. code:: yaml

   mtriple: "riscv64"
   mcpu: generic-rv64
   march: "rv64gc"
   model-plugin: None

You can also use the files specified below in the snippy command line to
generate the snippet based on the provided layouts without having to
enter long lists of options:

.. code:: yaml

   ./llvm-snippy layout-example.yaml
   ./llvm-snippy layout-accgroups.yaml

.. note::

   Although the preferred approach of specifying snippy options is to use a
   single YAML file with all required parameters, you can use more
   than one file as an argument and specify the ``options`` key in any
   of them. If you use more than one file to base the snippy run on, it
   merges the data from all files and uses it for the run.

.. _`_specifying_settings_as_options_via_command_line`:

Specifying Settings as Options via Command Line
-----------------------------------------------

You can specify snippy settings as options via the command line. For
this, when running a snippy configuration, first provide the options you
want to use, and then |nbsp| -- |nbsp| the configuration file. For example:

::

   ./llvm-snippy -mtriple=riscv64 -mcpu=<processor_model> <config>.yaml

The full list of all options you can use as settings is available in the
``llvm-snippy options`` section of the embedded snippy help. To call the
snippy help:

::

   ./llvm-snippy --help

.. _`_dumping_options`:

Dumping Options
---------------

You can dump all snippy options you specify using the following
command-line option:

::

   ./llvm-snippy -mtriple=riscv64 --dump-options

Warning Control Options
-----------------------

You can control the errors and warnings you get in your snippy runs. To
do it, you need to provide one of the following options followed by a
comma-separated list of warning categories that you want to be affected:

-  ``-Wdisable`` |nbsp| -- |nbsp| Disables getting specific warnings. For example:

   ::

      -Wdisable=<warning_category1>,<warning_category2>,...

   If you try to disable a category that does not exist, you will get an
   error.

-  ``-Werror`` |nbsp| -- |nbsp| Treats specific warnings as errors.

   Some warnings are treated as errors by default:

   -  ``non-reproducible-execution``

   You can convert these errors back to warnings by using ``-Wno-error``,
   as described below.

-  ``-Wno-error`` |nbsp| -- |nbsp| Does not treat specific warnings as errors (that is,
   to remove them from the list of warnings treated as errors).

   ``-Wno-error`` takes priority over ``-Werror``, which makes it
   possible to enable treating of all warnings as errors, and then
   disable it for some selected warnings. For example:

   ::

      -Werror -Wno-error=no-model-exec,memory-scheme

   treats all warnings as errors, except for the warnings of the
   ``no-model-exec`` and ``memory-scheme`` categories.

   The opposite is not possible. If you try to disable treating all
   warnings as errors by ``-Wno-error``, and then enable handling some
   warnings as errors via ``-Werror``, the result will be as if no
   ``-Werror`` is specified.

.. note::

   If you specify the ``-Werror`` and ``-Wno-error`` options via the command
   line, every occurrence of each appends to their value. For example,
   ``-Werror=A -Werror=B`` is equivalent to ``-Werror=A,B``.

.. _`_warning_categories`:

Warning Categories
~~~~~~~~~~~~~~~~~~

When you get a warning, you can see its category in parentheses. For
example:

::

   warning: (memory-access) Possibly wrong memory scheme: Following scheme may generate accesses outside of all provided RW sections in layout

   warning: (no-model-exec) Skipping snippet execution on the model: model was set to 'None'

So, if you do not want to keep getting such warnings, pass:

::

   -Wdisable=memory-access,no-model-exec

ABI Option
----------

You can set ABI to be used in the generated ``.elf`` file. For example:

::

   -mcpu=<processor_model> -mabi=lp64 -mattr="-f,-d,-c"

.. _`_generating_abi_with_respect_to_target`:

Generating ABI with Respect to Target
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

To automatically form a list of registers that need to be spilled to
follow a target ABI (callee-saved registers), use the
``--honor-target-abi`` option. When using this option, you must also add
the ``utility`` key to your layout with attributes that specify the
section for snippy to spill ``tp`` and ``gp`` to. For example:

.. code:: yaml

   ...
     - name:      utility
       VMA:       0x310000
       SIZE:      0x1000
       LMA:       0x310000
       ACCESS:    rw
   ...

Registers are "soft"-reserved |nbsp| -- |nbsp| the reserved register mechanism is no longer
intended to preserve ABI, just to increase registers pressure. This
means that even a reserved register can be used in ancillary instructions.

You can only reserve registers for main instructions. For more details,
refer to `Reserving Registers`_.

If one of the registers in a spill-list happens to be reserved via the
``--reserved-regs-list`` option, it is spilled anyway, and no error
or warning is raised.

.. important::

   When the ``--honor-target-abi`` option is used, the
   ``--spilled-regs-list`` option is ignored (if used) and the following
   warning is displayed:

   ::

      "warning: --spilled-regs-list is ignored: --honor-target-abi is enabled"


.. important::

   If you use this option, you cannot specify opcodes that
   require a stack pointer in the histogram. (For example, for RISC-V, this is ``C_LWSP``,
   ``C_LDSP``, ``C_SWSP``, ``C_SDSP``, ``C_FLWSP``, ``C_FLDSP``, ``C_FSWSP``,
   ``C_FSDSP``, ``C_ADDI16SP``, ``C_ADDI4SPN``.) You get the following error:

   ::

      "error: Incompatible options: When --honor-target-abi is enabled, generation of SP-relative instructions is not supported."


.. important::

   You must also specify the snippy `stack section <#stack-section>`__.

Preserving Caller-Saved Registers
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

If the code generated by snippy can make calls to external functions, you can request
the preservation of caller-saved registers around those calls.

Setting the option in the configuration file:

.. code:: yaml

  options:
    preserve-caller-saved-regs: [X, F, V]

Setting the option via the command line:

::

  -preserve-caller-saved-regs=X,F,V

If this option is specified, all caller-saved registers belonging to the passed
register groups (according to the ABI) are preserved around external function calls.
The notation uses the following abbreviations for register classes:

-  X stands for GPR (General Purpose Registers)

-  F stands for FPR (Floating-Point Registers)

-  V stands for vector registers

Also, when honor-target-abi is enabled, only live caller-saved registers are
preserved around external function calls.

Name of Generated Function
--------------------------

The default name of the function produced by llvm-snippy is "SnippyFunction".

This can be changed using the ``--entry-point`` option. It allows you to specify
a custom name for the generated function, which is useful when you want to call
it from a generic startup code. In case of generating several functions (like
with `generated-call-graph`_) this option renames the main (entry) function.

For example, if we want the entry function to be named "test_code":

.. code:: yaml

   options:
     entry-point: test_code

Or the same via command line:

::

  -entry-point=test_code

.. _`_last_instruction`:

Last Instruction
----------------

The default last instruction is ``EBREAK``.

If you want to set a custom last instruction, use the
``--last-instr=<string>`` option. To emit return, use ``RET``.

Use ``--last-instr=`` with no option specified to make no additional
last instruction.

.. _`_registers_subset_fix`:

Registers Management
--------------------

.. caution::
  If you specify spilled or reserved registers, verify you do not use the
  same register for both. A register can either be `spilled <#spilling-registers>`__
  or reserved by `register-reservation`_ (or `-reserved-regs-list`_)
  but not both at the same time.

.. _`_spilling_registers`:

Spilling Registers
~~~~~~~~~~~~~~~~~~

Use the ``spilled-regs-list`` option for the registers you want to spill
before the snippet execution. Once executed, the registers will be
restored.

.. important::

   You must also specify the snippy `stack section <#stack-section>`__.

Following is an example for the ``options`` key:

.. code:: yaml

   spilled-regs-list: [<string>]

where ``<string>`` is a list of registers to spill, for example,
``X1,X2,X3`` (comma-delimited).

.. important::

   When `--honor-target-abi option <#generating-abi-with-respect-to-target>`__
   is used, the ``--spilled-regs-list`` option is ignored and a
   warning is given.

In the following example, a spilled register (``X1``) is specified via
the command line. ``X1`` will be spilled in the prologue and restored in
the epilogue:

::

   ./llvm-snippy examples/layout-calls.yaml -seed=1 \
      -spilled-regs-list="X1,X2,X5"

.. _-reserved-regs-list:

Reserving Registers
~~~~~~~~~~~~~~~~~~~

Use the ``reserved-regs-list`` option for the registers that you want to
reserve and not use in the snippet code.

.. note::

   We do not recommend using this option as it reserves
   registers only for the primary instructions. However,
   ancillary instructions can still use these reserved registers.

.. warning::

   This option is deprecated and will be removed in a future major release.
   We recommend replacing it with `register-reservation`_. Adding a register to
   ``--reserved-regs-list`` is the same as adding it to the ``register-reservation``
   config with **SRW**.

Example for command line:

::

  ./llvm-snippy ./layout.yaml -seed=1 --reserved-regs-list=X1,X2,X3

The value of ``reserved-regs-list`` should be a comma-separated list of
register names. In the command line, spaces within the list are disallowed.

Alternatively it can be specified in YAML config under the ``options`` key (RISC-V, YAML flow format):

.. code:: yaml

  options:
    reserved-regs-list: [X1, X2, F10_D]

The same example in YAML block format:

.. code:: yaml

  options:
    reserved-regs-list:
      - X1
      - X2
      - F10_D

This option also accepts regular expressions. For example:

.. code:: yaml

  options:
    reserved-regs-list: [X10, "X2[0-9]"]

This code will reserve X10 as well as X20-X29 registers.

Register names are described in the `Register Naming`_ section.

Registers Initialization
------------------------

Initializing Registers in ``.elf``
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

To include initialization of registers with random values into the
output ``.elf`` file, use the ``--init-regs-in-elf`` setting in the command
line.

If you do not explicitly specify both ``init-regs-in-elf`` and
``initial-reg-yaml``, then snippy issues a
``non-reproducible-execution`` warning, which is treated as error by
default. In this case, snippy fails unless you pass
``-Wno-error=non-reproducible-execution``. For the details on how to
control errors and warnings, refer to the `Warning Control Options`_
chapter of this guide.

.. _RISC-V vector register initialization:

RISC-V Vector Register Initialization Modes
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use the ``--rvv-init-mode`` option to control how snippy initializes
vector registers. The following modes are available:

-  ``splats`` |nbsp| -- |nbsp| To use splats. It writes the value to ``xreg`` and moves
   it to ``vreg`` using the ``VMV.V.X`` instruction. This mode does not
   require an ``r`` section.

-  ``loads`` |nbsp| -- |nbsp| To use loads from the read-only section using the
   ``VL1RE8.V`` instruction.

-  ``slides`` |nbsp| -- |nbsp| To use slides for ``v0-v31`` initialization. It writes
   the value to ``xreg`` and slides it into ``vreg`` using the
   ``VSLIDE1DOWN.VX`` instruction. It repeats until ``vreg`` is filled.
   This mode does not require an ``r`` section.

-  ``mixed`` (default) |nbsp| -- |nbsp| To use slides for ``v0-v31`` initialization in
   `nomask mode <#nomask-mode>`__. And use loads for initialization ``v0`` as a mask for
   mask mode and slides for ``v1-v31`` in mask mode.

.. important::

   In the current implementation, you cannot set illegal configurations
   for the ``splats`` and ``slides`` modes. It is planned to remove this
   limitation in future releases.

.. _`_dumping_initial_registers_state`:

Dumping Initial Registers State
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. caution::

   This feature is not supported without a model plugin.

To get a dump with an initial registers state, run:

::

   ./llvm-snippy -mtriple=riscv64 -mcpu=<processor_model> \
       <config>.yaml -model-plugin=<model_plugin>.so -num-instrs=<int> \
       -seed=0 --dump-initial-registers-yaml[=<filename>] \
       -o layout.elf

where:

-  ``<config>.yaml`` |nbsp| -- |nbsp| Name of your configuration file.

-  ``--dump-initial-registers-yaml[=<filename>]`` |nbsp| -- |nbsp| Request for initial
   registers state to be dumped to file. The file name is optional. If
   you do not specify it, snippy uses the default value
   (``initial_registers_state.yml``).

.. _`_dumping_initial_registers_load`:

Loading Initial Registers State
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Snippy supports loading an initial register state from a file to a model.
This feature allows you to initialize registers with specific values rather
than random ones. The file format matches the one snippy uses to save registers
by means of the ``dump-initial-registers-yaml`` option, which makes it easy to
load initial values saved from a previous snippy run.

You can use the initial registers state dump to initialize registers on
the next run not to random but to the same values.

To load the initial registers dump file, use the
``--initial-regs-yaml=<filename>`` option:

::

   ./llvm-snippy -mtriple=riscv64 -mcpu=<processor_model> \
       <config>.yaml -model-plugin=<model_plugin> -num-instrs=<int> \
       -seed=0 --initial-regs-yaml=initial_registers_state.yml \
       -o layout.elf

where ``<config>.yaml`` is the name of your configuration file.

.. _`_value_histogram_valuegram`:

Value Histogram (Valuegram)
~~~~~~~~~~~~~~~~~~~~~~~~~~~

Configure a valuegram to initialize registers with values from a given
set before execution.

You can provide the data for a valuegram in the form of sequences and
mappings. They are backward compatible, and you can use both or either
of them, since they describe equal values. For example:

.. container:: formalpara-title

   **valuegram.yaml (example):**

.. code:: yaml

   histograms:
   - reg-type: X
     values:
       - [0xffff, 1.0]
       - type: bitvalue
         value: 0xffff
         weight: 1.0
       - [bitpattern, 1.0]
       - type: bitpattern
         weight: 1.0
       - type: uniform
       - [uniform, 1.0]
       - type: bitrange
         min: 0x8000000000000001
         max: 0x800fffffffffffff
         weight: 1.0
   ...

where the ``type`` options include:

-  ``bitvalue`` |nbsp| -- |nbsp| Specific bit value. You can provide a value in two
   formats:

   -  In the ordinary format of ``(-)(radix)num``

-  ``bitpattern`` |nbsp| -- |nbsp| Regular randomly generated bit pattern
   (evenly-spaced 1-s)

-  ``uniform`` |nbsp| -- |nbsp| Random uniformly distributed value

-  ``bitrange`` |nbsp| -- |nbsp| ``min`` to ``max`` range of bit values

You must include a valuegram as a separate YAML to your configuration
via the ``--initial-regs-yaml`` setting.

For example, if you run:

::

   ./llvm-snippy ./yml/layout-example.yaml -seed=1 --init-regs-in-elf \
      ./yml/valuegram.yaml

The result may look like:

::

   ....
   x8 <- 0x0080200802008020
   x9 <- 0x00000000000000FF
   x10 <- 0x2010080402010080
   x11 <- 0x992E2E3F0C6DA5A4
   x12 <- 0x00000000000000FF
   ....

where ``0x0080200802008020`` and ``0x2010080402010080`` are two
different bitpatterns.

.. _`-valuegram-operands-regs`:

Initializing Operand Registers
------------------------------

You can initialize all operand registers before each non-service
instruction via valuegrams. To do this, use the
``--valuegram-operands-regs`` option followed by the path to a YAML file
with initialization values to use. Operands that are addresses are not
initialized. For example:

.. code:: yaml

   ...
   options:
      valuegram-operands-regs: "registers.yaml"
   ...

.. important::

   If you use this feature together with `Histogram Patterns`_, then
   reinitialization will apply only to standalone opcodes from the histogram. This
   option does not apply to opcodes from patterns yet.

The input YAML file can have one of the following formats:

-  Specific register values. For example:

   .. code:: yaml

      registers:
              - [ X0,  0x03 ]
              - [ X7,  0x03 ]
              ...
              - [ F0,  0x01 ]
              - [ F1,  0x02 ]
              ...
              - [ V0,  0x0000d00000000002a000000000000001 ]
              - [ V1,  0x00000a00000000200b00000000000010 ]

-  Probabilistic patterns for groups of registers. The values you
   provide in this format are consistent with the format of
   `valuegrams <#value-histogram-valuegram>`__. For example:

   .. code:: yaml

      histograms:
        - reg-type: X
          values:
            - [uniform, 1.0]
            - [bitpattern, 1.0]
        - reg-type: F
          values:
            - [0123, 1.0]
            - [0xAA, 1.0]
        - reg-type: V
          values:
            - [0xD00000000002A000000000000001, 1.0]
            - [0xA00000000200B00000000000010, 1.0]

For example:

::

   ./llvm-snippy examples/layout-example.yaml -seed=1 \
      --init-regs-in-elf \
      --valuegram-operands-regs="./yml/valuegram.yaml"

.. _`_operands_reinitialization`:

Operands Reinitialization
-------------------------

You can per-opcode reinitialize all initializable operand registers using
``operands-reinitialization`` in layout.

.. important::

   Specifying ``operands-reinitialization`` together with the ``--valuegram-operands-regs``
   option is prohibited.

.. container:: formalpara-title

   **operands-reinitialization.yaml (example):**

.. code:: yaml

   operands-reinitialization:
      - type: valuegram
        weight: 2.0
        opcodes:
          - "FADD_S":
              - type: uniform
              - type: operands
                weight: 2.0
                values: [0x1.0p-1f, -inff] # Hex FP literals
              - type: operands
                values: [0x7f800001, 0x456] # SNaN and subnormal
              - type: operands
                values: [0x123, 0x456] # Encoded single-precision IEEE754 FP
          - "FADD_D":
              - type: operands
                values: # Each operand value could be specified via valuegram
                  - - [1.0d, 1.0] # Decimal FP literals
                    - [-nan, 1.0] # Negative qNaN
                  - -inf

As you can see in the example, operands-reinitialization is a list of
weighted data sources. The weight field is optional (1.0 by default) and
it determines the probability with which this data source will be selected
before each primary instruction initialization.

Currently, only the ``valuegram`` data source type is supported. It should include:

-  ``opcodes`` |nbsp| -- |nbsp| The list of the weighted valuegram opcode settings,
   which consist of an opcode regex and a list of weighted value sources.

   Value sources ``type`` includes:

   - ``uniform`` |nbsp| -- |nbsp| All considering operands will be reinitialized with
     uniformly generated values.

   - ``operands`` |nbsp| -- |nbsp| specific values for each operand.

      - ``values`` |nbsp| -- |nbsp| The ordered list of values. Floating point syntax
        and uniform are supported. The number of values must be equal to the number of
        initializable operands of all instructions that this regex matches. Also you
        can specify each value via valuegram, the same way as in the **histograms** and
        **imm-hist**.

.. note::

   If any opcodes specified in the histogram do not match any regex in the valuegram,
   they will not be reinitialized in this valuegram context.

   If some opcode matches multiple regex patterns in a single valuegram, the first
   matching entry will always be used for its reinitialization.

.. important::

   **RISC-V**:
   Reinitialization of ``VSET*`` operands via ``operands-reinitialization``
   is not supported, i.e. any matches to ``VSET*`` opcodes are ignored.
   To set operands of ``VSET*`` instructions, use
   `riscv-vector-unit config <#vector-unit-configurations>`__.

.. _`_final_registers_state`:

Final Registers State
---------------------

.. important::

   The state is obtained from the model, so this functionality is not
   supported without a model plugin.

.. caution::

   It is not recommended to use the results of comparing the final
   registers state obtained from the model with the state obtained from the
   device-under-the-test as a pass/fail criterion for the test. Such an
   approach may lead to false failures unless the ``initial-regs-yaml`` option
   is used to load registers (before snippet execution) in the model with
   values identical to those in the device-under-the-test.

To get a dump with final registers state after the execution, run:

::

   ./llvm-snippy -mtriple=riscv64 -mcpu=<processor_model> \
       <config>.yaml -model-plugin=<model_plugin>.so \
       -num-instrs=<int> -seed=0 \
       --dump-registers-yaml[=<filename>] \
       -o layout.elf

where:

-  ``<config>.yaml`` |nbsp| -- |nbsp| Name of your configuration file.

-  ``--dump-registers-yaml[=<filename>]`` |nbsp| -- |nbsp| Request for the final
   register dump file. The file name is optional. If you do not specify
   it, snippy uses the default value (``registers_state.yml``).

Execution Log
-------------

.. important::

   This feature is not supported without a model plugin.

By default, snippy prints the model execution log from a plugin to the
standard output. To redirect the log:

-  To a specific file, use the ``--trace-log <filename>`` option.

-  To a standard error (instead of the standard output), use ``-``
   instead of ``<filename>``, for example, ``--trace-log -``.

The program injects a special watermark line

::

   #===Simulation Start===

to clearly separate executions of the generation phase from the final
snippy execution.

Address Hazard Mode
-------------------

.. important::

   Address Hazard Mode is one of the `tracking modes`_. It requires a model plugin and
   a consistent initial state, see `Initial State in Tracking Modes`_.

In this mode, snippy tries to create a data dependency when forming the
address part of the memory instruction. To enable this mode, use the
``--enable-address-value-hazards`` option.

In the following example, an address for the second load in the register
``s1`` is formed by transforming it, adding the ``a0`` register value.
That way, the value of ``s1`` that was formed by the first load becomes
important, and a data hazard is formed here:

.. code:: asm

   ...
   lw s1, 0(a2)         // primary load instruction #1
   lui a0, 12
   addiw a0, a0, 1234
   add s1, s1, a0
   lw a1, 0(s1)         // primary load instruction #2
   ...

In some cases this feature does nothing:

*  Within `burst groups`_,
   since they cannot contain ancillary instructions, and therefore
   the instructions that form data hazards cannot be inserted.

*  Within code generated from Cartesian products (``*``)
   and from Repetitions (``^``) when `Histogram Patterns`_ are used,
   because it cannot contain ancillary instructions as well.

.. _`_stack_section`:

Stack Section
-------------

Add a stack section in the following cases:

-  When using functions and calls to them.

-  When setting up `environment
   initialization <#environment-initialization>`__ for the snippet.

-  If you want to call a program that snippy generated from an external
   application. In this case, you must also use the
   `--honor-target-abi option <#generating-abi-with-respect-to-target>`__ to properly save
   the register state.

To specify ``stack``, add a ``stack`` section to the layout file. This
makes the stack location and size configurable. For example:

::

   ...
     - name:      stack
       VMA:       0x0
       SIZE:      0x100000
       LMA:       0x0
       ACCESS:    rw
   ...

The access mask of a ``stack`` section must be ``rw``, otherwise you get
an error.

.. _`_external_stack`:

External Stack
~~~~~~~~~~~~~~

Another option is to use external application/system stack space. You
can use it in the same cases as a snippy stack space.

To enable using an external stack space, use the ``--external-stack``
option.

.. important::

   If you use this function, you cannot run snippy on a model. You get
   the following error:

   ::

      LLVM ERROR: Cannot run snippet on model: external stack was enabled.

Like the usual snippy stack option, it contradicts reserving a stack
pointer:

::

   error: Cannot configure external stack: stack pointer register is explicitly reserved.

.. _`_stack_pointers`:

Stack Pointers
--------------

By default, snippy uses any suitable random register as a stack pointer.
You can change the register to use as a stack pointer via the following
setting:

::

   --redefine-sp=

The options are:

-  ``any`` |nbsp| -- |nbsp| Any random suitable register. Suitable registers
   are not reserved and not spilled; registers ``X0``, ``X1``, ``X6``
   are excluded.

-  ``reg::R`` |nbsp| -- |nbsp| Any register, for example: ``reg::X7``, ``reg::X12``,
   etc.

-  ``SP`` |nbsp| -- |nbsp| Stack pointer register specified by the ABI.

-  ``any-not-SP`` |nbsp| -- |nbsp| Any random suitable register except SP.

**Default** is:

-  ``SP`` |nbsp| -- |nbsp| When the option ``--honor-target-abi`` is set to ``true``.

-  ``any-not-SP`` |nbsp| -- |nbsp| When the histogram contains SP-based instructions
   (For example, for RISC-V, this is ``C_LWSP``, ``C_LDSP``, ``C_SWSP``, ``C_SDSP``,
   ``C_FLWSP``, ``C_FLDSP``, ``C_FSWSP``, ``C_FSDSP``, ``C_ADDI16SP``, ``C_ADDI4SPN``.).

-  ``any`` |nbsp| -- |nbsp| In all other cases.

This setting has the same value in all functions in the call graph.

.. important::

   If you use this option with "any", "SP", or a register hat is a stack pointer
   (for example, "reg::X2" for RISC-V), you cannot specify in the histogram opcodes
   that require a stack pointer. (For example, for RISC-V, this is ``C_LWSP``,
   ``C_LDSP``, ``C_SWSP``, ``C_SDSP``, ``C_FLWSP``, ``C_FLDSP``, ``C_FSWSP``,
   ``C_FSDSP``, ``C_ADDI16SP``, ``C_ADDI4SPN``.) You get the following error:

   ::

      "error: Incompatible options: When the stack pointer is redefined to 'SP', generation of SP-relative instructions is not supported. Redefine it to 'any-not-SP' or remove SP-relative instructions from the histogram."

.. _`_return_address`:

Return Address
--------------

Snippy generates return instructions at the end of each secondary function and
in the main function if the ``--last-instr=RET`` option is specified. In these
instructions and in all generated call instructions it uses the same register for
return address, which is chosen at the configuration stage. You can control the choice
using the following option:

::

   --redefine-ra=

The options are:

-  ``any`` |nbsp| -- |nbsp| Any random suitable register. If the ``--honor-target-abi`` option
   is specified, the target ABI return address register is always chosen.

-  ``reg::R`` |nbsp| -- |nbsp| Specific register ``R``. If the register is not suitable to be
   used as a return address for at least one of the call instructions specified in the histogram, an error is issued.

-  ``RA`` |nbsp| -- |nbsp| Return address register specified by the ABI.

-  ``any-not-RA`` |nbsp| -- |nbsp| Any random suitable register except for RA.

**Default** is:

-  ``any``

The return address register must be distinct from stack pointer register; be cautious when using
this option in pair with ``--redefine-sp``. The configuration error may occur if:

- The same register is specified in both options. E.g. ``--redefine-ra=reg::X2 --redefine-sp=SP``

- There are not enough available registers to choose distinct ra and sp.


.. important::

   If ``--honor-target-abi`` and ``--redefine-ra=any-not-RA`` are both specified, ra is
   chosen among ABI caller-saved (temporary) registers because its value is dirty at the returning
   instruction. Using ``--honor-target-abi`` and ``--redefine-ra=reg::R`` with an ``R`` that is
   not caller-saved is discouraged because its value would not be preserved. The warning is issued in both cases:

   ::

      "warning: When using --honor-target-abi and --redefine-sp/ra=reg::R  options together, target ABI may not be preserved in case of traps: use these options in combination only for valid code generation"

::

   --preserve-ra

This flag enables return address value to be preserved in order to safely exit root function back to
caller code. This is done by spilling it to stack, as is done in the ``--honor-target-abi`` mode.

When the snippet uses an external stack, its prologue initializes the address and stack pointer registers (``x1`` and ``x2`` on RISC-V) selected by ``--redefine-ra`` and ``--redefine-sp``. The selected registers may differ from the ABI registers or exchange their roles.

If Snippy selects the ABI stack pointer register to hold return addresses, the
snippet's epilogue restores the caller's stack pointer and moves the saved return
address into the ABI return address register. A hard write reservation leaves
that register unchanged. The snippet then returns to its caller using that
register. Calls and returns within the snippet use the register selected by
``--redefine-ra``.

.. _`_static_stack`:

Static Stack
------------

Snippy can use a static stack, which means it does not rely on
the stack pointer value, instead, it calculates the stack location for each function statically.
This feature reserves part of the stack for every function, and each of them saves
its values to the predefined addresses in any call.

To enable static stack:

::

   --enable-static-stack=true

If no option is specified, snippy uses static stack **automatically** whenever possible.

Static stack can be explicitly disabled by ``--enable-static-stack=false``.

The feature is **not supported** (and therefore snippy does not enable it automatically) when:

- ``--honor-target-abi`` is enabled
- section ``stack`` is not provided
- external stack is provided
- calls to external functions are possible
- ``SMC`` is enabled
- ``--num-instrs=all`` is specified
- loop generation is possible

**Benefits** this feature provides:

- When a stack area is specified, it becomes possible to generate instructions with SP
  register operand and stack-pointer specific instructions. (For RISC-V, these
  include compressed SP-based instructions that implicitly use X2.)
- More registers are available because the SP register is no longer reserved.

**Drawbacks** of this feature:

- Snippets that use a static stack may occupy more stack space. The wider the function
  call graph, the greater the increase of the required stack size. We are going to
  implement some optimizations that would partially mitigate this effect in the future.
- Increasing the size of the ancillary code.

  - The size of each function body increases. Additional ancillary instructions
    are used to load the address of the function static stack area into the temporary register.
    This is done in both prologue and epilogue (for RISC-V, approximately 3 + 3 = 6 instructions).

  - Additional ancillary instructions are generated whenever a function is called. These
    are necessary to load the address of the callee static stack area (approximately 6 instructions
    per function call). This is necessary for spilling registers before a call and reloading them after a call.

  - Let us consider an example -- a snippet that contains three functions, each of which
    contains one call to another function, and let each function consist of 1000 instructions,
    i.e. total 3000 instructions. Static stack would add 6 instructions per function plus 6
    instructions per call, totaling 36 instructions, which represents an increase of approximately 1.2%.

.. _`_section_names_prefix`:

Section Names Prefix
--------------------

You can override the section names prefix in the output file using ``--sections-prefix=<string>``.

By default, snippy uses ``.snippy`` as the section names prefix. For example:

::

   .snippy.text.rx
   .snippy.data.rw
   .snippy.stack.rw

etc.

.. _type of output .elf file:

Type of Output ``.elf`` File
----------------------------

The type of the output ``.elf`` file is controlled by the ``--object-type`` option:

.. code:: shell

   --object-type=<type-of-output-file>

Where ``<type-of-output-file>`` should be one of:

* ``reloc`` - Relocatable object file plus `generated linker script`_. This is the default.
* ``exec`` - Executable .elf. To produce it, snippy uses ld.lld from the snippy pack, and feeds
  it with commands identical to those written to the `generated linker script`_.
* ``shared`` - Shared object: the same layout as ``exec`` plus dynamic section.

.. important::

   If ``--model-plugin`` is not ``none`` and you would like to obtain an executable ``.elf``,
   identical to the one executed by the model, specify the ``--object-type=exec`` option.

.. _`_target_specific_configurationrisc_v`:

Target-Specific Configuration -- RISC-V
=======================================

This chapter covers target-specific configuration and attributes.
Currently, it only covers RISC-V, but it will expand to other targets
accordingly once they become available.

.. _`_rvv_support`:

RVV Support
-----------

Snippy supports RVV and has some knowledge about its semantics to avoid (or produce by request)
illegal instructions and modes. Just specify vector instructions in the layout.

.. container:: formalpara-title

   **Example:**

::

   ./llvm-snippy -mtriple=riscv64 -seed=0 -march=rv64gcv_zvl256b \
       ./yml/layout-vector.yaml

where:

-  ``./yml/layout-vector.yaml`` |nbsp| -- |nbsp| A sample layout file with vector
   instructions.

-  ``--init-regs-in-elf`` |nbsp| -- |nbsp| A parameter that includes initialization of registers
   into the output ``.elf`` file. For the details, refer to
   `Initializing Registers in .elf <#initializing-registers-in-elf>`__.

-  ``./yml/memory-aligned.yaml`` |nbsp| -- |nbsp| A sample layout file used as an
   example of an aligned access scheme. For the details, refer to
   `Memory Scheme <#memory-scheme>`__.

.. _`_vector_unit_configurations`:

Vector Unit Configurations
~~~~~~~~~~~~~~~~~~~~~~~~~~

You configure reachable vector unit configurations by describing this
set via a dedicated configuration section.

You can specify the probability of selecting a new RVV configuration in
two mutually exclusive modes:

-  Histogram mode |nbsp| -- |nbsp| For this, you need to have ``VSET*``-like
   instructions in a histogram (see an example in the
   ``layout-vector.yaml`` file). This mode is preferable.

-  Biased mode |nbsp| -- |nbsp| For this, no ``VSET*`` instructions are allowed in
   histograms, and you specify the desired bias for the mode change
   directly. For the details, refer to `Biased Mode <#biased-mode>`__.

As a result, you have a random vector unit mode change on each ``VSET*``
in the code.

.. warning::

   If you do not specify a configuration, the only reachable RVV configuration is:

   ::

      { SEW=64, VL=2, TU, MU, VM=all_ones, LMUL=1, VXRM=rnu }

   Generally, this default RVV config does not provide testing coverage that
   is good enough for practical purposes.
   That is why if RVV testing is needed, then some description of reachable
   RVV configurations should be provided explicitly.

   Alternatively, you can pass the ``--riscv-rvv-use-uniform-distribution``
   command-line option to replace this default configuration with a
   distribution that is uniform over every legal SEW, LMUL, VMA, VTA, VL,
   VM and VXRM value. This way snippets exercise real vector-mode handling
   (varying ``vtype``/``vl``/``vm``/``vxrm``) even when no explicit
   ``riscv-vector-unit`` configuration is given.

.. _`_reachable_vector_configurations`:

Reachable Vector Configurations
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

You describe a set of reachable RVV configurations using settings that
you specify via a dedicated configuration section. If necessary, you can
then `dump the information on the dedicated section in the configuration
file <#rvv-configuration-dump>`__.

By default, if a certain RVV mode is set, snippy only generates the
instructions that are possible in this RVV mode, that is, the
instructions that are compatible with each other and this mode and do
not cause an exception.

The behavior when there is no opcode available for any RVV
configuration depends on the mode in which the generation takes place:

-  In `Histogram mode <#vector-unit-configurations>`__, snippy generates
   **all** configurations from ``riscv-vector-unit``. This is because, in
   this mode, the ``VSET*`` instructions are treated as ordinary
   instructions that are valid for any configuration.

-  In `Biased Mode <#biased-mode>`__, you must provide a valid opcode for
   any RVV configuration from ``riscv-vector-unit``, otherwise snippy
   generates an error:

   .. error::

      Incorrect RVV setup: there are none opcodes available for any RVV mode

   In this mode, the ``VSET*`` instructions cannot be used for any
   configuration, because they are considered support instructions.

.. important::

   For every vector burst group (see `Burst Mode`_) and every vector histogram
   pattern (see `Histogram Patterns`_), at least one compatible RVV configuration
   in ``riscv-vector-unit`` must be specified.
   A RVV configuration is considered compatible with:

   - burst group if at least one opcode from it is valid for this configuration
   - pattern if at least one opcode sequence from it is valid for this configuration

   Otherwise, snippy generates errors:

   - Cannot find suitable RVV configuration for burst group [<opcodes>].
   - Cannot find suitable RVV configuration for histogram pattern <name>.

.. note::

   Regardless of the weight of RVV configurations for which valid opcodes are
   available, at least one such configuration will be generated in each basic block. This is
   necessary in order to satisfy the opcode probabilities as much as possible.

Regardless of the generation mode, you can pass the
``--rvv-exclude-configs-without-available-opcodes`` option
to exclude RVV configurations without available opcodes from the
generation. The default value is ``false``.

.. note::

   The way some facilities function is specific to snippy, while
   some other facilities partially or fully match the `official RVV
   specification <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc>`__.
   We will provide the links to specific descriptions where applicable.

Below is the list of settings you can specify to control the set of
reachable RVV configurations for the snippet:

-  ``VL`` |nbsp| -- |nbsp| Vector length. ``VL`` sets the number of elements to be
   processed by instructions. For the details on ``VL``, refer
   `here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#35-vector-length-register-vl>`__.

   ``VL`` is selected from a weighted combination of:

   -  Unsigned integers (for example, ``2``, ``4``, ``Ox10``).

   -  ``max_encodable`` |nbsp| -- |nbsp| Maximum possible value of ``VL`` that you can
      set via a particular VSET instruction. A VSET instruction, in
      turn, has its own limitations that depend on the selected RVV mode
      and the mode-changing instruction.

      For example, the vector length is set as ``32``, but the main VSET
      instruction that sets this vector unit configuration cannot use
      it, as its max is ``16``. In this case, ``max_encodable`` is
      ``16``.

      .. important::

         Even though ``VL`` is taken from the RVV specification,
         currently, the definition of ``max_encodable`` does not fully
         match the one provided there. Consider the description above
         when setting ``max_encodable`` as the ``VL`` value.

   -  ``vlmax`` |nbsp| -- |nbsp| Compliant with RVV specification value:
      ``vlmax`` = ``LMUL`` * ``VLEN`` / ``SEW``. It behaves the same as
      ``max_encodable``, but it will not be selected if, according to the current
      situation, ``vlmax`` cannot be selected (for example, to change the RVV
      mode, opcode ``VSETIVLI`` is selected, where the maximum ``vl`` value that
      fits into the encoding is 31, and ``vlmax`` is greater than 31).

   -  ``any_legal`` |nbsp| -- |nbsp| Allows any legal value given the selected RVV mode
      and the mode-changing instruction.

-  ``VM`` |nbsp| -- |nbsp| Vector mask. Via ``VM``, you provide the mask value as per
   the RVV specification.

   ``VM`` is selected from a weighted combination of:

   -  Unsigned integers (for example, ``2``, ``0b10100``, ``0xFA``).

   -  ``all_ones`` |nbsp| -- |nbsp| The mask is selected to consist of ones only.
      The bit width of the mask is exactly ``VL``.

   -  ``any_legal`` |nbsp| -- |nbsp| Allows any value given the selected ``VL``.

   Not all vector instructions require or consume masks. For the details
   on vector masking, refer
   `here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#53-vector-masking>`__.

-  ``SEW`` (optional*) |nbsp| -- |nbsp| Selected element width. This parameter defines the widths
   of the elements in ``VL`` (in bits). Possible parameters are
   ``sew_8``, ``sew_16``, ``sew_32``, ``sew_64``.
   For them, you specify the relative weights.

   For the details on ``SEW``, refer
   `here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#341-vector-selected-element-width-vsew20>`__.

-  ``LMUL`` (optional*) |nbsp| -- |nbsp| Multiplier that allows you to pack multiple vector
   registers into a group. Possible parameters are
   ``mf8``, ``mf4``, ``mf2``, ``m1``, ``m2``, ``m4``, ``m8``.
   For them, you specify the relative weights.

   For the details on ``LMUL``, refer
   `here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#4-mapping-of-vector-elements-to-vector-register-state>`__.

-  ``mode-list`` (optional*) |nbsp| -- |nbsp| An exact list of ``{SEW, LMUL}``
   combinations to select from, with their relative weights. Use it when the
   set of modes you need cannot be expressed as a product of separate ``SEW``
   and ``LMUL`` distributions:

   .. code:: yaml

    mode-distribution:
      mode-list:
        - [[sew_8, m1], 1.0]
        - [[sew_64, m8], 3.0]
    # other fields...

   Here ``{sew_8, m1}`` and ``{sew_64, m8}`` are the only reachable
   ``{SEW, LMUL}`` combinations, selected with the probabilities ``0.25`` and
   ``0.75``.

   .. note::

      All ``{SEW, LMUL}`` combinations which are illegal for the target
      will be ignored. Illegal combinations are still controlled by
      `Pvill <#biased-mode>`__ |nbsp| -- |nbsp| it sets their total
      probability, while the weights inside ``mode-list`` are normalized to
      ``1 - Pvill``.

   .. important::

      ``mode-list``, ``SEW``, ``LMUL`` are marked as *optional\** because
      ``mode-list`` is specified **instead** of the ``SEW`` and ``LMUL`` keys
      of ``VTYPE``: you provide either both ``SEW`` and ``LMUL`` or a
      ``mode-list``, but never both at once.

-  ``VMA``, ``VTA`` |nbsp| -- |nbsp| Vector mask agnostic and vector tail agnostic
   modes. For the details, refer
   `here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#343-vector-tail-agnostic-and-vector-mask-agnostic-vta-and-vma>`__.

-  ``VXRM`` |nbsp| -- |nbsp| Fixed-point rounding mode. For the details, refer
   `here <https://github.com/riscv/riscv-v-spec/blob/master/v-spec.adoc#38-vector-fixed-point-rounding-mode-register-vxrm>`__.

-  ``marginal-priorities`` (optional) |nbsp| -- |nbsp| Specifies the tradeoff for
   the 3D ``{SEW, LMUL, VL}`` distribution. It does not add or remove
   any reachable configurations. In the configuration file, you only
   define separate *marginal* distributions for ``SEW``, ``LMUL``, and ``VL``.
   Due to `architectural constraints <https://github.com/riscvarchive/riscv-v-spec/blob/master/v-spec.adoc#342-vector-register-grouping-vlmul20>`__,
   all marginal distributions cannot simultaneously be satisfied exactly when an
   arbitrary configuration is given.

   ``marginal-priorities`` is defined by a weighted combination of:

   -  ``3d_uniform`` |nbsp| -- |nbsp| This option does not satisfy any marginal
      distribution exactly. It tries to balance the tradeoff across all three dimensions.
      It is the best one if you want to cover all possible ``{SEW, LMUL, VL}`` combinations.
      For example, the following configuration creates a true 3D-uniform distribution
      containing all legal configurations:

      .. code:: yaml

       mode-distribution:
         marginal-priorities:
           - [3d_uniform, 1.0]
         VL:
           - [any_legal, 1.0]
         VTYPE:
           SEW:
             sew_8: 1.0
             sew_16: 1.0
             sew_32: 1.0
             sew_64: 1.0
           LMUL:
             mf8: 1.0
             mf4: 1.0
             mf2: 1.0
             m1: 1.0
             m2: 1.0
             m4: 1.0
             m8: 1.0
       # other fields...

      With this option, combinations of ``{SEW, LMUL}`` that support only a few ``VL``
      values **from the configuration** are less likely to appear.

   -  ``sew_lmul`` (default) |nbsp| -- |nbsp| Distribution is built such that
      2D marginal distribution of ``{SEW, LMUL}`` is satisfied. For example,
      with the above config you would get the same number of modes with
      ``{sew_8, m1}`` as with ``{sew_32, m8}``.

      With this option, large ``VL`` values are less likely to appear.

   -  ``vl`` |nbsp| -- |nbsp| Distribution is built such that marginal distribution
      of ``VL`` is satisfied. For example, with the above config you would get
      the same number of modes with ``VL:1`` as with ``VL:16``.

      With this option, combinations of ``{SEW, LMUL}``
      that have small ``vlmax`` are less likely to appear.

      .. note::

         In this mode ``VL:max_encodable``, ``VL:vlmax``, and ``VL:any_legal`` have their
         ``VL`` limited to **global** ``VLMAX`` across all given ``SEW`` and ``LMUL``
         combinations.

.. _`_example_of_vector_configuration`:

Example of Vector Configuration
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Following is an example of vector options specific to RISC-V:

::

   ./llvm-snippy -mtriple=riscv64 -seed=0 \
      -mattr=+v ./yml/layout-vector.yaml \
      ./yml/riscv-vector-unit.yaml

where:

-  ``-mattr=+v`` |nbsp| -- |nbsp| An attribute that enables vector instructions.

-  ``./yml/layout-vector.yaml`` |nbsp| -- |nbsp| A sample layout file with
   VSETVL-like instructions.

-  ``./yml/riscv-vector-unit.yaml`` |nbsp| -- |nbsp| A sample layout file you can use
   to specify the vector unit configuration.

   .. container:: formalpara-title

      **riscv-vector-unit.yaml (example):**

   ::

      riscv-vector-unit:
        mode-distribution:
          VM:
            - [all_ones, 2.0]
          VL:
            - [max_encodable, 2.0]
            - [any_legal, 1.0]
          VXRM:
            rnu: 1.0
            rne: 1.0
            rdn: 1.0
            ron: 1.0
          VTYPE:
            SEW:
              sew_8: 1.0
              sew_16: 1.0
              sew_32: 1.0
              sew_64: 1.0
            LMUL:
              m1: 1.0
              m2: 1.0
              m4: 1.0
              m8: 1.0
              mf2: 1.0
              mf4: 1.0
              mf8: 1.0
            VMA:
              mu: 1.0
              ma: 1.0
            VTA:
              tu: 1.0
              ta: 1.0

   .. note::

      You do not need to list all values and set zero weights for
      those that you do not want to be generated.

-  ``./yml/memory-stride1.yaml`` |nbsp| -- |nbsp| A sample layout file used as an
   example of memory access scheme. For the details, refer to `Memory
   Strides <#memory-strides>`__.

.. _`_biased_mode`:

Biased Mode
~~~~~~~~~~~

To specify a mode-changing bias, add the ``mode-change-bias`` key to the
RVV-configuration YAML file. Use this mode to set:

-  ``P`` |nbsp| -- |nbsp| A fixed probability of an RVV mode change, regardless of the
   number and type of instructions in the input histogram. Can be either a number from 0.0 to 1.0
   or ``deduced``, which deduces the probability from the ``vset{i}vl{i}`` instructions in the histogram.

-  ``Pvill`` (optional) |nbsp| -- |nbsp| A probability that an illegal configuration (SEW, LMUL)
   will be selected when the opcode ``vset{i}vl{i}`` is selected. It is
   equivalent to the probability of setting a ``vill`` bit in a CSR
   ``vtype``. Defaults to ``0`` when omitted.

   When an illegal configuration is selected, snippy generates only the
   opcodes that are legal for that configuration. These opcodes must be
   explicitly specified in the histogram, otherwise snippy generates an
   error. For example:

   .. code:: yaml

      histogram:
             # Illegal when vill set
             - [VAADDU_VV, 1.0]
             - [VAADD_VX, 1.0]
             - [VADC_VIM, 1.0]
             ...

             # Legal when vill set
             - [VL1RE16_V, 1.0]
             - [VL1RE32_V, 1.0]
             - [VL1RE64_V, 1.0]
             ...

   After changing the configuration to a legal one, snippy continues to
   generate opcodes according to the whole histogram.

-  ``Pnomask`` (optional) |nbsp| -- |nbsp| A probability that, after a change
   of the vector configuration with a ``vset`` instruction, snippy switches
   into the *nomask mode* for the subsequent vector instructions.
   Defaults to ``0.33`` when omitted.

   .. _`_nomask_mode`:

   In the **nomask mode**, after a ``vset`` change of the vector
   configuration, only *unmasked* vector instructions are generated, that
   is, instructions that do not use a mask register. An instruction that
   explicitly uses the ``v0`` register as a mask (``vadc``, ``vsbc``, and
   ``vmerge``) in the nomask mode does **not** contain the value of ``VM``
   configuration field. Since no mask is required, the ``v0`` register is
   free and can be used by the generated code as an ordinary operand,
   including as the destination or temporary register of an instruction.

   In the **mask mode**, vector instructions can be generated both masked
   and unmasked, but in this case the ``v0`` register always holds the
   value specified by the ``VM`` field of the vector configuration. As a
   result, ``v0`` cannot be overwritten by the result of an instruction and
   cannot be used as the destination register.

   .. note::

      The default value ``0.33`` is chosen so that, on average, the number of
      masked instructions is twice as small as the number of unmasked ones.

   The numeric value of ``Pnomask`` means the following:

   -  ``1``: Always use the nomask mode. Every RVV mode change switches
      into the nomask mode, and a mask register is never generated.

   -  ``0``: Never use the nomask mode. Every RVV mode change keeps using a
      legitimately generated mask. In this case ``v0`` always holds mask value
      and cannot be used as the destination or temporary register.

   -  Greater than ``0`` but less than ``1``: On each RVV mode change,
      snippy switches into the nomask mode with the given probability. The
      higher the value, the more often the nomask mode is selected.

See an example below.

.. important::

   You cannot use ``VSET*`` instructions in the histogram in the biased
   mode, unless ``P: deduced`` is specified. That makes it possible to use
   ``Pvill`` with the `Histogram mode <#vector-unit-configurations>`__.

.. container:: formalpara-title

   **riscv-vector-ill.yaml:**

.. code:: yaml

   riscv-vector-unit:
     mode-change-bias:
       P: 0.2
       Pvill: 1.0
       Pnomask: 0.1
     mode-distribution:
       VM:
         - [all_ones, 2.0]
       VL:
         - [max_encodable, 1.0]
       VXRM:
         rnu: 1.0
       VTYPE:
         SEW:
           sew_8: 1.0
         LMUL:
           m8: 1.0
         VMA:
           mu: 1.0
         VTA:
           tu: 1.0

The ``mode-change-bias`` key represents the weight of mode changing
instructions relative to **all other** instructions in a histogram
(regardless of the instruction type). More specifically, the final
weight of ``VSET*`` instructions is calculated as follows:

::

   WEIGHT = WEIGHT_OF_ALL_INSTRUCTIONS_FROM_HISTOGRAM * mode-change-bias::P / 3

where it is divided by 3 because there are exactly 3 mode-changing
instructions: ``VSETVL``, ``VSETVLI``, ``VSETIVLI``.

For example, if ``mode-change-bias::P`` is ``1.0``, the probability to
encounter a ``VSET*`` instruction is about 50 %.

Example snippy run:

::

   ./llvm-snippy -mtriple=riscv64 -seed=0 -mattr=+v \
      ./yml/layout-vector-nvs.yaml ./yml/riscv-vector-ill.yaml \
      -num-instrs=1000

.. important::

   You need to have some possibly illegal instructions (like ``V1SR_V``) in histogram.
   Otherwise you will get an error "cannot create any primary instruction in this context",
   which informs you (in this case), that in an illegal context no possibly illegal instructions
   are found. In other contexts, this error may mean different things (like no legal found, etc.).


.. _`_rvv_configuration_dump`:

RVV Configuration Dump
~~~~~~~~~~~~~~~~~~~~~~

Use the ``-riscv-dump-rvv-config[=<filename>]`` option to dump
information on a declared RVV configuration.

You can omit specifying the filename. In this case, snippy prints the
information to stdout.

The resulting output looks similar to the following:

.. code:: yaml

    --- RVV Configuration Info ---
     - Derived VLEN: 128 (VLENB = 16)
     - Mode Change Decision Policy: Configuration Bias
     - Mode Change Probability: 0.5
     - VL Selection Rules:
       P: 0.66667 <vlmax>
       P: 0.33333 <any_legal>
     - VM Selection Rules:
       P: 0.66667 <all_ones>
       P: 0.33333 <any_legal>
     - Configuration Bag Listing:
       P: 0.25 Conf: { e64, m1, tu, mu, vxrm: rnu }/MaxVL: 2
       P: 0.25 Conf: { e64, m2, tu, mu, vxrm: rnu }/MaxVL: 4
       P: 0.25 Conf: { e64, m4, tu, mu, vxrm: rnu }/MaxVL: 8
       P: 0.25 Conf: { e64, m8, tu, mu, vxrm: rnu }/MaxVL: 16
       P: 0.5 Conf: {  Illegal Configurations:  1344 points }/MaxVL: 0
     - Configuration Bag Size: 4
     - State Cardinality: 30 ~ {MASKS}
    --- RVV Configuration End  ---


.. _Avoiding Unordered Memory Accesses to the Same Addresses:

Avoiding Unordered Memory Accesses to the Same Addresses
--------------------------------------------------------

The memory accesses performed by a single instruction when the same memory
location is accessed more than once are called *intersecting memory accesses*.
Unordered intersecting memory accesses can lead to
non-reproducible/unpredictable results of snippet execution,
which are generally undesirable.

RISC-V ISA has instructions that are capable of performing unordered
intersecting memory accesses. The ``riscv-disallow-intersecting-mem-accesses``
option is intended to avoid such accesses by providing these instructions
with non-intersecting memory addresses.

The option accepts a *regex* that should match the opcodes
for which intersecting memory accesses must be prevented.
Then snippy will produce only disjoint memory addresses for these opcodes.

.. code:: yaml

   # Prevent indexed-unordered vector instructions
   # from intersecting memory stores.
   options:
      mtriple: riscv64
      mattr: +v
      riscv-disallow-intersecting-mem-accesses: "VSUXEI.*"

.. important::
   Currently this feature supports only
   `indexed unordered <#indexed-loadstore>`__,
   `strided and strided-segmented <#strided-loadstore>`__ RVV stores.
   We believe this is sufficient to avoid unpredictable results of snippet
   execution on RISC-V targets.
   This may change in the future.

   Other opcodes, when they match the regex, are ignored.

.. warning::
   The functionality works only with
   `Strided Memory Schemes <#memory-strides>`__ (``access-ranges``).
   Other kinds of memory schemes (e.g.
   `Memory Eviction <#memory-eviction>`__,
   `Addresses Enumeration <#addresses-enumeration-scheme>`__,
   `Negative Memory <#negative-memory-scheme>`__ schemes)
   are unable to generate the disjoint addresses required for the feature
   to function. That is why the instructions that are capable of producing
   intersecting memory accesses but prohibited from doing so
   (by this option) take addresses only from the ``access-range`` memory
   schemes and ignore all others.

   The above means that
   when different kinds of memory schemes are used in the snippet
   and ``riscv-disallow-intersecting-mem-accesses`` is engaged as well,
   the memory accesses may be distributed unevenly.
   **We do not recommend using memory schemes other than** ``access-ranges``
   **in combination with this feature.**

.. note::
   RVV unordered store instructions that write only **one** element
   cannot write to the same memory location more than once.
   Therefore, snippets containing such instructions cannot
   be impacted by the intersecting memory accesses problem.
   Such instructions are not affected by the
   ``riscv-disallow-intersecting-mem-accesses`` option and
   are allowed to take addresses from all kinds of memory schemes.

Support for Floating-Point Control and Status Registers
-------------------------------------------------------

Accessing and Initializing ``fflags`` and ``frm`` CSRs
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Snippy supports accessing ``fflags`` and ``frm`` CSRs by means of the following
pseudoinstructions:

- ``ReadFFLAGS``, ``ReadFRM`` and ``ReadFCSR`` - Read CSR into a GPR.
- ``WriteFFLAGSImm``, ``WriteFRMImm`` and ``WriteFCSRImm`` - Write an immediate value into CSR.
- ``SwapFFLAGSImm``, ``SwapFRMImm`` and ``SwapFCSRImm`` - Save previous CSR value into a GPR and write immediate into it.
- ``WriteFFLAGS``, ``WriteFRM``, ``WriteFCSR`` - Write register to CSR. Best used in combination with `Operands Reinitialization <#operands-reinitialization>`__

These pseudoinstructions, in conjunction with
`Immediate Histograms <#immediate-histograms>`__, provide flexible manipulation
of static and dynamic rounding modes, reading, clearing and writing exception
flags, and so on. A few examples follow.

When `register initialization code <#initializing-registers-in-elf>`__ (``-init-regs-in-elf``) is used,
snippy emits service code that randomizes ``frm`` and ``fflags``.

Example: Specifying a rounding mode for each opcode. ``FADD_S`` uses randomized
rounding mode via DYN (thanks to the randomization of ``frm``), while ``FSUB_S``
uses RNE:

.. code:: yaml

  histogram:
    - [FADD_S, 1.0]
    - [FSUB_S, 1.0]
  imm-hist:
    opcodes:
      - "FADD_S":
          - [7, 1.0] # DYN
      - "FSUB_S":
          - [0, 1.0] # RNE
   # COM: RNE - 0b000
   # COM: RTZ - 0b001
   # COM: RDN - 0b010
   # COM: RUP - 0b011
   # COM: RMM - 0b100
   # COM: DYN - 0b111

Example: Controlled randomization of the dynamic rounding mode in the ``frm`` CSR.
The emitted FP instructions that engage DYN mode randomly use two (RNE, RTZ)
out of five available rounding modes:

.. code:: yaml

  histogram:
    - [WriteFRMImm, 1.0]
    - [SwapFRMImm, 1.0]
    - [ReadFRM, 1.0]
    - [WriteFRM, 1.0]
  imm-hist:
    opcodes:
      - "WriteFRMImm|SwapFRMImm":
          - [0, 1.0] # RNE
          - [1, 1.0] # RTZ
   operands-reinitialization:
     - type: valuegram
       opcodes:
         - "WriteFRM":
             - type: operands
               values: [0] # RNE
             - type: operands
               values: [1] # RTZ

Example: Read ``fflags`` and write immediate values into it:

.. code:: yaml

  histogram:
    - [ReadFFLAGS, 1.0]
    - [WriteFFLAGSImm, 1.0]
    - [SwapFFLAGSImm, 1.0]
  imm-hist:
    opcodes:
      - "WriteFFLAGSImm|SwapFFLAGSImm":
          - [0, 1.0] # Clear fflags. Other values can be used, but this is the simplest use case.

.. _`RISC-V pseudoinstructions`:

RISC-V Opcode Support Details
-----------------------------

.. note::

   RISC-V specifications use a dot (``.``) in the opcode mnemonics.
   Snippy uses an underscore (``_``) instead of a dot.

.. note::

   Snippy uses opcode names as defined in LLVM TableGen files.
   Therefore, the opcode names should not be assumed stable and
   may change depending on the LLVM version snippy is based on.
   For the actual list of supported opcodes,
   run snippy with ``-mtriple=.... -march=.... -list-opcode-names``
   or use `llvm-ie <#llvm-ie-documentation>`_.

Snippy-Specific Pseudoinstructions
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The following snippy-specific pseudoinstructions (pseudo-opcodes)
can be used in histograms:

*  ``PseudoC_JRB`` - Same as ``C_JR``.
*  ``PseudoNOP`` - Expands to ``ADDI x0, x0, 0``.
*  ``ReadFCSR``, ``ReadFFLAGS``, ``ReadFRM``,
   ``SwapFCSRImm``, ``SwapFFLAGSImm``, ``SwapFRMImm``,
   ``WriteFCSRImm``, ``WriteFCSR``, ``WriteFFLAGSImm``,
   ``WriteFFLAGS``, ``WriteFRMImm``, ``WriteFRM`` -
   See `Accessing and initializing fflags and frm CSRs`_.

.. note::

   ``PseudoC_JRB`` is deprecated. Use ``C_JR`` instead.

Opcode Limitations
~~~~~~~~~~~~~~~~~~

*  ``AUIPC`` - Incompatible with all `Self-check`_ modes.

.. _`_self_check`:

Self-Check
==========

.. important::

   Self-check features are not supported without a model plugin.

Self-check is one of the `tracking modes`_. The snippet must start
from the same state as the model plugin, see `Initial State in Tracking Modes`_.

Self-check is a code generation mode that supports validation of the results
of the primary instructions. The reference values are obtained from the
model plugin.

There are three families of self-check modes:

-  Memory-based ``code`` mode |nbsp| -- |nbsp| This is the default.
   After each ``N`` primary instructions, snippy materializes
   a reference value, and then inserts some ancillary code that stores
   this reference value together with the actual result of the primary
   instruction (its destination register) into the ``selfcheck`` section.
   After execution completes, you can compare the reference vs. actual values
   by means of an additional routine embedded into your harness.
   See `Memory-based Self-check`_.

-  Memory-based ``memory`` mode |nbsp| -- |nbsp|
   It is functionally the same as the ``code`` mode, but reference values
   are placed into the ``selfcheck`` section at build time, so ancillary code
   is not required. The result of the instruction (a destination
   register) is still stored into ``selfcheck`` by ancillary code.

-  Register-based ``checksum`` mode |nbsp| -- |nbsp| Snippy inserts code
   that computes and compares a running checksum on the fly and traps
   immediately if a mismatch is detected. This mode does not require a
   ``selfcheck`` section. See `Register-based Self-check (Checksum Mode)`_.

Legacy Self-Check Options
-----------------------------

The legacy method of enabling self-check and setting its mode is via options.
The ``selfcheck=<N>`` option enables self-check, and
the ``selfcheck-ref-value-storage=<mode>`` option selects its mode.

The options can be used in the CLI or placed under
the ``options`` key in the configuration file.

.. note::

   The ``--selfcheck`` option has the default value ``<N>`` of ``1``,
   so all primary instructions are self-checked if this option is used
   without parameters.

   If the ``selfcheck-ref-value-storage`` option is
   not provided, then the ``code`` mode is selected by default.

"selfcheck" Configuration Key
------------------------------------

In addition to the legacy way of enabling self-check
via options (see above), you can use the top-level ``selfcheck``
configuration key. Example:

.. code:: yaml

   selfcheck:
     mode: memory
     period: 5
     selfcheck-gv: true
     selfcheck-td-options:
       enable-selfcheck-rvv: true

where:

-  ``mode`` (required) |nbsp| -- |nbsp| Selects the self-check mode:

   -  ``code`` |nbsp| -- |nbsp| Memory-based. Reference values are
      materialized and stored in the ``selfcheck`` section at runtime.

   -  ``memory`` |nbsp| -- |nbsp| Memory-based. Reference values are
      materialized and stored in the ``selfcheck`` section at build time.

   -  ``checksum`` |nbsp| -- |nbsp| Register-based.
      See `Register-based Self-check (Checksum Mode)`_.

-  ``period`` (optional) |nbsp| -- |nbsp| Same meaning as ``<N>`` in
   ``options: selfcheck: <N>`` |nbsp| -- |nbsp| self-check occurs every ``period``-th
   instruction. Defaults to ``1``.

-  ``selfcheck-gv`` (optional) |nbsp| -- |nbsp| Same effect as the
   ``--selfcheck-gv`` command-line option. Defaults to ``false``.
   See `Exporting "selfcheck" Section Properties to Global Variables`_.
   Only applicable to memory-based modes.

-  ``selfcheck-td-options`` (optional) |nbsp| -- |nbsp| Target-dependent
   self-check options. For RISC-V, this currently supports:

   -  ``enable-selfcheck-rvv`` (optional) |nbsp| -- |nbsp| equivalent to the
      ``--enable-selfcheck-rvv`` option. Defaults to ``false``.
      See `Self-check for RVV`_.

.. important::

   You cannot specify the same setting (self-check period, ``selfcheck-gv``,
   ``enable-selfcheck-rvv``) both as a command-line option and inside the
   ``selfcheck`` configuration key at the same time.

Self-Check with Loops
---------------------

Self-check supports loops (see `Generating Loops`_) in all modes, and, when enabled,
floating-point and vector instructions (see
`Self-check for RVV`_) inside loops. Every iteration of a loop yields the
same side effects, so the reference values remain valid for all iterations.
See `Loops in Tracking Modes`_ for details and requirements.

Memory-Based Self-Check
-----------------------

After each ``N`` primary instructions,
snippy stores a reference value and the result of the
instruction (actual value) in the ``selfcheck`` section.
After snippet execution, the section is filled with actual and reference
values, which can be compared to find out if there are any differences.
To use this feature:

#. Enable self-check and select the mode:

   .. code:: yaml

      options:
         selfcheck: <N>
         selfcheck-ref-value-storage: <mode> # the default is code

   *  ``<N>`` defines self-check *period*, i.e. how many primary instructions
      skipped between *checkpoints*. For example, if N=3, then the
      1st instruction is self-checked, then the next two instructions
      are skipped, then the 4th instruction is checked and so on,
      i.e. each 3rd instruction is self-checked.

   *  ``<mode>`` selects the self-check mode. For the Memory-based Self-check,
      it should be one of: ``"code"``, ``"memory"``.

#. Add the ``selfcheck`` section with ``rw`` access rights to the layout in
   order to provide space in memory for holding actual/reference values.
   Example:

   .. code:: yaml

      sections:
      ...
          - name:    selfcheck
            ACCESS:  rw
            VMA:     0x310000
            SIZE:    0x100000
            LMA:     0x310000
      ...

   After snippet execution, the section is filled with ``K``
   "actual/reference" value pairs, where ``K`` is the number of *checkpoints*.
   Each value occupies 128 bits (unused upper bits are zeroed).
   There should be enough space in the section to hold all values,
   i.e. the size of the section should be at least ``K*2*16 = N*32`` bytes.
   Section format:

   ::

      ACTUAL-1, REF-1, ACTUAL-2, REF-2, ACTUAL-3, REF-3, ...

#. In Memory-based modes, the address and size of the ``selfcheck`` section
   together with some other parameters can be exported as global variables.
   This allows accessing the section contents after snippet execution
   from the code linked to the snippet.
   See more in `Exporting "selfcheck" Section Properties to Global Variables`_.
   To enable this feature:

   .. code:: yaml

      options:
         selfcheck-gv: true # the default is false.

Register-Based Self-Check (Checksum Mode)
------------------------------------------

Unlike the memory-based modes, the ``checksum`` self-check mode does not
store reference/actual value pairs in the ``selfcheck`` section for later
comparison. Instead, snippy inserts
inline instructions that:

1. Accumulate a running checksum (bitwise XOR) of the selfchecked
   register values into a spare register, as they are produced by the
   snippet.

2. Materialize the reference checksum computed from the model plugin’s
   execution into another register.

3. Compare the two registers and trap (``EBREAK``/``C.EBREAK`` on
   RISC-V) immediately if they differ.

Because the check happens inline and traps as soon as a mismatch is
detected, this mode requires neither the ``selfcheck`` section nor
the external tooling to detect a divergence.
The generated snippet checks itself while it runs.

To enable this mode, use the ``checksum`` value of the ``mode`` key:

.. code:: yaml

   sections:
       - name:      1
         VMA:       0x100000
         SIZE:      0x100000
         LMA:       0x100000
         ACCESS:    rx
       - name:      2
         VMA:       0x210000
         SIZE:      0x100000
         LMA:       0x210000
         ACCESS:    rw

   selfcheck:
     mode: checksum
     period: 1

   histogram:
       - [ADD, 1.0]
       - [SUB, 1.0]

The legacy way of doing the same via CLI:

::

   --selfcheck 1 --selfcheck-ref-value-storage=checksum

.. important::

   Limitations of the ``checksum`` mode:

   -  ``selfcheck-gv`` does not make sense with this mode (there is no
      ``selfcheck`` section to describe), and specifying both is an
      error.

   -  As with any self-check mode, ``AUIPC`` is not supported in the
      histogram.

Self-Check for RVV
------------------

Self-check for RVV is currently experimental. To enable it:

::

   --enable-selfcheck-rvv

.. _selfcheck-related global constants:

Exporting "selfcheck" Section Properties to Global Variables
------------------------------------------------------------

Self-check requires a certain amount of additional memory to be
available. If you need to learn where the ``selfcheck`` key is after
generation in other applications, add its properties (such as VMA, size,
and byte stride) to `global constants`_. This makes it possible to link
them as external variables.

To add the properties of the ``selfcheck`` key as global constants, use
the ``--selfcheck-gv`` setting. Once generated, global variables
explicitly indicate where the ``selfcheck`` key starts and ends.

Following is an example of the external user code to work with snippy
self-check global variables:

.. code:: c

   // Exported variables:
   extern const unsigned long long *__snippy_selfcheck_section_address;
   extern unsigned long long __snippy_selfcheck_section_size;
   extern unsigned __snippy_selfcheck_data_byte_stride;

   // Usage example:
   static const size_t SIZEOF_VALUES = (32/8); // Assume RV32.
   const char * check_selfcheck_section() {
     const char *p = (const char *)__snippy_selfcheck_section_address;
     const char * const end = p + __snippy_selfcheck_section_size;
     const size_t distance_to_next_pair = 2 * __snippy_selfcheck_data_byte_stride;
     for (; p < end; p += distance_to_next_pair)
       if (memcmp(p,
             p + __snippy_selfcheck_data_byte_stride,
             SIZEOF_VALUES))
         return p; // Comparison failure, return ptr to mismatched values.
     return NULL; // Success.
   }

.. _selfcheck annotation file:

Exporting Self-Check Annotations to a File
------------------------------------------

This feature works in conjunction with the memory-based self-check modes.
It makes it easy to find the PC of the primary instruction that
produced an actual value that does not match the reference value.

Self-check annotations are output to a YAML file whose name matches
the name of the generated ELF file,
but with the suffix ".elf" replaced with ".selfcheck.yaml".
The file is generated automatically when
any of the memory-based self-check modes is activated.

Annotations reside under the top-level ``selfcheck-annotation`` YAML key
and consist of ``K`` pairs of values:

*  ``address`` - the address of the data tuple
   (that contains actual and reference values)
   in the selfcheck section,

*  ``pc`` - the address of the primary instruction that yielded the values,

where ``K`` is the number of *checkpoints* in the snippet.

Example annotation file:

.. code:: yaml

   ---
   selfcheck-annotation:
   - address:         '0x310000'
     pc:              '0x1003C4'
   - address:         '0x310020'
     pc:              '0x100408'
   - address:         '0x310040'
     pc:              '0x100454'
   ...

.. _global constants:

Global Constants
================

In some scenarios, snippy produces global constants.
For example, this is necessary for
`RISC-V vector register initialization`_ and
`selfcheck-related global constants`_.

Read-Only Sections
------------------

When a snippet uses global constants,
a read-only section is required to hold constant data.

A description of the read-only section should be provided in
the ``sections`` entry of the snippy configuration file.
The next subsection provides an example based on ``./yml/layout-vector-init.yaml``.
You can use this file as a template for your own configuration.

.. _generated linker script:

Generated Linker Script
=======================

A linker script is generated by default when you run snippy and the
`type of output .elf file`_ is relocatable.

The linker script is intended to properly place
sections into the resulting executable image.
If you would like to use the snippet as a part of some application
(which is often so), then you have to pass information from
the linking script to the link stage of the application.
Use whatever means convenient for you to do this:
directly insert the contents of the generated script
into the application linking script,
or insert it indirectly,
e.g. by means of the linker ``INCLUDE()`` command, and so on.

Consider an example with a read-only section below:

.. container:: formalpara-title

   **Command line:**

.. code:: shell

   ./llvm-snippy -mtriple=riscv64 -mattr=+v \
       ./yml/layout-vector-init.yaml -num-instrs=100 -seed=0 \
       ./yml/memory-aligned.yaml \
       -init-regs-in-elf -o layout.elf

Notice the description of the read-only section
(the one with ``ACCESS: r``) in ``layout-vector-init.yaml``:

.. container:: formalpara-title

   **layout-vector-init.yaml:**

.. code:: yaml

   sections:
     - name:      1
       VMA:       0x310000
       SIZE:      0x100000
       LMA:       0x310000
       ACCESS:    r
     - name:      2
       VMA:       0x210000
       SIZE:      0x100000
       LMA:       0x210000
       ACCESS:    rx
     - name:      3
       VMA:       0x500000
       SIZE:      0x100000
       LMA:       0x500000
       ACCESS:    rw

   histogram:
       - [VADC_VIM, 1.0]
       - [VADD_VI, 1.0]
       - [VAND_VI, 1.0]
       - [VMERGE_VIM, 1.0]

.. container:: formalpara-title

   **Generated linker script, layout.elf.ld:**

.. code:: c

   MEMORY {
     SNIPPY (rwx) : ORIGIN = 2162688, LENGTH = 4194304
   }
   SECTIONS {
     .snippy.2.rx 2162688: {
     KEEP(*(.snippy.2.rx))
   } >SNIPPY
     .snippy.1.r 3211264: {
     KEEP(*(.snippy.1.r))
   } >SNIPPY
     .snippy.3.rw 5242880 (NOLOAD) : {
     KEEP(*(.snippy.3.rw))
   } >SNIPPY
   }

.. tip::

   Additional options for GCC-based toolchains:

   -  ``-T script-name`` |nbsp| -- |nbsp| Add this option to the GCC invocation to pass
      a custom linker script.

   -  ``--script=script-name`` |nbsp| -- |nbsp| Use this option to pass a custom linker
      script directly to ld.

   -  ``-Wl,--verbose`` |nbsp| -- |nbsp| Run the GCC link step with this option to get
      the environment default linker script.

.. _generated_linker_options_file:

Generated Linker Options File
=============================

Additionally, snippy generates a text file containing the linker options that users need to pass
to their linker. This enables the creation of a binary file identical to the one executed on the internal model.

.. important::

   **Why it matters?**
   Consider an example where you generate a snippet containing several
   functions that call each other for the rv32imc architecture. If the
   linker flags you use do not match those that snippy passes to its internal
   linker before model execution, your linker might compress some jal
   calls into c.jal instructions. Since this compression did not occur
   during the internal linking process, a trace mismatch will occur.

During snippet generation, alongside the ``<outname>.ld`` linker
script file, snippy generates the ``<outname>.ldargs`` file containing
all necessary linker options (empty if no specific options are required).

This way, when you have a config:

.. code:: yaml

  # layout-generated-linker-options.yaml
  options:
    mtriple: riscv32
    march: rv32imc
    num-instrs: 2000
    init-regs-in-elf: true
    num-instr-ancil: 5
    disable-linker-relaxations: true

  sections:
    - name: 1
      VMA: 0x1000
      LMA: 0x1000
      SIZE: 0x1000
      ACCESS: rx
    - name: 2
      VMA: 0x2000
      LMA: 0x2000
      SIZE: 0x1000
      ACCESS: rw

  histogram:
    - [ADDI, 1.0]
    - [JAL, 1.0]
  call-graph:
    entry-point: SnippyFunction
    function-list:
      - name: SnippyFunction
        callees:
          - foo
      - name: foo

And run snippy as follows:

.. code:: bash

  llvm-snippy layout-generated-linker-options.yaml -model-plugin=<SOME_MODEL> -o path/to/snippet

Then alongside the ``path/to/snippet.ld`` linker script you will see the ``path/to/snippet.ldargs`` file.
Then, to match the snippet executed on internal model you just need to pass this ``.ldargs`` file to your linker via the ``@`` argument:

.. code:: bash

   ld.lld path/to/snippet.elf -T path/to/snippet.ld @path/to/snippet.ldargs -o a.out

.. note::

   For more documentation on linker options file see ld manual: https://linux.die.net/man/1/ld

Additionally, you can pass the linker options file to your compiler driver, if
you do not call linker directly:

.. code:: bash

   riscv64-gcc startup.S path/to/snippet.elf -T path/to/snippet.ld -Wl,@path/to/snippet.ldargs -o a.out


Converting Traces
=================

Use the ``--trace-SNTF=<sntf_file_name>`` option to convert traces from the model to the
**SNippy Trace Format (SNTF)**. The model that you convert from must support callbacks.
If you set model to ``None``, you will get an error.

SNTF file format
----------------

A SNTF file begins with a **header** containing, after **#** (comments), the following, each on a new line:

1. Format name (SNTF)
2. Version
3. List of enabled features of the current version ``+<feature-name>`` (ex: ``+time``)
4. List of disabled features of the current version ``-<feature-name>`` (ex: ``-next-pc``)

Together, items 3 and 4 should list all features of the version from item 2.

.. note::

  Changes to the SNTF format are **additive only** within a fixed major
  version family: a minor version bump (e.g. 1.1 to 1.2) may only introduce
  new features, that is, new columns, while the syntax and semantics of all
  existing features and columns remain unchanged. Any change that violates
  these guarantees (e.g. altering, reordering, or removing existing
  features or columns) requires a major version bump. The probability of
  ever moving to a new major version, 2.0, is very low, which means
  backward compatibility will most likely never be broken: the main idea
  of the format is to add new feature flags, not break the old ones.

.. note::

  For any fixed major version N, a single compliant parser can support
  **all** versions N.x: parsers that support an older version remain
  compatible with newer versions within the same major version family, as
  long as they ignore unknown features and the columns corresponding to
  them.

All names of the features in **version 1.1**:

* ``time``
* ``pc``
* ``instr-code``
* ``next-pc``
* ``registers-changed``
* ``csrs-changed``
* ``memory-accesses``

You can enable or disable these features using the ``sntf-config`` key in your layout:

.. code:: yaml

  sntf-config:
    time: on
    pc: on
    instr-code: on
    next-pc: on
    registers-changed: on
    csrs-changed: on
    memory-accesses: on

**Header example:**

.. code:: yaml

  # SNTF
  # 1.1
  # +time
  # +pc
  # +instr-code
  # +next-pc
  # +registers-changed
  # +csrs-changed
  # +memory-accesses

After the header, each line contains the entries that were selected in the
header, separated by a whitespace.

The order of columns in each entry strictly follows the order of the
``+<feature>`` lines in the header: each enabled feature has its own
column, printed in the same order as the feature is listed in the header.
The only exception is ``csrs-changed`` — the only feature that does not
have its own dedicated column. If ``registers-changed`` is enabled, it
does not matter where ``csrs-changed`` is listed in the header: CSR
updates are always printed in the column of register updates
(``registers-changed``), separated from them and from each other by a
comma. If ``registers-changed`` is disabled, CSR updates are printed in
the column corresponding to the position of ``csrs-changed`` in the
header.

**Entry format:**

+-----------+------------+---------------+------------+---------------+-------------------------------+
|**Time in**|**Program** |**Instruction**|**Next**    |**Register**   |**Memory**                     |
|**nanosec**|**counter** |**code**       |**program** |**values if**  |**addrs if**                   |
|           |            |               |**counter** |**changed**    |**changed or read**            |
+-----------+------------+---------------+------------+---------------+-------------------------------+
|520        |000086d0    |11010093       |000086d4    |f4=017f7ff0    |2ff4fe98:W:fa,2ff4fe99:R:ee    |
+-----------+------------+---------------+------------+---------------+-------------------------------+

* ``time`` is synchronized with the moment the instruction was fetched from memory. For now, it is just a number of the instruction.
* Vector registers are printed element by element. Each element is 64 bits long:

  (``vlen`` = 128) ``v4=[1]:0000000000227c3d[0]:0000000100227c3d``

  (``vlen`` = 256) ``v7=[3]:00000f0000000001[2]:0000000000000a00[1]:0000b00000000000[0]:00000c0000000000``
* CSR updates are printed in the same column as register updates, in the form ``csr<csr-id>=<value>`` (e.g. ``csr1=00000000``).
* The format of memory accesses: ``<Addr>:<AccessType>:<Value>``.

  The access size is determined by the number of characters in the Value. ``AccessType`` can be either **W** (write) or **R** (read).

**Detailed example:**

The example below is a fragment of a real SNTF trace. Some columns of an
entry are printed only when there is data to report for them: if an
instruction made no memory accesses, the memory column is omitted; if no
registers or CSRs were changed, the register column is omitted as well.
Currently, this applies only to the register and memory columns — all
the remaining columns are always printed.

.. code:: yaml

   48 0000000010000054 81497357 0000000010000058 x6=0000000000000005,csr8=0000000000000000,csr3104=0000000000000005,csr3105=00000000000000c0
   49 0000000010000058 00010cb7 000000001000005c x25=0000000000010000
   50 000000001000005c 140c8c93 0000000010000060 x25=0000000000010140
   51 0000000010000060 028c8007 0000000010000064 v0=[1]:0000000000000000[0]:0000000000000000,csr8=0000000000000000 0000000000010140:R:00,0000000000010141:R:00,0000000000010142:R:00,0000000000010143:R:00,0000000000010144:R:00,0000000000010145:R:00,0000000000010146:R:00,0000000000010147:R:00,0000000000010148:R:00,0000000000010149:R:00,000000000001014a:R:00,000000000001014b:R:00,000000000001014c:R:00,000000000001014d:R:00,000000000001014e:R:00,000000000001014f:R:00
   52 0000000010000064 036d8c57 0000000010000068 v24=[1]:ffffffffffffffff[0]:fffffff2aff856b9,csr8=0000000000000000
   53 0000000010000068 00a209d7 000000001000006c v19=[1]:ffffffffffffffff[0]:ffffffffffffffff,csr8=0000000000000000
   54 000000001000006c 03db5393 0000000010000070 x7=0000000000000006
   55 0000000010000070 01615593 0000000010000074 x11=0000003742dd95c0
   56 0000000010000074 003956b3 0000000010000078 x13=0000000000000000
   57 0000000010000078 00000713 000000001000007c x14=0000000000000000
   58 000000001000007c 0040006f 0000000010000080
   59 0000000010000080 00000f93 0000000010000084 x31=0000000000000000
   60 0000000010000084 0c000d93 0000000010000088 x27=00000000000000c0
   61 0000000010000088 81bffed7 000000001000008c x29=0000000000000000,csr8=0000000000000000,csr3104=0000000000000000
   62 000000001000008c 7e002057 0000000010000090 csr8=0000000000000000
   63 0000000010000090 297bc2b7 0000000010000094 x5=00000000297bc000
   64 0000000010000094 cc628293 0000000010000098 x5=00000000297bbcc6
   65 0000000010000098 bef2a523 000000001000009c 00000000297bb8b0:W:2ff404b1
   66 000000001000009c 26a1f437 00000000100000a0 x8=0000000026a1f000
   67 00000000100000a0 e7440413 00000000100000a4 x8=0000000026a1ee74
   68 00000000100000a4 d0a42223 00000000100000a8 0000000026a1eb78:W:00000004
   69 00000000100000a8 41b205b3 00000000100000ac x11=080943f912ba21f3

So, in the entries above, the instruction ``0040006f`` changed no
registers and accessed no memory, so its entry line simply has no
register and no memory columns. The instruction ``7e002057`` changed
only a CSR, so its register column contains the CSR update alone. The
entries of the store instructions (``bef2a523`` and ``d0a42223``)
contain only the memory column.

For example, you can use the following layout:

.. container:: formalpara-title

   **layout.yaml**

.. code:: yaml

   options:
     mtriple: riscv64
     mcpu: generic-rv64
     num-instrs: 1000
     model-plugin: <model_with_callbacks>

   branches:
   ...
   sections:
   ...
   histogram:
   ...

Then, to convert the traces, run:

::

   llvm-snippy layout.yaml -trace-SNTF <sntf_file_name>

where ``<sntf_file_name>`` is the name of the output SNTF file, for
example, ``trace.sntf``.

The result of this conversion is the ``trace.sntf`` file.


.. _`_trace_end_pc_option`:

``--trace-end-pc`` Option
-------------------------

Additionally, you can use the ``--trace-end-pc`` option to set a
specific value of PC, which will be set at the end of the whole trace.
The default value is ``0``.

The SNTF format contains the ``next-pc`` field.
If you set the ``--trace-end-pc`` value, the trace uses it as ``next-pc`` when it reaches the end.
Otherwise, the ``next-pc`` value after the last executed instruction is set to ``0``.

.. _`_comparing_traces`:

.. _`_co_simulation`:

Co-simulation
=============

.. important::

   This feature is not supported without a model plugin.

Co-simulation allows you to run a generated snippy ``.elf`` file on
multiple models and perform a step-by-step comparison of their states.

The generation process uses only one "primary" model plugin |nbsp| -- |nbsp| the one
you specify in the ``model-plugin`` string. All other plugins are
"secondary", or co-simulation, models, and you specify them in the
``cosim-model-plugins`` string.

.. important::

   Do not use the same plugin for both ``model-plugin`` and
   ``cosim-model-plugins``: it leads to an undefined result.

To specify two or more models:

-  Via ``options``:

   .. code:: yaml

      model-plugin: <primary_model>
      cosim-model-plugins: [<cosim_model1>, <cosim_model2>]


-  Via snippy command line:

   ::

      -model-plugin=<primary_model> \
      -cosim-model-plugins=<model_1>,<model_2>

.. _`_state_comparison`:

State Comparison
----------------

At each step of the simulation, the program compares the state of each
model against a "primary" one. If the program finds a difference, it
issues an error and terminates further execution.

The program compares what the models report as changed or accessed by
the executed instruction:

-  the general-purpose, floating-point, and vector registers the
   instruction writes;

-  the bytes the instruction writes to memory;

-  the bytes the instruction reads from memory, if both models report
   the read;

-  the program counter.

If a model does not report changes, the program compares the
whole register file after each instruction and the whole memory before
and after the run instead.

.. warning::

   If at least one of the models does not report its changes,
   co-simulation becomes much slower. The cost of comparing the whole
   memory grows with the total size of the memory sections.

.. container:: formalpara-title

   **Error message:**

::

   LLVM ERROR: Interpreters states differ

The message lists the step, the address of the executed instruction, and
each differing register or memory range with the values from both
models.

Preceding the error message, you can also see a combined log from all
the simulator executions with messages from the respective simulators.
Use the log to check the last executed instruction and find the cause of
the error.

.. _`_trace_log`:

Trace Log
---------

.. _`_dump_filename`:

Dump Filename
~~~~~~~~~~~~~

When you use the ``--trace-log=<filename>`` with multiple models, a log
from all co-simulation models is redirected to the
``<filename>.plugin`` file. The "primary" model log is directed as
before. This way, each model gets its own log file.

.. container:: formalpara-title

   **Run example:**

::

   ./llvm-snippy -mtriple=riscv64 -mcpu=<processor_model> \
       ./yml/layout.yaml -num-instrs=100 -seed=0 ./yml/memory.yaml \
       -model-plugin=<model_plugin>.so -cosim-model-plugins=<co-sim_model>.so \
       --init-regs-in-elf -trace-log=log -o layout.elf

In this case, you get two files: ``log`` and ``log.<co-sim_model>``.

.. _`_range_of_instruction_addresses`:

Range of Instruction Addresses
------------------------------

You can specify the range of instruction addresses that you need
data from. Snippy then uses this setting to generate an output file with
the metadata of all useful addresses in a closed ``[first, last]``
interval in the hex format.

To specify the range:

-  Via ``options``:

   .. code:: yaml

        dump-intervals-to-verify: ""
        dump-intervals-to-verify: "-"
        dump-intervals-to-verify: "<filename>.yaml"

-  Via the command line:

   ::

      -dump-intervals-to-verify
      -dump-intervals-to-verify=-
      -dump-intervals-to-verify=<filename>.yaml

where you use:

-  ``""`` |nbsp| -- |nbsp| To dump the output to a default file
   ``${output_basename}.intervals-to-verify.yaml``.

-  ``"-"`` |nbsp| -- |nbsp| To dump the output to stdout.

-  ``"<filename>.yaml"`` |nbsp| -- |nbsp| To dump the output to ``<filename>.yaml``.

Supported Architectures
=======================

RISC-V
------

Wherever the manual mentions valid RISC-V *isa-string*,
it implies a string composed according to the
`RISC-V Extension Naming Conventions
<https://docs.riscv.org/reference/isa/v20260120/unpriv/naming.html>`_,
and then **converted to lowercase**.

   .. admonition:: Example

      ``rv32imafdc_zicsr``

Supported Base Integer ISAs and Extensions are listed below.

Base Integer RISC-V ISA
~~~~~~~~~~~~~~~~~~~~~~~

Snippy supports the following RISC-V Base Integer ISA strings:

- **rv32i** - Base Integer Instruction Set (32-bit)
- **rv64i** - Base Integer Instruction Set (64-bit)
- **rv32e** - Base Integer Instruction Set with 16 registers (32-bit)
- **rv64e** - Base Integer Instruction Set with 16 registers (64-bit)

RISC-V Extensions
~~~~~~~~~~~~~~~~~

RISC-V architecture is supported with the following extensions. For the details, refer to the RISC-V specifications.

.. important::

   The list of supported extensions provided in this chapter may be incomplete and is subject to change.


**Standard Extensions**

.. _RISC-V C extension:
.. If/when we decide to create a separate section about RISC-V C
   extension, the hyperlink references to it may remain the same.

- **I** - Base Integer Instruction Set
- **M** - Integer Multiplication and Division
- **A** - Atomic Instructions
- **F** - Single-Precision Floating-Point
- **D** - Double-Precision Floating-Point
- **C** - Compressed Instructions
- **V** - Vector Operations

**Zc* Code Size Reduction**

- **Zca** - Compressed non-floating-point
- **Zcb** - Simple code-size saving instructions
- **Zcd** - Compressed double precision loads and stores
- **Zcf** - Compressed single precision loads and stores
- **Zcmop** - Compressed May-Be-Operations
- **Zcmp** - Compressed Multiple-Register/Stack Operations
- **Zcmt** - Compressed table jump instructions

**Zi* Extensions**

- **Zicas** - Custom Atomic Operations
- **Zicbom** - Cache-Block Clean/Flush/Invalidate
- **Zicbop** - Cache-Block Prefetch
- **Zicboz** - Cache-Block Zero
- Main memory regions with both cacheability and coherence PMAs:

  - **Ziccamoa** - Support all atomics in A
  - **Ziccamoc** - Reliably support Zacas
  - **Ziccif** - Support instruction fetch with atomicity requirement
  - **Zicclsm** - Support misaligned loads and stores
  - **Ziccrse** - Support forward progress on LR/SC sequences

- **Zicond** - Integer Conditional Operations
- **Zicsr** - CSR Instructions
- **Zifencei** - Instruction-Fetch Fence
- **Zihintntl** - Non-Temporal Locality Hints
- **Zihintpause** - Pause hint
- **Zimop** - May-be operations

**Za* Extensions**

- **Za128rs** - Reservation set size of 128 bytes
- **Za64rs** - Reservation set size of 64 bytes
- **Zaamo** - Atomic memory operations
- **Zabha** - Byte and Halfword Atomic Memory Operations
- **Zacas** - Atomic Compare-and-Swap (CAS) Instructions
- **Zalrsc** - Load-Reserved/Store-Conditional Instructions

**Zba* Extensions**

- **Zba** - Address Generation Instructions
- **Zbb** - Basic Bit-Manipulation
- **Zbc** - Carry-Less Multiplication
- **Zbs** - Single-Bit Operations

**Zbk*, Zk* Cryptography and More**

- **Zbkb** - Bit Manipulation for Cryptography
- **Zbkc** - Cryptography Carry Operations
- **Zbkx** - Crossbar Permutation Instructions
- **Zkn** - NIST Suite: AES, SHA2, SM4, SM3
- **Zknd** - NIST AES Decryption
- **Zkne** - NIST AES Encryption
- **Zknh** - NIST Hash Functions (SHA-256, SHA-512)
- **Zkr** - Entropy Source (TRNG)
- **Zks** - ShangMi Suite: SM4, SM3
- **Zksed** - ShangMi SM4 Block Cipher
- **Zksh** - ShangMi SM3 Hash Function
- **Zkt** - Data Independent Execution Latency

**Zv* Vector Extensions**

- **Zvbb** - Vector Basic Bit-manipulation
- **Zvbc** - Vector Carry-less Multiplication
- **Zvfbfmin** - Vector BF16 Minimum Floating-Point
- **Zvfbfwma** - Vector BF16 Widening Multiply-Accumulate
- **Zvfh** - Vector Minimal Half-Precision Floating-Point
- **Zvfhmin** - Vector Minimal Half-Precision Floating-Point

**Zf*, Zd*, Zh* Floating-Point**

- **Zdinx** - Double-Precision Floating-Point in Integer Registers
- **Zfa** - Additional Floating-Point Instructions
- **Zfbfmin** - BF16 Minimum Floating-Point
- **Zfh** - Half-Precision Floating-Point
- **Zfhmin** - Minimal Half-Precision Floating-Point
- **Zfinx** - Single-Precision Floating-Point in Integer Registers
- **Zhinx** - Half-Precision Floating-Point in Integer Registers
- **Zhinxmin** - Minimal Half-Precision Floating-Point in Integer Registers


**Privileged Extensions**

- **Svinval** - Fine-Grained Address-Translation Cache Invalidation

Specifics of Supported Extensions
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Compressed Instruction Limitations
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
The following instructions from **C** extension are not supported with
`-honor-target-abi <#generating-abi-with-respect-to-target>`__ option:
``C_ADDI16SP``, ``C_ADDI4SPN``, ``C_LDSP``, ``C_LWSP``, ``C_SDSP``, and ``C_SWSP``.

Svinval recommendations
^^^^^^^^^^^^^^^^^^^^^^^

The most basic **Svinval** tests can be generated by the following config:

.. code:: yaml

   # llvm-snippy svinval-supervisor.yaml -o svinval.elf
   options:
     mtriple: riscv64
     march: rv64i_svinval
     num-instrs: 1000
     model-plugin: None
   sections:
     - name: 1
       VMA: 0x10000
       LMA: 0x10000
       SIZE: 0x10000
       ACCESS: rx
     - name: 2
       VMA: 0x20000
       LMA: 0x20000
       SIZE: 0x10000
       ACCESS: rw
   histogram:
      # supervisor instructions from svinval
      - [SFENCE_INVAL_IR, 1.0]
      - [SFENCE_W_INVAL, 1.0]
      - [SINVAL_VMA, 1.0]
      # some other memory operations
      - [SD, 1.0]
      - [LD, 1.0]

.. note::

  Replace supervisor instructions with **HINVAL_FVMA** and **HINVAL_VVMA** to
  generate test for hypervisor svinval instructions

However, semantics of the instructions from the **Svinval** extension depend on the
source registers used (**X0** or others). And the above config chooses source
registers randomly. This means that the probability of generating **X0** as at least
one operand is ``2/32``. To increase the probability of generating **X0** as a
source register you can explicitly reserve other registers. We will also add
`Operands Reinitialization Config <#operands-reinitialization>`__ to specify
values that are written to source registers:

.. _svinval-hypervisor:

.. code:: yaml

   # llvm-snippy svinval-hypervisor.yaml -o svinval.elf
   options:
     mtriple: riscv64
     march: rv64ifd_svinval
     num-instrs: 1000
     model-plugin: None
     # reserve X10-X31
     reserved-regs-list: ["X[123][0-9]"]
     entry-point: svinval_random
     honor-target-abi: true
     external-stack: true

   sections:
     - name: 1
       VMA: 0x10000
       LMA: 0x10000
       SIZE: 0x10000
       ACCESS: rx
     - name: 2
       VMA: 0x20000
       LMA: 0x20000
       SIZE: 0x10000
       ACCESS: rw
   histogram:
      # hypervisor instructions from svinval
      - [HINVAL_VVMA, 1.0]
      - [HINVAL_GVMA, 1.0]
      # some other memory operations
      - [SD, 1.0]
      - [LD, 1.0]
   operands-reinitialization:
     - type: valuegram
       weight: 1.0
       opcodes:
         - "HINVAL_GVMA":
             # address spaces
             - type: operands
               values: [0, 0]
             - type: operands
               values: [0, 1]
             - type: operands
               values: [1, 0]
            # hand-written virtual-address
             - type: operands
               values: [1, 0x20000]
         - "HINVAL_VVMA":
             - type: operands
               values: [0, 0]
             - type: operands
               values: [0, 1]
             - type: operands
               values: [1, 0]
             - type: operands
               values: [1, 1]

With this config, the probability of choosing **X0** as a source register is ``1/5``.
However limiting the number of available registers might affect generation of
all instructions from histogram. Let us take a look at a possible solution to
this problem that involves generating 2 snippets with custom call graph.

The first snippet will reuse the :ref:`config above <svinval-hypervisor>` that
produces a ``svinval_random`` function.

The second snippet is generated using the following config:

.. code:: yaml

  # llvm-snippy svinval-caller.yaml -o svinval-caller.elf
  options:
    mtriple: riscv64
    march: rv64ifd_svinval
    num-instrs: 300
    model-plugin: None
    entry-point: top_level
    honor-target-abi: true
    external-stack: true
  # same sections
  sections:
     - name: 1
       VMA: 0x10000
       LMA: 0x10000
       SIZE: 0x10000
       ACCESS: rx
     - name: 2
       VMA: 0x20000
       LMA: 0x20000
       SIZE: 0x10000
       ACCESS: rw
   histogram:
     - [FLD, 1.0]
     - [FLW, 1.0]
     - [FSD, 1.0]
     - [FSW, 1.0]
     - [SD, 1.0]
     - [SW, 1.0]
     - [FNMADD_D, 1.0]
     - [FNMSUB_S, 1.0]
     - [JAL, 1.0]

   call-graph:
     entry-point: top_level
     function-list:
       - name: top_level
         callees:
           - svinval_random
       - name: svinval_random
         external: true

This config generates random code that uses all available registers and
periodically calls ``svinval_random`` that was generated previously. Now we
need to link ``svinval-caller.elf`` and ``svinval.elf`` together and we
get a random snippet with normal generation of instructions from the second
config and constrained generation of svinval instructions that increases probability
of using **X0** as source register.

AArch64
-------

Snippy currently supports only the **AArch64** (A64) base ISA
and a handful of its “basic” instructions. The supported
subset is intended mainly for demonstration and simple
testing purposes; the list of supported and tested instructions can be found in
the test/tools/llvm-snippy/aarch64 directory.


.. rst-class:: break_before

.. include:: llvm-ie.rst