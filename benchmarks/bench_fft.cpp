// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
// Float FFT driver adapted from the PFFFT fork's bench_hotloops.cpp.
// Allocation, round-trip validation and checksums stay outside the timed loops.
#include "pffft/pffft.h"
#include "pffft_internal.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

using perf_clock = std::chrono::steady_clock;

// A buffer of count floats starting `pad` floats into its allocation
// (pffft_aligned_malloc(): 64-byte aligned), for the environment variable
// PFFFT_BENCH_OFFSET, the bytes by which every buffer starts past a line:
// 0 (the default), 16, 32 or 48, the API's 16-byte alignment. With 0 the
// allocations are those of a driver without it.
class Buffer {
  public:
    Buffer(int count, int pad)
        : owner_(static_cast<float*>(pffft_aligned_malloc((count + pad) * sizeof(float))), pffft_aligned_free) {
        if (owner_ == nullptr) {
            throw std::bad_alloc();
        }
        data_ = owner_.get() + pad;
        std::fill_n(owner_.get(), count + pad, 0.0f);
    }

    float*
    get() const {
        return data_;
    }

    float&
    operator[](int i) const {
        return data_[i];
    }

  private:
    std::unique_ptr<float[], decltype(&pffft_aligned_free)> owner_;
    float* data_ = nullptr;
};

// the floats of PFFFT_BENCH_OFFSET (no allocation: getenv())
int
buffer_pad() {
    const char* text = std::getenv("PFFFT_BENCH_OFFSET");
    if (text == nullptr || *text == '\0' || std::strcmp(text, "0") == 0) {
        return 0;
    }
    if (std::strcmp(text, "16") == 0) {
        return 4;
    }
    if (std::strcmp(text, "32") == 0) {
        return 8;
    }
    if (std::strcmp(text, "48") == 0) {
        return 12;
    }
    throw std::runtime_error("invalid PFFFT_BENCH_OFFSET: 0, 16, 32 or 48 bytes");
}

double
elapsed(perf_clock::time_point start) {
    return std::chrono::duration<double>(perf_clock::now() - start).count();
}

template <class Function>
void
measure(const std::string& backend, const char* kind, const std::string& op, int n, int repeats, double seconds,
        int output_count, float* output, Function run) {
    size_t count = 1;
    double calibration;
    do {
        const auto start = perf_clock::now();
        for (size_t i = 0; i < count; ++i) {
            run();
        }
        calibration = elapsed(start);
        if (calibration < 0.01) {
            count *= 2;
        }
    } while (calibration < 0.01);
    count = std::max<size_t>(1, static_cast<size_t>(count * seconds / calibration));
    for (int repeat = 0; repeat < repeats; ++repeat) {
        std::memset(output, 0, output_count * sizeof(float));
        const auto start = perf_clock::now();
        for (size_t i = 0; i < count; ++i) {
            run();
        }
        const double duration = elapsed(start);
        double checksum = 0;
        for (int i = 0; i < output_count; ++i) {
            if (!std::isfinite(output[i])) {
                throw std::runtime_error("nonfinite output");
            }
            checksum += output[i];
        }
        if (std::printf("float,%s,%s,%s,%d,%d,%zu,%.9f,%.3f,%.9g\n", backend.c_str(), kind, op.c_str(), n, repeat,
                        count, duration, duration * 1e9 / count, checksum)
                < 0
            || std::fflush(stdout) != 0) {
            throw std::runtime_error("could not write benchmark sample");
        }
    }
}

void
fill(float* x, int n) {
    unsigned state = 1729;
    for (int i = 0; i < n; ++i) {
        state = state * 1664525u + 1013904223u;
        x[i] = static_cast<float>(static_cast<int>(state >> 16) - 32768) / 65536;
    }
}

void
check_equal(const float* a, const float* b, int n, double scale) {
    const double tolerance = 2e-5;
    for (int i = 0; i < n; ++i) {
        if (!std::isfinite(a[i]) || std::fabs(a[i] * scale - b[i]) > tolerance) {
            (void)std::fprintf(stderr, "validation failed at %d: %.17g vs %.17g\n", i, a[i] * scale,
                               static_cast<double>(b[i]));
            throw std::runtime_error("FFT validation failed");
        }
    }
}

