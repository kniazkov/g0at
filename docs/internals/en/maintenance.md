# Maintaining comments and guides

[Contents](index.md) · [Русский](../ru/maintenance.md)

## Source readability

A reviewer should be able to open a file, identify its job and trace a table entry
to the code that uses it. Apply these checks across the compiler, runtime, public
headers, tools, examples, tests and build scripts.

- Start each hand-written C source or header with a Doxygen file comment. Give its
  actual filename in `@file`. In `@brief`, describe the operation or contract in
  one English sentence. For example, `gc_admission.h` checks whether the test VM
  may collect garbage after an `ARRAY` instruction. Keep issue history in Git or
  in a linked design note. Spell out unfamiliar project terms where they first matter.
- Give each enum member and each row of a dispatch table its own line. A row should
  show its key and handler or value together, including aliases and reserved entries.
  Use C designated initializers such as `[BLOAD] = exec_binding,` for enum-indexed
  tables. Use named struct fields for registrations and group long catalogs by purpose.
  Keep a long list of named build or test cases vertical. Compact numeric
  vectors, short argument lists and literal input data can keep their natural layout.
- Keep one convention from the first entry to the last. In a documented catalog,
  attach each description to the entry it explains. Align short descriptions within
  a group. Move details that exceed the line width into the surrounding documentation.
  Keep the operation's meaning in one place. For opcodes it lives in `opcodes.h`,
  while the dispatch and disassembly tables show their respective mappings.
- Preserve published numeric values, ordering with runtime meaning, and exact fixture
  bytes. Change generated files through their generators and upstream code through
  the project's dependency workflow.
- Review the whole list after adding a member. Read the file summary without the issue
  open, check shared handlers and aliases, and remove comments about future additions.
  Run `bash scripts/check_style.sh` from the repository root. It checks clang-format 18,
  hand-written C file headers and the layout of named records in implementation tables.
  It compares both VM tables with the published opcode list.
  Reviewers check the meaning of the descriptions and their agreement with the code.

## What belongs beside a declaration

State why a function exists and which stage calls it. Add non-obvious ownership,
lifetime, failure and partial-result rules. Explain units, sentinels or ordering
when the type/name does not express them. Do not repeat every self-explanatory
parameter, getter or assignment. English is used for C comments; overview pages
have matching English and Russian versions.

Put an algorithm's reasoning next to the decision that depends on it: why a join
ignores terminated paths, why a loader delays publication, or why an unknown call
invalidates knowledge. Keep exact API rules in the header and connect them to a
guide with `@see`; do not maintain multiple copies of a long contract.

## When a subsystem changes

1. Review its entry point, owner/destructor and error paths, not just the edited line.
2. Update the appropriate page from the [implementation map](architecture.md) in
   both languages. Distinguish a current limitation from an invariant.
3. Prefer a registered fixture when explaining an analysis rule. Include the actual
   `.goat` and `.expect` files; do not paste a second independently edited program.
4. Run the relevant suite and documentation generation. Check the generated HTML,
   because a link working on GitHub can still be unresolved in Doxygen.
5. Keep CI status separate from prose review. Passing tests establish their stated
   assertions, not complete correctness of the documentation.

## Reading the generated documentation

Run `bash scripts/check_docs.sh` from the repository root and open
`build/doxygen-check/html/index.html`. The check configuration includes production
code, public headers, tools and test code/support. Generated Unicode/schema tables
are excluded from API extraction: their source and update workflow are documented
in [tools](tools.md). Third-party code is outside this guide's ownership scope.

The Markdown filter expands `<!--! ... -->` commands for Doxygen 1.9.8. GitHub
hides those directives and exposes adjacent canonical source links. Each embedded
analysis source must have a nonempty expectation file and be in the normal test
manifest. This validation does not execute the tests; use [testing](testing.md).

The older implementation book explicitly describes named revisions. Use it for
background, but verify present-day paths and contracts against these guides and
current headers before changing code. These overviews cover subsystem boundaries;
they are not a claim that every helper needs a new comment.
