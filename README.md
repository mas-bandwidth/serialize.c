# serialize.c

[![CI](https://github.com/mas-bandwidth/serialize.c/actions/workflows/ci.yml/badge.svg)](https://github.com/mas-bandwidth/serialize.c/actions/workflows/ci.yml)
[![License: BSD-3-Clause](https://img.shields.io/badge/license-BSD--3--Clause-blue.svg)](LICENSE)

![serialize.c logo with a packed row of colored blocks](images/serialize.png)

A bitpacking serialization library for **C**. Wire compatible with the
[C++](https://github.com/mas-bandwidth/serialize),
[C#](https://github.com/mas-bandwidth/serialize.cs),
[Dart](https://github.com/mas-bandwidth/serialize.dart),
[Elixir](https://github.com/mas-bandwidth/serialize.elixir),
[Go](https://github.com/mas-bandwidth/serialize.go),
[Java](https://github.com/mas-bandwidth/serialize.java),
[JavaScript](https://github.com/mas-bandwidth/serialize.js),
[Rust](https://github.com/mas-bandwidth/serialize.rs),
[Lua](https://github.com/mas-bandwidth/serialize.lua),
[Luau](https://github.com/mas-bandwidth/serialize.luau),
[Squirrel](https://github.com/mas-bandwidth/serialize.nut),
[Goose](https://github.com/mas-bandwidth/serialize.goose),
[Lobster](https://github.com/mas-bandwidth/serialize.lobster) and
[moo](https://github.com/mas-bandwidth/serialize.moo) ports — the same values
produce the same bytes in all fifteen, so a stream written by one reads in any
other. The wire is specified by [STANDARD.md](STANDARD.md), vendored here
verbatim; this release implements **format version 2.1**.

If you would rather not write serialize functions by hand,
[Schema](https://github.com/mas-bandwidth/schema) generates them for C and
many other languages from one definition of your data. The packet code it
generates for C uses this library as its runtime.

```c
#include "serialize.h"

serialize_write_stream_t stream;
serialize_uint8_t buffer[1024];

serialize_write_stream_init( &stream, buffer, sizeof( buffer ) );

serialize_write_int( &stream, health, 0, 1000 );   /* 10 bits, not 32 */
serialize_write_bool( &stream, at_rest );          /* 1 bit */
serialize_write_float( &stream, position_x );
serialize_write_end( &stream );                    /* emits nothing */

serialize_write_flush( &stream );

serialize_int64_t bytes = serialize_write_bytes_processed( &stream );
```

### Format 2.1

Release **2.2.0** carries format 2.1 (2026-12-24). **One operation changed on the
wire, `int_relative`.** Its five bounded tiers now hold exactly 4, 16, 256, 4096
and 65536 values (differences 2 to 5, 6 to 21, 22 to 277, 278 to 4373 and 4374 to
69909), so their payloads are 2, 4, 8, 12 and 16 bits, each one bit less than in
format 2.0. The absolute tier now starts at a difference of 69910.

**A 2.1 endpoint and a 2.0 endpoint do not interoperate through `int_relative`**:
each misreads the other's field, usually accepting a wrong value, and reads what
follows from the wrong bit. Upgrade both ends together. Every other operation
keeps its exact bytes, so a protocol that never uses `int_relative` is
unaffected. No function signature changed. (Library release 2.1.0, below, is not
format 2.1: it carried format 2.0.)

### Format 2.0

The principle 2.0 adopts (2026-10-22): **the wire carries only
integers and bytes, and every value has exactly one encoding.** Every finite
value 1.1 could carry keeps its exact bytes. What changed, and what it breaks:

- **`wstring` is removed** — `serialize_write_wstring`, `serialize_read_wstring`
  and `serialize_measure_wstring` are gone. Text is `string`, UTF-8; a program
  holding wide text converts at its own boundary.
- **`float` and `double` carry finite values only.** A reader refuses NaN
  (any payload, either sign) and both infinities as `non_finite_float`, on the
  raw bits, with the destination unwritten; a writer asserts it is handed a
  finite value. `-0` and the subnormals are finite and keep their exact bits.
- **`compressed_float` refuses a non-finite decode**, and a declaration whose
  top decodes to an infinity asserts on write.
- **`int_relative` is canonical**: the absolute tier carrying a difference a
  bounded tier would have taken is refused as `non_canonical`.
- **`end` is new**: `serialize_read_end` refuses a whole byte after the object
  as `trailing_data` and a set bit in the final byte's padding as
  `nonzero_padding`. A packet reader **must** read it after the last field.
- **Every refusal has a reason**, from the closed list STANDARD.md defines:
  `serialize_read_refusal` reports the first one, `serialize_refusal_name`
  spells it, and `serialize_read_fail` now takes one.

**2.1** (standard 2.1, wire still format 2.0) adds the caller's own refusal,
`rejected`: `serialize_read_reject`, and the object composition
`serialize_read_object` / `serialize_write_object` / `serialize_measure_object`
(a function pointer plus a context), whose failing callback latches it. No
byte of the wire changes.

**2.1.1** applies the reference's 2.1.1 rulings, with no wire change. Write
misuse has one mechanism, the trap — in C, `serialize_assert` (IMPLEMENTING.md
U9) — and never latches: `serialize_write_fail` sets the write error flag and
nothing else, so a later write emits exactly what it would have without it. A
measure makes every check its write makes except room (U6): inverted
`serialize_measure_int` / `serialize_measure_int64` bounds, a
`serialize_measure_bits` width outside `[1,32]`, a negative
`serialize_measure_bytes` count and a compressed float declaration whose top
decodes to an infinity now assert. The derive-per-call
`serialize_read_compressed_float` refuses a bad declaration as
`value_out_of_range` before any bits move instead of asserting (U7, U16).
`serialize_copy_string` zeroes the rest of the destination, backs off to a
whole character, and asserts `dest_size >= 1` (U15).

**2.1.2** changes no byte of the format. API: `serialize_write_int`,
`serialize_read_int`, `serialize_measure_int` and the three `int_relative` functions take their
value, bounds and `previous` as `serialize_int64_t` (the read destination stays
`serialize_int32_t *`), and `serialize_write_uint8` / `serialize_write_uint16`
take `serialize_uint32_t`; the int32 domain is judged before narrowing, asserted
on write and measure and refused as `value_out_of_range` on read. Refusals:
`serialize_read_stream_init_padded` refuses bad sizes as `value_out_of_range`
(was `past_end`) in every build, with no assertion; `serialize_read_bytes`
refuses a `NULL` destination with a positive count as `value_out_of_range`.
`serialize_write_bits` asserts on a write after a flush. A refused
`serialize_read_string` leaves the buffer NUL-terminated, and an empty bytes
block with a `NULL` pointer copies nothing on either side. Build: the
compressed-float products are pinned to float32 in the source, so the wire does
not depend on `-ffp-contract`; a target with `FLT_EVAL_METHOD != 0` (x87)
is refused by `#error`; and the header checks its integer and floating-point
type widths at compile time.

If this library helps you, **[please support it](https://www.patreon.com/MasBandwidth/membership)**

## Getting it

serialize.c ships as source today. The implementation is ready and there is no
package on any index: no Homebrew formula, no vcpkg port, no Conan recipe, under
this name or any other. The C++ library next door is in `homebrew/core`, this one
is not. Publishing it is a separate round.

That costs less here than it would elsewhere, because the library is a single
header with no build system to adopt:

```sh
git clone https://github.com/mas-bandwidth/serialize.c.git
```

then copy `serialize.h` into your source tree, or point your include path at the
clone. It needs `-lm` and nothing else — no floating-point contraction flag is
required, because the header pins the compressed-float products to float32
itself, so the wire does not depend on the compiler's contraction setting. Pin
a release tag rather than tracking `main`: a release states a format version,
and two endpoints interoperate only when they carry the same one. The library
version is `SERIALIZE_VERSION` after including the header.

Supported targets are those that evaluate `float` arithmetic in `float`
(`FLT_EVAL_METHOD == 0`): x86-64, arm64, 32-bit x86 with SSE math
(`-msse2 -mfpmath=sse`), and big-endian machines, all built in CI. **x87
floating point is not supported**: 32-bit x86 built for the x87 unit (GCC's
`-m32` default) stops at an `#error` in the header, because it cannot produce
the compressed-float roundings the wire pins.

## What is different about this port

The C++ library expresses reading and writing **once**, as a single function
templated over a write stream, a read stream or a measure stream. C has no
templates, and faking them with macros produces a library that is hard to
read, hard to step through, and hard to get useful errors out of.

So this port does the honest thing: **separate `serialize_write_*` and
`serialize_read_*` functions**. You write the two halves yourself.

That is more typing and one more thing to keep in sync — and keeping them in
sync is exactly the drift that
[schema](https://github.com/mas-bandwidth/schema) removes, by generating both
halves from one declaration.

## Historical and modern C

The floor is **C89**, and that is checked rather than claimed:

```
make test-all-standards
```

builds and runs the suite under `c89`, `c99`, `c11` and `c17`.

In practice that means comments use `/* */` delimiters, declarations at the
top of their block, no `bool`, and no assumption that `stdint.h` exists —
there are fallback typedefs for a toolchain without it. 64-bit integers are
required; C89 has no `long long`, but every C89 compiler that matters shipped
one as an extension, and `serialize_int64_t` is the single hook if yours
spells it differently.

Nothing about the standard you build against changes the bytes.

## Errors

Every operation returns `int` for a uniform surface, and the two halves mean
different things by it.

**Reads can fail, and read failure is sticky.** A read returns 1 on success,
0 on failure, and once a read stream fails, subsequent reads fail without
touching the buffer — so you check once at the end of a message rather than
after every field. **Reads reject, they do not clamp.** A value outside its
declared range, a malformed alignment pad, a non-finite float, malformed
text, a non-canonical encoding, or a read past the end of the buffer all fail
the read. This library is used on packet paths facing the open internet, and
a read is where untrusted data arrives.

**Every refusal names its reason**, from the closed list in STANDARD.md, and
the stream keeps the **first** one — the later refusals of a failed stream are
echoes:

| `serialize_refusal_t` | name | the rule that refuses |
|---|---|---|
| `SERIALIZE_REFUSAL_PAST_END` | `past_end` | a read needs more bits than the stream holds |
| `SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE` | `value_out_of_range` | a decoded value outside its declared range or domain |
| `SERIALIZE_REFUSAL_NONZERO_PADDING` | `nonzero_padding` | a set bit in an align's padding, or in the final byte's unused bits at the end |
| `SERIALIZE_REFUSAL_TRAILING_DATA` | `trailing_data` | a whole byte or more after the end of the object |
| `SERIALIZE_REFUSAL_NON_FINITE_FLOAT` | `non_finite_float` | a float or double that is NaN or an infinity, or a non-finite compressed decode |
| `SERIALIZE_REFUSAL_INVALID_UTF8` | `invalid_utf8` | a string payload that is not well-formed UTF-8 |
| `SERIALIZE_REFUSAL_EMBEDDED_NUL` | `embedded_nul` | a zero byte among a string's transmitted bytes |
| `SERIALIZE_REFUSAL_NON_CANONICAL` | `non_canonical` | the `int_relative` absolute tier carrying a bounded difference |
| `SERIALIZE_REFUSAL_REJECTED` | `rejected` | the bytes were well formed, and your code refused the value they carry |

**Your own refusal is `rejected`** (standard 2.1). When every primitive
accepted the bytes and your validation says no, an enum value you do not know,
two fields that contradict each other, refuse through `serialize_read_reject`.
It is terminal like every other refusal, and the first reason wins: rejecting a
stream that already refused keeps the wire's reason. A failed read stream never
reports `none`; `serialize_read_fail` given no reason latches `rejected`.

**A nested object is a function pointer plus a context.**
`serialize_read_object( stream, function, context )` calls your
`int function( serialize_read_stream_t *, void * context )` against the same
stream, adding no bytes of its own. It refuses on entry on a failed stream
without calling you, and a function that returns 0 with nothing refused
latches `rejected`, so `return 0;` and `serialize_read_reject` agree.
`serialize_write_object` and `serialize_measure_object` are the write and
measure spellings.

```c
static int read_player( serialize_read_stream_t * stream, void * context )
{
    player_t * player = (player_t *) context;
    if ( !serialize_read_int( stream, &player->team, 0, 3 ) ) return 0;
    if ( player->team == TEAM_SPECTATOR && player->is_captain ) return 0;  /* rejected */
    return 1;
}

serialize_read_object( &stream, read_player, &player );
```

```c
if ( !serialize_read_end( &stream ) )
{
    printf( "refused: %s\n", serialize_refusal_name( serialize_read_refusal( &stream ) ) );
}
```

**A packet ends with an end.** STANDARD.md requires a packet reader to read
the end after the last field of the packet's top-level object, over exactly
the bytes the writer reported: `serialize_read_end` refuses a whole byte left
over and a set bit in the final byte's padding, so one value is one byte
sequence. The writer's and the measure's ends emit and cost nothing.

**A refused read leaves your value unwritten.** When a read of a scalar
fails, the destination you passed holds exactly what it held before the
call — nothing partial, nothing zero-filled, nothing the stream never
carried. Two things that rule does not reach, deliberately: a read into a
buffer you own — `serialize_read_bytes`, `serialize_read_string` — leaves
that buffer's **contents unspecified** after a refusal, because a copy path
is not restructured for it; and a sequence of reads over a struct or an array
may leave earlier members written, because each primitive read carries the
rule alone.

**Failure is terminal, and the stream enforces it, not your discipline.**
Nothing after a failing operation has a defined position, so nothing after it
is interpretable. The first failed read poisons the stream, every later read
fails without consuming bits or writing a destination, and the failure
persists until you point the stream at a new buffer with
`serialize_read_stream_init` (or `serialize_read_stream_init_padded`) or
discard it. This is the standard's **latch**, implemented as a read cursor
poisoned one bit past the end of the buffer — the C++ `ReadStream`'s latch,
exactly: every read already tests the cursor against the buffer end, so
terminality costs the read path nothing.

**A stream can start failed.** `serialize_read_stream_init_padded` refuses a
destination that cannot hold `bytes + 8` — in every build, not just a debug
one — by copying nothing and latching the stream, so a caller who got the
size wrong decodes nothing instead of over-reading; its reason is
`value_out_of_range`, as the C++ `InitializePadded` reports it. It is the
one caller size here that is a runtime refusal rather than an assert alone,
because it is the one the library is actually given: see
[Reading a packet you did not allocate](#reading-a-packet-you-did-not-allocate).

**Writes are trusted and always return 1 in a release build.** Under `NDEBUG`
the write path performs no validation at all — no per-field checks and no
capacity check — exactly matching the C++ library
([serialize#52](https://github.com/mas-bandwidth/serialize/issues/52), the
ruling: "C should match C++ and have no checks on write at all (except
assert). ... C and C++ should be equivalent."). Everything that can go wrong
on write is caller error: bounds the wrong way round, a value outside its
declared range, a bit count outside `[1,32]`, a non-finite float, double or
compressed float, a compressed float declaration whose top decodes to an
infinity, a buffer too small for the message. Those are `serialize_assert`, which fires
in a debug build — `test/assertdeath.c` proves each one does — and compiles
out under `NDEBUG`. Size the buffer with a measure stream if you are not
certain the message fits: writing past the end of your buffer in a release
build is undefined behavior, yours.

**Write misuse traps, and never latches** (IMPLEMENTING.md U9). The trap is
`serialize_assert` — `assert` unless you define it, so an abort — at the
call, before it returns, and before any bit of the operation is written where
room is a whole-operation check (U10). No misuse records a reason on a write
or measure stream or makes a later operation fail; `value_out_of_range`,
`non_finite_float`, `invalid_utf8`, `embedded_nul` and `past_end` are a
reader's reasons only. Under `NDEBUG` the checks compile out and the output
after misuse is unspecified.

That trust is the whole caller-facing surface, not just the write half. The
**measure stream carries the same contracts the same way** (U6): it makes
every check its write makes except room — a string longer than its declared
buffer or not UTF-8, an `int_relative` that does not increase, inverted
bounds at every width, a bit count outside its width, a negative byte count,
a compressed float or fixed point declaration the write refuses — as debug
asserts, and a release-build measure is pure bit
arithmetic with zero checks — like the C++ `MeasureStream`, whose release
build checks nothing either. A **read** never traps (IMPLEMENTING.md U7 and
U16, since 2.1): a bad declaration on a read stream (a bit count outside its
range, inverted bounds, an `int_relative` previous outside its domain, a
compressed float declaration whose min is not below its max, whose
resolution is not positive, or whose span or step count is not finite,
precomputed compressed float constants no declaration derives, a fixed point
declaration that does not fit its Q format, a string buffer below 1, a
negative byte count) is refused as `value_out_of_range` before any bits move,
in every build, exactly as the C++ `ReadStream` refuses them since 2.1. With
literal declarations each test folds away. What a reader checks for real — in every build mode — is the **data**: a
value outside its declared range, a read past the end of the buffer, nonzero
padding, trailing data, a non-finite float, a non-canonical tier and
malformed string content are refused, the same refusals the C++ reader keeps
in its release build. The model is exact
parity with C++, operation by operation: zero release-build validation of
the caller, full release-build refusal of the wire.

The one exception is `serialize_read_stream_init_padded`, and it is not a
parity break: the C++ library has no such function, because it is this
port's answer to a payload that arrives without slack. It takes the
destination's size as a parameter, so it is the only place the library is
told how big a caller's allocation is — and where it is told, it checks.

If you need to mark a read stream failed yourself, call `serialize_read_fail`
(with the reason, from the closed list); do not set the `error` field by
hand, because a read stream's failure is carried by its poisoned cursor as
well as by that flag, and is sticky as above. `serialize_write_fail` sets the
**write error flag**, the one record a write stream carries (U9): it is
reported by `serialize_write_error` in every build, and changes nothing else
— no operation returns 0 or traps because of it, and a later write emits
exactly what it would have without it.

## Building

There is no build system to adopt: the library is header-only. Include
`serialize.h` and you have all of it. It needs `-lm` for `ceil` and `floor`
on the compressed-float path, and nothing else — no floating-point contraction
flag is required, because the header's barrier pins the intermediate products
to float32, so the wire does not depend on the compiler's contraction setting.

`serialize.c` still ships as an empty compatibility stub, so a build that
compiles and links it keeps working unchanged — but linking it is optional,
the way a single-header library works.

The Makefile here is for developing the library itself:

```
make test                  # round trip, rejection, measure-stream,
                           # writer-contract (assert) and conformance-corpus
                           # tests, and the negative controls
make controls              # the negative controls alone
make golden                # the pinned wire vectors, core and wide
make diff                  # byte-compare against the C++ library
make test-all-standards    # c89, c99, c11, c17
```

Every build in this repository passes `-ffp-contract=off` (MSVC passes
`/fp:precise`), so the compressed-float wire's distinct roundings cannot be
fused into one FMA; `test/precomputed.c` (and its `precomputed-fma` twin at
`-ffp-contract=fast`, where the header's float32 pinning keeps the roundings
distinct) verify it, and
`tools/check_fp_contract.sh` lists every compiler invocation and fails any
that lacks the flag.

### The conformance corpus

`conformance/` is a **verbatim vendored copy** of the shared corpus in
[mas-bandwidth/serialize](https://github.com/mas-bandwidth/serialize), the way
`STANDARD.md` is, and CI holds both copies to upstream. It is the family's one
conformance instrument: every implementation runs the same vectors, one file
per covered operation, each stating the bytes, the decoded value or a refusal,
and the bits a conforming reader consumes. `make test` runs every vector in it
through this library's **reader, writer and measure** — accepted vectors must
yield the stated value and consume the stated bits, refused vectors must be
refused **for the stated reason** with the scalar destination left unwritten
and the stream left terminal, a vector marked `writer = canonical` must
re-emit byte for byte, a `writer_input` must produce the record's bytes, and a
sequence carrying `measure_at_least` pins a floor the measure must reach.
Vector names are unique across the corpus.
`test/conformance.c` **scans** the directory rather than listing its files, so
a vector file the corpus gains runs as soon as it is vendored; an empty
directory fails the run, and an operation, a parameter or a fixed point
declaration with no runner is a failure rather than a silent skip. Nothing here
regenerates its own expectations: a suite that checks a port against itself
proves only that the port agrees with itself.

**The negative controls** prove the instrument responds. `conformance-controls/`
is vendored verbatim beside the corpus. `make controls` (part of `make test`)
runs the runner over `unknown-operation.txt`, which it must reject, and then,
for each of the eighteen refusal rules, builds a reader with that one rule
deleted (`tools/sabotage.c` patches a scratch copy of the header) and requires
it to fail **exactly** the vectors `conformance-controls/<rule>.expected`
names — the reference's own lists — and no others. A needle that stops
matching is a hard failure: a control that has quietly stopped sabotaging
anything is worse than no control at all. `tools/revendor.sh <tag>` brings
STANDARD.md, the corpus and the controls back into step with a reference tag.

CI additionally runs the golden wire test on a **big-endian** machine
(s390x under qemu). That job earns its place: a round trip test cannot catch
an endianness bug, because a packer writing the scratch word in the wrong byte
order would be read back in the same wrong order and every round trip would
pass while the bytes stayed incompatible with the other fourteen languages. Only a
pinned golden on a big-endian machine proves the byte order.

The golden pins **two** sequences and the big-endian job runs both, each
ending with an end. The second covers `uint128`, ranged `int128` and
`fixed32`/`64`/`128` — the
hand-rolled two-lane 64-bit emulation, which is both the likeliest place for a
byte order bug and the part a round trip proves least about. Two of its cases
span more than 64 bits deliberately, so the offset reaches the high lane;
everything narrower fits in the low one and would leave half the emulation
unproven.

The pinned bytes are not merely self-consistent. They live in `test/vectors.h`,
and the C++ twins behind `make diff` check their own output against the *same*
constants — so the vector is agreed by two independent implementations, and a
drift between the golden's sequence and the differential's fails loudly instead
of quietly turning the pin into a string that agrees only with itself.

`make diff` expects the C++ library as a sibling checkout; override with
`SERIALIZE_CPP=/path/to/serialize`.

## Buffer contract

The **writer** commits whole 8-byte words, so the final commit may touch bytes
past the meaningful length. Give it a buffer that is a multiple of 8 bytes —
and big enough: the writer checks capacity only as a debug assert, never in a
release build (see Errors). Ask for the meaningful length with
`serialize_write_bytes_processed` after flushing.

The **reader** loads whole 8-byte windows at byte granularity,
unconditionally — the same read path as the C++ library, load for load. The
allocation backing the buffer must therefore extend **at least 8 bytes past
the end of the data**: near the end of the stream the final window begins
inside the last bytes and reaches past them. The bytes past the end are
loaded but **never interpreted** — poison there changes no decoded value and
no refusal, and the test suite proves it. Any allocation at least 8 bytes
longer than the data satisfies the contract; the in-tree tests
spell it `[N + 8]`. The data pointer itself needs no alignment — windows are
loaded with `memcpy`, because packet payloads typically start at an unaligned
offset once the transport header is stripped.

This is the family's accepted best practice
([IMPLEMENTING.md](https://github.com/mas-bandwidth/serialize/blob/main/IMPLEMENTING.md),
the buffer contract): reading whole words through the
end of the buffer, with the allocation extended so the final word load is
legal, is how a conforming implementation reads. Machinery that avoids the
slack obligation at the cost of per-operation work in the hot path is a
slower correct option, and is refused.

The buffer must not change while the stream is reading it. Handing
`serialize_read_stream_init` an allocation without the slack is caller error
with no runtime check at any build setting — like every allocation, it is yours.

### Reading a packet you did not allocate

A payload that arrives in an exactly sized allocation does not meet the
contract. `serialize_read_stream_init_padded` is the supported way to read
one. It copies the payload into a destination you supply, zeroes the 8 slack
bytes past the copy, and initializes the stream over the copy:

```c
serialize_uint8_t scratch[MAX_PACKET_BYTES + 8];   /* + 8: the slack */
serialize_read_stream_t stream;

serialize_read_stream_init_padded( &stream, scratch, sizeof( scratch ),
                                   packet, packet_bytes );

serialize_read_int( &stream, &health, 0, 1000 );
serialize_read_bool( &stream, &at_rest );
serialize_read_float( &stream, &position_x );
serialize_read_end( &stream );                     /* the packet ends here */

if ( serialize_read_error( &stream ) )
{
    /* refuse the packet: serialize_read_refusal says why */
}
```

The library allocates nothing, so the destination is yours. One buffer of
your largest packet size plus 8 serves every packet.

A destination smaller than `bytes + 8` is caller error, and unlike every
other size contract here it is **refused in every build** rather than
asserted and trusted. Nothing is copied, and the stream comes back in its
**failed state** — the same latch a refused read leaves — so
`serialize_read_error` is set from the start, the first read fails and writes
nothing, and the processed counters are meaningless. Its reason is
`value_out_of_range`. Every build turns it into a refusal instead of a copy
past the end of your destination.

This is the one caller size the library can act on: `destination_bytes` is a
parameter, where every other allocation arrives as a bare pointer with
nothing to test it against.

The cost is one `memcpy` of the payload. Reading in place through
`serialize_read_stream_init` stays the fast path, and is what you want
whenever the receive buffer is yours to size.

## The full surface

Everything the wire standard defines is here, so a schema using any feature of
the language can target C:

- bits, over the whole width the standard gives the operation: `[1,32]`
  through `serialize_write_bits` and `[1,64]` through
  `serialize_write_bits64`, which splits a wide value into the low 32 bits
  first and the remaining high bits second
- bool, align, and the fixed-width helpers
- ranged `int`, `int64` and `int128`, where `min <= max` is the legal
  relation at every width: a **degenerate range** where `min == max` is a
  field, not a misuse, and costs zero bits — the writer emits nothing, the
  reader takes the value from `min` and consumes nothing, and a measure adds
  nothing. (`compressed_float` is not a ranged operation and does require
  `min < max`: a zero span has no quantization to define.) `int` takes its
  value and bounds as `serialize_int64_t`, so a 64-bit caller can hand them
  over whole, and judges the int32 domain `[-2^31, 2^31 - 1]` before
  narrowing: a value or bound outside it is caller error on write and measure,
  and is refused as `value_out_of_range` on read.
- `uint128`, always 128 bits
- **fixed point** (`serialize_write_fixed32` / `64` / `128`) — the Q-format
  path, exact by construction, which is what makes lockstep simulation and
  deterministic replay possible
- float, double and compressed float, finite values only
- bytes and string (UTF-8; format 2.0 removed the wide string)
- `end`, which a packet reader reads after the last field
- `int_relative`, all seven tiers, over the domain `0` to `2^31 - 1`. Both
  `previous` and `current` live in it, are taken as `serialize_int64_t`, and
  are judged against the domain before they are narrowed. `previous` is your
  own state and never arrives off the wire, so one outside the domain is
  caller error, asserted on write and refused as `value_out_of_range` on read;
  `current` is reconstructed in a width that cannot wrap and then refused
  unless it lands in the domain and above `previous` — in **every** tier,
  including the absolute one, whose 32 raw bits are read unsigned. There is no
  wrapping sequence number here and no truncation to a signed type: a stream
  that would reconstruct past the top of the domain is refused, not wrapped.
  The absolute tier is canonical: carrying a difference of 69909 or less, one
  a bounded tier would have taken, it is refused as `non_canonical`.
- the measure stream, with **one operation per write operation** — including
  `int_relative` and `string`, whose widths depend on the value and so cannot
  be worked around with `serialize_measure_bits` by a caller unwilling to
  reimplement the tier ladder. The count is a **conservative upper bound**,
  never an under-count: align (and everything that aligns) charges its worst
  case of 7 bits, because padding is bit position dependent and a message is
  measured once but written at arbitrary positions — the same charge the C++
  `MeasureStream` makes. Every operation is tested against the bits the
  corresponding write actually emits: never below, and above by exactly the
  align worst case.

128-bit integers are **emulated as two 64-bit lanes** rather than requiring
`__int128`, because C89 has no such type and neither does MSVC. The wire is
identical either way — STANDARD.md defines these in terms of 32-bit groups
from least significant upward, which two lanes reproduce exactly.

## Speed

The whole library is defined in `serialize.h`, so every operation inlines
into your code and its bit width folds to a literal the way the C++ macros
do. You get that by compiling normally: no LTO flag, no define. The bulk
bodies — strings, the byte-block write, int_relative, 128-bit, fixed point —
are ordinary inline header functions whose cost is the work rather than the
call, but header residency is what lets a call site carrying literal bounds
fold their width computations too; as separate-TU functions every short
string paid a boundary call the C++ template did not.

The per-field spines go one step further: they **demand** inlining
(`SERIALIZE_ALWAYS_INLINE`) instead of hinting at it. A serialize path is a
chain of fallible operations, the compiler's static branch heuristics treat
each success/failure split as even odds, and a few fields into a message every
remaining callsite is judged cold and refused at a threshold these functions
do not fit — the later fields of a message quietly fall out of line. The read
spine took the demand first, closing most of the gap to the C++ library on
the stranded read rows; the write spine took it while it still carried a
per-field capacity check, and keeps it now that the check is gone, for the
same reason the C++ library demands its own write spine: an out-of-line field
costs the call and un-folds the bit width.

Benchmarking for the serialize family lives in [mas-bandwidth/schema](https://github.com/mas-bandwidth/schema)'s data-driven bench, which measures the generated codecs across every language on one corpus.

Caller error is `serialize_assert` and compiles out under `NDEBUG`, matching
the C++ library operation for operation: bounds the wrong way round, a value
outside its declared range on write, a bit count outside `[1,32]`, a write
past the end of the buffer. What stays in a release build is everything that
judges the network — range checks on read, nonzero padding, trailing data,
reads past the end, non-finite floats, non-canonical tiers, malformed string
content — and nothing on write,
measure, or the caller-owned parameters of a read at all, with the one
deliberate exception the Errors section names: the padded wrapper's
destination size, which is refused rather than trusted.

## Zig and Odin

There is no native Zig or Odin port, deliberately: both languages import C as
a first-class act, and a header-only C89 library is exactly the C they import
best. [bindings/](bindings) holds working examples of each — Zig
through `@cImport`, Odin through a `foreign` block — round trip with its end,
and truncated read refusal.

## Contributing

Contributions are accepted under the repository's
[BSD 3-Clause license](LICENSE).

## Licence

BSD 3-Clause, matching the rest of the family. See [LICENSE](LICENSE).
