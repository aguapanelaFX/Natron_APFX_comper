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
    static const bool yes = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("f16c");

    return yes;
}

// all the tests are on the bits: the release flags let the compiler assume that there are no NaNs
__attribute__( ( target("avx2,f16c") ) ) static bool
packBlock(const float* src, std::uint16_t* dst, std::size_t n, bool* exact)
{
    const __m256i mask = _mm256_set1_epi32(0x7fffffff);
    const __m256i largest = _mm256_set1_epi32(0x477fe000);  // 65504
    const __m256i infinite = _mm256_set1_epi32(0x7f800000);
    const __m256i tiny = _mm256_set1_epi32(0x2b8cbccc);     // 1e-12
    const __m256i zero = _mm256_setzero_si256();
    __m256i bad = zero, off = zero;
    for (std::size_t i = 0; i < n; i += 8) {
        float tmp[8];
        std::uint16_t half[8];
        const std::size_t left = n - i;
        const float* s = src + i;
        if (left < 8) {
            std::memset( tmp, 0, sizeof(tmp) );
            std::memcpy( tmp, s, left * sizeof(float) );
            s = tmp;
        }
        const __m256i bits = _mm256_loadu_si256( (const __m256i*)s );
        const __m256i a = _mm256_and_si256(bits, mask);
        // finite and too large, or not 0 and too small
        bad = _mm256_or_si256( bad, _mm256_and_si256( _mm256_cmpgt_epi32(a, largest), _mm256_cmpgt_epi32(infinite, a) ) );
        bad = _mm256_or_si256( bad, _mm256_and_si256( _mm256_cmpgt_epi32(a, zero), _mm256_cmpgt_epi32(tiny, a) ) );
        const __m128i h = _mm256_cvtps_ph(_mm256_castsi256_ps(bits), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
        off = _mm256_or_si256( off, _mm256_xor_si256( bits, _mm256_castps_si256( _mm256_cvtph_ps(h) ) ) );
        if (left < 8) {
            _mm_storeu_si128( (__m128i*)half, h );
            std::memcpy( dst + i, half, left * sizeof(std::uint16_t) );
        } else {
            _mm_storeu_si128( (__m128i*)(dst + i), h );
        }
    }
    *exact = _mm256_testz_si256(off, off) != 0;

    return _mm256_testz_si256(bad, bad) != 0;
}

__attribute__( ( target("avx2,f16c") ) ) void
unpack(const std::uint16_t* src, float* dst, std::size_t n)
{
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        _mm256_storeu_ps( dst + i, _mm256_cvtph_ps( _mm_loadu_si128( (const __m128i*)(src + i) ) ) );
    }
    if (i < n) {
        std::uint16_t h[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        float f[8];
        std::memcpy( h, src + i, (n - i) * sizeof(std::uint16_t) );
        _mm256_storeu_ps( f, _mm256_cvtph_ps( _mm_loadu_si128( (const __m128i*)h ) ) );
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
