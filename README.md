# zc

The compiler and command line tool for the **Zarc** programming language.
`zc` turns `.zrc` files into C and runs your C compiler on the result.

## Install

`zc` is one file (`zarc` is the same file under another name). You also need a C compiler on the machine (`cc`, `gcc` or `clang`), because that
is how `zc` produces the final program.

**Linux and macOS**

```sh
curl -fsSL https://raw.githubusercontent.com/VALENCESE/zc/master/install.sh | sh
```

This downloads a prebuilt binary from the latest release, or builds from source if there is none
for your machine, and installs two commands to `~/.local/bin` (no sudo): `zc`, the compiler, and
`zarc`, which runs `.zrc` files directly. Prebuilt binaries exist for Linux x86_64, aarch64 and 32-bit ARMv7
(a Raspberry Pi 3 on a 32-bit OS) and for Apple Silicon Macs; other machines build from source.

**From a clone**

```sh
git clone https://github.com/VALENCESE/zc && cd zc
./install.sh              # or: make install      (use PREFIX=/usr/local with sudo for everyone)
zc --version
```

**Windows:** `zc` needs a POSIX system. Install WSL (`wsl --install`), then use the Linux
instructions inside it. A native Windows build is not done yet.

**C compiler:** Debian/Ubuntu `sudo apt install build-essential`, Fedora `sudo dnf install gcc`,
macOS `xcode-select --install`.

Uninstall with `make uninstall` (same `PREFIX`).

## Run programs like Python

```sh
zarc hello.zrc            # compiles on the first run, then starts the cached program instantly
```

A script can start with a shebang line and be run directly:

```zarc
#!/usr/bin/env zarc
main :: () { print("hello") }
```

```sh
chmod +x hello.zrc && ./hello.zrc
```

Compiled programs are cached in `~/.cache/zarc` (`ZARC_NO_CACHE=1` to bypass, delete the folder
to clear it). Debug checks (integer overflow traps) are on, as in `zc run`.

## Use

```
zarc <file.zrc>                         run a program (cached)
zc run   <file.zrc> [extra.c ...] [-lLIB -LDIR -IDIR]   compile and run (overflow checks on, -O0)
zc build <file.zrc> [extra.c ...] [-lLIB -LDIR -IDIR] [-o out] [--release]  executable
zc check <file.zrc>                       parse and type-check only
zc emit  <file.zrc>                       print the generated C
```

Editor/LSP support lives in [`lsps/`](./lsps) (Neovim + VS Code; see `lsps/README.md`).

```sh
zc run examples/hello.zrc
```

## What the language supports in v0.4

```zarc
square :: (x: int) -> int { x * x }          -- functions; the last expression is the return value

main :: () {
    name = "Zarc"                            -- immutable by default
    score = @0                               -- '@' makes it mutable
    for i in 0..10 { score += square(i) }    -- '0..10' is exclusive, '0..=10' inclusive
    if score > 100 and name == "Zarc" {      -- and / or / not, if / else if / else
        print("big: {score}")                -- interpolation; print(a, b) joins with spaces
    }
    taut(score > 0, "score must be positive")   -- Luau-style check, always on
    half = score as float / 2                -- 'as' widens, 'as!' truncates
}
```

- Types: `int` (64-bit), `float` (double), `bool`, `str`, `void`, and your own classes. Integer literals adapt to float.
- Statements: declarations, assignment (`=`, `+=`, `-=`, `*=`, `/=`, `%=`), `if`, `while`, `loop`,
  `for`, `return`, `break`, `continue`.
- Classes: fields with defaults, creation with field names, methods with `self` or `@self`, nested classes:
  ```zarc
  Player :: class {
      name: str,
      hp: int = 100,

      hit :: (@self, n: int) { self.hp -= n }
      alive :: (self) -> bool { self.hp > 0 }
  }

  main :: () {
      p = @Player(name: "Zed")     -- '@' because we change it below
      p.hit(30)
      print("{p.name}: {p.hp} hp, alive: {p.alive()}")
  }
  ```
  Changing a field or calling an `@self` method needs a mutable (`@`) variable; the compiler says so if not.
- Integer overflow traps in `zc run` and wraps in `zc build`; division by zero always traps.
- Errors point at `file:line:col` with a plain explanation.

New in v0.4.0 (MVP): C interop via `grab name with "c" from "header.h" as ns` and `ns.func(...)`
(simple C prototype scan), `extern` declarations, `nil` / `is nil` / `?:`, basic `defer` / `~>`
and `fail`, extra C sources and `-l` / `-L` / `-I` link flags, and local `.zrc` module grab merge:

```zarc
grab c with "c" from "stdio.h" as c

main :: () {
    c.puts("hello from C")
}
```

For C++ libraries use a C ABI wrapper (e.g. `cimgui` for Dear ImGui).

Not yet: full `?T` / `T!` error propagation, `alt`, `match`, real arrays and slices,
allocators, the `:>` pipe, full modules/packages, `ship`, `seed`, generics, traits, `test`/`bench`
blocks, the other integer and float sizes, promises. Interpolated strings are never freed yet.

## Repository layout

```
metal/         the compiler source (C11)
  main.c         command line driver
  lexer.c  parser.c  checker.c  codegen.c  util.c  zarc.h
  runtime/zarc_rt.h    the runtime that generated programs include (embedded into zc)
dist/          build output (git-ignored): dist/zc and the generated embed header
examples/      sample programs
tests/         ok/ (output), err/ (compile errors), trap/ (runtime), run.sh
install.sh     installer
.github/workflows/release.yml   builds release binaries when you push a v* tag
```

```sh
make            # build dist/zc
make test       # 38 tests
make install    # install to ~/.local/bin
make clean      # remove dist/
```

This repo holds only the compiler. The language spec, standard library, docs site and the Taza
package manager live in their own repositories.

## Releasing

Tag a version and push it: `git tag v0.2.0 && git push --tags`. The workflow builds
`zc-linux-x86_64`, `zc-linux-aarch64`, `zc-linux-armv7` and `zc-darwin-aarch64` and attaches them to the release, which is what `install.sh` downloads. (The workflow has not run
yet; check the first release.)

To cross-build the 32-bit ARM binary by hand: `make armv7` (needs `arm-linux-gnueabihf-gcc`).
