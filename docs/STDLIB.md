# TECH Standard Library Reference

The TECH standard library provides comprehensive functionality for scientific computing, signal processing, linear algebra, and system-level operations. All libraries are written in pure `.tech` and are designed to be deterministic and self-contained.


## 2026 ecosystem expansion modules

The expansion plan added the following pure `.tech` module landing zones. These
are intentionally small, deterministic seeds that give the build system, package
manager, registry, formatter, linter, debugger, IDE, and pure runtime concrete
APIs to grow against.

| module | purpose | status |
|---|---|---|
| `stdlib/syscall.tech` | raw syscall constants and wrapper facade | landing zone; native lowering pending |
| `stdlib/platform.tech` | unified OS/architecture detection helpers | seed |
| `stdlib/platform_linux.tech` | Linux platform shim | seed |
| `stdlib/platform_macos.tech` | macOS platform shim | seed |
| `stdlib/platform_windows.tech` | Windows platform shim | seed |
| `stdlib/string.tech` | byte-string helpers: trim, equality, search | seed |
| `stdlib/json.tech` | JSON whitespace/type-start primitives | seed |
| `stdlib/http.tech` | HTTP GET detection and response builders | seed |
| `stdlib/crypto.tech` | integrity helpers and crypto facade | seed |
| `stdlib/time.tech` | time facade over runtime milliseconds | seed |
| `stdlib/collections.tech` | stack, queue, hash helper primitives | seed |
| `stdlib/random.tech` | RNG convenience wrappers | seed |
| `stdlib/log.tech` | structured logging levels/facade | seed |
| `stdlib/test.tech` | minimal assertion/test result helpers | seed |
| `stdlib/regex.tech` | regex-lite literal and byte matching | seed |
| `stdlib/encoding.tech` | hex and URL/base encoding primitives | seed |
| `stdlib/archive.tech` | TECHPKG/archive marker helpers | seed |
| `stdlib/ffi.tech` | C/Python/Rust ABI bridge facade | landing zone |

These modules are compiled by `make test-tools-pure`/`make test-ecosystem` when
referenced by ecosystem tools. As the pure runtime matures, syscall, platform,
FFI, HTTP, archive, and crypto modules should replace placeholder behavior with
verified direct OS/runtime behavior.

## Core Libraries

### `stdlib/math.tech` — Advanced Mathematical Functions

Comprehensive mathematical operations for scientific computing, engineering applications, and complex simulations.

**Constants:**
- `MATH_PI` — π (3.141592653589793)
- `MATH_PI_2` — π/2 (1.5707963267948966)
- `MATH_E` — e (2.718281828459045)
- `MATH_G` — Earth gravity (9.80665 m/s²)
- `MATH_C` — Speed of light (299792458.0 m/s)
- Additional physical constants

**Functions:**
- `math_min(a, b)` — Minimum of two values
- `math_max(a, b)` — Maximum of two values
- `math_clamp(v, lo, hi)` — Clamp value to range
- `math_abs(v)` — Absolute value
- `math_sin(x)` — Sine (Taylor series approximation)
- `math_cos(x)` — Cosine (Taylor series approximation)
- `math_tan(x)` — Tangent
- `math_sqrt(x)` — Square root (Newton-Raphson)
- `math_mean(data, count)` — Statistical mean
- `math_variance(data, count)` — Variance
- `math_stddev(data, count)` — Standard deviation
- `math_lerp(a, b, t)` — Linear interpolation
- `math_distance(x1, y1, x2, y2)` — 2D distance
- `math_distance_3d(x1, y1, z1, x2, y2, z2)` — 3D distance
- `math_linear_slope(x_data, y_data, count)` — Linear regression slope
- `math_integrate_trap(f_data, dx, count)` — Numerical integration (trapezoidal)
- `math_deg2rad(deg)` — Degrees to radians
- `math_rad2deg(rad)` — Radians to degrees
- `math_feq(a, b, tol)` — Floating point comparison
- `math_sign(v)` — Sign function
- `math_step(v)` — Heaviside step function
- `math_smooth_step(edge0, edge1, x)` — Hermite interpolation

