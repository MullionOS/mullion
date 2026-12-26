# Third-party code in src/acpica

This directory is mostly ACPICA, Intel's ACPI Component Architecture,
taken from release **20261217** in December 2026: the file
`acpica-unix-20261217.tar.gz` from github.com/open-acpica/acpica,
SHA-256 `4befda42e8b2bcce932b144727bf9f77228b49ca5329bf24d5f271966fb7bac2`.

Every ACPICA source file is dual-licensed, `BSD-3-Clause OR
GPL-2.0-only` in its own SPDX line, and this project takes it under
**BSD-3-Clause**, whose text is `LICENSE.BSD-3-Clause` beside this file.
The MIT-licensed tree around this directory may use it, on the terms of
decision 8's amendment in CLAUDE.md; the GPL option is not used and the
tree does not become GPL.

| Here | Upstream | Licence | Changed |
|---|---|---|---|
| `include/*.h` | `source/include` | BSD-3-Clause OR GPL-2.0-only | no |
| `include/platform/acenv.h`, `acenvex.h`, `acgcc.h`, `acgccex.h`, `achaiku.h` | `source/include/platform` | BSD-3-Clause OR GPL-2.0-only | no |
| `components/{dispatcher,events,executer,hardware,namespace,parser,resources,tables,utilities}/*.c` | `source/components/...` | BSD-3-Clause OR GPL-2.0-only | no |
| `LICENSE.BSD-3-Clause` | the release's top level | - | no |

"No" means byte-identical to the release. `tools/acpicacheck.sh` says
so, given the tarball: it compares every file here with its original.
Any change this project needs is made in `compat/` and `glue/`, never in
those files.

Left out on purpose: the debugger, the disassembler, the compiler and
the tools, none of which a kernel runs; the other platform headers; and
`components/resources/rsdump.c`, which is copied but not built - it is
the debugger's resource dumper, and Linux leaves it out as well.

## Written here (MIT, the tree's licence)

- `compat/KernelExport.h` - what ACPICA's Haiku platform header includes,
  and the reason ACPICA is built as Haiku.
- `glue/osl.c` - the AcpiOs functions, ACPICA's OS services layer.
- `glue/mullion.c` - ACPICA started and its namespace walked.
- and outside this directory, `include/acpibridge.h` and
  `src/kernel/acpibridge.c`, the kernel's half of the OS layer.
