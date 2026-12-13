# NeoNano

**NeoNano** is a lightweight terminal text editor written in C, built on top of **GNU nano**, featuring a native **Language Server Protocol (LSP 3.17)** client with zero heavy external dependencies.

## Features (v0.1.0)
- **Native POSIX LSP 3.17 Client (`src/modules/lsp/`):** Communicates directly with language servers (`clangd`, `rust-analyzer`, `pyright`, `gopls`) over non-blocking `pipe()` + `fork()` streams using `Content-Length` framing and UTF-8 byte offsets.
- **Inline Autocompletion:** Press `Tab` (after an identifier) or `Ctrl+P` to request completions, automatically handle cold AST preamble builds, and cycle through candidates directly in the buffer and status bar.
- **Clean Architecture:** Keeps core GNU nano diffs minimal (< 50 lines across `nano.c` and `winio.c`) to simplify upstream rebases.
- **GPLv3 Licensed:** Preserves full compatibility with GNU nano's license.

## Prerequisites
- Build tools: `gcc`, `make`, `autoconf`, `automake`, `gettext`, `texinfo`, `ncurses-devel`
- Language servers (optional, for autocomplete): `clangd` (C/C++), `rust-analyzer` (Rust), `pyright` (Python), or `gopls` (Go)

## Build & Install

```bash
git clone https://github.com/AleSZLucero/neonano.git
cd neonano
./autogen.sh
./configure --prefix=$HOME/.local
make -j$(nproc)
make install
```

## Usage
Open any supported source file (`.c`, `.h`, `.cpp`, `.py`, `.rs`, `.go`) and press **`Tab`** while typing an identifier:

```bash
neonano main.c
```