// A BACKEND request: "auto" (pffft_new_setup()), or "native" or "w8",
// each optionally followed by "+v3" or "+no-v3" (the 4-lane transforms
// compiled for AVX2 and FMA, or the native ones), "+ri" or "+no-ri" (the
// [re | im] kernels of their last complex pass forced or never taken; "+ri"
// asks for the 4-lane FMA transforms too) and "+split0" (the split limit 0:
// as many split levels as the plan allows), where the library has them
// (PFFFT_INTERNAL_HAS_V3, PFFFT_INTERNAL_HAS_V3_RI, PFFFT_BACKEND_SPLIT);
// "auto" with such options is pffft_new_setup()'s choice with them. A request that
// needs a feature the library lacks is an error. Parsed once, before any
// allocation, over the argument's characters: a valid request allocates
// nothing, so that every request leaves the heap as main's driver does
// (the setup's tables land at the same addresses; an error may allocate).
struct backend_request {
    bool automatic = true;
    int backend = 0;
    bool split0 = false;
};

// whether [begin, end) spells word
bool
spells(const char* begin, const char* end, const char* word) {
    const std::size_t length = std::strlen(word);
    return static_cast<std::size_t>(end - begin) == length && std::strncmp(begin, word, length) == 0;
}

backend_request
parse_request(const char* request) {
    backend_request r;
    if (std::strcmp(request, "auto") == 0) {
        return r;
    }
    r.automatic = false;
    const char* rest = request;
    if (std::strncmp(rest, "auto+", 5) == 0) {
        r.backend = PFFFT_BACKEND_AUTO;
        rest += 4;
    } else if (std::strncmp(rest, "native", 6) == 0) {
        r.backend = PFFFT_BACKEND_NATIVE;
        rest += 6;
    } else if (std::strncmp(rest, "w8", 2) == 0) {
        r.backend = PFFFT_BACKEND_W8;
        rest += 2;
    } else {
        throw std::runtime_error(std::string("invalid arguments: unknown BACKEND ") + request);
    }
    while (*rest != '\0') {
        // a token: '+' and the characters up to the next '+'
        const char* end = std::strchr(rest + 1, '+');
        if (end == nullptr) {
            end = rest + std::strlen(rest);
        }
        if (spells(rest, end, "+split0")) {
#ifdef PFFFT_BACKEND_SPLIT
            r.split0 = true;
#else
            throw std::runtime_error("invalid arguments: +split0 needs a library with the split schedule");
#endif
        } else if (spells(rest, end, "+v3") || spells(rest, end, "+no-v3")) {
#ifdef PFFFT_INTERNAL_HAS_V3
            r.backend |= spells(rest, end, "+v3") ? PFFFT_BACKEND_V3 : PFFFT_BACKEND_NO_V3;
#else
            throw std::runtime_error("invalid arguments: " + std::string(rest, end)
                                     + " needs a library with the 4-lane FMA transforms");
#endif
        } else if (spells(rest, end, "+ri") || spells(rest, end, "+no-ri")) {
#ifdef PFFFT_INTERNAL_HAS_V3_RI
            r.backend |= spells(rest, end, "+ri") ? PFFFT_BACKEND_RI : PFFFT_BACKEND_NO_RI;
#else
            throw std::runtime_error("invalid arguments: " + std::string(rest, end)
                                     + " needs a library with the [re | im] kernels");
#endif
        } else {
            throw std::runtime_error(std::string("invalid arguments: unknown BACKEND ") + request);
        }
        rest = end;
    }
    return r;
}

// the setup of a parsed request; nullptr where the library cannot make it
PFFFT_Setup*
make_setup(int n, pffft_transform_t transform, const backend_request& r) {
    if (r.automatic) {
        return pffft_new_setup(n, transform);
    }
#ifdef PFFFT_BACKEND_SPLIT
    if (r.split0) {
        return pffft_internal_new_setup_split(n, transform, r.backend, 0);
    }
#endif
    return pffft_internal_new_setup(n, transform, r.backend);
}

