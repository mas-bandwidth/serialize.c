/* Round-trips every operation and checks the read path rejects what it must.
   Wire compatibility is proven separately by diff_c.c against the C++
   library; this is about the read half being correct and safe. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* On clang and GCC the header's copies are spelled __builtin_memcpy, and a
   copy with a NULL pointer is undefined even at length 0 -- but a sanitizer
   only sees it on some toolchains. So for the header's own code, and only
   there, each copy goes through this probe, which counts the NULL ones. */
#if defined(__clang__) || defined(__GNUC__)
static int null_copies = 0;
static void * copy_probe( void * dst, const void * src, size_t bytes )
{
    if ( dst == NULL || src == NULL )
    {
        null_copies++;
    }
    if ( bytes > 0 )
    {
        memcpy( dst, src, bytes );
    }
    return dst;
}
#define SERIALIZE_TEST_COPY_PROBE 1
#define __builtin_memcpy copy_probe
#endif

#include "../serialize.h"

#ifdef SERIALIZE_TEST_COPY_PROBE
#undef __builtin_memcpy
#endif

static int failed = 0;
#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); failed = 1; } } while (0)

/*
    Performs one operation on a write stream and its measure counterpart on a
    measure stream, from the same starting point, and requires the measured
    count to be write + surplus EXACTLY, where surplus is the operation's
    align worst case minus the padding actually written here.

    A measure is a CONSERVATIVE bound, not an exact size (the fork ruling:
    "measure must be large enough to serialize the message but doesn't need
    to be exact", because "align is going to be different in 1st and 2nd
    times serialize is called. it is bit position dependent") -- align
    charges 7 bits wherever it appears, like the C++ MeasureStream. So a
    position-independent operation must still measure EXACTLY (surplus 0 --
    an overcount there is drift, and drift in a measure sizes every buffer
    wrong), an align-bearing one measures its pinned worst case, and in
    particular the measure is NEVER BELOW the write: an under-count sizes a
    buffer that then overflows.

    The 3-bit prelude is not decoration. align, bytes, string -- everything
    that pads -- costs a number of bits that depends on where in the byte the
    operation begins, and an exact-from-zero measure under-counts at exactly
    these unaligned starts. This prelude is what showed it.
*/
#define MEASURED(w_op, m_op, surplus) do {                                                       \
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );                              \
        serialize_measure_stream_init( &m );                                                      \
        CHECK( serialize_write_bits( &w, 5, 3 ) );                                                \
        CHECK( serialize_measure_bits( &m, 3 ) );                                                 \
        CHECK( w_op );                                                                            \
        CHECK( m_op );                                                                            \
        CHECK( !serialize_write_error( &w ) );                                                     \
        CHECK( serialize_measure_bits_processed( &m ) >= serialize_write_bits_processed( &w ) );  \
        CHECK( serialize_measure_bits_processed( &m ) == serialize_write_bits_processed( &w ) + (surplus) ); \
    } while ( 0 )

/*
    A failed read stream is TERMINAL (STANDARD.md, Reader Obligations): the
    stream carries the failure, every later read fails, and a refused read
    leaves the caller's destination unwritten. This asks a failed stream for
    two reads that would be perfectly valid on a fresh stream -- one ranged
    int, one int_relative -- and requires both to fail with their destinations
    untouched. The library implements the latch by poisoning the read cursor
    past the end of the buffer, so what is really under test is that the
    poison outlives every kind of failure and that nothing writes through on
    the way out.
*/
static int latched( serialize_read_stream_t * r )
{
    serialize_int32_t guard = 0x5A5A5A5;
    serialize_int32_t relative = 0x3C3C3C3;
    int ok = 1;

    if ( !serialize_read_error( r ) ) ok = 0;
    if ( serialize_read_int( r, &guard, 0, 100 ) ) ok = 0;
    if ( guard != 0x5A5A5A5 ) ok = 0;
    if ( serialize_read_int_relative( r, 100, &relative ) ) ok = 0;
    if ( relative != 0x3C3C3C3 ) ok = 0;

    return ok;
}

/*
    The DEGENERATE reads, which latched() above cannot reach. Every read in
    this family costs ZERO bits when min == max -- the value is the range --
    so each returns before the buffer-end test that the poisoned cursor
    speaks through, and the only thing that can refuse it is the error flag.
    STANDARD.md requires a read to consult the failure state before it does
    anything, zero-bit reads included, so on a failed stream all six must
    refuse and leave the destination exactly as it was. read_fixed32,
    read_fixed64 and read_fixed128 funnel through serialize_read_fixed_core,
    whose bits == 0 branch is the one place in the library that used to write
    the destination and return 1 without consulting anything.
*/
static int degenerate_latched( serialize_read_stream_t * r )
{
    serialize_int32_t i32 = 0x2D2D2D2;
    serialize_int64_t i64 = 0x4E4E4E4E4E4ELL;
    serialize_int128_t i128;
    serialize_int128_t five = serialize_int128_from_int64( 5 );
    int ok = 1;

    i128.lo = 0x6F6F6F6F; i128.hi = 0x7A7A7A7A;

    if ( !serialize_read_error( r ) ) ok = 0;

    if ( serialize_read_int( r, &i32, 7, 7 ) ) ok = 0;
    if ( i32 != 0x2D2D2D2 ) ok = 0;

    if ( serialize_read_int64( r, &i64, 9, 9 ) ) ok = 0;
    if ( i64 != 0x4E4E4E4E4E4ELL ) ok = 0;

    if ( serialize_read_int128( r, &i128, five, five ) ) ok = 0;
    if ( i128.lo != 0x6F6F6F6F || i128.hi != 0x7A7A7A7A ) ok = 0;

    if ( serialize_read_fixed32( r, &i32, 16, 8, 3, 3 ) ) ok = 0;
    if ( i32 != 0x2D2D2D2 ) ok = 0;

    if ( serialize_read_fixed64( r, &i64, 32, 8, 3, 3 ) ) ok = 0;
    if ( i64 != 0x4E4E4E4E4E4ELL ) ok = 0;

    if ( serialize_read_fixed128( r, &i128, 64, 8, 3, 3 ) ) ok = 0;
    if ( i128.lo != 0x6F6F6F6F || i128.hi != 0x7A7A7A7A ) ok = 0;

    /* the core itself, not through a wrapper. The three above guard on
       stream->error before they call it, so they would refuse whatever the
       core did; this asks the core directly, which is the only way to see
       its own guard. */
    {
        serialize_uint128_t core_raw, bound;
        core_raw.lo = 0xDEAD; core_raw.hi = 0xBEEF;
        bound = serialize_raw_bound( 3, 8 );
        if ( serialize_read_fixed_core( r, &core_raw, bound, bound ) ) ok = 0;
        if ( core_raw.lo != 0xDEAD || core_raw.hi != 0xBEEF ) ok = 0;
    }

    /* and the stream is still failed, and its cursor still poisoned */
    if ( !serialize_read_error( r ) ) ok = 0;
    if ( serialize_read_bits_remaining( r ) != -1 ) ok = 0;

    return ok;
}

/* U2 object callbacks. A context counts the calls, so a test can see the
   callback was never reached on a failed stream. */
typedef struct
{
    int calls;
    int result;                     /* what the callback returns */
    int read_bits;                  /* bits to read first, 0 for none */
} object_probe_t;

static int object_probe_read( serialize_read_stream_t * stream, void * context )
{
    object_probe_t * probe = (object_probe_t *) context;
    probe->calls++;
    if ( probe->read_bits > 0 )
    {
        serialize_uint32_t value = 0;
        (void) serialize_read_bits( stream, &value, probe->read_bits );
    }
    return probe->result;
}

static int object_probe_write( serialize_write_stream_t * stream, void * context )
{
    object_probe_t * probe = (object_probe_t *) context;
    probe->calls++;
    return serialize_write_bits( stream, 0x5, 4 ) && probe->result;
}

static int object_probe_measure( serialize_measure_stream_t * stream, void * context )
{
    object_probe_t * probe = (object_probe_t *) context;
    probe->calls++;
    return serialize_measure_bits( stream, 4 ) && probe->result;
}

static int test_serialize_reject( void )
{
    serialize_uint8_t data[8 + 8] = { 0x05, 0xAB, 0, 0, 0, 0, 0, 0 };   /* + 8: read allocations extend 8 bytes past the data */
    serialize_read_stream_t r;
    serialize_uint32_t value;
    object_probe_t probe;
    int ok = 1;

    if ( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_REJECTED ), "rejected" ) != 0 ) ok = 0;

    /* the top level reject: well formed bits accepted, then the caller refuses */
    serialize_read_stream_init( &r, data, 2 );
    value = 0;
    if ( !serialize_read_bits( &r, &value, 4 ) || value != 5 ) ok = 0;
    if ( serialize_read_reject( &r ) ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_REJECTED ) ok = 0;
    /* terminal: a readable byte refuses, its destination untouched, and the reason stays */
    value = 0xFFFFFFFFu;
    if ( serialize_read_bits( &r, &value, 8 ) || value != 0xFFFFFFFFu ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_REJECTED ) ok = 0;

    /* the first reason wins: a reject on a stream that refused keeps the wire's */
    serialize_read_stream_init( &r, data, 0 );
    if ( serialize_read_bits( &r, &value, 1 ) ) ok = 0;
    if ( serialize_read_reject( &r ) ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_PAST_END ) ok = 0;

    /* a fail with no reason, or one outside the list, is the caller refusing:
       rejected, never none, never a trap */
    serialize_read_stream_init( &r, data, 2 );
    if ( serialize_read_fail( &r, SERIALIZE_REFUSAL_NONE ) ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_REJECTED ) ok = 0;
    serialize_read_stream_init( &r, data, 2 );
    if ( serialize_read_fail( &r, SERIALIZE_REFUSAL_NUM_REASONS ) ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_REJECTED ) ok = 0;

    /* an object whose callback reads and accepts is accepted, at no cost in bits */
    serialize_read_stream_init( &r, data, 2 );
    probe.calls = 0; probe.result = 1; probe.read_bits = 4;
    if ( !serialize_read_object( &r, object_probe_read, &probe ) || probe.calls != 1 ) ok = 0;
    if ( serialize_read_bits_processed( &r ) != 4 ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_NONE ) ok = 0;

    /* a callback that fails with nothing latched latches rejected, terminally */
    serialize_read_stream_init( &r, data, 2 );
    probe.calls = 0; probe.result = 0; probe.read_bits = 4;
    if ( serialize_read_object( &r, object_probe_read, &probe ) ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_REJECTED ) ok = 0;
    if ( serialize_read_bits( &r, &value, 8 ) ) ok = 0;

    /* a failed stream refuses the object on entry, without calling it */
    probe.calls = 0; probe.result = 1; probe.read_bits = 0;
    if ( serialize_read_object( &r, object_probe_read, &probe ) || probe.calls != 0 ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_REJECTED ) ok = 0;

    /* a primitive inside refused first: its reason is kept whether the callback
       then fails or swallows the refusal and reports success */
    serialize_read_stream_init( &r, data, 1 );
    probe.calls = 0; probe.result = 0; probe.read_bits = 16;
    if ( serialize_read_object( &r, object_probe_read, &probe ) ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_PAST_END ) ok = 0;
    serialize_read_stream_init( &r, data, 1 );
    probe.calls = 0; probe.result = 1; probe.read_bits = 16;
    if ( serialize_read_object( &r, object_probe_read, &probe ) ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_PAST_END ) ok = 0;

    /* write and measure: the object is its callback, and adds no bits of its own */
    {
        serialize_uint8_t out[8];
        serialize_write_stream_t w;
        serialize_measure_stream_t m;
        serialize_write_stream_init( &w, out, 8 );
        probe.calls = 0; probe.result = 1;
        if ( !serialize_write_object( &w, object_probe_write, &probe ) || probe.calls != 1 ) ok = 0;
        if ( serialize_write_bits_processed( &w ) != 4 ) ok = 0;
        probe.result = 0;
        if ( serialize_write_object( &w, object_probe_write, &probe ) ) ok = 0;
        serialize_measure_stream_init( &m );
        probe.calls = 0; probe.result = 1;
        if ( !serialize_measure_object( &m, object_probe_measure, &probe ) || probe.calls != 1 ) ok = 0;
        if ( serialize_measure_bits_processed( &m ) != 4 ) ok = 0;
    }

    return ok;
}

/*
    IMPLEMENTING.md U7 and U16: a reader never traps. A bad declaration on a
    READ stream -- a bit count outside its range, ranged bounds the wrong way
    round, a previous outside the int_relative domain, precomputed
    compressed_float constants no declaration derives, a fixed point
    declaration that does not fit its Q format, a string buffer below 1, a
    negative byte count -- refuses as value_out_of_range before any bits
    move, in every build: no assert, no abort, never wrong data, and never a
    write the wire chooses. The destination is left unwritten, the stream is
    terminal, and a stream that already refused keeps its first reason. The
    C++ reference's test_uniform_rules, spelled in C.
*/
static int refused_out_of_range( serialize_read_stream_t * r )
{
    return serialize_read_error( r ) && serialize_read_refusal( r ) == SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE;
}