**Usage:**
```tech
IMPORT stdlib/math.tech
DECL angle : float<64> = 1.5707963267948966  # π/2
DECL sin_val : float<64> = math_sin(angle)
```

### `stdlib/signal.tech` — Signal Processing and Analysis

Comprehensive signal processing capabilities for time-series analysis, filtering, transform operations, and correlation functions.

**Functions:**
- `signal_normalize(signal, count, result)` — Normalize to [-1, 1]
- `signal_scale(signal, count, gain, result)` — Scale with gain
- `signal_offset(signal, count, offset, result)` — Add offset
- `signal_moving_average(signal, count, window_size, result)` — Moving average filter
- `signal_ema(signal, count, alpha, result)` — Exponential moving average
- `signal_highpass(signal, count, alpha, result)` — High-pass filter
- `signal_rms(signal, count)` — Root mean square
- `signal_peak_to_peak(signal, count)` — Peak-to-peak amplitude
- `signal_energy(signal, count)` — Signal energy
- `signal_power(signal, count)` — Average power
- `signal_zero_crossing_rate(signal, count)` — Zero-crossing rate
- `signal_autocorrelation(signal, count, max_lag, result)` — Auto-correlation
- `signal_cross_correlation(signal1, signal2, count, max_lag, result)` — Cross-correlation
- `signal_convolution(signal, kernel, signal_count, kernel_count, result)` — Convolution
- `signal_dft(signal, count, real_result, imag_result)` — Discrete Fourier Transform
- `signal_magnitude_spectrum(real, imag, count, magnitude)` — Magnitude spectrum
- `signal_hamming_window(count, window)` — Hamming window
- `signal_hanning_window(count, window)` — Hanning window
- `signal_apply_window(signal, window, count, result)` — Apply window
- `signal_extract_features(signal, count, features)` — Extract features

**Usage:**
```tech
IMPORT stdlib/signal.tech
DECL raw_signal : buf<16, float<64>> = null
DECL filtered : buf<16, float<64>> = null
signal_moving_average(raw_signal, 16, 5, filtered)
```

### `stdlib/matrix.tech` — Linear Algebra and Matrix Operations

Comprehensive matrix operations for scientific computing, simulations, and engineering applications.

**Functions:**
- `matrix_add(a, b, rows, cols, result)` — Matrix addition
- `matrix_subtract(a, b, rows, cols, result)` — Matrix subtraction
- `matrix_scalar_mult(a, rows, cols, scalar, result)` — Scalar multiplication
- `matrix_multiply(a, b, rows_a, cols_a, cols_b, result)` — Matrix multiplication
- `matrix_transpose(a, rows, cols, result)` — Matrix transpose
- `matrix_identity(rows, cols, result)` — Identity matrix
- `matrix_zero(rows, cols, result)` — Zero matrix
- `matrix_diagonal(vec, size, result)` — Diagonal matrix
- `matrix_rotation_2d(angle, result)` — 2D rotation matrix
- `matrix_rotation_3d_x(angle, result)` — 3D rotation around X-axis
- `matrix_rotation_3d_y(angle, result)` — 3D rotation around Y-axis
- `matrix_rotation_3d_z(angle, result)` — 3D rotation around Z-axis
- `matrix_trace(a, rows, cols)` — Matrix trace
- `matrix_determinant_2x2(a)` — 2x2 determinant
- `matrix_determinant_3x3(a)` — 3x3 determinant
- `matrix_norm(a, rows, cols)` — Frobenius norm
- `matrix_solve_gaussian(a, b, n, x)` — Gaussian elimination solver
- `matrix_inverse_2x2(a, result)` — 2x2 matrix inversion
- `matrix_upper_triangular(a, rows, cols, result)` — Upper triangular
- `matrix_lower_triangular(a, rows, cols, result)` — Lower triangular
- `matrix_is_symmetric(a, rows, cols)` — Symmetry check
- `vector_dot(v1, v2, size)` — Vector dot product
- `vector_cross_3d(v1, v2, result)` — 3D cross product
- `vector_normalize(v, size, result)` — Vector normalization
- `vector_magnitude(v, size)` — Vector magnitude

