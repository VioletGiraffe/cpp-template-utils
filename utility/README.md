# General utilities

Compile-time, representation, lifetime, runtime, and preprocessor helpers that do not belong to a narrower module.

| Header | Facility |
|---|---|
| `aligned_wrapper.hpp` | `Aligned<T, N>` stores a value at explicit alignment; `CacheLinePadded<T>` selects 128-byte alignment on Apple platforms and 64 bytes elsewhere. |
| `callback_caller.hpp` | Non-owning subscriber registry with add/remove and interface-method broadcast. By-value arguments remain intact for every subscriber and are moved only into the final call. |
| `constexpr_algorithms.hpp` | `consteval_for`, fold-based `constexpr_for_fold`/`static_for`, and dispatch from a bounded runtime value to a non-type template argument. |
| `extra_type_traits.hpp` | Traits for trivial byte serialization, cv/ref removal, specialization detection, member-pointer value type, equality comparability, and random-access sortable containers. |
| `heap_optional.hpp` | `heap_optional<T>`: an optional value on the heap, one pointer wide whether or not it holds a value. Copies deep-copy, `==` compares values, and a moved-from object is empty. |
| `integer_literals.hpp` | `_u64`, `_i64`, `_u16`, `_i16`, and `_z` fixed-type integer literal suffixes. |
| `interactive_diagnostics.hpp` | `disableInteractiveDiagnostics()` sends MSVC assertion failures and aborts to stderr rather than a modal dialog, which an unattended run would hang on. Empty elsewhere. |
| `macro_utils.h` | Expansion-aware two/three-token concatenation and stringification macros. |
| `memory_cast.hpp` | `memory_cast` reinterprets a trivially serializable value, constant-evaluable via `std::bit_cast`, or reads one out of caller-supplied memory; `zero_object` clears an object's raw representation. |
| `named_type_wrapper.hpp` | `NamedType<T, Tag>` distinguishes otherwise identical trivial values while retaining implicit conversion to `T`; macros generate types named by their tag: the same tag is the same type everywhere. |
| `odd_sized_integer.hpp` | Comparable unsigned integer stored in any native-representation width from one through eight bytes. |
| `on_scope_exit.hpp` | `EXEC_ON_SCOPE_EXIT` calls any callable at the end of the enclosing scope, also when an exception leaves it. At most one per source line. |
| `optional_consteval.hpp` | Optional-like value whose construction and access are restricted to constant evaluation. |
| `performance_cores.hpp` | `pinToPerformanceCores()` restricts the process to the performance cores of a hybrid CPU, so a benchmark's timings do not depend on which core type it ran on, and returns their logical processor count for sizing worker pools. Warns on stderr when the active power plan allows core parking, which stalls pinned threads. Windows, processor group 0 only; returns 0 elsewhere. |
| `power_throttling.hpp` | `disablePowerThrottling()` exempts the process from Windows power throttling, which moves an unfocused process to efficiency cores and skews benchmarks. Empty elsewhere. |
| `static_data_buffer.hpp` | Fixed-capacity byte buffer with logical size, cursor, seek, bounded read/write, direct data access, and range iteration. |
| `template_magic.hpp` | Intentional compile-failure macros, `sfinae` alias, compile-time type printer, and overload-set builder for visitors. |

## Common patterns

```cpp
EXEC_ON_SCOPE_EXIT([&] {
    releaseResource();
});

auto visitor = overload{
    [](int) {},
    [](const std::string&) {}
};
```

`EXEC_ON_SCOPE_EXIT` declares a local variable, so under an `if` it needs braces: as the only statement there, it calls the callable at once. The callable must not throw: that terminates the program.

`CallbackCaller` stores raw subscriber pointers and does not manage their lifetime. Subscribers must be removed before destruction. `memory_cast`, `zero_object`, and `odd_sized_integer` operate on object representations; use them only when padding, byte order, and representation stability are acceptable for the intended boundary.
