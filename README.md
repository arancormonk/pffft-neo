<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com> -->
# pffft-neo

[![Float FFT](https://github.com/arancormonk/pffft-neo/actions/workflows/c-cpp.yml/badge.svg)](https://github.com/arancormonk/pffft-neo/actions/workflows/c-cpp.yml)

pffft-neo is a small C library for fast Fourier transforms (FFT) of single-precision data. It is a
fork of [PFFFT](https://github.com/marton78/pffft) that keeps PFFFT's C interface for `float` and
chooses its code for the CPU at run time.

- One-dimensional transforms of real and complex data, forward and backward
- Lengths with the prime factors 2, 3 and 5, up to 2^26 points
- Multiplication of spectra, for fast convolution
- SSE on x86, NEON on Arm, plain C on everything else
- On x86-64 also AVX2 and FMA, used only on CPUs that have them, so one program runs on old and new
  machines
- C99 for GCC, Clang and MSVC, with no other library and no heap allocation during a transform

PFFFT is by Julien Pommier, Hayati Ayguen, Dario Mambro, Márton Danóczy and others. It is based on
FFTPACK by Dr Paul Swarztrauber of NCAR. pffft-neo is the FFT of
[dsd-neo](https://github.com/arancormonk/dsd-neo) and
[mbelib-neo](https://github.com/arancormonk/mbelib-neo).

## How it differs from PFFFT

- **Single precision only.** PFFFT's double-precision transforms, C++ wrapper, fast convolution
  library (PFFASTCONV) and signal-processing functions (PFDSP) are not here. Neither is its code for
  other instruction sets, such as AltiVec and WebAssembly.
- **The same functions.** `pffft.h` has every function that PFFFT's had when the two split in
  September 2026, with the same parameters. `pffft_setup_simd_size()` is new. Functions that PFFFT has
  added since, such as `pffft_new_setup_tuned()`, are not here.
- **Different code inside.** There are 8-lane AVX2 transforms for real and complex data, 4-lane ones
  with FMA, functions for short lengths, and large transforms done in parts that fit the cache. Later
  changes of PFFFT are taken over by hand where they fit.
- **The order of an unordered spectrum depends on the CPU,** as in newer versions of PFFFT, but here for
  real transforms too. Programs that only hand such a spectrum back to the library work as before.
  Programs that read it themselves need the ordered one (see [Use it](#use-it)).
- **The GPL.** New code is under the GPL, version 2 or later. PFFFT has a BSD-like license, which still
  covers the code that comes from it. See [License](#license).

## Add it to a project

The library needs GCC, Clang or MSVC, and its CMake build CMake 3.18 or later. Put the source into your
project, for example as a Git submodule, and add:

```cmake
add_subdirectory(external/pffft-neo)
target_link_libraries(my_program PRIVATE PFFFT::PFFFT)
```

There are no releases yet, so pin a commit. The library is static and is built with your program: there
is no install step. If you set compiler flags for it, set them on the `PFFFT` target, not on its source
files.

Without CMake, compile `src/pffft.c` and `src/pffft_common.c`. [Build options and
embedding](docs/building.md#without-cmake) has the flags, and the files that add faster code for some
CPUs.

| CMake option | Default | Effect |
|---|---|---|
| `PFFFT_USE_SIMD` | ON | OFF: plain C instead of SSE or NEON |
| `PFFFT_ENABLE_WIDE_DISPATCH` | ON | OFF: the same code on every x86-64 CPU, without the AVX2 and FMA versions |
| `PFFFT_DISABLE_FMA` | OFF | ON: no fused multiply-adds |
| `PFFFT_BUILD_TESTS`, `PFFFT_WARNINGS_AS_ERRORS` | OFF in your project, ON in a build of its own | Build the tests; stop at compiler warnings |

## Use it

```c
#include <pffft/pffft.h>
#include <stdio.h>

int main(void) {
    const int n = 1024;
    PFFFT_Setup* setup = pffft_new_setup(n, PFFFT_REAL);
    float* signal = pffft_aligned_malloc(n * sizeof(float));
    float* spectrum = pffft_aligned_malloc(n * sizeof(float));
    float* work = pffft_aligned_malloc(n * sizeof(float));

    if (setup && signal && spectrum && work) {
        for (int i = 0; i < n; i++) { /* 16 periods of a square wave: its first peak is bin 16 */
            signal[i] = (i % 64 < 32) ? 1.0f : -1.0f;
        }
        pffft_transform_ordered(setup, signal, spectrum, work, PFFFT_FORWARD);
        printf("bin 16: %g %+gi\n", spectrum[2 * 16], spectrum[2 * 16 + 1]);

        pffft_transform_ordered(setup, spectrum, signal, work, PFFFT_BACKWARD);
        printf("first sample: %g\n", signal[0] / n); /* the library does not scale */
    }
    pffft_aligned_free(work);
    pffft_aligned_free(spectrum);
    pffft_aligned_free(signal);
    pffft_destroy_setup(setup);
    return 0;
}
```

What to know before you call it:

- **Length.** With the default options `N` must be a multiple of 32 (real) or 16 (complex), up to 2^26,
  without prime factors other than 2, 3 and 5. `pffft_new_setup()` returns `NULL` for any other length.
  `pffft_is_valid_size()` checks one, and `pffft_nearest_transform_size(N, PFFFT_REAL, 1)` rounds one up
  to a valid one, or gives 2^26 if `N` is larger than that.
- **Buffers.** Input, output and work each hold `N` floats for a real transform and `2 * N` for a complex
  one (real part, imaginary part, and so on). Each must be aligned to 16 bytes: allocate it with
  `pffft_aligned_malloc()` and free it with `pffft_aligned_free()`, not `free()`. Input and output may be
  the same buffer. Work must be another one.
- **Stack.** With `NULL` for the work buffer, the transform takes that space from the stack. That suits
  short transforms. A long one can overflow the stack of a thread. Some transforms of up to 256 points
  use a few KiB of stack in any case.
- **Scaling.** Forward and then backward gives `N` times the input.
- **Order.** `pffft_transform_ordered()` writes and reads spectra in the usual order. A real transform has
  bins 0 to `N/2`. Bins 0 and `N/2` are real and share the first pair: `spectrum[0]` and `spectrum[1]`.
  `pffft_transform()` skips the sorting. The order of its spectra is internal and depends on the CPU, so
  transform them back with `pffft_transform()` too, and do not store or send them.
- **Convolution.** Transform both signals forward with `pffft_transform()`, multiply them with
  `pffft_zconvolve_scale(setup, a, b, ab, 1.0f / N)`, and transform `ab` backward with
  `pffft_transform()`. The result is their circular convolution.
- **Threads.** Threads can share a setup. Each needs buffers of its own.
- **Rounding.** Another CPU can run other code, so the last bits of a result can differ.

[`include/pffft/pffft.h`](include/pffft/pffft.h) describes every function.

## Documentation

- [Build options and embedding](docs/building.md): all options, builds without CMake, compiler flags
- [How the library picks its code](docs/cpu-selection.md): what runs on which CPU, with measurements
- [Benchmarks and accuracy](docs/benchmarking.md): how to compare two builds
- [Development](docs/development.md): the checks to run before a change

## Build and test it on its own

With Ninja and CMake 3.21 or later:

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

## License

Copyright (C) 2026 by arancormonk. Starting November 22, 2026, arancormonk's
original contributions to this distribution are licensed under the GNU General
Public License, version 2 or (at your option) any later version
(`GPL-2.0-or-later`). This includes arancormonk's work carried over from an
earlier fork of PFFFT, which is no longer online. The fork's last commit in
common with PFFFT is
[aa16fd3](https://github.com/marton78/pffft/tree/aa16fd3db58de4ba5dae8b0438440bb9da46b6fa);
some later changes of PFFFT were taken over by hand.
See [LICENSE](LICENSE) for the full GPLv2 text.

Inherited PFFFT and FFTPACK portions retain their original permissive terms.
Files with both project and upstream contributions carry the SPDX expression
`GPL-2.0-or-later AND LicenseRef-PFFFT` and keep the upstream
copyright notice at the top. See the
[upstream notices](third_party/pffft/LicenseRef-PFFFT.txt) for the copyright
notices, redistribution conditions, and disclaimers, including those specific
to the x86 FMA header. The [original PFFFT license](third_party/pffft/LICENSE.txt)
is also included.

When distributing a binary, include the license texts and notices. Standalone
CMake builds collect them in `pffft-neo-licenses/` in the build directory.
One way to meet GPLv2's source requirement is to distribute the complete
matching source tree, including the build scripts, alongside the binary.