**Usage:**
```tech
IMPORT stdlib/matrix.tech
DECL mat_a : buf<4, float<64>> = null
DECL mat_b : buf<4, float<64>> = null
DECL result : buf<4, float<64>> = null
matrix_multiply(mat_a, mat_b, 2, 2, 2, result)
```

## Enhanced Libraries

### `stdlib/patterns.tech` — Enhanced Pattern Registry

Extended pattern registry with new computational patterns for advanced applications.

**New Pattern Types:**
- `ode_integration` — Differential equation integration patterns
- `matrix_solve` — Linear system solving patterns
- `correlation` — Statistical correlation patterns
- `physics_step` — Multi-physics simulation step patterns

**Enhanced Pattern Count:**
- Original: 4 patterns (matmul, convolution, fft, bfs)
- Enhanced: 8 patterns (adds ODE, matrix solve, correlation, physics)

### `stdlib/scheduler.tech` — Advanced Scheduling

Enhanced deterministic static work partitioning with additional scheduling algorithms.

**New Features:**
- Cyclic scheduling for load balancing
- Priority-based scheduling
- Adaptive threshold selection
- Block-based scheduling for cache efficiency
- Work-stealing aware scheduling
- Load-aware work redistribution

**New Functions:**
- `sched_cyclic_start(tid, parts, total)` — Cyclic scheduling start
- `sched_cyclic_stride(parts)` — Cyclic stride
- `sched_cyclic_count(tid, parts, total)` — Cyclic element count
- `sched_priority_assign(priority, count, parts, result)` — Priority assignment
- `sched_adaptive_threshold(total, complexity_factor)` — Adaptive threshold
- `sched_block_partition(total, block_size)` — Block partitioning
- `sched_block_range(block_idx, block_size, total)` — Block range
- `sched_worksteal_init(tid, parts)` — Work-stealing initialization
- `sched_load_aware_balance(completion_rates, parts, total, new_assignment)` — Load balancing
- `sched_optimal_block_size(total, cache_line_size)` — Optimal block size
- `sched_parallel_efficiency(total, parts)` — Parallel efficiency estimation

## System Libraries

### `stdlib/compress.tech` — LZSS Compression

Byte-oriented LZSS compression for metadata compression and binary optimization.

### `stdlib/pgo.tech` — Profile-Guided Optimization

Instrumentation library for hot/cold path classification and optimization advice.

### `stdlib/scheduler.tech` — Basic Scheduling

Deterministic static work partitioning for parallel computation.

### `stdlib/fs.tech` — Filesystem

WAL journaling filesystem with commit/rollback/redo capabilities.

### `stdlib/mempool.tech` — Memory Management

Memory pools, regions, and 64-byte alignment for efficient memory allocation.

### `stdlib/gpu.tech` — GPU Simulation

Device-model GPU with allocation, copy, launch, and free operations.

### `stdlib/numa.tech` — NUMA Support

NUMA node-tagged addressing for multi-socket systems.

### `stdlib/distributed.tech` — Distributed Computing

Distributed coordination over network sockets.

### `stdlib/nl_dict.tech` — Natural Language

TECH-Speak lexicon for the natural language frontend.

## Design Principles

All standard library modules follow these design principles:

1. **Self-contained** — No external dependencies within the standard library
2. **Deterministic** — Same input always produces same output
3. **Efficient** — Optimized algorithms for performance
4. **Pure .tech** — Written entirely in the TECH language
5. **Well-documented** — Clear function signatures and usage examples

## Performance Considerations

- Mathematical functions use approximations suitable for most applications
- Matrix operations are optimized for common sizes (up to reasonable dimensions)
- Signal processing functions use efficient algorithms (O(n) or O(n log n) where possible)
- All functions are designed to work with TECH's buffer system

## Extension

The standard library is designed to be extensible. New modules can be added following the same patterns:
- Self-contained implementation
- Deterministic behavior
- Clear function interfaces
- Comprehensive documentation

For more information on specific implementations, see the source files in `stdlib/`.