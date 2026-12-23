/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "Engine/SolvfxHalf.h"

#include <algorithm>
#include <cstring>
#include <system_error>
#include <thread>
#include <vector>

#if ( defined(__GNUC__) || defined(__clang__) ) && ( defined(__x86_64__) || defined(__i386__) )
#define SOLVFX_HALF_X86
#include <immintrin.h>
#endif

namespace SolvfxHalf {

#ifdef SOLVFX_HALF_X86

bool
available()
{
    static const bool yes = __builtin_cpu_supports("avx") && __builtin_cpu_supports("f16c");

    return yes;
}

// All the tests are on the bits: the release flags let the compiler assume that there are no NaNs.
// 4 values at a time: the Windows compiler does not align 32 byte values that it puts on the stack.
__attribute__( ( target("sse4.1,f16c") ) ) static bool
packBlock(const float* src, std::uint16_t* dst, std::size_t n, bool* exact)
{
    const __m128i mask = _mm_set1_epi32(0x7fffffff);
    const __m128i largest = _mm_set1_epi32(0x477fe000);  // 65504
    const __m128i infinite = _mm_set1_epi32(0x7f800000);
    const __m128i tiny = _mm_set1_epi32(0x2b8cbccc);     // 1e-12
    const __m128i zero = _mm_setzero_si128();
    __m128i bad = zero, off = zero;
    for (std::size_t i = 0; i < n; i += 4) {
        float tmp[4] = { 0.f, 0.f, 0.f, 0.f };
        const std::size_t left = n - i;
        const float* s = src + i;
        if (left < 4) {
            std::memcpy( tmp, s, left * sizeof(float) );
            s = tmp;
        }
        const __m128i bits = _mm_loadu_si128( (const __m128i*)s );
        const __m128i a = _mm_and_si128(bits, mask);
        // finite and too large, or not 0 and too small
        bad = _mm_or_si128( bad, _mm_and_si128( _mm_cmpgt_epi32(a, largest), _mm_cmpgt_epi32(infinite, a) ) );
        bad = _mm_or_si128( bad, _mm_and_si128( _mm_cmpgt_epi32(a, zero), _mm_cmpgt_epi32(tiny, a) ) );
        const __m128i h = _mm_cvtps_ph(_mm_castsi128_ps(bits), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
        off = _mm_or_si128( off, _mm_xor_si128( bits, _mm_castps_si128( _mm_cvtph_ps(h) ) ) );
        std::uint16_t half[4];
        _mm_storel_epi64( (__m128i*)half, h );
        std::memcpy( dst + i, half, std::min<std::size_t>(left, 4) * sizeof(std::uint16_t) );
    }
    *exact = _mm_testz_si128(off, off) != 0;

    return _mm_testz_si128(bad, bad) != 0;
}

__attribute__( ( target("sse4.1,f16c") ) ) void
unpack(const std::uint16_t* src, float* dst, std::size_t n)
{
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        _mm_storeu_ps( dst + i, _mm_cvtph_ps( _mm_loadl_epi64( (const __m128i*)(src + i) ) ) );
    }
    if (i < n) {
        std::uint16_t h[4] = { 0, 0, 0, 0 };
        float f[4];
        std::memcpy( h, src + i, (n - i) * sizeof(std::uint16_t) );
        _mm_storeu_ps( f, _mm_cvtph_ps( _mm_loadl_epi64( (const __m128i*)h ) ) );
        std::memcpy( dst + i, f, (n - i) * sizeof(float) );
    }
}

#else

bool available() { return false; }
static bool packBlock(const float*, std::uint16_t*, std::size_t, bool*) { return false; }
void unpack(const std::uint16_t*, float*, std::size_t) {}

#endif

bool
pack(const float* src, std::uint16_t* dst, std::size_t n, bool* exact)
{
    *exact = true;
    if ( !available() ) {
        return false;
    }
    // in blocks: pictures that do not fit are given up early
    const std::size_t block = 65536;
    for (std::size_t i = 0; i < n; i += block) {
        bool e = true;
        if ( !packBlock(src + i, dst + i, std::min(block, n - i), &e) ) {
            return false;
        }
        *exact = *exact && e;
    }

    return true;
}

void
unpack(const std::uint16_t* src, float* dst, std::size_t n, int threads)
{
    const std::size_t each = 4 * 1024 * 1024;   // less is not worth a thread
    const int count = (int)std::max<std::size_t>( 1, std::min<std::size_t>( std::max(1, threads), n / each ) );
    std::vector<std::thread> pool;
    const std::size_t part = (n / count + 7) / 8 * 8;
    std::size_t at = 0;
    for (int i = 0; i + 1 < count; ++i, at += part) {
        try {
            pool.push_back( std::thread( [=] { unpack(src + at, dst + at, part); } ) );
        } catch (const std::system_error&) {
            unpack(src + at, dst + at, part);
        }
    }
    unpack(src + at, dst + at, n - at);
    for (std::thread& t : pool) {
        t.join();
    }
}

} // namespace SolvfxHalf
