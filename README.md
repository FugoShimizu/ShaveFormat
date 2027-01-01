<img src="assets/logo.svg" alt="Shave Format logo" width="96" height="96">

# Shave Format

[![Release](https://github.com/FugoShimizu/ShaveFormat/actions/workflows/release.yml/badge.svg)](https://github.com/FugoShimizu/ShaveFormat/actions/workflows/release.yml) [![Licence](https://img.shields.io/badge/licence-MIT-blue.svg)](LICENSE)

Shave Format is an opinionated formatter and linter with a native C++ command-line tool and a VS Code extension. Line width is its only formatting preference.

Supported languages are C, C++, C#, Java, Go, Rust, Kotlin, Swift, PHP, JavaScript, TypeScript, Ruby, Python, JSON, HTML, and CSS, including JSX, TSX, ERB, JSONC, and SCSS.

## Formatting

Shave Format normalises layout, performs supported syntax transformations, and synchronises documentation. It is not limited to whitespace changes: compatible declarations can be merged or split, and eligible returns made explicit. Comment text is rewritten to one sentence per logical line without sentence-ending full stops, and comment notation is converted. Transformations require established semantic conditions. The linter reports detected violations and review candidates.

Layout follows syntax rather than the input's nonsemantic whitespace. Comments do not determine code wrapping or blank lines. Line width defaults to 128 Unicode code points, excluding indentation and separately handled comments. Use `--chars 0` to disable width-based wrapping; required structural line breaks remain. Protected content and indivisible tokens may exceed the limit. Reformatting with the same settings must not change the result.

## Installation

### Command-line tool

Download `shavefmt-<platform>.tar.gz`, or `shavefmt-win32-x64.zip` on Windows, from [Releases](https://github.com/FugoShimizu/ShaveFormat/releases), extract it, and place `shavefmt` (`shavefmt.exe` on Windows) on `PATH`. Platforms are `darwin-x64`, `darwin-arm64`, `linux-x64`, `linux-arm64`, and `win32-x64`; check the release assets for availability. macOS binaries require macOS 14.0 or later, and Linux binaries require glibc 2.28 or later. Windows on Arm runs the x64 binary through x64 emulation. Each archive also contains `LICENSE` and `THIRD_PARTY_NOTICES`.

### VS Code

Download the matching `.vsix` from [Releases](https://github.com/FugoShimizu/ShaveFormat/releases) and run **Extensions: Install from VSIX...** in VS Code. Targets are `darwin-x64`, `darwin-arm64`, `linux-x64`, `linux-arm64`, `win32-x64`, and `win32-arm64`, which bundles the x64 binary for x64 emulation; check the release assets for availability. The extension bundles its native binary and requires VS Code 1.100.0 or later and a trusted workspace.

To format on save, add this to `settings.json`:

```json
{"editor.formatOnSave": true, "editor.defaultFormatter": "foogoo.shavefmt"}
```

The `shavefmt.chars` setting controls line width and defaults to `128`; `0` disables width-based wrapping.

### Agent skill

Install the `apply-standards` skill in Claude Code with:

```bash
claude plugin install apply-standards --marketplace FugoShimizu/ShaveFormat
```

For other agents such as Codex, run `npx skills add FugoShimizu/ShaveFormat --skill apply-standards`. For the Claude apps, download `apply-standards.zip` from [Releases](https://github.com/FugoShimizu/ShaveFormat/releases) and upload it as a custom skill. The skill runs Shave Format through the command-line tool on `PATH` or the binary bundled with the VS Code extension, then fixes the reported warnings and any violations of the coding-standard rules that Shave Format does not apply.

### Build from source

Requirements are Git, a C17 compiler and a C++23 compiler, CMake 3.20 or later, Python 3.10 or later, Node.js, and tree-sitter CLI 0.27.3 on `PATH`. Use tree-sitter runtime 0.27.3 with language ABI 15 support, pinned below to the same commit as the [release workflow](.github/workflows/release.yml). The workflow uses Node.js 22; its [CLI installer](.github/actions/tree-sitter-cli/action.yml) records the release assets and checksums.

The commands below use Bash and run from the repository root after cloning. On Windows, use a Bash environment with the native compiler toolchain available.

```bash
git clone --recursive https://github.com/FugoShimizu/ShaveFormat.git
cd ShaveFormat
```

Build the pinned runtime into a project-local directory:

```bash
(
	set -eu
	runtime_source="$(mktemp -d "${TMPDIR:-/tmp}/shaveformat-tree-sitter.XXXXXX")"
	trap 'rm -rf -- "$runtime_source"' EXIT
	git -C "$runtime_source" init -q
	runtime_commit=a1e07467b9bcfffe154936c496450ef0f7c0e80a
	git -C "$runtime_source" fetch -q --depth 1 https://github.com/tree-sitter/tree-sitter.git "$runtime_commit"
	git -C "$runtime_source" checkout -q FETCH_HEAD
	configure_args=(
		-S "$runtime_source"
		-B "$runtime_source/build"
		-DCMAKE_BUILD_TYPE=Release
		-DBUILD_SHARED_LIBS=OFF
		-DCMAKE_INSTALL_LIBDIR=lib
		-DCMAKE_POLICY_DEFAULT_CMP0091=NEW
		-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
		"-DCMAKE_PROJECT_INCLUDE=$PWD/tools/TreeSitterHardening.cmake"
	)
	cmake "${configure_args[@]}"
	cmake --build "$runtime_source/build" --config Release --parallel
	cmake --install "$runtime_source/build" --config Release --prefix "$PWD/.tree-sitter-runtime"
)
```

Build the formatter; CMake generates the extended parsers during the build:

```bash
(
	set -eu
	cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DTREE_SITTER_ROOT="$PWD/.tree-sitter-runtime"
	cmake --build build --config Release --parallel
)
```

The executable is `build/shavefmt` (`build/shavefmt.exe` on Windows). CMake also copies it to `vscode-extension/bin/shavefmt-<platform>[.exe]`.

## Usage

From the repository root after building, write changes, format standard input, or check files without writing:

```bash
./build/shavefmt --write src/
./build/shavefmt --stdin --lang cpp < src/Main.cpp
./build/shavefmt --check --fail-on-skip src/
```

These are independent examples. Review changes before committing them.

### Options

| Option | Description |
|---|---|
| `-w`, `--write` | Write successful formatting results; otherwise files are not modified. |
| `-c`, `--check` | Check without writing and fail when changes are required. |
| `--diff` | Show differences; combine with `--check` to fail on required changes. |
| `-l`, `--lang ID` | Select the language for standard input or an explicitly named file. |
| `-m`, `--chars N` | Set non-negative line width. |
| `--stdin` | Read standard input and write the result to standard output; requires `--lang`. |
| `--no-lint` | Disable lint analysis, not formatting or input/output diagnostics. |
| `--fail-on-skip` | Fail on skipped inputs and explicitly named paths through symbolic links. |
| `-h`, `--help` | Show command help. |
| `-v`, `--version` | Show the version. |
| `--` | Treat subsequent arguments as paths. |

Separate values with a space: `--chars 100`, not `--chars=100`. Language IDs and extension aliases are case-insensitive; a conflicting known file name or extension is rejected. `--check` and `--write` are mutually exclusive. `--stdin` cannot be combined with `--check`, `--write`, `--diff`, or file paths.

Directory scans exclude dependency, build, and hidden directories, lockfiles, and minified JavaScript/CSS. Explicit paths bypass their own name exclusion, not exclusions below them. Symbolic links are never followed. For directories, `--lang` is ignored with a notice; each file uses VS Code's file-name association when one exists, otherwise its extension, and otherwise its first line.

## Diagnostics and limitations

Diagnostics go to standard error: `[warn]` reports lint, partial-formatting, or unformatted-embedded-code warnings; `[notice]` provides notices and guidance; `[skip]` identifies unformatted inputs. Warnings alone do not fail the command. Warning positions on successful output refer to formatted text, which can differ from the file on disk under `--check`.

| Exit status | Meaning |
|---|---|
| `0` | Success, a permitted skip, or no supported input outside check mode. |
| `1` | Required changes or no supported input in check mode; a missing or unsupported named path; an operation failure or cancellation; or an input or path rejected by `--fail-on-skip`. On POSIX, cancellation ends the process with the received signal instead. |
| `2` | Invalid command-line usage. |

Skipped or failed formatting retains the original input bytes. Successful formatting does not prove arbitrary program equivalence or compliance with every coding rule. Partial formatting preserves unread regions, unsupported embedded content, or child code that was skipped. The corresponding warning is emitted; `--fail-on-skip` does not reject successful partial formatting.

For an unexpected result, report the version, command, diagnostics, expected behaviour, and a minimal input through [Issues](https://github.com/FugoShimizu/ShaveFormat/issues), after removing sensitive information.

Input and output are each limited to 16 MiB. Each parse has a time limit, and some parsers have documented limits. Successful output is UTF-8 without a BOM, using LF for generated lines; files read through an encoding declaration are written in the declared encoding, other non-UTF-8 bytes are kept as they are, and protected content retains its required bytes.

## Development

### Tests

Build the native targets first and run the commands below from the repository root. Use npm in addition to the build requirements; the release workflow uses Python 3.13. Language-specific checks need the corresponding toolchains, and unavailable checks are not evidence of coverage.

Install extension dependencies and build the JavaScript required by its process-integration test:

```bash
(
	set -eu
	npm ci --ignore-scripts --prefix vscode-extension
	npm run build --prefix vscode-extension
)
```

Run the main checks, stopping at the first failed command:

```bash
(
	set -eu
	ctest --test-dir build -C Release --output-on-failure --no-tests=error
	bash tools/golden_test.sh
	python3 tools/verify_golden_syntax.py
	python3 tools/verify_node_type_names.py
	python3 tools/verify_runtime.py ./build/shavefmt
	node tools/VerifyExtension.cjs ./build/shavefmt
	python3 tools/verify_semantic_preservation.py
	python3 tools/verify_local_corpus.py
	python3 tools/verify_space_random_ast.py
)
```

On Windows, ensure `python3` resolves to the intended interpreter.

### Extension packaging

After building the native binary and installing extension dependencies, select a VSIX target matching that binary:

```bash
(
	set -eu
	cd vscode-extension
	npx --no-install vsce package --target "<platform>"
)
```

Replace `<platform>` with `darwin-x64`, `darwin-arm64`, `linux-x64`, `linux-arm64`, `win32-x64`, or `win32-arm64`. The package command runs the configured prepublish build.

## Documentation

- [Coding standards](CODING_STANDARDS.md): formatting and coding rules.
- [Formatter specification](docs/formatter_spec.md): transformations, preservation, diagnostics, and resource limits.
- [Line-breaking specification](docs/line_breaking_spec.md): wrapping rules and examples.
- [Token-spacing specification](docs/token_spacing_spec.md): spacing by syntactic role.

## Licence

[MIT](LICENSE) © 2026 Fugo Shimizu