// the timed setup operations: a setup that cannot be made ends the run
PFFFT_Setup*
timed_setup(int n, pffft_transform_t transform, const backend_request& r) {
    PFFFT_Setup* setup = make_setup(n, transform, r);
    if (setup == nullptr) {
        throw std::runtime_error("a timed setup returned NULL (out of memory?)");
    }
    return setup;
}

#ifdef PFFFT_INTERNAL_HAS_V3_RI
// the directions of the transforms an operation times: 1 forward, 2
// backward, 3 both (pipeline), 0 none (reorder, zconv, setup)
int
timed_directions(const std::string& op) {
    if (op == "forward" || op == "ordered-forward" || op == "inplace-forward" || op == "inplace-ordered-forward"
        || op == "setup-transform") {
        return 1;
    }
    if (op == "backward" || op == "ordered-backward" || op == "inplace-backward" || op == "inplace-ordered-backward") {
        return 2;
    }
    return op == "pipeline" ? 3 : 0;
}

// whether the transforms an operation times (directions: timed_directions())
// run a [re | im] kernel with the setup (not just the setup's permission: a
// real transform, a forward one of a single radix-4 pass, or one whose last
// passes are too small, runs none)
bool
runs_ri_kernels(const PFFFT_Setup* setup, int directions) {
    return ((directions & 1) != 0 && pffft_internal_v3_ri_kernels(setup, PFFFT_FORWARD) != 0)
           || ((directions & 2) != 0 && pffft_internal_v3_ri_kernels(setup, PFFFT_BACKWARD) != 0);
}
#endif

// the backend column: the SIMD architecture, what the setup runs (+v3: the
// 4-lane FMA transforms, +ri: [re | im] kernels in the transforms the
// operation op times,
// +pf: prefetching passes, +df: depth first,
// +splitL: L split levels) and its lanes (-xN, which the tools parse)
std::string
describe(const PFFFT_Setup* setup, const std::string& op) {
    std::string text = pffft_simd_arch();
#ifdef PFFFT_INTERNAL_HAS_V3
    if (pffft_internal_v3_passes(setup) != 0) {
        text += "+v3";
    }
#endif
#ifdef PFFFT_INTERNAL_HAS_V3_RI
    if (runs_ri_kernels(setup, timed_directions(op))) {
        text += "+ri";
    }
#else
    (void)op;
#endif
#ifdef PFFFT_BACKEND_PREFETCH
    if (pffft_internal_prefetch_passes(setup) != 0) {
        text += "+pf";
    }
#endif
#ifdef PFFFT_BACKEND_DEPTH_FIRST
    if (pffft_internal_depth_first_levels(setup) != 0) {
        text += "+df";
    }
#endif
#ifdef PFFFT_BACKEND_SPLIT
    if (pffft_internal_split_levels(setup) != 0) {
        text += "+split" + std::to_string(pffft_internal_split_levels(setup));
    }
#endif
    return text + "-x" + std::to_string(pffft_setup_simd_size(setup));
}

} // namespace

