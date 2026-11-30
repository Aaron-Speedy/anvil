// cflags: -mavx2 -mfma
// x86 intrinsics of AVX, AVX2 and FMA (gcc's headers) in functions with
// the target attribute (and built with -mavx2 -mfma too), each result
// printed lane by lane; skipped on a CPU without them
#include <immintrin.h>
#include <stdio.h>
static void show(char const *name, void const *p, int n)
{
    unsigned char const *b = p;
    printf("%s:", name);
    for (int i = 0; i < n; i++) printf(" %02x", b[i]);
    printf("\n");
}
#define Y(e) do { __m256i r_ = (__m256i)(e); show(#e, &r_, 32); } while (0)
#define X(e) do { __m128i r_ = (__m128i)(e); show(#e, &r_, 16); } while (0)
#define I(e) printf("%s: %lld\n", #e, (long long)(e))
static float fa[16] __attribute__((aligned(32))) = {1.5f, -2.25f, 3.0f, 100.75f, -0.0f, 0.5f, 7.0f, -8.5f, 2, 4, 8, 16, -1, -3, 5, 0.125f};
static double da[8] __attribute__((aligned(32))) = {1.25, -3.5, 1e10, 0.1, 2.5, -7, 9, 0.75};
static int ia[16] __attribute__((aligned(32))) = {1, -2, 0x7fffffff, -0x7fffffff - 1, 255, 65536, -300, 12345678, 3, 33, 333, -3333, 7, 77, -777, 7777};
__attribute__((noinline, target("avx2,fma"))) static __m256 axpy(__m256 a, __m256 x, __m256 y) { return _mm256_fmadd_ps(a, x, y); }
__attribute__((noinline, target("avx2,fma"))) static void avx(void)
{
    __m256 a = _mm256_loadu_ps(fa), b = _mm256_loadu_ps(fa + 8);
    __m256d c = _mm256_loadu_pd(da), d = _mm256_loadu_pd(da + 4);
    Y(_mm256_add_ps(a, b)); Y(_mm256_sub_pd(c, d)); Y(_mm256_mul_ps(a, b)); Y(_mm256_div_pd(c, d));
    Y(_mm256_min_ps(a, b)); Y(_mm256_max_pd(c, d)); Y(_mm256_sqrt_ps(_mm256_max_ps(a, b)));
    Y(_mm256_and_ps(a, b)); Y(_mm256_andnot_pd(c, d)); Y(_mm256_or_ps(a, b)); Y(_mm256_xor_pd(c, d));
    Y(_mm256_addsub_ps(a, b)); Y(_mm256_hadd_pd(c, d)); Y(_mm256_hsub_ps(a, b)); Y(_mm256_dp_ps(a, b, 0xff));
    Y(_mm256_cmp_ps(a, b, _CMP_LT_OQ)); Y(_mm256_cmp_pd(c, d, _CMP_NEQ_UQ)); Y(_mm256_cmp_ps(a, b, _CMP_GE_OS));
    Y(_mm256_blend_ps(a, b, 0xa5)); Y(_mm256_blendv_pd(c, d, c)); Y(_mm256_shuffle_ps(a, b, 0x4e));
    Y(_mm256_shuffle_pd(c, d, 5)); Y(_mm256_unpacklo_ps(a, b)); Y(_mm256_unpackhi_pd(c, d));
    Y(_mm256_permute_ps(a, 0x1b)); Y(_mm256_permute_pd(c, 6)); Y(_mm256_permute2f128_ps(a, b, 0x21));
    Y(_mm256_permute2f128_pd(c, d, 0x83)); Y(_mm256_permutevar_ps(a, _mm256_setr_epi32(3, 2, 1, 0, 0, 1, 2, 3)));
    Y(_mm256_movehdup_ps(a)); Y(_mm256_moveldup_ps(a)); Y(_mm256_movedup_pd(c));
    Y(_mm256_round_ps(a, _MM_FROUND_TO_NEAREST_INT)); Y(_mm256_floor_pd(c)); Y(_mm256_ceil_ps(a));
    Y(_mm256_cvtepi32_ps(_mm256_loadu_si256((__m256i const *)ia))); Y(_mm256_cvtps_epi32(a));
    Y(_mm256_cvttps_epi32(a)); Y(_mm256_cvtps_pd(_mm_loadu_ps(fa))); Y(_mm256_cvtepi32_pd(_mm_loadu_si128((__m128i const *)ia)));
    X(_mm256_cvtpd_ps(c)); X(_mm256_cvtpd_epi32(c)); X(_mm256_cvttpd_epi32(d));
    X(_mm256_extractf128_ps(a, 1)); X(_mm256_castps256_ps128(b)); Y(_mm256_insertf128_pd(c, _mm_set1_pd(5), 0));
    Y(_mm256_insertf128_si256(_mm256_castps_si256(a), _mm_set1_epi32(9), 1));
    Y(_mm256_broadcast_ss(fa + 3)); Y(_mm256_broadcast_sd(da + 2)); Y(_mm256_broadcast_ps((__m128 const *)fa));
    Y(_mm256_set_ps(1, 2, 3, 4, 5, 6, 7, 8)); Y(_mm256_set1_pd(-1.5)); Y(_mm256_setzero_si256());
    Y(_mm256_set_m128(_mm_set1_ps(1), _mm_set1_ps(2))); Y(_mm256_zextps128_ps256(_mm_set1_ps(3)));
    I(_mm256_movemask_ps(a)); I(_mm256_movemask_pd(c)); I(_mm256_testz_ps(a, b)); I(_mm256_testc_pd(c, c));
    I(_mm256_testnzc_si256(_mm256_castps_si256(a), _mm256_castps_si256(b))); I(_mm_testz_ps(_mm_set1_ps(1), _mm_set1_ps(-1)));
    Y(_mm256_rcp_ps(_mm256_set1_ps(4))); Y(_mm256_rsqrt_ps(_mm256_set1_ps(16)));
    X(_mm_permutevar_ps(_mm_loadu_ps(fa), _mm_setr_epi32(1, 1, 0, 3))); X(_mm_permute_pd(_mm_loadu_pd(da), 1));
    X(_mm_broadcast_ss(fa + 5)); X(_mm_cmp_ss(_mm_loadu_ps(fa), _mm_loadu_ps(fa + 4), _CMP_GT_OQ));
    __m256 m = _mm256_maskload_ps(fa + 1, _mm256_setr_epi32(-1, 0, -1, 0, 0, 0, -1, -1));
    Y(m);
    float st[8] = {0};
    _mm256_maskstore_ps(st, _mm256_setr_epi32(0, -1, 0, -1, -1, 0, 0, -1), a);
    _mm256_storeu_ps(st, _mm256_add_ps(_mm256_loadu_ps(st), b));
    Y(_mm256_loadu_ps(st));
    static double sd[4] __attribute__((aligned(32)));
    _mm256_stream_pd(sd, c);
    Y(_mm256_loadu_pd(sd));
    _mm256_zeroupper();
    Y(axpy(a, b, a));
}
__attribute__((noinline, target("avx2,fma"))) static void avx2(void)
{
    __m256i x = _mm256_loadu_si256((__m256i const *)ia), y = _mm256_loadu_si256((__m256i const *)(ia + 8));
    __m128i h = _mm_loadu_si128((__m128i const *)ia);
    Y(_mm256_add_epi8(x, y)); Y(_mm256_add_epi16(x, y)); Y(_mm256_add_epi32(x, y)); Y(_mm256_add_epi64(x, y));
    Y(_mm256_sub_epi16(x, y)); Y(_mm256_adds_epi8(x, y)); Y(_mm256_adds_epu16(x, y)); Y(_mm256_subs_epu8(x, y));
    Y(_mm256_mullo_epi16(x, y)); Y(_mm256_mullo_epi32(x, y)); Y(_mm256_mulhi_epi16(x, y)); Y(_mm256_mulhi_epu16(x, y));
    Y(_mm256_mul_epi32(x, y)); Y(_mm256_mul_epu32(x, y)); Y(_mm256_mulhrs_epi16(x, y)); Y(_mm256_madd_epi16(x, y));
    Y(_mm256_maddubs_epi16(x, y)); Y(_mm256_sad_epu8(x, y)); Y(_mm256_avg_epu8(x, y)); Y(_mm256_mpsadbw_epu8(x, y, 3));
    Y(_mm256_abs_epi8(x)); Y(_mm256_abs_epi32(x)); Y(_mm256_sign_epi16(x, y)); Y(_mm256_hadd_epi32(x, y));
    Y(_mm256_hsubs_epi16(x, y)); Y(_mm256_max_epi8(x, y)); Y(_mm256_max_epu32(x, y)); Y(_mm256_min_epi16(x, y));
    Y(_mm256_min_epu8(x, y)); Y(_mm256_and_si256(x, y)); Y(_mm256_andnot_si256(x, y)); Y(_mm256_or_si256(x, y));
    Y(_mm256_xor_si256(x, y)); Y(_mm256_cmpeq_epi8(x, x)); Y(_mm256_cmpeq_epi64(x, y)); Y(_mm256_cmpgt_epi16(x, y));
    Y(_mm256_cmpgt_epi64(x, y)); Y(_mm256_slli_epi16(x, 4)); Y(_mm256_slli_epi64(x, 63)); Y(_mm256_srli_epi32(x, 9));
    Y(_mm256_srai_epi16(x, 15)); Y(_mm256_srai_epi32(x, 33)); Y(_mm256_sll_epi64(x, _mm_cvtsi32_si128(3)));
    Y(_mm256_sra_epi32(x, _mm_cvtsi32_si128(2))); Y(_mm256_slli_si256(x, 3)); Y(_mm256_srli_si256(x, 11));
    Y(_mm256_sllv_epi32(x, _mm256_setr_epi32(0, 1, 2, 31, 32, 33, 5, 6))); Y(_mm256_srav_epi32(x, y));
    Y(_mm256_srlv_epi64(x, _mm256_setr_epi64x(1, 64, 63, 0))); X(_mm_sllv_epi64(h, _mm_set_epi64x(1, 2)));
    Y(_mm256_packs_epi16(x, y)); Y(_mm256_packus_epi32(x, y)); Y(_mm256_unpacklo_epi8(x, y));
    Y(_mm256_unpackhi_epi16(x, y)); Y(_mm256_unpacklo_epi64(x, y)); Y(_mm256_shuffle_epi8(x, y));
    Y(_mm256_shuffle_epi32(x, 0x93)); Y(_mm256_shufflelo_epi16(x, 0x1b)); Y(_mm256_shufflehi_epi16(x, 0x4e));
    Y(_mm256_alignr_epi8(x, y, 7)); Y(_mm256_blend_epi16(x, y, 0x3c)); Y(_mm256_blend_epi32(x, y, 0x96));
    X(_mm_blend_epi32(h, h, 3)); Y(_mm256_blendv_epi8(x, y, x)); Y(_mm256_permute4x64_epi64(x, 0x4b));
    Y(_mm256_permute4x64_pd(_mm256_castsi256_pd(y), 0x1e)); Y(_mm256_permute2x128_si256(x, y, 0x30));
    Y(_mm256_permutevar8x32_epi32(x, _mm256_setr_epi32(7, 6, 5, 4, 3, 2, 1, 0)));
    Y(_mm256_permutevar8x32_ps(_mm256_castsi256_ps(x), _mm256_setr_epi32(0, 0, 1, 1, 7, 7, 2, 3)));
    X(_mm256_extracti128_si256(x, 1)); Y(_mm256_inserti128_si256(x, h, 0)); Y(_mm256_broadcastb_epi8(h));
    Y(_mm256_broadcastw_epi16(h)); Y(_mm256_broadcastd_epi32(h)); Y(_mm256_broadcastq_epi64(h));
    X(_mm_broadcastd_epi32(h)); Y(_mm256_broadcastss_ps(_mm_loadu_ps(fa))); Y(_mm256_broadcastsi128_si256(h));
    Y(_mm256_cvtepi8_epi16(h)); Y(_mm256_cvtepi8_epi64(h)); Y(_mm256_cvtepu16_epi32(h)); Y(_mm256_cvtepi32_epi64(h));
    I(_mm256_movemask_epi8(x)); I(_mm256_extract_epi32(x, 6)); I(_mm256_extract_epi16(x, 13)); I(_mm256_extract_epi64(y, 3));
    Y(_mm256_insert_epi8(x, 42, 30)); Y(_mm256_set1_epi16(-2)); Y(_mm256_setr_epi8(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32));
    Y(_mm256_maskload_epi32(ia + 2, _mm256_setr_epi32(-1, -1, 0, 0, -1, 0, -1, 0)));
    X(_mm_maskload_epi64((long long const *)ia, _mm_set_epi64x(-1, 0)));
    int st[8] = {0};
    _mm256_maskstore_epi32(st, _mm256_setr_epi32(-1, 0, 0, -1, 0, 0, 0, -1), y);
    Y(_mm256_loadu_si256((__m256i const *)st));
    Y(_mm256_i32gather_epi32(ia, _mm256_setr_epi32(15, 0, 3, 7, 1, 1, 2, 9), 4));
    Y(_mm256_mask_i32gather_ps(_mm256_set1_ps(-1), fa, _mm256_setr_epi32(1, 2, 3, 4, 5, 6, 7, 8), _mm256_castsi256_ps(_mm256_setr_epi32(-1, 0, -1, 0, -1, 0, -1, 0)), 4));
    Y(_mm256_i64gather_pd(da, _mm256_setr_epi64x(7, 0, 2, 1), 8)); X(_mm_i32gather_epi64((long long const *)ia, _mm_setr_epi32(0, 3, 0, 0), 8));
    Y(_mm256_stream_load_si256((__m256i const *)ia));
}
__attribute__((noinline, target("avx2,fma"))) static void fmaops(void)
{
    __m256 a = _mm256_loadu_ps(fa), b = _mm256_loadu_ps(fa + 8);
    __m256d c = _mm256_loadu_pd(da), d = _mm256_loadu_pd(da + 4);
    __m128 p = _mm_loadu_ps(fa), q = _mm_loadu_ps(fa + 4);
    Y(_mm256_fmadd_ps(a, b, a)); Y(_mm256_fmsub_pd(c, d, c)); Y(_mm256_fnmadd_ps(a, b, b)); Y(_mm256_fnmsub_pd(c, d, d));
    Y(_mm256_fmaddsub_ps(a, b, a)); Y(_mm256_fmsubadd_pd(c, d, c)); X(_mm_fmadd_ps(p, q, p)); X(_mm_fmadd_ss(p, q, q));
    X(_mm_fmsub_sd(_mm_loadu_pd(da), _mm_loadu_pd(da + 2), _mm_loadu_pd(da))); X(_mm_fnmadd_ps(p, q, p));
    X(_mm_fmaddsub_pd(_mm_loadu_pd(da), _mm_loadu_pd(da + 4), _mm_loadu_pd(da + 2)));
}
int main(void)
{
    __builtin_cpu_init();
    if (!__builtin_cpu_supports("avx2") || !__builtin_cpu_supports("fma")) return 0;
    avx();
    avx2();
    fmaops();
    return 0;
}