static int test_uniform_read_rules( void )
{
    serialize_uint8_t data[16 + 8];                 /* + 8: read allocations extend 8 bytes past the data */
    serialize_read_stream_t r;
    serialize_uint32_t u32;
    serialize_uint64_t u64;
    serialize_int32_t i32;
    serialize_int64_t i64;
    serialize_int128_t i128;
    float f;
    int ok = 1;

    memset( data, 0, sizeof( data ) );

    /* U7: a negative byte count latches value_out_of_range at init */
    serialize_read_stream_init( &r, data, -1 );
    if ( !refused_out_of_range( &r ) ) ok = 0;
    u32 = 0xFFFFFFFFu;
    if ( serialize_read_bits( &r, &u32, 1 ) || u32 != 0xFFFFFFFFu ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE ) ok = 0;

    /* U16: a bit count outside [1,32], and outside [1,64] for bits64 */
    serialize_read_stream_init( &r, data, 16 );
    u32 = 0xFFFFFFFFu;
    if ( serialize_read_bits( &r, &u32, 0 ) || u32 != 0xFFFFFFFFu || !refused_out_of_range( &r ) ) ok = 0;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_bits( &r, &u32, 33 ) || u32 != 0xFFFFFFFFu || !refused_out_of_range( &r ) ) ok = 0;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_bits( &r, &u32, -1 ) || u32 != 0xFFFFFFFFu || !refused_out_of_range( &r ) ) ok = 0;
    u64 = 7;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_bits64( &r, &u64, 0 ) || u64 != 7 || !refused_out_of_range( &r ) ) ok = 0;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_bits64( &r, &u64, 65 ) || u64 != 7 || !refused_out_of_range( &r ) ) ok = 0;

    /* U16: ranged bounds the wrong way round refuse rather than decode */
    i32 = -77;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_int( &r, &i32, 5, 4 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_int( &r, &i32, 0x7FFFFFFF, -0x7FFFFFFF - 1 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;

    /* U16: the int32 domain is [-2^31, 2^31 - 1]; a bound outside it is a bad
       declaration, refused before any bits move. */
    i32 = -77;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_int( &r, &i32, 0, 4294967296LL ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    i32 = -77;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_int( &r, &i32, -4294967297LL, 0 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;

    i64 = -77;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_int64( &r, &i64, 1, -1 ) || i64 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    i128 = serialize_int128_from_int64( -77 );
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_int128( &r, &i128, serialize_int128_from_int64( 1 ), serialize_int128_from_int64( -1 ) ) ) ok = 0;
    if ( !serialize_int128_equal( i128, serialize_int128_from_int64( -77 ) ) || !refused_out_of_range( &r ) ) ok = 0;

    /* U16: an int_relative previous outside the domain 0 to 2^31 - 1 */
    i32 = -77;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_int_relative( &r, -1, &i32 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    /* 2^31 itself is above the domain 0 to 2^31 - 1 */
    i32 = -77;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_int_relative( &r, 2147483648LL, &i32 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;

    /* U16: precomputed compressed_float constants no declaration derives.
       [0,10] at 0.01 derives 1000, 10 bits, delta 10. */
    {
        static const serialize_uint32_t infinity_pattern = 0x7F800000UL;
        static const serialize_uint32_t nan_pattern = 0x7FC00000UL;
        float infinity_delta;
        float nan_delta;
        memcpy( &infinity_delta, &infinity_pattern, 4 );
        memcpy( &nan_delta, &nan_pattern, 4 );
        f = 42.0f;
        serialize_read_stream_init( &r, data, 16 );
        if ( serialize_read_compressed_float_precomputed( &r, &f, 1000, 11, 10.0f, 0.0f ) || f != 42.0f || !refused_out_of_range( &r ) ) ok = 0;
        serialize_read_stream_init( &r, data, 16 );
        if ( serialize_read_compressed_float_precomputed( &r, &f, 0, 0, 10.0f, 0.0f ) || f != 42.0f || !refused_out_of_range( &r ) ) ok = 0;
        serialize_read_stream_init( &r, data, 16 );     /* above the 4294967040 clamp, though bits agree */
        if ( serialize_read_compressed_float_precomputed( &r, &f, 0xFFFFFFFFu, 32, 10.0f, 0.0f ) || f != 42.0f || !refused_out_of_range( &r ) ) ok = 0;
        serialize_read_stream_init( &r, data, 16 );
        if ( serialize_read_compressed_float_precomputed( &r, &f, 1000, 10, 0.0f, 0.0f ) || f != 42.0f || !refused_out_of_range( &r ) ) ok = 0;
        serialize_read_stream_init( &r, data, 16 );
        if ( serialize_read_compressed_float_precomputed( &r, &f, 1000, 10, -10.0f, 0.0f ) || f != 42.0f || !refused_out_of_range( &r ) ) ok = 0;
        serialize_read_stream_init( &r, data, 16 );
        if ( serialize_read_compressed_float_precomputed( &r, &f, 1000, 10, infinity_delta, 0.0f ) || f != 42.0f || !refused_out_of_range( &r ) ) ok = 0;
        serialize_read_stream_init( &r, data, 16 );
        if ( serialize_read_compressed_float_precomputed( &r, &f, 1000, 10, nan_delta, 0.0f ) || f != 42.0f || !refused_out_of_range( &r ) ) ok = 0;
        /* the conforming constants still read */
        serialize_read_stream_init( &r, data, 16 );
        if ( !serialize_read_compressed_float_precomputed( &r, &f, 1000, 10, 10.0f, 0.0f ) || f != 0.0f ) ok = 0;
    }

    /* U7 and U16: the derive-per-call compressed_float read refuses a bad
       declaration as value_out_of_range before any bits move, in every
       build: min not below max, a resolution that is not positive, and a
       span or step count that is not finite in float32. The last is the
       declaration the write half traps on and the old read accepted in a
       release build, reading 32 bits through a clamped step count. */
    {
        static const serialize_uint32_t nan_pattern = 0x7FC00000UL;
        float nan_value;
        float mins[7];
        float maxs[7];
        float ress[7];
        int i;
        memcpy( &nan_value, &nan_pattern, 4 );
        mins[0] = 0.0f;       maxs[0] = 1.0e38f;   ress[0] = 1.0e-38f;     /* step count overflows */
        mins[1] = -3.0e38f;   maxs[1] = 3.0e38f;   ress[1] = 1.0f;         /* span overflows */
        mins[2] = 10.0f;      maxs[2] = 0.0f;      ress[2] = 0.01f;        /* min above max */
        mins[3] = 5.0f;       maxs[3] = 5.0f;      ress[3] = 0.01f;        /* min equals max */
        mins[4] = 0.0f;       maxs[4] = 10.0f;     ress[4] = 0.0f;         /* resolution zero */
        mins[5] = 0.0f;       maxs[5] = 10.0f;     ress[5] = -0.01f;       /* resolution negative */
        mins[6] = nan_value;  maxs[6] = 10.0f;     ress[6] = 0.01f;        /* min NaN */
        for ( i = 0; i < 7; i++ )
        {
            f = 42.0f;
            serialize_read_stream_init( &r, data, 16 );
            if ( serialize_read_compressed_float( &r, &f, mins[i], maxs[i], ress[i] ) || f != 42.0f || !refused_out_of_range( &r ) ) ok = 0;
        }
        /* the failure state first: a stream that already refused keeps its reason */
        serialize_read_stream_init( &r, data, 16 );
        if ( serialize_read_reject( &r ) ) ok = 0;
        if ( serialize_read_compressed_float( &r, &f, 0.0f, 1.0e38f, 1.0e-38f ) ) ok = 0;
        if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_REJECTED ) ok = 0;
        /* a conforming declaration still reads */
        serialize_read_stream_init( &r, data, 16 );
        if ( !serialize_read_compressed_float( &r, &f, 0.0f, 10.0f, 0.01f ) || f != 0.0f ) ok = 0;
    }

    /* U16, the audit's fixed_qformat reproducer: a Q16.16 declared over
       [-40000, 40000] whole units does not fit Q16.16 ([-32768, 32767]). The
       wire offset below carries the raw value 2^31, which the old reader
       accepted and handed back sign flipped, as -32768.0. */
    {
        serialize_uint8_t wire[16];
        serialize_write_stream_t w;
        serialize_uint64_t raw_min = (serialize_uint64_t) ( (serialize_int64_t) -40000 * 65536 );
        serialize_uint64_t offset = ( (serialize_uint64_t) 1 << 31 ) - raw_min;
        memset( wire, 0, sizeof( wire ) );
        serialize_write_stream_init( &w, wire, 8 );
        serialize_write_bits64( &w, offset, 33 );
        serialize_write_flush( &w );
        memcpy( data, wire, 8 );
        i32 = -77;
        serialize_read_stream_init( &r, data, (int) serialize_write_bytes_processed( &w ) );
        if ( serialize_read_fixed32( &r, &i32, 16, 16, -40000, 40000 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;
        memset( data, 0, sizeof( data ) );
    }

    /* U16: the rest of the fixed point declaration */
    i32 = -77;
    serialize_read_stream_init( &r, data, 16 );     /* integer + fraction bits must fit the storage width */
    if ( serialize_read_fixed32( &r, &i32, 24, 16, 0, 200 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    serialize_read_stream_init( &r, data, 16 );     /* at least one integer bit: the sign bit counts */
    if ( serialize_read_fixed32( &r, &i32, 0, 32, 0, 0 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_fixed32( &r, &i32, 33, -1, 0, 1 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    serialize_read_stream_init( &r, data, 16 );     /* min above max */
    if ( serialize_read_fixed32( &r, &i32, 16, 16, 1, 0 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    serialize_read_stream_init( &r, data, 16 );     /* Q16.16 max is 32767 whole units */
    if ( serialize_read_fixed32( &r, &i32, 16, 16, 0, 32768 ) || i32 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    i64 = -77;
    serialize_read_stream_init( &r, data, 16 );     /* Q32.32 min is -2^31 whole units */
    if ( serialize_read_fixed64( &r, &i64, 32, 32, -2147483647 - (serialize_int64_t) 2, 0 ) || i64 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_fixed64( &r, &i64, 48, 32, 0, 1 ) || i64 != -77 || !refused_out_of_range( &r ) ) ok = 0;
    i128 = serialize_int128_from_int64( -77 );
    serialize_read_stream_init( &r, data, 16 );
    if ( serialize_read_fixed128( &r, &i128, 100, 40, 0, 1 ) || !refused_out_of_range( &r ) ) ok = 0;
    if ( !serialize_int128_equal( i128, serialize_int128_from_int64( -77 ) ) ) ok = 0;
    /* the edges of a conforming declaration still read */
    i32 = -77;
    serialize_read_stream_init( &r, data, 16 );
    if ( !serialize_read_fixed32( &r, &i32, 16, 16, -32768, 32767 ) || i32 != (serialize_int32_t) ( -2147483647 - 1 ) ) ok = 0;
    i64 = -77;
    serialize_read_stream_init( &r, data, 16 );
    if ( !serialize_read_fixed64( &r, &i64, 64, 0, -9223372036854775807LL - 1, 9223372036854775807LL ) ) ok = 0;
    i32 = -77;
    serialize_read_stream_init( &r, data, 16 );     /* a Q8.8, narrower than its fixed32 storage, is legal */
    if ( !serialize_read_fixed32( &r, &i32, 8, 8, -128, 127 ) || i32 != -128 * 256 ) ok = 0;

    /* U7 and U16, the audit's string_bufsize0 reproducer: a string buffer
       below 1 refuses before the length field is read. The old reader let a
       length field of all ones decode to -1 and store string[-1] = 0 one
       byte before the caller's buffer, and copied a length of 12 into a
       buffer declared as size 0. */
    {
        struct { char guard_before[8]; char buffer[8]; char guard_after[8]; } m;
        serialize_uint8_t packet[16 + 8];
        int sizes[3];
        int i;
        sizes[0] = 0; sizes[1] = -1; sizes[2] = -2147483647 - 1;
        for ( i = 0; i < 3; i++ )
        {
            memset( &m, 'G', sizeof( m ) );
            memset( packet, 0, sizeof( packet ) );
            packet[0] = 0xFF; packet[1] = 0xFF; packet[2] = 0xFF; packet[3] = 0xFF;
            serialize_read_stream_init( &r, packet, 4 );
            if ( serialize_read_string( &r, m.buffer, sizes[i] ) || !refused_out_of_range( &r ) ) ok = 0;
            if ( m.guard_before[7] != 'G' || m.buffer[0] != 'G' ) ok = 0;

            memset( &m, 'G', sizeof( m ) );
            memset( packet, 0, sizeof( packet ) );
            packet[0] = 12;
            memcpy( packet + 4, "AAAAAAAAAAAA", 12 );
            serialize_read_stream_init( &r, packet, 16 );
            if ( serialize_read_string( &r, m.buffer, sizes[i] ) || !refused_out_of_range( &r ) ) ok = 0;
            if ( memcmp( m.guard_after, "GGGGGGGG", 8 ) != 0 || m.buffer[0] != 'G' ) ok = 0;
        }
    }

    /* the failure state first: a stream that already refused keeps its
       reason when a bad declaration follows */
    serialize_read_stream_init( &r, data, 0 );
    if ( serialize_read_bits( &r, &u32, 1 ) ) ok = 0;
    if ( serialize_read_int( &r, &i32, 5, 4 ) ) ok = 0;
    if ( serialize_read_bits( &r, &u32, 0 ) ) ok = 0;
    if ( serialize_read_fixed32( &r, &i32, 24, 16, 0, 1 ) ) ok = 0;
    if ( serialize_read_string( &r, (char *) data, 0 ) ) ok = 0;
    if ( serialize_read_refusal( &r ) != SERIALIZE_REFUSAL_PAST_END ) ok = 0;

    return ok;
}

/*
    IMPLEMENTING.md U9: the C write error flag is the one record a write
    stream carries. serialize_write_fail sets it, in every build, for the
    caller to read, and it changes nothing else: no operation returns 0 or
    traps because of it, and a later write emits exactly what it would have
    without it. The same sequence is written twice, once with a fail in the
    middle, and the bytes and bit counts must match.
*/
static int write_after_fail_sequence( serialize_uint8_t * buffer, int bytes, int fail_midway, serialize_int64_t * bits, int * error )
{
    serialize_write_stream_t w;
    int ok = 1;
    serialize_write_stream_init( &w, buffer, bytes );
    if ( !serialize_write_bits( &w, 5, 3 ) ) ok = 0;
    if ( !serialize_write_int( &w, 42, 0, 1000 ) ) ok = 0;
    if ( fail_midway && serialize_write_fail( &w ) != 0 ) ok = 0;
    if ( !serialize_write_uint32( &w, 0xDEADBEEFu ) ) ok = 0;
    if ( !serialize_write_compressed_float( &w, 0.75f, 0.0f, 1.0f, 0.01f ) ) ok = 0;
    if ( !serialize_write_string( &w, "after the fail", 32 ) ) ok = 0;
    if ( !serialize_write_bytes( &w, (const serialize_uint8_t *) "\x01\x02\x03", 3 ) ) ok = 0;
    if ( !serialize_write_end( &w ) ) ok = 0;
    serialize_write_flush( &w );
    *bits = serialize_write_bits_processed( &w );
    *error = serialize_write_error( &w );
    return ok;
}

static int test_write_fail_changes_no_write( void )
{
    serialize_uint8_t clean[64];
    serialize_uint8_t failed_midway[64];
    serialize_int64_t clean_bits = 0;
    serialize_int64_t failed_bits = 0;
    int clean_error = -1;
    int failed_error = -1;
    int ok = 1;
    memset( clean, 0, sizeof( clean ) );
    memset( failed_midway, 0, sizeof( failed_midway ) );
    if ( !write_after_fail_sequence( clean, (int) sizeof( clean ), 0, &clean_bits, &clean_error ) ) ok = 0;
    if ( !write_after_fail_sequence( failed_midway, (int) sizeof( failed_midway ), 1, &failed_bits, &failed_error ) ) ok = 0;
    if ( clean_error != 0 || failed_error != 1 ) ok = 0;
    if ( clean_bits != failed_bits ) ok = 0;
    if ( memcmp( clean, failed_midway, sizeof( clean ) ) != 0 ) ok = 0;
    return ok;
}

/*
    IMPLEMENTING.md U15, serialize_copy_string: the bytes before the first
    NUL; if more than dest_size - 1, the first dest_size - 1 of them, then
    bytes dropped from the end while the first byte left out is a
    continuation byte (10xxxxxx). The rest of dest is zeroed, and nothing past
    dest_size is touched. The vectors are the reference's test_copy_string,
    ill-formed ones included: the rule is defined on bytes.
*/
static int copy_string_case( const char * source, unsigned long dest_size, const char * expected )
{
    char dest[16 + 8];
    size_t expected_length = strlen( expected );
    unsigned long i;
    memset( dest, 'G', sizeof( dest ) );
    serialize_copy_string( dest, source, dest_size );
    if ( memcmp( dest, expected, expected_length ) != 0 ) return 0;
    for ( i = (unsigned long) expected_length; i < dest_size; i++ )
    {
        if ( dest[i] != '\0' ) return 0;
    }
    for ( i = dest_size; i < (unsigned long) sizeof( dest ); i++ )
    {
        if ( dest[i] != 'G' ) return 0;
    }
    return 1;
}

static int test_copy_string( void )
{
    int ok = 1;
    if ( !copy_string_case( "abc", 8, "abc" ) ) ok = 0;
    if ( !copy_string_case( "a\0bc", 8, "a" ) ) ok = 0;
    if ( !copy_string_case( "abcdefghij", 4, "abc" ) ) ok = 0;
    if ( !copy_string_case( "\xC3\xA9\xC3\xA9", 4, "\xC3\xA9" ) ) ok = 0;
    if ( !copy_string_case( "\xC3\xA9\xC3\xA9", 3, "\xC3\xA9" ) ) ok = 0;
    if ( !copy_string_case( "a\xF0\x9F\x98\x80", 3, "a" ) ) ok = 0;
    if ( !copy_string_case( "a\xF0\x9F\x98\x80", 4, "a" ) ) ok = 0;
    if ( !copy_string_case( "a\xF0\x9F\x98\x80", 5, "a" ) ) ok = 0;
    if ( !copy_string_case( "a\xF0\x9F\x98\x80", 6, "a\xF0\x9F\x98\x80" ) ) ok = 0;
    if ( !copy_string_case( "ab\x80\x80", 4, "a" ) ) ok = 0;
    if ( !copy_string_case( "\xC3\xA9\xA9\xA9", 4, "" ) ) ok = 0;
    if ( !copy_string_case( "abc", 1, "" ) ) ok = 0;
    /* the result is what serialize_write_string accepts at buffer_size = dest_size */
    {
        char dest[4];
        serialize_uint8_t buffer[16];
        serialize_write_stream_t w;
        serialize_copy_string( dest, "\xC3\xA9\xC3\xA9", sizeof( dest ) );
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        if ( !serialize_write_string( &w, dest, (int) sizeof( dest ) ) ) ok = 0;
    }
    return ok;
}

/*
    IMPLEMENTING.md U15: serialize_write_bytes splits its write around the
    64-bit scratch word -- a word store for the head, a straight copy for the
    body, a reload of the tail word -- so it is swept across every starting
    bit offset in a word. A prefix of 0..70 bits puts the payload's align at
    every offset 0..63 and across a word boundary, and every byte length
    0..40 runs the payload from inside one word to across several. Each
    stream is compared byte for byte, through the last word the flush stores,
    against the same fields written one bit at a time, and nothing past that
    word is touched. The read half then decodes the prefix, the exact payload
    and the trailing field, and writes nothing outside the payload's place.
*/
#define SWEEP_CAPACITY 64           /* bytes: 70 + 7 + 40 * 8 + 13 bits fits in 7 words */
#define SWEEP_GUARD 32              /* bytes past the capacity no write may touch */
#define SWEEP_SENTINEL 0xA5
#define SWEEP_MAX_PREFIX 70
#define SWEEP_MAX_LENGTH 40
#define SWEEP_TRAILER 0x1ABCu
#define SWEEP_TRAILER_BITS 13

static serialize_uint32_t sweep_prefix_group( int group, int bits )
{
    serialize_uint32_t value = 0x9E3779B9u ^ ( (serialize_uint32_t) group * 0x85EBCA6Bu );
    return bits == 32 ? value : value & ( ( 1u << bits ) - 1u );
}

static void sweep_write_one_bit_at_a_time( serialize_write_stream_t * stream, serialize_uint32_t value, int bits )
{
    int i;
    for ( i = 0; i < bits; i++ )
    {
        (void) serialize_write_bits( stream, ( value >> i ) & 1u, 1 );
    }
}

static int test_write_bytes_offset_sweep( void )
{
    serialize_uint8_t payload[SWEEP_MAX_LENGTH];
    serialize_uint8_t out_buffer[SWEEP_CAPACITY + SWEEP_GUARD];
    serialize_uint8_t ref_buffer[SWEEP_CAPACITY + SWEEP_GUARD];
    serialize_uint8_t received[1 + SWEEP_MAX_LENGTH + 1];
    serialize_write_stream_t w;
    serialize_write_stream_t ref;
    serialize_read_stream_t r;
    int prefix;
    int length;
    int reported = 0;
    int ok = 1;

    for ( prefix = 0; prefix <= SWEEP_MAX_PREFIX; prefix++ )
    {
        for ( length = 0; length <= SWEEP_MAX_LENGTH; length++ )
        {
            serialize_int64_t stored;
            serialize_uint32_t value;
            int remaining;
            int chunk = 0;
            int group;
            int i;
            int case_ok = 1;

            for ( i = 0; i < length; i++ )
            {
                payload[i] = (serialize_uint8_t) ( 0x5A ^ ( i * 37 + length ) );
            }
            memset( out_buffer, SWEEP_SENTINEL, sizeof( out_buffer ) );
            memset( ref_buffer, SWEEP_SENTINEL, sizeof( ref_buffer ) );

            /* the stream under test, and the same fields one bit at a time */
            serialize_write_stream_init( &w, out_buffer, SWEEP_CAPACITY );
            serialize_write_stream_init( &ref, ref_buffer, SWEEP_CAPACITY );
            for ( remaining = prefix, group = 0; remaining > 0; remaining -= chunk, group++ )
            {
                chunk = remaining > 32 ? 32 : remaining;
                if ( !serialize_write_bits( &w, sweep_prefix_group( group, chunk ), chunk ) ) case_ok = 0;
                sweep_write_one_bit_at_a_time( &ref, sweep_prefix_group( group, chunk ), chunk );
            }
            if ( !serialize_write_bytes( &w, payload, length ) ) case_ok = 0;
            while ( serialize_write_bits_processed( &ref ) % 8 != 0 )
            {
                sweep_write_one_bit_at_a_time( &ref, 0, 1 );
            }
            for ( i = 0; i < length; i++ )
            {
                sweep_write_one_bit_at_a_time( &ref, payload[i], 8 );
            }
            if ( !serialize_write_bits( &w, SWEEP_TRAILER, SWEEP_TRAILER_BITS ) ) case_ok = 0;
            sweep_write_one_bit_at_a_time( &ref, SWEEP_TRAILER, SWEEP_TRAILER_BITS );
            serialize_write_flush( &w );
            serialize_write_flush( &ref );

            if ( serialize_write_error( &w ) || serialize_write_error( &ref ) ) case_ok = 0;
            if ( serialize_write_bits_processed( &w ) != serialize_write_bits_processed( &ref ) ) case_ok = 0;

            /* every byte through the last stored word matches, and the bytes
               past it are untouched */
            stored = ( serialize_write_bits_processed( &ref ) + 63 ) / 64 * 8;
            for ( i = 0; i < (int) sizeof( out_buffer ); i++ )
            {
                serialize_uint8_t expected = i < (int) stored ? ref_buffer[i] : (serialize_uint8_t) SWEEP_SENTINEL;
                if ( out_buffer[i] != expected )
                {
                    if ( reported < 8 )
                    {
                        printf( "write_bytes sweep: prefix %d bits, length %d: byte %d expected 0x%02X actual 0x%02X\n",
                                prefix, length, i, (unsigned) expected, (unsigned) out_buffer[i] );
                        reported++;
                    }
                    case_ok = 0;
                    break;
                }
            }

            /* the read half: prefix, the exact payload into its place and
               nowhere else, then the trailing field */
            memset( received, SWEEP_SENTINEL, sizeof( received ) );
            serialize_read_stream_init( &r, out_buffer, (int) serialize_write_bytes_processed( &w ) );
            for ( remaining = prefix, group = 0; remaining > 0; remaining -= chunk, group++ )
            {
                chunk = remaining > 32 ? 32 : remaining;
                value = 0;
                if ( !serialize_read_bits( &r, &value, chunk ) || value != sweep_prefix_group( group, chunk ) ) case_ok = 0;
            }
            if ( !serialize_read_bytes( &r, received + 1, length ) ) case_ok = 0;
            if ( memcmp( received + 1, payload, (size_t) length ) != 0 ) case_ok = 0;
            if ( received[0] != SWEEP_SENTINEL ) case_ok = 0;
            for ( i = 1 + length; i < (int) sizeof( received ); i++ )
            {
                if ( received[i] != SWEEP_SENTINEL ) case_ok = 0;
            }
            value = 0;
            if ( !serialize_read_bits( &r, &value, SWEEP_TRAILER_BITS ) || value != SWEEP_TRAILER ) case_ok = 0;
            if ( serialize_read_error( &r ) ) case_ok = 0;
            if ( serialize_read_bits_processed( &r ) != serialize_write_bits_processed( &w ) ) case_ok = 0;

            if ( !case_ok )
            {
                if ( reported < 8 )
                {
                    printf( "write_bytes sweep: prefix %d bits, length %d failed\n", prefix, length );
                    reported++;
                }
                ok = 0;
            }
        }
    }
    return ok;
}

int main( void )
{
    static serialize_uint8_t buffer[2048 + 8];      /* + 8: read buffer allocations extend 8 bytes past the data */
    serialize_write_stream_t w;
    serialize_read_stream_t r;

    /* issue #67: write/measure bit counters are 64-bit. 256 MiB * 8 overflows
       a 32-bit int (2147483648). Do not write — the pointer is only a dummy. */
    {
        serialize_write_stream_t cap;
        serialize_write_stream_init( &cap, buffer, 268435456 );
        CHECK( serialize_write_bits_available( &cap ) == (serialize_int64_t) 268435456 * 8 );
        CHECK( serialize_write_bits_processed( &cap ) == 0 );
    }

    /* and the measure side, which needs no buffer: 256 MiB through
       serialize_measure_bytes plus the align worst case of 7 bits. */
    {
        serialize_measure_stream_t m;
        serialize_measure_stream_init( &m );
        CHECK( serialize_measure_bytes( &m, 268435456 ) );
        CHECK( serialize_measure_bits_processed( &m ) == (serialize_int64_t) 268435456 * 8 + 7 );
    }

    /* ---- round trip every operation ---- */
    {
        serialize_uint32_t b3 = 0; int t = 0, f = 1;
        serialize_int32_t i1 = 0, i2 = 0;
        serialize_uint8_t u8 = 0; serialize_uint16_t u16 = 0; serialize_uint32_t u32 = 0;
        serialize_uint64_t u64 = 0; serialize_int64_t i64 = 0;
        float fv = 0.0f, cf = 0.0f; double dv = 0.0;
        serialize_uint8_t blob[5] = { 0, 0, 0, 0, 0 };
        char str[64];
        serialize_int32_t rel = 0;

        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 5, 3 );
        serialize_write_bool( &w, 1 );
        serialize_write_bool( &w, 0 );
        serialize_write_int( &w, 42, 0, 1000 );
        serialize_write_int( &w, -7, -100, 100 );
        serialize_write_uint8( &w, 0xAB );
        serialize_write_uint16( &w, 0xBEEF );
        serialize_write_uint32( &w, 0xDEADBEEF );
        serialize_write_uint64( &w, 0x0123456789ABCDEFULL );
        serialize_write_int64( &w, -1234567890123LL, -2000000000000LL, 2000000000000LL );
        serialize_write_float( &w, 3.1415926f );
        serialize_write_double( &w, 1.0 / 3.0 );
        serialize_write_compressed_float( &w, 0.75f, 0.0f, 1.0f, 0.01f );
        { static const serialize_uint8_t src[5] = { 1, 2, 3, 250, 255 };
          serialize_write_bytes( &w, src, 5 ); }
        serialize_write_string( &w, "the quick brown fox", 64 );
        serialize_write_int_relative( &w, 100, 999999 );
        serialize_write_flush( &w );
        CHECK( !serialize_write_error( &w ) );

        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_bits( &r, &b3, 3 ) );      CHECK( b3 == 5 );
        CHECK( serialize_read_bool( &r, &t ) );          CHECK( t == 1 );
        CHECK( serialize_read_bool( &r, &f ) );          CHECK( f == 0 );
        CHECK( serialize_read_int( &r, &i1, 0, 1000 ) ); CHECK( i1 == 42 );
        CHECK( serialize_read_int( &r, &i2, -100, 100 ) ); CHECK( i2 == -7 );
        CHECK( serialize_read_uint8( &r, &u8 ) );        CHECK( u8 == 0xAB );
        CHECK( serialize_read_uint16( &r, &u16 ) );      CHECK( u16 == 0xBEEF );
        CHECK( serialize_read_uint32( &r, &u32 ) );      CHECK( u32 == 0xDEADBEEF );
        CHECK( serialize_read_uint64( &r, &u64 ) );      CHECK( u64 == 0x0123456789ABCDEFULL );
        CHECK( serialize_read_int64( &r, &i64, -2000000000000LL, 2000000000000LL ) );
        CHECK( i64 == -1234567890123LL );
        CHECK( serialize_read_float( &r, &fv ) );        CHECK( fv == 3.1415926f );
        CHECK( serialize_read_double( &r, &dv ) );       CHECK( dv == 1.0 / 3.0 );
        CHECK( serialize_read_compressed_float( &r, &cf, 0.0f, 1.0f, 0.01f ) );
        CHECK( cf > 0.74f && cf < 0.76f );               /* lossy by construction */
        CHECK( serialize_read_bytes( &r, blob, 5 ) );
        CHECK( blob[0] == 1 && blob[3] == 250 && blob[4] == 255 );
        CHECK( serialize_read_string( &r, str, 64 ) );
        CHECK( strcmp( str, "the quick brown fox" ) == 0 );
        CHECK( serialize_read_int_relative( &r, 100, &rel ) ); CHECK( rel == 999999 );
        CHECK( !serialize_read_error( &r ) );
    }

    /* ---- an empty bytes block may come with no data pointer at all: a
            NULL source or destination with bytes == 0 still aligns, and
            copies nothing ---- */
    {
        serialize_uint32_t b3 = 0;
        serialize_uint8_t u8 = 0;

        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 5, 3 );
        CHECK( serialize_write_bytes( &w, NULL, 0 ) );
        serialize_write_uint8( &w, 0xAB );
        serialize_write_flush( &w );
        CHECK( !serialize_write_error( &w ) );
        CHECK( serialize_write_bytes_processed( &w ) == 2 );

        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_bits( &r, &b3, 3 ) );      CHECK( b3 == 5 );
        CHECK( serialize_read_bytes( &r, NULL, 0 ) );
        CHECK( serialize_read_uint8( &r, &u8 ) );        CHECK( u8 == 0xAB );
        CHECK( !serialize_read_error( &r ) );
#ifdef SERIALIZE_TEST_COPY_PROBE
        CHECK( null_copies == 0 );
#endif
    }

    /* ---- a NULL destination with a positive count is a bad declaration,
            refused on read as value_out_of_range before anything is copied,
            as the C++ reference does ---- */
    {
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        CHECK( serialize_write_uint32( &w, 0x12345678 ) );
        serialize_write_flush( &w );
        CHECK( !serialize_write_error( &w ) );

        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( !serialize_read_bytes( &r, NULL, 4 ) );
        CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE );
#ifdef SERIALIZE_TEST_COPY_PROBE
        CHECK( null_copies == 0 );
#endif
    }

    /* ---- every int_relative tier, including the 4374..69909 one that
            STANDARD.md omitted ---- */
    {
        static const serialize_int32_t deltas[] = { 1, 2, 5, 6, 21, 22, 277, 278, 4373, 4374, 69909, 69910, 1000000 };
        int i;
        for ( i = 0; i < (int) ( sizeof( deltas ) / sizeof( deltas[0] ) ); i++ )
        {
            serialize_int32_t got = 0;
            serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
            serialize_write_int_relative( &w, 1000, 1000 + deltas[i] );
            serialize_write_flush( &w );
            CHECK( !serialize_write_error( &w ) );
            serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
            CHECK( serialize_read_int_relative( &r, 1000, &got ) );
            CHECK( got == 1000 + deltas[i] );
        }
    }

    /* ---- each bounded int_relative tier holds exactly a power of two values
            (format 2.1), so every difference up to the first absolute one
            costs exactly its tier's width, on the write and the measure, and
            round trips. One value too many costs that tier a bit (format 2.0
            did, in all five) and one too few moves its neighbour, so either
            goes red here. ---- */
    {
        static const struct { serialize_int32_t last; int bits; } tiers[] =
        {
            { 1, 1 }, { 5, 4 }, { 21, 7 }, { 277, 12 }, { 4373, 17 }, { 69909, 22 }, { 69910, 38 }
        };
        serialize_int32_t difference;
        int tier = 0;
        int wrong = 0;
        for ( difference = 1; difference <= 69910; difference++ )
        {
            serialize_measure_stream_t m;
            serialize_int32_t got = 0;
            if ( difference > tiers[tier].last ) tier++;
            serialize_write_stream_init( &w, buffer, 8 );
            if ( !serialize_write_int_relative( &w, 1000, 1000 + difference ) ) wrong++;
            serialize_write_flush( &w );
            if ( serialize_write_error( &w ) || serialize_write_bits_processed( &w ) != tiers[tier].bits ) wrong++;
            serialize_measure_stream_init( &m );
            if ( !serialize_measure_int_relative( &m, 1000, 1000 + difference ) ) wrong++;
            if ( serialize_measure_bits_processed( &m ) != tiers[tier].bits ) wrong++;
            serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
            if ( !serialize_read_int_relative( &r, 1000, &got ) || got != 1000 + difference || !serialize_read_end( &r ) ) wrong++;
        }
        CHECK( wrong == 0 );
        CHECK( tier == 6 );
    }

    /* ---- the read path must REJECT, not clamp ---- */
    {
        serialize_int32_t v = 0;

        /* A value outside the declared range fails the read. [0,100] needs 7
           bits, so the injected value has to exceed 100 IN 7 BITS -- writing a
           wider value would just be truncated into range by the reader, which
           is a decode, not a rejection. */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 127, 7 );          /* 127 is outside [0,100] */
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( !serialize_read_int( &r, &v, 0, 100 ) );
        CHECK( serialize_read_error( &r ) );

        /* nonzero align padding is malformed and must fail */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 1, 1 );
        serialize_write_bits( &w, 0x7F, 7 );         /* padding that is not zero */
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        { serialize_uint32_t one = 0; CHECK( serialize_read_bits( &r, &one, 1 ) ); }
        CHECK( !serialize_read_align( &r ) );
        CHECK( serialize_read_error( &r ) );

        /* reading past the end fails rather than reading whatever is there */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 1, 8 );
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, 1 );
        { serialize_uint32_t x = 0;
          CHECK( serialize_read_bits( &r, &x, 8 ) );
          CHECK( !serialize_read_bits( &r, &x, 8 ) ); }
        CHECK( serialize_read_error( &r ) );

        /* errors are sticky: once failed, later operations do not succeed */
        CHECK( !serialize_read_int( &r, &v, 0, 10 ) );
    }

    /* ---- a degenerate range costs zero bits, per STANDARD.md ----

            At EVERY width. The wide operations get their span from a 128-bit
            subtraction whose bit length is then taken, and a span of zero is
            the one input a count-leading-zeros instruction is undefined on --
            so this is the case an implementation reaching for that instruction
            gets wrong, silently, in exactly one place. */
    {
        serialize_measure_stream_t m;
        serialize_int32_t v = 0;
        serialize_int64_t v64 = 0;
        serialize_int128_t v128 = serialize_int128_from_int64( 42 );
        serialize_int128_t out128;
        serialize_int32_t f32 = 0;
        serialize_int64_t f64 = 0;
        serialize_int128_t f128;

        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_measure_stream_init( &m );
        CHECK( serialize_write_int( &w, 5, 5, 5 ) );                            CHECK( serialize_measure_int( &m, 5, 5 ) );
        CHECK( serialize_write_int64( &w, 7, 7, 7 ) );                          CHECK( serialize_measure_int64( &m, 7, 7 ) );
        CHECK( serialize_write_int128( &w, v128, v128, v128 ) );                CHECK( serialize_measure_int128( &m, v128, v128 ) );
        CHECK( serialize_write_fixed32( &w, 5 * 65536, 16, 16, 5, 5 ) );        CHECK( serialize_measure_fixed32( &m, 16, 16, 5, 5 ) );
        CHECK( serialize_write_fixed64( &w, 7LL * 65536, 48, 16, 7, 7 ) );      CHECK( serialize_measure_fixed64( &m, 48, 16, 7, 7 ) );
        CHECK( serialize_write_fixed128( &w, serialize_int128_from_int64( 9LL * 65536 ), 112, 16, 9, 9 ) );
        CHECK( serialize_measure_fixed128( &m, 112, 16, 9, 9 ) );
        /* negative degenerate bounds: the raw min is negative, and the reader
           must still recover it exactly from the range alone */
        CHECK( serialize_write_fixed64( &w, -7LL * 65536, 48, 16, -7, -7 ) );   CHECK( serialize_measure_fixed64( &m, 48, 16, -7, -7 ) );
        CHECK( serialize_write_fixed128( &w, serialize_int128_from_int64( -9LL * 65536 ), 112, 16, -9, -9 ) );
        CHECK( serialize_measure_fixed128( &m, 112, 16, -9, -9 ) );
        /* Q64.64 over min == max == 0: the fraction alone spans a full 64-bit
           field, so a wide path that cost fraction_bits of zeros -- instead of
           the zero bits STANDARD.md requires on every storage width -- would
           show here as 64 bits */
        CHECK( serialize_write_fixed128( &w, serialize_int128_from_int64( 0 ), 64, 64, 0, 0 ) );
        CHECK( serialize_measure_fixed128( &m, 64, 64, 0, 0 ) );
        CHECK( !serialize_write_error( &w ) );
        CHECK( serialize_write_bits_processed( &w ) == 0 );
        CHECK( serialize_measure_bits_processed( &m ) == 0 );
        serialize_write_flush( &w );

        serialize_read_stream_init( &r, buffer, 8 );
        CHECK( serialize_read_int( &r, &v, 5, 5 ) );                            CHECK( v == 5 );
        CHECK( serialize_read_int64( &r, &v64, 7, 7 ) );                        CHECK( v64 == 7 );
        CHECK( serialize_read_int128( &r, &out128, v128, v128 ) );              CHECK( serialize_int128_equal( out128, v128 ) );
        CHECK( serialize_read_fixed32( &r, &f32, 16, 16, 5, 5 ) );              CHECK( f32 == 5 * 65536 );
        CHECK( serialize_read_fixed64( &r, &f64, 48, 16, 7, 7 ) );              CHECK( f64 == 7LL * 65536 );
        CHECK( serialize_read_fixed128( &r, &f128, 112, 16, 9, 9 ) );
        CHECK( serialize_int128_equal( f128, serialize_int128_from_int64( 9LL * 65536 ) ) );
        CHECK( serialize_read_fixed64( &r, &f64, 48, 16, -7, -7 ) );            CHECK( f64 == -7LL * 65536 );
        CHECK( serialize_read_fixed128( &r, &f128, 112, 16, -9, -9 ) );
        CHECK( serialize_int128_equal( f128, serialize_int128_from_int64( -9LL * 65536 ) ) );
        f128 = serialize_int128_from_int64( 1 );        /* a wrong value, so recovery is observable */
        CHECK( serialize_read_fixed128( &r, &f128, 64, 64, 0, 0 ) );
        CHECK( serialize_int128_equal( f128, serialize_int128_from_int64( 0 ) ) );
        CHECK( !serialize_read_error( &r ) );
        CHECK( serialize_read_bits_processed( &r ) == 0 );
    }

    /* ---- the quantization ceiling lives in the unsigned domain ----

            The compressed float ceiling clamps at 4294967040 quantization
            steps, above INT32_MAX. The width computation must stay in the
            unsigned domain the whole way: narrowing the ceiling through a
            signed parameter is implementation-defined at this library's C89
            floor, and on two's-complement machines it happened to produce the
            right width -- which is exactly the kind of accident that holds
            until the compiler changes. The clamped field is 32 bits, and a
            value must survive the round trip through it. */
    {
        serialize_measure_stream_t m;
        float out = 0.0f;

        CHECK( serialize_bits_required( 0, 4294967040u ) == 32 );
        CHECK( serialize_bits_required( 0, 0x7FFFFFFFu ) == 31 );

        serialize_measure_stream_init( &m );
        CHECK( serialize_measure_compressed_float( &m, 0.0f, 1.0e9f, 0.0001f ) );
        CHECK( serialize_measure_bits_processed( &m ) == 32 );

        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        CHECK( serialize_write_compressed_float( &w, 123456.0f, 0.0f, 1.0e9f, 0.0001f ) );
        CHECK( !serialize_write_error( &w ) );
        CHECK( serialize_write_bits_processed( &w ) == 32 );
        serialize_write_flush( &w );

        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_compressed_float( &r, &out, 0.0f, 1.0e9f, 0.0001f ) );
        CHECK( !serialize_read_error( &r ) );
    }

    /* ---- the normative integer clamp after the floor ----

            STANDARD.md, amended 2026-08-23:
            in [2^23, 2^24) the float32 ulp is 1, so scaled + 0.5f lands on a
            tie and round-to-even can push the quantized integer past
            max_integer_value. Both witnesses write max. Before the clamp the
            first wrote a top-of-range code its own reader rejected, and the
            second wrote a code one bit wider than its 24-bit field. */
    {
        float out;

        /* witness A: [0, 8388609] at resolution 1 -> max_integer_value 2^23+1,
           24 bits -- the reader-rejects class */
        out = 0.0f;
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        CHECK( serialize_write_compressed_float( &w, 8388609.0f, 0.0f, 8388609.0f, 1.0f ) );
        serialize_write_flush( &w );
        CHECK( !serialize_write_error( &w ) );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_compressed_float( &r, &out, 0.0f, 8388609.0f, 1.0f ) );
        CHECK( !serialize_read_error( &r ) );
        CHECK( out == 8388609.0f );

        /* witness B: [0, 16777215] at resolution 1 -> max_integer_value 2^24-1,
           24 bits -- the wire-divergence class: the unclamped code was 2^24,
           one bit wider than the field */
        out = 0.0f;
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        CHECK( serialize_write_compressed_float( &w, 16777215.0f, 0.0f, 16777215.0f, 1.0f ) );
        serialize_write_flush( &w );
        CHECK( !serialize_write_error( &w ) );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_compressed_float( &r, &out, 0.0f, 16777215.0f, 1.0f ) );
        CHECK( !serialize_read_error( &r ) );
        CHECK( out == 16777215.0f );
    }

    /* ---- failure is sticky whatever caused it ----

            The buffer end is what every operation tests the cursor against,
            and failing a stream poisons the cursor past it -- which is what
            makes one comparison do the work of two. A failure path that set
            the error flag and left the cursor alone would leave a stream that
            reports failure and keeps reading, so each KIND of failure is
            checked here, not just running out of buffer. */
    {
        serialize_int32_t v = 0;
        serialize_uint32_t raw = 0;
        serialize_uint8_t u8 = 0;

        /* a value out of its declared range */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 127, 7 );                  /* outside [0,100] */
        serialize_write_bits( &w, 0xAB, 8 );                 /* and a valid field behind it */
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( !serialize_read_int( &r, &v, 0, 100 ) );
        CHECK( serialize_read_error( &r ) );
        CHECK( !serialize_read_bits( &r, &raw, 8 ) );        /* the field behind it must NOT be readable */
        CHECK( !serialize_read_uint8( &r, &u8 ) );
        CHECK( !serialize_read_int( &r, &v, 0, 255 ) );

        /* nonzero align padding */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 1, 1 );
        serialize_write_bits( &w, 0x7F, 7 );
        serialize_write_bits( &w, 0xCD, 8 );
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_bits( &r, &raw, 1 ) );
        CHECK( !serialize_read_align( &r ) );
        CHECK( serialize_read_error( &r ) );
        CHECK( !serialize_read_bits( &r, &raw, 8 ) );

        /* including the operations that would otherwise do nothing at all: a
           zero length bytes on a failed stream is still a failure, and used
           not to be, because it reached neither a read nor an align that
           would have noticed */
        {
            serialize_uint8_t none[1];
            CHECK( !serialize_read_bytes( &r, none, 0 ) );
            CHECK( !serialize_read_align( &r ) );
        }

        /* The write side has no counterpart to any of this: writes are
           trusted and perform no release-build checks at all (issue #52) —
           a write past the end of the buffer is caller error, asserted in a
           debug build like every other writer contract, so there is no
           return value to observe here. test/assertdeath.c is where that
           contract is proven to fire. */
    }

    /* ---- terminal failure, one cause at a time, each followed by two reads
            that would succeed on a fresh stream ----

            The kinds are the standard's own list: past the end before
            anything was consumed and after a field was, a value outside its
            declared range, malformed align padding, a malformed string
            payload, and an int_relative outside the domain. Every one must
            leave a stream on which a VALID read fails and writes nothing --
            the two halves of the rule, terminality and non-mutation, checked
            together because a latch that lets a destination through is the
            failure a caller actually feels. */
    {
        char str_out[64];
        serialize_int32_t v = 0;
        serialize_uint32_t raw = 0;

        /* past the end, before a single bit was consumed */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 1, 8 );
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, 1 );
        CHECK( !serialize_read_bits( &r, &raw, 16 ) );
        CHECK( latched( &r ) );

        /* past the end, after a field was consumed */
        serialize_read_stream_init( &r, buffer, 1 );
        CHECK( serialize_read_bits( &r, &raw, 8 ) );
        CHECK( !serialize_read_bits( &r, &raw, 8 ) );
        CHECK( latched( &r ) );

        /* range headroom: 127 does not fit [0,100], which 7 bits can carry */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 127, 7 );
        serialize_write_bits( &w, 0xAB, 8 );
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( !serialize_read_int( &r, &v, 0, 100 ) );
        CHECK( latched( &r ) );

        /* alignment: padding that is not zero */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 1, 1 );
        serialize_write_bits( &w, 0x7F, 7 );
        serialize_write_bits( &w, 0xCD, 8 );
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_bits( &r, &raw, 1 ) );
        CHECK( !serialize_read_align( &r ) );
        CHECK( latched( &r ) );

        /* a malformed string payload: a lone 0x80 is not UTF-8 */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_int( &w, 1, 0, 63 );
        { static const unsigned char bad[1] = { 0x80 };
          serialize_write_bytes( &w, bad, 1 ); }
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( !serialize_read_string( &r, str_out, 64 ) );
        CHECK( latched( &r ) );

        /* int_relative outside the domain: the one-bit tier one step past the
           top, which reconstructs to 2^31 and is refused rather than wrapped */
        {
            serialize_int32_t rel = 0x1B1B1B1;
            serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
            serialize_write_bool( &w, 1 );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
            CHECK( !serialize_read_int_relative( &r, 2147483647, &rel ) );
            CHECK( rel == 0x1B1B1B1 );                  /* refused, so unwritten */
            CHECK( latched( &r ) );
        }
    }

    /* ---- the ZERO-BIT reads on a failed stream, and the cursor's re-clamp ----

            Two things latched() does not reach. First the degenerate ranged
            and fixed reads, which cost no bits and so never reach the
            buffer-end test: they must refuse on the flag alone, from every
            kind of failure. Second the shape of the latch itself. Failure is
            terminal here because serialize_read_fail RE-CLAMPS the cursor to
            num_bits + 1 on EVERY refusal, not because the cursor only ever
            grows -- a refused read advances it past num_bits + 1 first and
            the latch pulls it back DOWN. So bits_remaining is exactly -1
            after a failure and after any number of later refusals, which is
            what this pins. ---- */
    {
        serialize_uint32_t raw = 0;
        serialize_int64_t poison;
        int i;

        /* explicit latch on a fresh stream */
        serialize_read_stream_init( &r, buffer, 4 );
        CHECK( !serialize_read_fail( &r, SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE ) );
        CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE );
        CHECK( degenerate_latched( &r ) );

        /* latched by running past the end */
        serialize_read_stream_init( &r, buffer, 4 );
        CHECK( serialize_read_bits( &r, &raw, 32 ) );
        CHECK( !serialize_read_bits( &r, &raw, 32 ) );
        CHECK( degenerate_latched( &r ) );

        /* latched by an out-of-range value decided INSIDE the buffer */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 127, 7 );
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        {
            serialize_int32_t v = 0;
            CHECK( !serialize_read_int( &r, &v, 0, 100 ) );
        }
        CHECK( degenerate_latched( &r ) );

        /* the cursor re-clamps: a past-end refusal overshoots num_bits + 1
           and the latch brings it back, over and over, so the poison is a
           FIXED POINT rather than a value that climbs */
        serialize_read_stream_init( &r, buffer, 4 );
        CHECK( !serialize_read_fail( &r, SERIALIZE_REFUSAL_PAST_END ) );
        poison = serialize_read_bits_processed( &r );
        CHECK( serialize_read_bits_remaining( &r ) == -1 );
        for ( i = 0; i < 1000; i++ )
        {
            CHECK( !serialize_read_bits( &r, &raw, 32 ) );
            CHECK( serialize_read_bits_processed( &r ) == poison );
            CHECK( serialize_read_bits_remaining( &r ) == -1 );
        }
        CHECK( serialize_read_bits_processed( &r ) == poison );
        CHECK( degenerate_latched( &r ) );
    }

    /* ---- the measure stream agrees with the writer, ONE OPERATION AT A TIME.

            There is a measure counterpart for every write operation, and the
            README says so; this is what makes that true rather than claimed.
            The variable-width ones matter most -- int_relative picks its tier
            from the difference and string its length field from the buffer
            size, so neither can be worked around with measure_bits by a
            caller who does not want to reimplement the ladder. ---- */
    {
        serialize_measure_stream_t m;
        static const serialize_uint8_t src[3] = { 9, 8, 7 };
        serialize_int128_t i128lo = serialize_int128_from_int64( -2000000000000LL );
        serialize_int128_t i128hi = serialize_int128_from_int64( 2000000000000LL );
        serialize_int128_t widelo = serialize_int128_make( 0xFFFFFFF000000000ULL, 0x0000000000000000ULL );
        serialize_int128_t widehi = serialize_int128_make( 0x0000001000000000ULL, 0x0000000000000000ULL );
        serialize_int128_t wideval = serialize_int128_make( 0x0000000F23456789ULL, 0xABCDEF0123456789ULL );
        int i;

        MEASURED( serialize_write_bits( &w, 5, 3 ),  serialize_measure_bits( &m, 3 ), 0 );
        MEASURED( serialize_write_bool( &w, 1 ),     serialize_measure_bool( &m ), 0 );
        /* the named before/after case for the fork ruling: align at bit 3
           pads 5, so this used to measure exactly (8 == 8) and now measures
           the pinned worst case of 7 (10 == 8 + 2) */
        MEASURED( serialize_write_align( &w ),       serialize_measure_align( &m ), 2 );

        MEASURED( serialize_write_int( &w, 42, 0, 1000 ),    serialize_measure_int( &m, 0, 1000 ), 0 );
        MEASURED( serialize_write_int( &w, -7, -100, 100 ),  serialize_measure_int( &m, -100, 100 ), 0 );
        MEASURED( serialize_write_int( &w, 5, 5, 5 ),        serialize_measure_int( &m, 5, 5 ), 0 );

        MEASURED( serialize_write_int64( &w, -1234567890123LL, -2000000000000LL, 2000000000000LL ),
                  serialize_measure_int64( &m, -2000000000000LL, 2000000000000LL ), 0 );
        MEASURED( serialize_write_int64( &w, 3, 0, 7 ), serialize_measure_int64( &m, 0, 7 ), 0 );

        MEASURED( serialize_write_uint8( &w, 0xAB ),        serialize_measure_uint8( &m ), 0 );
        MEASURED( serialize_write_uint16( &w, 0xBEEF ),     serialize_measure_uint16( &m ), 0 );
        MEASURED( serialize_write_uint32( &w, 0xDEADBEEF ), serialize_measure_uint32( &m ), 0 );
        MEASURED( serialize_write_uint64( &w, 0x0123456789ABCDEFULL ), serialize_measure_uint64( &m ), 0 );

        MEASURED( serialize_write_float( &w, 3.1415926f ), serialize_measure_float( &m ), 0 );
        MEASURED( serialize_write_double( &w, 1.0 / 3.0 ), serialize_measure_double( &m ), 0 );
        MEASURED( serialize_write_compressed_float( &w, 0.75f, 0.0f, 1.0f, 0.01f ),
                  serialize_measure_compressed_float( &m, 0.0f, 1.0f, 0.01f ), 0 );
        MEASURED( serialize_write_compressed_float( &w, -3.5f, -10.0f, 10.0f, 0.001f ),
                  serialize_measure_compressed_float( &m, -10.0f, 10.0f, 0.001f ), 0 );

        /* bytes aligns first: at bit 3 the write pads 5, the measure charges 7 */
        MEASURED( serialize_write_bytes( &w, src, 3 ),  serialize_measure_bytes( &m, 3 ), 2 );
        MEASURED( serialize_write_bytes( &w, src, 0 ),  serialize_measure_bytes( &m, 0 ), 2 );
        /* string: the 6-bit length field lands the align at bit 9, where the
           actual padding IS the worst case 7 -- the bound is tight here */
        MEASURED( serialize_write_string( &w, "the quick brown fox", 64 ),
                  serialize_measure_string( &m, "the quick brown fox", 64 ), 0 );
        MEASURED( serialize_write_string( &w, "", 64 ), serialize_measure_string( &m, "", 64 ), 0 );

        /* an end emits nothing and costs nothing */
        MEASURED( serialize_write_end( &w ),  serialize_measure_end( &m ), 0 );

        MEASURED( serialize_write_uint128( &w, serialize_uint128_make( 0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL ) ),
                  serialize_measure_uint128( &m ), 0 );
        MEASURED( serialize_write_int128( &w, serialize_int128_from_int64( -1234567890123LL ), i128lo, i128hi ),
                  serialize_measure_int128( &m, i128lo, i128hi ), 0 );
        /* a span wider than 64 bits, so the count covers the high lane too */
        MEASURED( serialize_write_int128( &w, wideval, widelo, widehi ),
                  serialize_measure_int128( &m, widelo, widehi ), 0 );

        MEASURED( serialize_write_fixed32( &w, 100 * 65536, 16, 16, -180, 180 ),
                  serialize_measure_fixed32( &m, 16, 16, -180, 180 ), 0 );
        MEASURED( serialize_write_fixed32( &w, 12345, 32, 0, 0, 1000000 ),
                  serialize_measure_fixed32( &m, 32, 0, 0, 1000000 ), 0 );
        MEASURED( serialize_write_fixed64( &w, -5000LL * 65536, 48, 16, -1000000, 1000000 ),
                  serialize_measure_fixed64( &m, 48, 16, -1000000, 1000000 ), 0 );
        MEASURED( serialize_write_fixed128( &w, serialize_int128_from_int64( 777LL * 65536 ), 112, 16, -1000000, 1000000 ),
                  serialize_measure_fixed128( &m, 112, 16, -1000000, 1000000 ), 0 );
        MEASURED( serialize_write_fixed128( &w, serialize_int128_from_int64( -12345LL * ( (serialize_int64_t) 1 << 48 ) ), 80, 48, -1000000, 1000000 ),
                  serialize_measure_fixed128( &m, 80, 48, -1000000, 1000000 ), 0 );

        /* every int_relative tier, including the raw fallback */
        {
            static const serialize_int32_t deltas[] = { 1, 2, 5, 6, 21, 22, 277, 278, 4373, 4374, 69909, 69910, 1000000 };
            for ( i = 0; i < (int) ( sizeof( deltas ) / sizeof( deltas[0] ) ); i++ )
            {
                MEASURED( serialize_write_int_relative( &w, 1000, 1000 + deltas[i] ),
                          serialize_measure_int_relative( &m, 1000, 1000 + deltas[i] ), 0 );
            }
        }

        /* a whole message at once, so nothing that depends on the position
           within the byte can agree operation by operation and still drift
           over a sequence */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_measure_stream_init( &m );
        CHECK( serialize_write_bits( &w, 5, 3 ) );            CHECK( serialize_measure_bits( &m, 3 ) );
        CHECK( serialize_write_bool( &w, 1 ) );               CHECK( serialize_measure_bool( &m ) );
        CHECK( serialize_write_int( &w, 42, 0, 1000 ) );      CHECK( serialize_measure_int( &m, 0, 1000 ) );
        CHECK( serialize_write_int_relative( &w, 100, 400 ) ); CHECK( serialize_measure_int_relative( &m, 100, 400 ) );
        CHECK( serialize_write_align( &w ) );                 CHECK( serialize_measure_align( &m ) );
        CHECK( serialize_write_bytes( &w, src, 3 ) );         CHECK( serialize_measure_bytes( &m, 3 ) );
        CHECK( serialize_write_string( &w, "fox", 64 ) );     CHECK( serialize_measure_string( &m, "fox", 64 ) );
        CHECK( serialize_write_fixed64( &w, 65536, 48, 16, -1000000, 1000000 ) );
        CHECK( serialize_measure_fixed64( &m, 48, 16, -1000000, 1000000 ) );
        CHECK( serialize_write_compressed_float( &w, 0.5f, 0.0f, 1.0f, 0.01f ) );
        CHECK( serialize_measure_compressed_float( &m, 0.0f, 1.0f, 0.01f ) );
        CHECK( !serialize_write_error( &w ) );
        /* never below the write -- the guarantee a fits-check depends on --
           and above it by exactly the three aligns' worst-case surplus:
           the standalone align lands at bit 31 and pads 1 (surplus 6), the
           bytes align at bit 32 pads 0 (surplus 7), the string align lands at
           bit 62 and pads 2 (surplus 5). 6 + 7 + 5 = 18 bits over. */
        CHECK( serialize_measure_bits_processed( &m ) >= serialize_write_bits_processed( &w ) );
        CHECK( serialize_measure_bits_processed( &m ) == serialize_write_bits_processed( &w ) + 18 );
        CHECK( serialize_measure_bytes_processed( &m ) >= serialize_write_bytes_processed( &w ) );

        /* measure carries the writer's contracts as debug asserts and
           nothing else — a string that does not fit, an int_relative that
           does not increase, inverted 128-bit bounds are all caller error,
           asserted like every other writer contract (issue #52) and checked
           by nothing in a release build, exactly like the C++ MeasureStream.
           test/assertdeath.c proves each of those asserts fires. */
    }

    /* ---- 128-bit and fixed point ---- */
    {
        serialize_uint128_t u = serialize_uint128_make( 0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL );
        serialize_uint128_t u_out = { 0, 0 };
        serialize_int128_t i_in = serialize_int128_from_int64( -1234567890123LL );
        serialize_int128_t i_out;
        serialize_int128_t lo = serialize_int128_from_int64( -2000000000000LL );
        serialize_int128_t hi = serialize_int128_from_int64( 2000000000000LL );
        serialize_int32_t f32 = 0;
        serialize_int64_t f64 = 0;
        serialize_int128_t f128 = { 0, 0 };

        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_uint128( &w, u );
        serialize_write_int128( &w, i_in, lo, hi );
        serialize_write_fixed32( &w, 100 * 65536, 16, 16, -180, 180 );
        serialize_write_fixed64( &w, -5000LL * 65536, 48, 16, -1000000, 1000000 );
        serialize_write_fixed128( &w, serialize_int128_from_int64( 777LL * 65536 ), 112, 16, -1000000, 1000000 );
        serialize_write_flush( &w );
        CHECK( !serialize_write_error( &w ) );

        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_uint128( &r, &u_out ) );
        CHECK( serialize_uint128_equal( u_out, u ) );
        CHECK( serialize_read_int128( &r, &i_out, lo, hi ) );
        CHECK( serialize_int128_equal( i_out, i_in ) );
        CHECK( serialize_read_fixed32( &r, &f32, 16, 16, -180, 180 ) );
        CHECK( f32 == 100 * 65536 );
        CHECK( serialize_read_fixed64( &r, &f64, 48, 16, -1000000, 1000000 ) );
        CHECK( f64 == -5000LL * 65536 );
        CHECK( serialize_read_fixed128( &r, &f128, 112, 16, -1000000, 1000000 ) );
        CHECK( serialize_int128_equal( f128, serialize_int128_from_int64( 777LL * 65536 ) ) );
        CHECK( serialize_read_end( &r ) );
        CHECK( !serialize_read_error( &r ) );

        /* fixed point is EXACT -- that is the whole reason it exists, so a
           round trip that merely lands nearby would defeat the purpose */
        CHECK( f32 == 100 * 65536 );

        /* fraction_bits = 0 makes it a plain ranged integer */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_fixed32( &w, 12345, 32, 0, 0, 1000000 );
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_fixed32( &r, &f32, 32, 0, 0, 1000000 ) );
        CHECK( f32 == 12345 );

        /* and the read still rejects an out-of-range 128-bit offset */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        serialize_write_bits( &w, 0xFFFFFFFFu, 32 );
        serialize_write_bits( &w, 0xFFFFFFFFu, 32 );
        serialize_write_flush( &w );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( !serialize_read_int128( &r, &i_out, lo, hi ) );
        CHECK( serialize_read_error( &r ) );
    }

    /* ---- the read path refuses malformed string CONTENT (ruling #8,
            adopted 2026-08-15): (a) invalid UTF-8, refused as invalid_utf8,
            and (b) an interior NUL, refused as embedded_nul.

            Every stream here is DOCTORED through the primitives -- write_int
            for the length, then write_bytes/write_bits for the payload --
            because write_string debug-asserts these contracts
            away and could never produce the bytes. The wire shape is exactly
            what the reader parses; only the content is hostile. And every
            refusal class is fenced by an accepted neighbor as close to the
            boundary as the format allows: a vector that cannot fail is not
            evidence, and a refusal test that over-refuses is a different
            bug. ---- */
    {
        char str_out[64];
        int k;

        /* (a) invalid UTF-8, one payload per malformation class. All are
           refused by the well-formedness definition, not by byte shape:
           the overlongs are correctly-shaped lead+continuation sequences
           and are the classic filter bypass. */
        {
            static const struct { unsigned char byte[4]; int length; } bad_utf8[] =
            {
                { { 0xC0, 0xAF, 0x00, 0x00 }, 2 },  /* overlong '/': the classic bypass */
                { { 0xE0, 0x80, 0x80, 0x00 }, 3 },  /* overlong NUL, 3-byte form */
                { { 0xF0, 0x80, 0x80, 0x80 }, 4 },  /* overlong, 4-byte form */
                { { 0xED, 0xA0, 0x80, 0x00 }, 3 },  /* U+D800: surrogate as UTF-8 */
                { { 0xED, 0xBF, 0xBF, 0x00 }, 3 },  /* U+DFFF: surrogate as UTF-8 */
                { { 0xF4, 0x90, 0x80, 0x80 }, 4 },  /* above U+10FFFF */
                { { 0xF5, 0x80, 0x80, 0x80 }, 4 },  /* lead byte can never appear */
                { { 0xE2, 0x82, 0x41, 0x00 }, 3 },  /* continuation replaced by ASCII */
                { { 0x41, 0xC3, 0x00, 0x00 }, 2 },  /* sequence truncated by the length */
                { { 0x80, 0x41, 0x00, 0x00 }, 2 }   /* bare continuation byte */
            };
            for ( k = 0; k < (int) ( sizeof( bad_utf8 ) / sizeof( bad_utf8[0] ) ); k++ )
            {
                serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
                CHECK( serialize_write_int( &w, bad_utf8[k].length, 0, 63 ) );
                CHECK( serialize_write_bytes( &w, bad_utf8[k].byte, bad_utf8[k].length ) );
                serialize_write_flush( &w );
                serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
                CHECK( !serialize_read_string( &r, str_out, 64 ) );
                CHECK( serialize_read_error( &r ) );
                CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_INVALID_UTF8 );
            }
        }

        /* the accepted fence for (a): the boundary code points on each side
           of every refusal above -- U+D7FF/U+E000 around the surrogate
           block, U+10FFFF itself, the shortest legal 2- and 4-byte forms --
           doctored through the same primitives, must round trip intact */
        {
            static const unsigned char good_utf8[] =
            {
                0x41,                       /* 'A' */
                0xC2, 0x80,                 /* U+0080: shortest legal 2-byte */
                0xED, 0x9F, 0xBF,           /* U+D7FF: last before the surrogate block */
                0xEE, 0x80, 0x80,           /* U+E000: first after it */
                0xF0, 0x90, 0x80, 0x80,     /* U+10000: shortest legal 4-byte */
                0xF4, 0x8F, 0xBF, 0xBF      /* U+10FFFF: the ceiling itself */
            };
            const int good_length = (int) sizeof( good_utf8 );
            serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
            CHECK( serialize_write_int( &w, good_length, 0, 63 ) );
            CHECK( serialize_write_bytes( &w, good_utf8, good_length ) );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
            CHECK( serialize_read_string( &r, str_out, 64 ) );
            CHECK( !serialize_read_error( &r ) );
            CHECK( (int) strlen( str_out ) == good_length );
            CHECK( memcmp( str_out, good_utf8, (size_t) good_length ) == 0 );
        }

        /* (b) an interior NUL in a narrow string. Every byte is valid UTF-8
           -- NUL is U+0000 -- so this is the case the UTF-8 validator CANNOT
           catch, which is why it is a separate refusal: the wire says 3
           bytes, strlen would say 1, and that disagreement is the smuggling
           primitive. The fence is the same bytes with the NUL replaced. */
        {
            static const unsigned char nul_inside[3] = { 0x41, 0x00, 0x42 };    /* "A\0B" */
            static const unsigned char nul_fence[3]  = { 0x41, 0x20, 0x42 };    /* "A B"  */

            serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
            CHECK( serialize_write_int( &w, 3, 0, 63 ) );
            CHECK( serialize_write_bytes( &w, nul_inside, 3 ) );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
            CHECK( !serialize_read_string( &r, str_out, 64 ) );
            CHECK( serialize_read_error( &r ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_EMBEDDED_NUL );

            serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
            CHECK( serialize_write_int( &w, 3, 0, 63 ) );
            CHECK( serialize_write_bytes( &w, nul_fence, 3 ) );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
            CHECK( serialize_read_string( &r, str_out, 64 ) );
            CHECK( strcmp( str_out, "A B" ) == 0 );
        }

        /* refusal is the standard read-failure convention: sticky */
        {
            serialize_int32_t v = 0;
            serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
            CHECK( serialize_write_int( &w, 1, 0, 63 ) );
            { static const unsigned char bad[1] = { 0x80 };
              CHECK( serialize_write_bytes( &w, bad, 1 ) ); }
            CHECK( serialize_write_int( &w, 7, 0, 100 ) );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
            CHECK( !serialize_read_string( &r, str_out, 64 ) );
            CHECK( !serialize_read_int( &r, &v, 0, 100 ) );         /* the in-range int behind it is unreachable */
            CHECK( serialize_read_error( &r ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_INVALID_UTF8 );   /* the first reason, not the echo */
        }

        /* a refused string still leaves the caller's buffer NUL-terminated:
           fifteen 0xFF bytes fill a 16-byte buffer pre-filled with 'X' */
        {
            unsigned char ff[15];
            char name[16];
            memset( ff, 0xFF, sizeof( ff ) );
            memset( name, 'X', sizeof( name ) );
            serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
            CHECK( serialize_write_int( &w, 15, 0, 15 ) );
            CHECK( serialize_write_bytes( &w, ff, 15 ) );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
            CHECK( !serialize_read_string( &r, name, 16 ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_INVALID_UTF8 );
            CHECK( name[15] == '\0' );
        }
    }

    /* ---- valid string round trips through the PUBLIC writer are unchanged
            by the refusals: multi-byte UTF-8 through write_string ---- */
    {
        static const char cafe[] = "caf"
                                   "\xC3\xA9"              /* "café" */
                                   " "
                                   "\xE2\x82\xAC"          /* the euro sign */
                                   " "
                                   "\xF0\x9F\x98\x80";     /* U+1F600 */
        char str_out[64];

        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        CHECK( serialize_write_string( &w, cafe, 64 ) );
        serialize_write_flush( &w );
        CHECK( !serialize_write_error( &w ) );
        serialize_read_stream_init( &r, buffer, (int) serialize_write_bytes_processed( &w ) );
        CHECK( serialize_read_string( &r, str_out, 64 ) );
        CHECK( !serialize_read_error( &r ) );
        CHECK( strcmp( str_out, cafe ) == 0 );
    }

    /* ---- the buffer-fit rule sees the caller's UNTRUNCATED length ----

            serialize_length_fits_buffer is the one home of the rule the two
            string entry points assert -- serialize_write_string and
            serialize_measure_string -- and it takes the length as size_t, the
            width strlen produces, so it runs BEFORE
            the length is narrowed to the int the length field carries. A check
            placed after that narrowing is handed a value the narrowing already
            made legal: a string of 2^32 + 5 bytes arrives as 5, which fits any
            buffer, and the check that exists to diagnose it cannot see it.

            The length is constructed rather than measured, because a string
            that produces it would have to be four gigabytes long. Each of the
            three below has low 32 bits that fit the buffer and a real value
            four gigabytes past it, so the narrowing form accepts all three,
            and each is stated beside the neighbouring lengths that must still
            be judged correctly. Only where size_t is wider than the int: on a
            32-bit size_t there is nothing to truncate. ---- */
    {
        const int wide_size_t = sizeof( size_t ) >= 8 ? 1 : 0;   /* a local, so /W4 does not flag the constant conditional */
        const size_t four_gigabytes = ( (size_t) 1 << 16 ) << 16;
        const int buffer_size = 16;

        CHECK( serialize_length_fits_buffer( 0, buffer_size ) );
        CHECK( serialize_length_fits_buffer( 15, buffer_size ) );
        CHECK( !serialize_length_fits_buffer( 16, buffer_size ) );
        CHECK( !serialize_length_fits_buffer( 17, buffer_size ) );

        /* a buffer with no room for even the terminator: the length field's
           bounds would run the wrong way round */
        CHECK( !serialize_length_fits_buffer( 0, 0 ) );

        if ( wide_size_t )
        {
            CHECK( !serialize_length_fits_buffer( four_gigabytes + 0, buffer_size ) );
            CHECK( !serialize_length_fits_buffer( four_gigabytes + 5, buffer_size ) );
            CHECK( !serialize_length_fits_buffer( four_gigabytes + 15, buffer_size ) );
        }
    }

    /* ---- past-end poison: the other half of the allocation contract ----

            The reader loads 64-bit windows at byte granularity and requires
            the allocation to extend at least 8 bytes past the end of the
            data (see the read stream struct); near the end of the stream
            those windows load bytes past the end. This proves the "loaded
            but never interpreted" half, the same way the C++ test suite
            proves it for its reader: poison planted beyond the stream end
            must not change a single decoded value, and must not change
            refusal behavior. ---- */
    {
        serialize_uint8_t clean[64 + 8];        /* + 8: read buffer allocations extend 8 bytes past the data */
        serialize_uint8_t poison[64 + 8];
        int n;

        /* a message whose final field ends mid-byte, so the last windows
           genuinely reach past the data: 3 + 10 + 64 + 9 = 86 bits, 11 bytes */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        CHECK( serialize_write_bits( &w, 5, 3 ) );
        CHECK( serialize_write_int( &w, 42, 0, 1000 ) );
        CHECK( serialize_write_uint64( &w, 0x0123456789ABCDEFULL ) );
        CHECK( serialize_write_bits( &w, 0x155u, 9 ) );
        serialize_write_flush( &w );
        CHECK( !serialize_write_error( &w ) );
        n = (int) serialize_write_bytes_processed( &w );

        /* accept path: identical decode with a zeroed tail and a poisoned tail */
        {
            serialize_read_stream_t rc, rp;
            serialize_uint32_t vc3 = 0, vp3 = 0, vc9 = 0, vp9 = 0;
            serialize_int32_t ic = 0, ip = 0;
            serialize_uint64_t uc = 0, up = 0;

            memset( clean, 0, sizeof( clean ) );
            memset( poison, 0xFF, sizeof( poison ) );   /* poison everywhere, including the loaded-but-never-interpreted slack */
            memcpy( clean, buffer, (size_t) n );
            memcpy( poison, buffer, (size_t) n );

            serialize_read_stream_init( &rc, clean, n );
            serialize_read_stream_init( &rp, poison, n );

            CHECK( serialize_read_bits( &rc, &vc3, 3 ) );       CHECK( serialize_read_bits( &rp, &vp3, 3 ) );
            CHECK( serialize_read_int( &rc, &ic, 0, 1000 ) );   CHECK( serialize_read_int( &rp, &ip, 0, 1000 ) );
            CHECK( serialize_read_uint64( &rc, &uc ) );         CHECK( serialize_read_uint64( &rp, &up ) );
            CHECK( serialize_read_bits( &rc, &vc9, 9 ) );       CHECK( serialize_read_bits( &rp, &vp9, 9 ) );
            CHECK( vc3 == 5 );                  CHECK( vp3 == vc3 );
            CHECK( ic == 42 );                  CHECK( ip == ic );
            CHECK( uc == 0x0123456789ABCDEFULL );               CHECK( up == uc );
            CHECK( vc9 == 0x155u );             CHECK( vp9 == vc9 );
            CHECK( !serialize_read_error( &rc ) );
            CHECK( !serialize_read_error( &rp ) );
            CHECK( serialize_read_bits_processed( &rp ) == serialize_read_bits_processed( &rc ) );
        }

        /* refusal path: truncate the stream one byte short so the decode
           must fail. The bytes at and past the truncated end are exactly
           where the reader's windows load from, and the refusal must be
           identical whether they are zero or poison. */
        {
            serialize_read_stream_t rc, rp;
            serialize_uint32_t v = 0;
            serialize_int32_t iv = 0;
            serialize_uint64_t uv = 0;

            memset( clean, 0, sizeof( clean ) );
            memset( poison, 0xFF, sizeof( poison ) );
            memcpy( clean, buffer, (size_t) ( n - 1 ) );
            memcpy( poison, buffer, (size_t) ( n - 1 ) );

            serialize_read_stream_init( &rc, clean, n - 1 );
            serialize_read_stream_init( &rp, poison, n - 1 );

            CHECK( serialize_read_bits( &rc, &v, 3 ) );         CHECK( serialize_read_bits( &rp, &v, 3 ) );
            CHECK( serialize_read_int( &rc, &iv, 0, 1000 ) );   CHECK( serialize_read_int( &rp, &iv, 0, 1000 ) );
            CHECK( serialize_read_uint64( &rc, &uv ) );         CHECK( serialize_read_uint64( &rp, &uv ) );
            CHECK( !serialize_read_bits( &rc, &v, 9 ) );        CHECK( !serialize_read_bits( &rp, &v, 9 ) );
            CHECK( serialize_read_error( &rc ) );
            CHECK( serialize_read_error( &rp ) );
            CHECK( serialize_read_bits_processed( &rp ) == serialize_read_bits_processed( &rc ) );
        }
    }

    /* ---- the padded-copy wrapper reads an exactly sized payload ----

            serialize_read_stream_init_padded is the supported way to read a
            payload that arrived in an allocation with no slack. It must
            decode identically to the direct path over a padded buffer, and
            it must zero the 8 slack bytes it writes past the copy.

            The message is deliberately 11 bytes, not a multiple of 8, so the
            final window of the read genuinely reaches past the data and the
            slack is load bearing. A length that happened to be a multiple of
            8 would prove nothing about the tail. ---- */
    {
        serialize_uint8_t direct[64 + 8];       /* + 8: read buffer allocations extend 8 bytes past the data */
        serialize_uint8_t exact[64];            /* the payload as it arrives, no slack */
        serialize_uint8_t copy[64 + 8];
        serialize_read_stream_t rd, rw;
        serialize_uint32_t vd3 = 0, vw3 = 0, vd9 = 0, vw9 = 0;
        serialize_int32_t id = 0, iw = 0;
        serialize_uint64_t ud = 0, uw = 0;
        int n, i;

        /* 3 + 10 + 64 + 9 = 86 bits, 11 bytes */
        serialize_write_stream_init( &w, buffer, sizeof( buffer ) );
        CHECK( serialize_write_bits( &w, 5, 3 ) );
        CHECK( serialize_write_int( &w, 42, 0, 1000 ) );
        CHECK( serialize_write_uint64( &w, 0x0123456789ABCDEFULL ) );
        CHECK( serialize_write_bits( &w, 0x155u, 9 ) );
        serialize_write_flush( &w );
        CHECK( !serialize_write_error( &w ) );
        n = (int) serialize_write_bytes_processed( &w );
        CHECK( n % 8 != 0 );

        memset( direct, 0, sizeof( direct ) );
        memcpy( direct, buffer, (size_t) n );
        memcpy( exact, buffer, (size_t) n );

        /* poison the destination first: the wrapper owns every byte the
           reader can touch, so what survives here is what it wrote */
        memset( copy, 0xFF, sizeof( copy ) );

        serialize_read_stream_init( &rd, direct, n );
        serialize_read_stream_init_padded( &rw, copy, (int) sizeof( copy ), exact, n );

        CHECK( serialize_read_bits( &rd, &vd3, 3 ) );       CHECK( serialize_read_bits( &rw, &vw3, 3 ) );
        CHECK( serialize_read_int( &rd, &id, 0, 1000 ) );   CHECK( serialize_read_int( &rw, &iw, 0, 1000 ) );
        CHECK( serialize_read_uint64( &rd, &ud ) );         CHECK( serialize_read_uint64( &rw, &uw ) );
        CHECK( serialize_read_bits( &rd, &vd9, 9 ) );       CHECK( serialize_read_bits( &rw, &vw9, 9 ) );

        CHECK( vd3 == 5 );                      CHECK( vw3 == vd3 );
        CHECK( id == 42 );                      CHECK( iw == id );
        CHECK( ud == 0x0123456789ABCDEFULL );   CHECK( uw == ud );
        CHECK( vd9 == 0x155u );                 CHECK( vw9 == vd9 );
        CHECK( !serialize_read_error( &rd ) );
        CHECK( !serialize_read_error( &rw ) );
        CHECK( serialize_read_bits_processed( &rw ) == serialize_read_bits_processed( &rd ) );

        /* the copy is the payload, and the slack past it is zero */
        CHECK( memcmp( copy, exact, (size_t) n ) == 0 );
        for ( i = 0; i < 8; i++ )
        {
            CHECK( copy[n + i] == 0 );
        }

        /* refusal parity: a payload one byte short must fail the same way
           through the wrapper as it does through the direct path */
        {
            serialize_read_stream_t td, tw;
            serialize_uint32_t v = 0;
            serialize_int32_t iv = 0;
            serialize_uint64_t uv = 0;

            memset( direct, 0, sizeof( direct ) );
            memcpy( direct, buffer, (size_t) ( n - 1 ) );
            memset( copy, 0xFF, sizeof( copy ) );

            serialize_read_stream_init( &td, direct, n - 1 );
            serialize_read_stream_init_padded( &tw, copy, (int) sizeof( copy ), exact, n - 1 );

            CHECK( serialize_read_bits( &td, &v, 3 ) );         CHECK( serialize_read_bits( &tw, &v, 3 ) );
            CHECK( serialize_read_int( &td, &iv, 0, 1000 ) );   CHECK( serialize_read_int( &tw, &iv, 0, 1000 ) );
            CHECK( serialize_read_uint64( &td, &uv ) );         CHECK( serialize_read_uint64( &tw, &uv ) );
            CHECK( !serialize_read_bits( &td, &v, 9 ) );        CHECK( !serialize_read_bits( &tw, &v, 9 ) );
            CHECK( serialize_read_error( &td ) );
            CHECK( serialize_read_error( &tw ) );
            CHECK( serialize_read_bits_processed( &tw ) == serialize_read_bits_processed( &td ) );
        }

        /* an empty payload is a legal packet: the wrapper still writes the
           slack, and every read refuses */
        {
            serialize_read_stream_t ze;
            serialize_uint32_t v = 0;

            memset( copy, 0xFF, sizeof( copy ) );
            serialize_read_stream_init_padded( &ze, copy, (int) sizeof( copy ), exact, 0 );
            for ( i = 0; i < 8; i++ )
            {
                CHECK( copy[i] == 0 );
            }
            CHECK( !serialize_read_bits( &ze, &v, 1 ) );
            CHECK( serialize_read_error( &ze ) );
        }

        /* a destination too small for the payload and its slack.

           The size is the caller's contract, but it is the one caller size
           the library is handed rather than left to trust, so the wrapper
           refuses it in every build: it copies nothing and hands back a
           FAILED stream with value_out_of_range. This runs in checked
           and NDEBUG builds alike. */
        {
            serialize_read_stream_t sm;
            serialize_uint8_t undersized[16];
            serialize_uint32_t v = 0xABCDu;
            int j;

            /* room for the payload, none for the slack */
            memset( undersized, 0xFF, sizeof( undersized ) );
            serialize_read_stream_init_padded( &sm, undersized, (int) sizeof( undersized ), exact, (int) sizeof( undersized ) );

            /* failed before the first read, and nothing was copied */
            CHECK( serialize_read_error( &sm ) );
            CHECK( serialize_read_refusal( &sm ) == SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE );
            for ( j = 0; j < (int) sizeof( undersized ); j++ )
            {
                CHECK( undersized[j] == 0xFF );
            }

            /* the first read fails and writes nothing to the destination */
            CHECK( !serialize_read_bits( &sm, &v, 8 ) );
            CHECK( v == 0xABCDu );

            /* and the failure is the ordinary latch: it stays failed */
            CHECK( !serialize_read_bits( &sm, &v, 8 ) );
            CHECK( v == 0xABCDu );
            CHECK( serialize_read_error( &sm ) );

            /* one byte short of the slack is short: bytes + 8 is the contract */
            memset( undersized, 0xFF, sizeof( undersized ) );
            serialize_read_stream_init_padded( &sm, undersized, (int) sizeof( undersized ), exact, (int) sizeof( undersized ) - 7 );
            CHECK( serialize_read_error( &sm ) );
            CHECK( serialize_read_refusal( &sm ) == SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE );
            CHECK( undersized[0] == 0xFF );

            /* a destination below the 8 slack bytes is refused */
            memset( undersized, 0xFF, sizeof( undersized ) );
            serialize_read_stream_init_padded( &sm, undersized, 4, exact, 0 );
            CHECK( serialize_read_error( &sm ) );
            CHECK( serialize_read_refusal( &sm ) == SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE );
            CHECK( undersized[0] == 0xFF );

            /* a negative byte count is refused */
            memset( undersized, 0xFF, sizeof( undersized ) );
            serialize_read_stream_init_padded( &sm, undersized, (int) sizeof( undersized ), exact, -1 );
            CHECK( serialize_read_error( &sm ) );
            CHECK( serialize_read_refusal( &sm ) == SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE );
            CHECK( undersized[0] == 0xFF );

            /* exactly bytes + 8 is accepted: the boundary is not off by one */
            memset( undersized, 0xFF, sizeof( undersized ) );
            serialize_read_stream_init_padded( &sm, undersized, (int) sizeof( undersized ), exact, (int) sizeof( undersized ) - 8 );
            CHECK( !serialize_read_error( &sm ) );
            CHECK( memcmp( undersized, exact, sizeof( undersized ) - 8 ) == 0 );
            for ( j = 0; j < 8; j++ )
            {
                CHECK( undersized[ sizeof( undersized ) - 8 + (size_t) j ] == 0 );
            }
        }
    }

    /* ---- standard 2.1, IMPLEMENTING.md U2: the caller's refusal latches
            rejected, through serialize_read_reject and through a nested
            object whose callback fails with nothing latched ---- */
    CHECK( test_serialize_reject() );
    CHECK( test_uniform_read_rules() );
    CHECK( test_write_fail_changes_no_write() );
    CHECK( test_copy_string() );
    CHECK( test_write_bytes_offset_sweep() );

    /* ---- format 2.0: every refusal names its reason, the reader refuses
            non-finite floats and a non-finite compressed decode, the
            absolute int_relative tier is canonical, and a reader ends the
            object with serialize_read_end. The conformance corpus pins each
            rule with vectors and `make controls` deletes each one and
            watches the corpus go red; these are the same rules seen from
            the API, with the accessor, the destination and the latch in
            view. ---- */
    {
        serialize_uint8_t fbuf[64 + 8];             /* + 8: read buffer allocations extend 8 bytes past the data */
        int k;

        /* the closed list, spelled as STANDARD.md and the corpus spell it */
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_NONE ), "none" ) == 0 );
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_PAST_END ), "past_end" ) == 0 );
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE ), "value_out_of_range" ) == 0 );
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_NONZERO_PADDING ), "nonzero_padding" ) == 0 );
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_TRAILING_DATA ), "trailing_data" ) == 0 );
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_NON_FINITE_FLOAT ), "non_finite_float" ) == 0 );
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_INVALID_UTF8 ), "invalid_utf8" ) == 0 );
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_EMBEDDED_NUL ), "embedded_nul" ) == 0 );
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_NON_CANONICAL ), "non_canonical" ) == 0 );
        CHECK( strcmp( serialize_refusal_name( SERIALIZE_REFUSAL_NUM_REASONS ), "unknown" ) == 0 );

        /* a fresh stream has refused nothing, and re-initializing a failed
           one clears its reason with its latch */
        serialize_read_stream_init( &r, fbuf, 0 );
        CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_NONE );
        CHECK( !serialize_read_bool( &r, &k ) );
        CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_PAST_END );
        serialize_read_stream_init( &r, fbuf, 0 );
        CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_NONE );
        CHECK( !serialize_read_error( &r ) );

        /* float: every non-finite pattern is refused as non_finite_float with
           the destination untouched, and its finite neighbours -- the largest
           finite magnitude, -0 and the smallest subnormal -- come back bit
           exact. The refusal is on the raw bits, so a signaling NaN cannot
           be quieted into something else first. */
        {
            static const serialize_uint32_t refused[] = { 0x7F800000UL, 0xFF800000UL, 0x7FC00000UL, 0xFFC00000UL, 0x7F800001UL, 0x7FBFFFFFUL, 0xFFFFFFFFUL };
            static const serialize_uint32_t accepted[] = { 0x7F7FFFFFUL, 0xFF7FFFFFUL, 0x80000000UL, 0x00000001UL, 0x807FFFFFUL, 0x00000000UL };
            for ( k = 0; k < (int) ( sizeof( refused ) / sizeof( refused[0] ) ); k++ )
            {
                float out = 42.0f;
                serialize_write_stream_init( &w, fbuf, 64 );
                CHECK( serialize_write_bits( &w, refused[k], 32 ) );      /* doctored: write_float asserts finite */
                serialize_write_flush( &w );
                serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) );
                CHECK( !serialize_read_float( &r, &out ) );
                CHECK( out == 42.0f );
                CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_NON_FINITE_FLOAT );
                CHECK( latched( &r ) );
                CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_NON_FINITE_FLOAT );   /* the echoes keep the first reason */
            }
            for ( k = 0; k < (int) ( sizeof( accepted ) / sizeof( accepted[0] ) ); k++ )
            {
                float in, out = 42.0f;
                serialize_uint32_t bits = 0;
                memcpy( &in, &accepted[k], 4 );
                serialize_write_stream_init( &w, fbuf, 64 );
                CHECK( serialize_write_float( &w, in ) );
                serialize_write_flush( &w );
                serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) );
                CHECK( serialize_read_float( &r, &out ) );
                memcpy( &bits, &out, 4 );
                CHECK( bits == accepted[k] );
                CHECK( serialize_read_end( &r ) );
            }
        }

        /* double: the same at 64 bits, the payload in the low group alone
           included, which a reader that tests only the high group misses */
        {
            static const serialize_uint32_t refused_hi[] = { 0x7FF00000UL, 0xFFF00000UL, 0x7FF80000UL, 0x7FF00000UL, 0xFFFFFFFFUL };
            static const serialize_uint32_t refused_lo[] = { 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000001UL, 0xFFFFFFFFUL };
            for ( k = 0; k < (int) ( sizeof( refused_hi ) / sizeof( refused_hi[0] ) ); k++ )
            {
                double out = 42.0;
                serialize_write_stream_init( &w, fbuf, 64 );
                CHECK( serialize_write_bits( &w, refused_lo[k], 32 ) );
                CHECK( serialize_write_bits( &w, refused_hi[k], 32 ) );
                serialize_write_flush( &w );
                serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) );
                CHECK( !serialize_read_double( &r, &out ) );
                CHECK( out == 42.0 );
                CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_NON_FINITE_FLOAT );
            }
            {
                /* the largest finite double and -0, bit exact */
                double in, out = 42.0;
                serialize_uint64_t bits_in = ( (serialize_uint64_t) 0x7FEFFFFFUL << 32 ) | 0xFFFFFFFFUL;
                serialize_uint64_t bits_out = 0;
                memcpy( &in, &bits_in, 8 );
                serialize_write_stream_init( &w, fbuf, 64 );
                CHECK( serialize_write_double( &w, in ) );
                CHECK( serialize_write_double( &w, -0.0 ) );
                serialize_write_flush( &w );
                serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) );
                CHECK( serialize_read_double( &r, &out ) );
                memcpy( &bits_out, &out, 8 );
                CHECK( bits_out == bits_in );
                CHECK( serialize_read_double( &r, &out ) );
                memcpy( &bits_out, &out, 8 );
                CHECK( bits_out == ( (serialize_uint64_t) 1 << 63 ) );
                CHECK( serialize_read_end( &r ) );
            }
        }

        /* compressed float: over [3 * 2^103, FLT_MAX] at resolution 2^104 the
           top integer, 2^24 - 2, decodes to +inf and is refused with the
           destination untouched; the integer below it decodes finite. The
           declaration is non-conforming, so its WRITE asserts -- the read
           asserts nothing and refuses. Doctored through write_bits. */
        {
            const float min = 30423614405477505635920876929024.0f;     /* 3 * 2^103 */
            const float max = 340282346638528859811704183484516925440.0f;
            const float res = 20282409603651670423947251286016.0f;     /* 2^104 */
            float out = 42.0f;
            serialize_uint32_t bits = 0;

            serialize_write_stream_init( &w, fbuf, 64 );
            CHECK( serialize_write_bits( &w, 0xFFFFFEu, 24 ) );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) );
            CHECK( !serialize_read_compressed_float( &r, &out, min, max, res ) );
            CHECK( out == 42.0f );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_NON_FINITE_FLOAT );

            serialize_write_stream_init( &w, fbuf, 64 );
            CHECK( serialize_write_bits( &w, 0xFFFFFDu, 24 ) );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) );
            CHECK( serialize_read_compressed_float( &r, &out, min, max, res ) );
            memcpy( &bits, &out, 4 );
            CHECK( bits == 0x7F7FFFFEUL );
            CHECK( serialize_read_end( &r ) );
        }

        /* int_relative: the absolute tier carrying a difference a bounded
           tier would take is non_canonical; the first difference past the
           last tier is accepted; and the domain rule decides first, so a
           current outside the domain is value_out_of_range even with a
           small difference. Each case writes the absolute tier by hand:
           six zero flags, then current as 32 raw bits. */
        {
            static const struct { serialize_int32_t previous; serialize_uint32_t current; serialize_refusal_t expected; } cases[] =
            {
                { 100, 101, SERIALIZE_REFUSAL_NON_CANONICAL },                      /* the one-bit tier's difference */
                { 100, 100 + 69909, SERIALIZE_REFUSAL_NON_CANONICAL },              /* the last bounded tier's top */
                { 100, 100 + 69910, SERIALIZE_REFUSAL_NONE },                       /* the first difference only absolute carries */
                { 100, 100, SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE },                 /* not increasing: the domain rule first */
                { 2147483647 - 5, 2147483648UL, SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE } /* outside the domain, though the difference is small */
            };
            for ( k = 0; k < (int) ( sizeof( cases ) / sizeof( cases[0] ) ); k++ )
            {
                serialize_int32_t current = 0x1B1B1B1;
                int accepted;
                serialize_write_stream_init( &w, fbuf, 64 );
                CHECK( serialize_write_bits( &w, 0, 6 ) );
                CHECK( serialize_write_bits( &w, cases[k].current, 32 ) );
                serialize_write_flush( &w );
                serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) );
                accepted = serialize_read_int_relative( &r, cases[k].previous, &current );
                CHECK( accepted == ( cases[k].expected == SERIALIZE_REFUSAL_NONE ) );
                CHECK( serialize_read_refusal( &r ) == cases[k].expected );
                if ( accepted )
                {
                    CHECK( (serialize_uint32_t) current == cases[k].current );
                }
                else
                {
                    CHECK( current == 0x1B1B1B1 );
                }
            }
        }

        /* end: an exact stream is accepted, and the cursor lands on its end;
           a whole byte after the object is trailing_data even when zero, and
           wins over the padding; a set padding bit is nonzero_padding; the
           field's own bits are never examined; a failed stream refuses its
           end with its first reason; and nothing can be read after an end */
        {
            serialize_uint32_t field = 0;
            serialize_int32_t number = 0;

            /* the empty object over the empty stream */
            serialize_read_stream_init( &r, fbuf, 0 );
            CHECK( serialize_read_end( &r ) );
            CHECK( serialize_read_bits_processed( &r ) == 0 );

            /* three bits of field, five of zero padding */
            fbuf[0] = 0x07;
            serialize_read_stream_init( &r, fbuf, 1 );
            CHECK( serialize_read_bits( &r, &field, 3 ) );
            CHECK( field == 7 );
            CHECK( serialize_read_end( &r ) );
            CHECK( serialize_read_bits_processed( &r ) == 8 );
            CHECK( !serialize_read_bits( &r, &field, 1 ) );                     /* nothing is left */
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_PAST_END );

            /* the lowest and the highest padding bit */
            fbuf[0] = 0x0D;
            serialize_read_stream_init( &r, fbuf, 1 );
            CHECK( serialize_read_bits( &r, &field, 3 ) );
            CHECK( !serialize_read_end( &r ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_NONZERO_PADDING );
            fbuf[0] = 0x85;
            serialize_read_stream_init( &r, fbuf, 1 );
            CHECK( serialize_read_bits( &r, &field, 3 ) );
            CHECK( !serialize_read_end( &r ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_NONZERO_PADDING );

            /* a whole zero byte after an unaligned object, padding set too:
               trailing data is checked first */
            fbuf[0] = 0x0D; fbuf[1] = 0x00;
            serialize_read_stream_init( &r, fbuf, 2 );
            CHECK( serialize_read_bits( &r, &field, 3 ) );
            CHECK( !serialize_read_end( &r ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_TRAILING_DATA );

            /* one zero byte where the empty object should end */
            fbuf[0] = 0x00;
            serialize_read_stream_init( &r, fbuf, 1 );
            CHECK( !serialize_read_end( &r ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_TRAILING_DATA );

            /* a failed stream refuses its end and keeps the first reason */
            fbuf[0] = 0x7F;
            serialize_read_stream_init( &r, fbuf, 1 );
            CHECK( !serialize_read_int( &r, &number, 0, 100 ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE );
            CHECK( !serialize_read_end( &r ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_VALUE_OUT_OF_RANGE );

            /* a writer's end emits nothing: a whole message written and read
               with its end, over exactly the bytes the writer reported */
            serialize_write_stream_init( &w, fbuf, 64 );
            CHECK( serialize_write_bits( &w, 5, 3 ) );
            CHECK( serialize_write_string( &w, "end", 8 ) );
            CHECK( serialize_write_int( &w, 42, 0, 1000 ) );
            CHECK( serialize_write_end( &w ) );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) );
            {
                char text[8];
                CHECK( serialize_read_bits( &r, &field, 3 ) );
                CHECK( serialize_read_string( &r, text, 8 ) );
                CHECK( serialize_read_int( &r, &number, 0, 1000 ) );
                CHECK( serialize_read_end( &r ) );
                CHECK( field == 5 && number == 42 && strcmp( text, "end" ) == 0 );
            }

            /* the same bytes handed over with one byte too many */
            fbuf[ serialize_write_bytes_processed( &w ) ] = 0;
            serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) + 1 );
            {
                char text[8];
                CHECK( serialize_read_bits( &r, &field, 3 ) );
                CHECK( serialize_read_string( &r, text, 8 ) );
                CHECK( serialize_read_int( &r, &number, 0, 1000 ) );
                CHECK( !serialize_read_end( &r ) );
                CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_TRAILING_DATA );
            }
        }

        /* a length claim checked against the remaining bytes BEFORE any copy:
           this library allocates nothing (the destination is the caller's),
           and a tiny stream claiming a long payload is refused as past_end
           with nothing copied -- the string's claimed 200 bytes against the
           one byte left, and a bytes block of 200 against the same */
        {
            static char big[256];
            static serialize_uint8_t block[256];
            memset( big, 0x5A, sizeof( big ) );
            memset( block, 0x5A, sizeof( block ) );
            serialize_write_stream_init( &w, fbuf, 64 );
            CHECK( serialize_write_int( &w, 200, 0, 255 ) );
            CHECK( serialize_write_bits( &w, 0, 8 ) );
            serialize_write_flush( &w );
            serialize_read_stream_init( &r, fbuf, (int) serialize_write_bytes_processed( &w ) );
            CHECK( !serialize_read_string( &r, big, 256 ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_PAST_END );
            CHECK( big[0] == 0x5A && big[199] == 0x5A );

            fbuf[0] = 0x41;
            serialize_read_stream_init( &r, fbuf, 1 );
            CHECK( !serialize_read_bytes( &r, block, 200 ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_PAST_END );
            CHECK( block[0] == 0x5A && block[199] == 0x5A );
        }

        /* the align before the payload length: set padding is
           nonzero_padding even when the payload would also run past the end */
        {
            serialize_uint8_t block[4];
            serialize_uint32_t lead = 0;
            fbuf[0] = 0x81;                             /* bit 0 is a field, bit 7 set padding */
            serialize_read_stream_init( &r, fbuf, 1 );
            CHECK( serialize_read_bits( &r, &lead, 1 ) );
            CHECK( !serialize_read_bytes( &r, block, 4 ) );
            CHECK( serialize_read_refusal( &r ) == SERIALIZE_REFUSAL_NONZERO_PADDING );
        }
    }

    /* ---- NaN through compressed float, in a RELEASE build only.

       A non-finite value is non-conforming input (serialize fork #6, the
       ruling: "attempting to send NaN or INF or anything else through
       compressed float is non-conforming and should assert out on write
       too"), so in a debug build this write ASSERTS — test/assertdeath.c
       proves that it does, and this block cannot run there. What survives
       under NDEBUG is the deterministic fallback: the clamp's !>= form is
       false for NaN, so the value is forced to normalized = 0, the wire
       carries integer 0, and the reader reconstructs min exactly — a
       misbehaving release writer produces the bytes of min, on every
       platform, rather than undefined bytes. The NaN is built from its bit
       pattern rather than any NAN macro so ubsan actually exercises this
       path and finite-math builds still compile. */
#ifdef NDEBUG
    {
        static const serialize_uint32_t nan_patterns[2] = { 0x7FC00000UL, 0xFFC00000UL };  /* quiet NaN, and its negative */
        serialize_uint8_t nan_buffer[16 + 8];       /* + 8: read buffer allocations extend 8 bytes past the data */
        serialize_uint8_t min_buffer[16 + 8];       /* same size, so the memcmp below compares like with like */
        serialize_write_stream_t w2;
        float nan_value;
        float out;
        int i;

        for ( i = 0; i < 2; i++ )
        {
            memset( nan_buffer, 0, sizeof( nan_buffer ) );
            memset( min_buffer, 0, sizeof( min_buffer ) );
            memcpy( &nan_value, &nan_patterns[i], 4 );

            serialize_write_stream_init( &w, nan_buffer, sizeof( nan_buffer ) );
            CHECK( serialize_write_compressed_float( &w, nan_value, 0.0f, 10.0f, 0.01f ) );
            serialize_write_flush( &w );
            CHECK( !serialize_write_error( &w ) );

            serialize_write_stream_init( &w2, min_buffer, sizeof( min_buffer ) );
            CHECK( serialize_write_compressed_float( &w2, 0.0f, 0.0f, 10.0f, 0.01f ) );
            serialize_write_flush( &w2 );
            CHECK( !serialize_write_error( &w2 ) );

            CHECK( serialize_write_bits_processed( &w ) == serialize_write_bits_processed( &w2 ) );
            CHECK( memcmp( nan_buffer, min_buffer, sizeof( nan_buffer ) ) == 0 );

            out = 42.0f;
            serialize_read_stream_init( &r, nan_buffer, (int) serialize_write_bytes_processed( &w ) );
            CHECK( serialize_read_compressed_float( &r, &out, 0.0f, 10.0f, 0.01f ) );
            CHECK( out == 0.0f );       /* integer 0 reconstructs to min exactly */
        }
    }
#endif /* NDEBUG */

    printf( failed ? "FAILED\n" : "OK\n" );
    return failed;
}