int
main(int argc, char* const* argv) {
    if (argc != 6 && argc != 7) {
        (void)std::fprintf(stderr,
                           "usage: %s real|complex OP N REPEATS SECONDS [BACKEND]\n"
                           "OP: forward backward ordered-forward ordered-backward reorder "
                           "inplace-forward inplace-backward inplace-ordered-forward "
                           "inplace-ordered-backward zconv "
                           "pipeline setup setup-transform\n"
                           "BACKEND: auto (default), or native or w8 with +v3, +no-v3, +ri, +no-ri, +split0\n",
                           argv[0]);
        return 2;
    }
    try {
        const std::string kind(argv[1]), op(argv[2]);
        std::size_t n_end, repeats_end, seconds_end;
        const int n = std::stoi(argv[3], &n_end), repeats = std::stoi(argv[4], &repeats_end);
        const double seconds = std::stod(argv[5], &seconds_end);
        if (argv[3][n_end] != '\0' || argv[4][repeats_end] != '\0' || argv[5][seconds_end] != '\0') {
            throw std::runtime_error("invalid numeric argument");
        }
        const bool complex = kind == "complex";
        if ((kind != "real" && !complex) || n < 1 || n > (1 << 26)
            || pffft_is_valid_size(n, complex ? PFFFT_COMPLEX : PFFFT_REAL) == 0 || repeats < 1 || repeats > 100
            || !std::isfinite(seconds) || seconds <= 0 || seconds > 60) {
            throw std::runtime_error("invalid arguments: KIND is real or complex, N a size the library "
                                     "supports up to 2^26, REPEATS 1 to 100, SECONDS above 0 up to 60");
        }
        const int count = complex ? 2 * n : n;
        const backend_request request = parse_request(argc == 7 ? argv[6] : "auto");
        // Allocate buffers before creating the setup. Their page offsets affect FFT timings.
        const int pad = buffer_pad();
        Buffer input(count, pad);
        Buffer spectrum(count, pad);
        Buffer filter(count, pad);
        Buffer product(count, pad);
        Buffer output(count, pad);
        Buffer work(count, pad);
        Buffer ordered(count, pad);

        fill(input.get(), count);

        const pffft_transform_t transform = complex ? PFFFT_COMPLEX : PFFFT_REAL;
        std::unique_ptr<PFFFT_Setup, decltype(&pffft_destroy_setup)> plan(make_setup(n, transform, request),
                                                                          pffft_destroy_setup);
        PFFFT_Setup* setup = plan.get();
        if (setup == nullptr) {
            throw std::runtime_error("invalid arguments: no FFT setup for this KIND, N and BACKEND");
        }
#ifdef PFFFT_INTERNAL_HAS_V3_RI
        // the setup's choice as requested, then whether a kernel runs
        if ((request.backend & PFFFT_BACKEND_NO_RI) != 0 && pffft_internal_v3_ri(setup) != 0) {
            throw std::runtime_error("+no-ri, but the setup has the [re | im] kernels");
        }
        if ((request.backend & PFFFT_BACKEND_RI) != 0 && pffft_internal_v3_ri(setup) == 0) {
            throw std::runtime_error("+ri, but the setup does not have the [re | im] kernels");
        }
        if ((request.backend & PFFFT_BACKEND_RI) != 0 && !runs_ri_kernels(setup, timed_directions(op))) {
            throw std::runtime_error("invalid arguments: +ri, but no [re | im] kernel runs in the transforms OP "
                                     "times for this KIND and N on this schedule (passes of more than "
                                     + std::to_string(pffft_internal_v3_ri_min_bytes()) + " bytes take them)");
        }
#endif
#ifdef PFFFT_BACKEND_SPLIT
        if (request.split0 && pffft_internal_split_levels(setup) == 0) {
            throw std::runtime_error("invalid arguments: the plan of this N does not split");
        }
#ifdef PFFFT_INTERNAL_HAS_PLAN
        if (request.split0) {
            // the split limit 0 splits as deep as the plan allows: twice
            // where it has more than three passes, else once
            int passes = 0;
            (void)pffft_internal_plan(setup, &passes);
            const int levels = pffft_internal_split_levels(setup), want = passes > 3 ? 2 : 1;
            if (levels != want) {
                throw std::runtime_error("+split0: " + std::to_string(levels) + " split levels, a plan of "
                                         + std::to_string(passes) + " passes takes " + std::to_string(want));
            }
        }
#endif
#endif
        const std::string backend = describe(setup, op);
        pffft_transform(setup, input.get(), spectrum.get(), work.get(), PFFFT_FORWARD);
        pffft_transform(setup, spectrum.get(), output.get(), work.get(), PFFFT_BACKWARD);
        check_equal(output.get(), input.get(), count, 1.0 / n);
        pffft_transform_ordered(setup, input.get(), ordered.get(), work.get(), PFFFT_FORWARD);
        pffft_zreorder(setup, spectrum.get(), output.get(), PFFFT_FORWARD);
        check_equal(output.get(), ordered.get(), count, 1.0);
        pffft_transform_ordered(setup, ordered.get(), output.get(), work.get(), PFFFT_BACKWARD);
        check_equal(output.get(), input.get(), count, 1.0 / n);
        std::memcpy(output.get(), input.get(), count * sizeof(float));
        pffft_transform(setup, output.get(), output.get(), work.get(), PFFFT_FORWARD);
        check_equal(output.get(), spectrum.get(), count, 1.0);
        pffft_transform(setup, output.get(), output.get(), work.get(), PFFFT_BACKWARD);
        check_equal(output.get(), input.get(), count, 1.0 / n);
        std::memcpy(output.get(), input.get(), count * sizeof(float));
        pffft_transform_ordered(setup, output.get(), output.get(), work.get(), PFFFT_FORWARD);
        check_equal(output.get(), ordered.get(), count, 1.0);
        pffft_transform_ordered(setup, output.get(), output.get(), work.get(), PFFFT_BACKWARD);
        check_equal(output.get(), input.get(), count, 1.0 / n);
        for (int i = 0; i < count; ++i) {
            filter[i] = spectrum[i] / n;
        }
        // Repeated unnormalized in-place transforms would overflow random input. Validate
        // with random data above, then time zeros so the measured loop needs no reset.
        if (op.find("inplace-") == 0) {
            std::memset(output.get(), 0, count * sizeof(float));
        }

#define MEASURE(...) measure(backend, argv[1], op, n, repeats, seconds, count, output.get(), [&]() { __VA_ARGS__; })
        if (op == "inplace-forward") {
            MEASURE(pffft_transform(setup, output.get(), output.get(), work.get(), PFFFT_FORWARD));
        } else if (op == "inplace-backward") {
            MEASURE(pffft_transform(setup, output.get(), output.get(), work.get(), PFFFT_BACKWARD));
        } else if (op == "inplace-ordered-forward") {
            MEASURE(pffft_transform_ordered(setup, output.get(), output.get(), work.get(), PFFFT_FORWARD));
        } else if (op == "inplace-ordered-backward") {
            MEASURE(pffft_transform_ordered(setup, output.get(), output.get(), work.get(), PFFFT_BACKWARD));
        } else if (op == "forward") {
            MEASURE(pffft_transform(setup, input.get(), output.get(), work.get(), PFFFT_FORWARD));
        } else if (op == "backward") {
            MEASURE(pffft_transform(setup, spectrum.get(), output.get(), work.get(), PFFFT_BACKWARD));
        } else if (op == "ordered-forward") {
            MEASURE(pffft_transform_ordered(setup, input.get(), output.get(), work.get(), PFFFT_FORWARD));
        } else if (op == "ordered-backward") {
            MEASURE(pffft_transform_ordered(setup, ordered.get(), output.get(), work.get(), PFFFT_BACKWARD));
        } else if (op == "reorder") {
            MEASURE(pffft_zreorder(setup, spectrum.get(), output.get(), PFFFT_FORWARD));
        } else if (op == "zconv") {
            MEASURE(pffft_zconvolve(setup, spectrum.get(), filter.get(), output.get()));
        } else if (op == "setup" || op == "setup-transform") {
            // the validated setup is released first: the timed ones are the
            // only setups then
            plan.reset();
            setup = nullptr;
            if (op == "setup") {
                MEASURE(pffft_destroy_setup(timed_setup(n, transform, request)));
            } else {
                MEASURE(PFFFT_Setup* s = timed_setup(n, transform, request);
                        pffft_transform(s, input.get(), output.get(), work.get(), PFFFT_FORWARD);
                        pffft_destroy_setup(s));
            }
        } else if (op == "pipeline") {
            MEASURE(pffft_transform(setup, input.get(), spectrum.get(), work.get(), PFFFT_FORWARD);
                    pffft_zconvolve(setup, spectrum.get(), filter.get(), product.get());
                    pffft_transform(setup, product.get(), output.get(), work.get(), PFFFT_BACKWARD));
        } else {
            throw std::runtime_error("invalid arguments: unknown operation for the float driver");
        }
#undef MEASURE
        return 0;
    } catch (const std::exception& e) {
        (void)std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
