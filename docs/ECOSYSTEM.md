# TECH Ecosystem Status

This document maps the expansion roadmap to files currently present in the
repository.

| area | files | validation |
|---|---|---|
| Stable spec | `docs/SPEC.md`, `docs/grammar.peg` | `make test-spec` |
| Conformance | `tests/conformance/*.tech` | `make test-conformance` |
| Build system | `tech.toml`, `bootstrap/stage1/build.tech`, `./tech build` | `make test-tools-pure` |
| Package manager | `bootstrap/stage1/install.tech`, `./tech install` | `make test-tools-pure` |
| Registry | `bootstrap/stage1/registry.tech` | `make test-tools-pure` |
| Standard library expansion | `stdlib/string.tech`, `json.tech`, `http.tech`, `crypto.tech`, `time.tech`, `collections.tech`, `random.tech`, `log.tech`, `test.tech`, `regex.tech`, `encoding.tech`, `archive.tech` | module-level growth pending |
| Pure OS boundary | `stdlib/syscall.tech`, `stdlib/platform*.tech` | `make test-syscall` |
| Pure runtime | `bootstrap/stage1/runtime.tech` | `make test-runtime` |
| Pure JIT | `bootstrap/stage1/jit.tech`, `emit_*.tech` | `make test-jit-pure`, `make test-cross-pure` |
| Documentation | `tools/doc.tech`, tutorials, cookbook, migration guide | `make test-tools-pure` |
| IDE support | `tools/lsp.tech`, VS Code, Vim, Emacs, Tree-sitter skeletons | `make test-ecosystem` |
| Debugger | `bootstrap/stage1/debugger.tech`, `tools/dap.tech` | `make test-tools-pure` |
| Formatter/linter | `tools/fmt.tech`, `tools/lint.tech`, `tech.fmt.toml` | `./tech fmt`, `./tech lint` |
| FFI | `stdlib/ffi.tech` | facade seed |
| CI/CD | `tools/ci.tech`, `[ci]` in `tech.toml` | `./tech ci` |
| Cross-platform | `stdlib/platform*.tech`, target table in `tech.toml` | `make test-cross-pure` |

The status is deliberately split between **landing zone**, **compiles**, and
**full parity**. A landing zone means the API and ownership boundary exist; it
does not claim that the old implementation has been deleted.
