# NeoNano

**NeoNano** is a light terminal text editor written in C, built on top of **GNU nano**, featuring a native **Language Server Protocol (LSP 3.17)** client without heavy external dependencies and keeping its simplicity.

## Features (v0.1.0)
- **Native POSIX LSP 3.17 Client (`src/modules/lsp/`):** Communicates directly with language servers (`clangd`, `rust-analyzer`, `pyright`, `gopls`) over non-blocking `pipe()` + `fork()` streams using `Content-Length` framing and UTF-8 byte offsets.
- **Inline Autocompletion:** Press `Tab` (after an identifier) or `Ctrl+P` to request completions, automatically handle cold AST preamble builds, and cycle through candidates directly in the buffer and status bar.
- **Clean Architecture:** Keeps core GNU nano diffs minimal (< 50 lines across `nano.c` and `winio.c`) to simplify upstream rebases.
- **GPLv3 Licensed:** Preserves full compatibility with GNU nano's license.

## Prerequisites

Install the build dependencies and at least one Language Server (such as `clangd` for C/C++):

* **Fedora / RHEL:**
  ```bash
  sudo dnf install -y gcc make autoconf automake gettext-devel groff pkgconf-pkg-config texinfo ncurses-devel clang-tools-extra
  ```

* **Debian / Ubuntu:**
  ```bash
  sudo apt update && sudo apt install -y build-essential autoconf automake autopoint gettext groff pkg-config texinfo libncurses-dev clangd
  ```

* **Arch Linux:**
  ```bash
  sudo pacman -S --needed base-devel texinfo ncurses clang
  ```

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
