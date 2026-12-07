#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "platformator/collisiontypes.h"

#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
#define PLATFORMATOR_HAS_RUNTIME_AVX2 1
#include <immintrin.h>
#else
#define PLATFORMATOR_HAS_RUNTIME_AVX2 0
#endif

namespace platformator_solver_simd {
inline bool cpuSupportsAVX2() noexcept {
#if PLATFORMATOR_HAS_RUNTIME_AVX2
    static const bool supported = []() noexcept {
        if (const char* disable = std::getenv("PLATFORMATOR_DISABLE_SIMD_SOLVER");
            disable != nullptr && disable[0] == '1') {
            return false;
        }
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2") != 0 && __builtin_cpu_supports("fma") != 0;
    }();
    return supported;
#else
    return false;
#endif
}

struct alignas(32) WidePoint8 {
    alignas(32) float rnA[8] = {};
    alignas(32) float rnB[8] = {};
    alignas(32) float rtA[8] = {};
    alignas(32) float rtB[8] = {};
    alignas(32) float massNormal[8] = {};
    alignas(32) float massTangent[8] = {};
    alignas(32) float baseSep[8] = {};
    alignas(32) float accumNormal[8] = {};
    alignas(32) float accumTangent[8] = {};

    void clearLane(size_t lane) noexcept {
        rnA[lane] = 0.0f;
        rnB[lane] = 0.0f;
        rtA[lane] = 0.0f;
        rtB[lane] = 0.0f;
        massNormal[lane] = 0.0f;
        massTangent[lane] = 0.0f;
        baseSep[lane] = 0.0f;
        accumNormal[lane] = 0.0f;
        accumTangent[lane] = 0.0f;
    }
};

static_assert(sizeof(WidePoint8) == 9 * 32,
              "WidePoint8 layout must stay tightly packed on 32-byte boundaries");

// Hot solve/relax block (832 bytes): stores projected lever arms (rn = cross(r, n), rt = cross(r,
// t) = dot(r, n)) so warmstart, bias solve, relax, and restitution eliminate 2D relative-velocity
// and cross-product recomputation.
struct alignas(32) WideConstraint8 {
    alignas(32) float normalX[8] = {};
    alignas(32) float normalY[8] = {};

    WidePoint8 points[2];

    alignas(32) float friction[8] = {};
    alignas(32) float invIA[8] = {};
    alignas(32) float invIB[8] = {};

    uint32_t bodyIndexA[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    uint32_t bodyIndexB[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t twoPointMask = 0;
    uint8_t writeMaskA = 0;
    uint8_t writeMaskB = 0;
    uint8_t restitutionMask = 0;
    uint8_t readMaskA = 0;
    uint8_t readMaskB = 0;

    void resetMasks() noexcept {
        twoPointMask = 0;
        writeMaskA = 0;
        writeMaskB = 0;
        restitutionMask = 0;
        readMaskA = 0;
        readMaskB = 0;
    }
};

static_assert(sizeof(WideConstraint8) == 832,
              "WideConstraint8 layout must stay packed at 832 bytes");

// Cold companion block: only touched on prepare, optional restitution pass, and final impulse
// writeback.
struct alignas(32) WideConstraint8Cold {
    alignas(32) float relVel[2][8] = {};
    alignas(32) float restitution[8] = {};
    ClipPointsWithData* contactPoints[8] = {nullptr, nullptr, nullptr, nullptr,
                                            nullptr, nullptr, nullptr, nullptr};
    uint8_t pointCount[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

inline void clearWideLane(WideConstraint8& out, WideConstraint8Cold& cold, size_t lane) noexcept {
    out.bodyIndexA[lane] = 0;
    out.bodyIndexB[lane] = 0;
    out.normalX[lane] = 0.0f;
    out.normalY[lane] = 0.0f;
    out.points[0].clearLane(lane);
    out.points[1].clearLane(lane);
    out.friction[lane] = 0.0f;
    out.invIA[lane] = 0.0f;
    out.invIB[lane] = 0.0f;

    cold.contactPoints[lane] = nullptr;
    cold.pointCount[lane] = 0;
    cold.relVel[0][lane] = 0.0f;
    cold.relVel[1][lane] = 0.0f;
    cold.restitution[lane] = 0.0f;
}

inline void storeWideImpulses(const WideConstraint8& wide,
                              const WideConstraint8Cold& cold) noexcept {
    for (size_t lane = 0; lane < 8; ++lane) {
        ClipPointsWithData* cp = cold.contactPoints[lane];
        const uint8_t count = cold.pointCount[lane];
        if (cp == nullptr || count == 0) {
            continue;
        }
        cp->points[0].accumulatedNormalImpulse = wide.points[0].accumNormal[lane];
        cp->points[0].accumulatedTangentImpulse = wide.points[0].accumTangent[lane];
        if (count == 2) {
            cp->points[1].accumulatedNormalImpulse = wide.points[1].accumNormal[lane];
            cp->points[1].accumulatedTangentImpulse = wide.points[1].accumTangent[lane];
        }
    }
}

#if PLATFORMATOR_HAS_RUNTIME_AVX2

__attribute__((target("avx2,fma"))) inline __m256 invEffectiveMass8AVX2(
    const float* armA, const float* armB, __m256 invMSum, __m256 invIA, __m256 invIB, __m256 zero,
    __m256 one) noexcept {
    const __m256 rA = _mm256_load_ps(armA);
    const __m256 rB = _mm256_load_ps(armB);
    const __m256 k = _mm256_fmadd_ps(invIB, _mm256_mul_ps(rB, rB),
                                     _mm256_fmadd_ps(invIA, _mm256_mul_ps(rA, rA), invMSum));
    const __m256 gtZero = _mm256_cmp_ps(k, zero, _CMP_GT_OQ);
    return _mm256_and_ps(gtZero, _mm256_div_ps(one, _mm256_blendv_ps(one, k, gtZero)));
}

template <typename BodyStateT>
__attribute__((target("avx2,fma"))) inline void finalizeWideEffectiveMasses8AVX2(
    WideConstraint8& c, const BodyStateT* bodies) noexcept {
    const __m256 invMA =
        _mm256_setr_ps(bodies[c.bodyIndexA[0]].inverseMass, bodies[c.bodyIndexA[1]].inverseMass,
                       bodies[c.bodyIndexA[2]].inverseMass, bodies[c.bodyIndexA[3]].inverseMass,
                       bodies[c.bodyIndexA[4]].inverseMass, bodies[c.bodyIndexA[5]].inverseMass,
                       bodies[c.bodyIndexA[6]].inverseMass, bodies[c.bodyIndexA[7]].inverseMass);
    const __m256 invMB =
        _mm256_setr_ps(bodies[c.bodyIndexB[0]].inverseMass, bodies[c.bodyIndexB[1]].inverseMass,
                       bodies[c.bodyIndexB[2]].inverseMass, bodies[c.bodyIndexB[3]].inverseMass,
                       bodies[c.bodyIndexB[4]].inverseMass, bodies[c.bodyIndexB[5]].inverseMass,
                       bodies[c.bodyIndexB[6]].inverseMass, bodies[c.bodyIndexB[7]].inverseMass);
    const __m256 invMSum = _mm256_add_ps(invMA, invMB);
    const __m256 invIA = _mm256_load_ps(c.invIA);
    const __m256 invIB = _mm256_load_ps(c.invIB);
    const __m256 zero = _mm256_setzero_ps();
    const __m256 one = _mm256_set1_ps(1.0f);

    _mm256_store_ps(
        c.points[0].massNormal,
        invEffectiveMass8AVX2(c.points[0].rnA, c.points[0].rnB, invMSum, invIA, invIB, zero, one));
    _mm256_store_ps(
        c.points[0].massTangent,
        invEffectiveMass8AVX2(c.points[0].rtA, c.points[0].rtB, invMSum, invIA, invIB, zero, one));

    if (c.twoPointMask != 0) {
        const __m256i bits = _mm256_setr_epi32(1, 2, 4, 8, 16, 32, 64, 128);
        const __m256 active2 = _mm256_castsi256_ps(
            _mm256_cmpeq_epi32(_mm256_and_si256(_mm256_set1_epi32(c.twoPointMask), bits), bits));
        _mm256_store_ps(
            c.points[1].massNormal,
            _mm256_and_ps(active2, invEffectiveMass8AVX2(c.points[1].rnA, c.points[1].rnB, invMSum,
                                                         invIA, invIB, zero, one)));
        _mm256_store_ps(
            c.points[1].massTangent,
            _mm256_and_ps(active2, invEffectiveMass8AVX2(c.points[1].rtA, c.points[1].rtB, invMSum,
                                                         invIA, invIB, zero, one)));
    }
}

template <typename BodyStateT, float BodyStateT::* FirstField>
__attribute__((target("avx2,fma"))) inline void gatherBodyVec4x8AVX2(const uint32_t idx[8],
                                                                     const BodyStateT* bodies,
                                                                     uint8_t readMask, __m256& c0,
                                                                     __m256& c1, __m256& c2,
                                                                     __m256& c3) noexcept {
    if (readMask == 0) {
        c0 = _mm256_setzero_ps();
        c1 = _mm256_setzero_ps();
        c2 = _mm256_setzero_ps();
        c3 = _mm256_setzero_ps();
        return;
    }

    const __m256 r0 =
        _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps(&(bodies[idx[0]].*FirstField))),
                             _mm_load_ps(&(bodies[idx[4]].*FirstField)), 1);
    const __m256 r1 =
        _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps(&(bodies[idx[1]].*FirstField))),
                             _mm_load_ps(&(bodies[idx[5]].*FirstField)), 1);
    const __m256 r2 =
        _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps(&(bodies[idx[2]].*FirstField))),
                             _mm_load_ps(&(bodies[idx[6]].*FirstField)), 1);
    const __m256 r3 =
        _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps(&(bodies[idx[3]].*FirstField))),
                             _mm_load_ps(&(bodies[idx[7]].*FirstField)), 1);

    const __m256 t0 = _mm256_unpacklo_ps(r0, r1);
    const __m256 t1 = _mm256_unpackhi_ps(r0, r1);
    const __m256 t2 = _mm256_unpacklo_ps(r2, r3);
    const __m256 t3 = _mm256_unpackhi_ps(r2, r3);

    c0 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(1, 0, 1, 0));
    c1 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(3, 2, 3, 2));
    c2 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(1, 0, 1, 0));
    c3 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(3, 2, 3, 2));
}

template <typename BodyStateT>
__attribute__((target("avx2,fma"))) inline void gatherBodyVels8AVX2(const uint32_t idx[8],
                                                                    const BodyStateT* bodies,
                                                                    uint8_t readMask, __m256& vx,
                                                                    __m256& vy, __m256& w,
                                                                    __m256& invM) noexcept {
    gatherBodyVec4x8AVX2<BodyStateT, &BodyStateT::vx>(idx, bodies, readMask, vx, vy, w, invM);
}

template <typename BodyStateT>
__attribute__((target("avx2,fma"))) inline void gatherBodyDeltas8AVX2(const uint32_t idx[8],
                                                                      const BodyStateT* bodies,
                                                                      uint8_t readMask, __m256& dpX,
                                                                      __m256& dpY, __m256& dAngle,
                                                                      __m256& invI) noexcept {
    gatherBodyVec4x8AVX2<BodyStateT, &BodyStateT::dpX>(idx, bodies, readMask, dpX, dpY, dAngle,
                                                       invI);
}

template <typename BodyStateT, bool Masked>
__attribute__((target("avx2,fma"), always_inline)) inline void storeScatteredRows8AVX2(
    const uint32_t idx[8], BodyStateT* bodies, __m256 row04, __m256 row15, __m256 row26,
    __m256 row37, uint8_t writeMask) noexcept {
    if (!Masked || (writeMask & (1u << 0))) {
        _mm_store_ps(&bodies[idx[0]].vx, _mm256_castps256_ps128(row04));
    }
    if (!Masked || (writeMask & (1u << 1))) {
        _mm_store_ps(&bodies[idx[1]].vx, _mm256_castps256_ps128(row15));
    }
    if (!Masked || (writeMask & (1u << 2))) {
        _mm_store_ps(&bodies[idx[2]].vx, _mm256_castps256_ps128(row26));
    }
    if (!Masked || (writeMask & (1u << 3))) {
        _mm_store_ps(&bodies[idx[3]].vx, _mm256_castps256_ps128(row37));
    }
    if (!Masked || (writeMask & (1u << 4))) {
        _mm_store_ps(&bodies[idx[4]].vx, _mm256_extractf128_ps(row04, 1));
    }
    if (!Masked || (writeMask & (1u << 5))) {
        _mm_store_ps(&bodies[idx[5]].vx, _mm256_extractf128_ps(row15, 1));
    }
    if (!Masked || (writeMask & (1u << 6))) {
        _mm_store_ps(&bodies[idx[6]].vx, _mm256_extractf128_ps(row26, 1));
    }
    if (!Masked || (writeMask & (1u << 7))) {
        _mm_store_ps(&bodies[idx[7]].vx, _mm256_extractf128_ps(row37, 1));
    }
}

template <typename BodyStateT>
__attribute__((target("avx2,fma"))) inline void scatterBodyVels8AVX2(const uint32_t idx[8],
                                                                     BodyStateT* bodies, __m256 vx,
                                                                     __m256 vy, __m256 w,
                                                                     __m256 invM,
                                                                     uint8_t writeMask) noexcept {
    if (writeMask == 0) {
        return;
    }

    const __m256 u0 = _mm256_unpacklo_ps(vx, vy);
    const __m256 u1 = _mm256_unpackhi_ps(vx, vy);
    const __m256 u2 = _mm256_unpacklo_ps(w, invM);
    const __m256 u3 = _mm256_unpackhi_ps(w, invM);

    const __m256 row04 = _mm256_shuffle_ps(u0, u2, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 row15 = _mm256_shuffle_ps(u0, u2, _MM_SHUFFLE(3, 2, 3, 2));
    const __m256 row26 = _mm256_shuffle_ps(u1, u3, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 row37 = _mm256_shuffle_ps(u1, u3, _MM_SHUFFLE(3, 2, 3, 2));

    if (writeMask == 0xFFu) {
        storeScatteredRows8AVX2<BodyStateT, false>(idx, bodies, row04, row15, row26, row37,
                                                   writeMask);
    } else {
        storeScatteredRows8AVX2<BodyStateT, true>(idx, bodies, row04, row15, row26, row37,
                                                  writeMask);
    }
}

template <typename BodyStateT>
__attribute__((target("avx2,fma"))) inline void applyAndScatterLinearImpulse8AVX2(
    const WideConstraint8& c, BodyStateT* bodies, __m256 vAx, __m256 vAy, __m256 wA, __m256 invMA,
    __m256 vBx, __m256 vBy, __m256 wB, __m256 invMB, __m256 impX, __m256 impY) noexcept {
    vAx = _mm256_fnmadd_ps(impX, invMA, vAx);
    vAy = _mm256_fnmadd_ps(impY, invMA, vAy);
    vBx = _mm256_fmadd_ps(impX, invMB, vBx);
    vBy = _mm256_fmadd_ps(impY, invMB, vBy);
    scatterBodyVels8AVX2(c.bodyIndexA, bodies, vAx, vAy, wA, invMA, c.writeMaskA);
    scatterBodyVels8AVX2(c.bodyIndexB, bodies, vBx, vBy, wB, invMB, c.writeMaskB);
}

template <typename BodyStateT>
__attribute__((target("avx2,fma"), always_inline)) inline void applyWarmStartWide8AVX2(
    const WideConstraint8& c, BodyStateT* bodies) noexcept {
    __m256 vAx, vAy, wA, invMA, vBx, vBy, wB, invMB;
    gatherBodyVels8AVX2(c.bodyIndexA, bodies, c.readMaskA, vAx, vAy, wA, invMA);
    gatherBodyVels8AVX2(c.bodyIndexB, bodies, c.readMaskB, vBx, vBy, wB, invMB);
    const __m256 invIA = _mm256_load_ps(c.invIA);
    const __m256 invIB = _mm256_load_ps(c.invIB);

    const __m256 nX = _mm256_load_ps(c.normalX);
    const __m256 nY = _mm256_load_ps(c.normalY);

    __m256 sumN = _mm256_load_ps(c.points[0].accumNormal);
    __m256 sumT = _mm256_load_ps(c.points[0].accumTangent);
    __m256 angA = _mm256_fmadd_ps(sumN, _mm256_load_ps(c.points[0].rnA),
                                  _mm256_mul_ps(sumT, _mm256_load_ps(c.points[0].rtA)));
    __m256 angB = _mm256_fmadd_ps(sumN, _mm256_load_ps(c.points[0].rnB),
                                  _mm256_mul_ps(sumT, _mm256_load_ps(c.points[0].rtB)));

    if (c.twoPointMask != 0) {
        const __m256 aN1 = _mm256_load_ps(c.points[1].accumNormal);
        const __m256 aT1 = _mm256_load_ps(c.points[1].accumTangent);
        sumN = _mm256_add_ps(sumN, aN1);
        sumT = _mm256_add_ps(sumT, aT1);
        angA = _mm256_fmadd_ps(aN1, _mm256_load_ps(c.points[1].rnA),
                               _mm256_fmadd_ps(aT1, _mm256_load_ps(c.points[1].rtA), angA));
        angB = _mm256_fmadd_ps(aN1, _mm256_load_ps(c.points[1].rnB),
                               _mm256_fmadd_ps(aT1, _mm256_load_ps(c.points[1].rtB), angB));
    }

    const __m256 impX = _mm256_fnmadd_ps(sumT, nY, _mm256_mul_ps(sumN, nX));
    const __m256 impY = _mm256_fmadd_ps(sumT, nX, _mm256_mul_ps(sumN, nY));
    wA = _mm256_fnmadd_ps(invIA, angA, wA);
    wB = _mm256_fmadd_ps(invIB, angB, wB);
    applyAndScatterLinearImpulse8AVX2(c, bodies, vAx, vAy, wA, invMA, vBx, vBy, wB, invMB, impX,
                                      impY);
}

struct SoftStepBroadcast8 {
    __m256 invH;
    __m256 biasRate;
    __m256 massScale;
    __m256 impulseScale;
    __m256 negMaxPush;
    __m256 slop;
};

struct SoftStepVec8 {
    __m256 invMSum;
    __m256 invIA;
    __m256 invIB;
    __m256 dpN;
    __m256 dAngA;
    __m256 dAngB;
    __m256 fric;
    SoftStepBroadcast8 params;
};

template <bool UseBias>
__attribute__((target("avx2,fma"))) inline void solvePointSoftAVX2(__m256& dvN, __m256& dvT,
                                                                   __m256& wA, __m256& wB,
                                                                   __m256& totalN, __m256& totalT,
                                                                   const SoftStepVec8& step,
                                                                   WidePoint8& pt) noexcept {
    const __m256 zero = _mm256_setzero_ps();
    const __m256 rnA = _mm256_load_ps(pt.rnA);
    const __m256 rnB = _mm256_load_ps(pt.rnB);
    __m256 aN = _mm256_load_ps(pt.accumNormal);

    const __m256 vn = _mm256_fmadd_ps(wB, rnB, _mm256_fnmadd_ps(wA, rnA, dvN));

    __m256 deltaN;
    if constexpr (UseBias) {
        const __m256 sep = _mm256_fmadd_ps(
            step.dAngB, rnB,
            _mm256_fnmadd_ps(step.dAngA, rnA, _mm256_add_ps(_mm256_load_ps(pt.baseSep), step.dpN)));
        const __m256 posBias = _mm256_mul_ps(sep, step.params.invH);
        const __m256 penDepth = _mm256_min_ps(zero, _mm256_add_ps(sep, step.params.slop));
        const __m256 negBias =
            _mm256_max_ps(_mm256_mul_ps(step.params.biasRate, penDepth), step.params.negMaxPush);
        const __m256 bias =
            _mm256_blendv_ps(negBias, posBias, _mm256_cmp_ps(sep, zero, _CMP_GT_OQ));

        const __m256 scaledMass =
            _mm256_mul_ps(_mm256_load_ps(pt.massNormal), step.params.massScale);
        deltaN = _mm256_fnmadd_ps(scaledMass, _mm256_add_ps(vn, bias),
                                  _mm256_fnmadd_ps(step.params.impulseScale, aN, zero));
    } else {
        deltaN = _mm256_mul_ps(_mm256_load_ps(pt.massNormal), _mm256_sub_ps(zero, vn));
    }

    const __m256 newN = _mm256_max_ps(_mm256_add_ps(aN, deltaN), zero);
    const __m256 appliedN = _mm256_sub_ps(newN, aN);
    aN = newN;
    totalN = _mm256_add_ps(totalN, appliedN);
    dvN = _mm256_fmadd_ps(step.invMSum, appliedN, dvN);
    wA = _mm256_fnmadd_ps(_mm256_mul_ps(step.invIA, rnA), appliedN, wA);
    wB = _mm256_fmadd_ps(_mm256_mul_ps(step.invIB, rnB), appliedN, wB);

    const __m256 rtA = _mm256_load_ps(pt.rtA);
    const __m256 rtB = _mm256_load_ps(pt.rtB);
    __m256 aT = _mm256_load_ps(pt.accumTangent);
    const __m256 vt = _mm256_fmadd_ps(wB, rtB, _mm256_fnmadd_ps(wA, rtA, dvT));
    const __m256 rawT = _mm256_mul_ps(_mm256_load_ps(pt.massTangent), _mm256_sub_ps(zero, vt));
    const __m256 maxT = _mm256_mul_ps(step.fric, aN);
    const __m256 negMaxT = _mm256_sub_ps(zero, maxT);
    const __m256 newT = _mm256_max_ps(negMaxT, _mm256_min_ps(_mm256_add_ps(aT, rawT), maxT));
    const __m256 appliedT = _mm256_sub_ps(newT, aT);
    aT = newT;
    totalT = _mm256_add_ps(totalT, appliedT);
    dvT = _mm256_fmadd_ps(step.invMSum, appliedT, dvT);
    wA = _mm256_fnmadd_ps(_mm256_mul_ps(step.invIA, rtA), appliedT, wA);
    wB = _mm256_fmadd_ps(_mm256_mul_ps(step.invIB, rtB), appliedT, wB);

    _mm256_store_ps(pt.accumNormal, aN);
    _mm256_store_ps(pt.accumTangent, aT);
}

template <bool UseBias, typename BodyStateT>
__attribute__((target("avx2,fma"), always_inline)) inline void solveWide8SoftAVX2(
    WideConstraint8& c, BodyStateT* bodies, const SoftStepBroadcast8& broadcast) noexcept {
    __m256 vAx, vAy, wA, invMA, vBx, vBy, wB, invMB;
    gatherBodyVels8AVX2(c.bodyIndexA, bodies, c.readMaskA, vAx, vAy, wA, invMA);
    gatherBodyVels8AVX2(c.bodyIndexB, bodies, c.readMaskB, vBx, vBy, wB, invMB);

    const __m256 zero = _mm256_setzero_ps();
    const __m256 nX = _mm256_load_ps(c.normalX);
    const __m256 nY = _mm256_load_ps(c.normalY);

    __m256 dpN = zero;
    __m256 dAngA = zero;
    __m256 dAngB = zero;
    __m256 invIA, invIB;
    if constexpr (UseBias) {
        __m256 dpAx, dpAy, dpBx, dpBy;
        gatherBodyDeltas8AVX2(c.bodyIndexA, bodies, c.readMaskA, dpAx, dpAy, dAngA, invIA);
        gatherBodyDeltas8AVX2(c.bodyIndexB, bodies, c.readMaskB, dpBx, dpBy, dAngB, invIB);
        const __m256 dpX = _mm256_sub_ps(dpBx, dpAx);
        const __m256 dpY = _mm256_sub_ps(dpBy, dpAy);
        dpN = _mm256_fmadd_ps(dpX, nX, _mm256_mul_ps(dpY, nY));
    } else {
        invIA = _mm256_load_ps(c.invIA);
        invIB = _mm256_load_ps(c.invIB);
    }

    const __m256 dvX = _mm256_sub_ps(vBx, vAx);
    const __m256 dvY = _mm256_sub_ps(vBy, vAy);
    __m256 dvN = _mm256_fmadd_ps(dvX, nX, _mm256_mul_ps(dvY, nY));
    __m256 dvT = _mm256_fmsub_ps(dvY, nX, _mm256_mul_ps(dvX, nY));

    const SoftStepVec8 step{
        _mm256_add_ps(invMA, invMB), invIA,     invIB, dpN, dAngA, dAngB,
        _mm256_load_ps(c.friction),  broadcast,
    };

    __m256 totalN = zero;
    __m256 totalT = zero;
    solvePointSoftAVX2<UseBias>(dvN, dvT, wA, wB, totalN, totalT, step, c.points[0]);

    if (c.twoPointMask != 0) {
        solvePointSoftAVX2<UseBias>(dvN, dvT, wA, wB, totalN, totalT, step, c.points[1]);
    }

    const __m256 impX = _mm256_fnmadd_ps(totalT, nY, _mm256_mul_ps(totalN, nX));
    const __m256 impY = _mm256_fmadd_ps(totalT, nX, _mm256_mul_ps(totalN, nY));
    applyAndScatterLinearImpulse8AVX2(c, bodies, vAx, vAy, wA, invMA, vBx, vBy, wB, invMB, impX,
                                      impY);
}

__attribute__((target("avx2,fma"))) inline bool bouncePointSoftAVX2(
    __m256& dvN, __m256& wA, __m256& wB, __m256& totalN, __m256 invMSum, __m256 invIA, __m256 invIB,
    __m256 rest, __m256 negThreshold, const WidePoint8& pt, const float* relVelPtr) noexcept {
    const __m256 zero = _mm256_setzero_ps();
    const __m256 relVel = _mm256_load_ps(relVelPtr);
    const __m256 active = _mm256_and_ps(_mm256_cmp_ps(rest, zero, _CMP_GT_OQ),
                                        _mm256_cmp_ps(relVel, negThreshold, _CMP_LT_OQ));
    if (_mm256_movemask_ps(active) == 0) {
        return false;
    }
    const __m256 rnA = _mm256_load_ps(pt.rnA);
    const __m256 rnB = _mm256_load_ps(pt.rnB);
    const __m256 vn = _mm256_fmadd_ps(wB, rnB, _mm256_fnmadd_ps(wA, rnA, dvN));

    const __m256 targetVn = _mm256_sub_ps(zero, _mm256_mul_ps(rest, relVel));
    const __m256 rawImpulse =
        _mm256_mul_ps(_mm256_load_ps(pt.massNormal), _mm256_sub_ps(targetVn, vn));
    const __m256 appliedN = _mm256_and_ps(active, _mm256_max_ps(rawImpulse, zero));

    totalN = _mm256_add_ps(totalN, appliedN);
    dvN = _mm256_fmadd_ps(invMSum, appliedN, dvN);
    wA = _mm256_fnmadd_ps(_mm256_mul_ps(invIA, rnA), appliedN, wA);
    wB = _mm256_fmadd_ps(_mm256_mul_ps(invIB, rnB), appliedN, wB);
    return true;
}

template <typename BodyStateT>
__attribute__((target("avx2,fma"), always_inline)) inline void applyRestitutionWide8AVX2(
    const WideConstraint8& c, const WideConstraint8Cold& cold, BodyStateT* bodies,
    __m256 negThreshold) noexcept {
    if (c.restitutionMask == 0) {
        return;
    }

    __m256 vAx, vAy, wA, invMA, vBx, vBy, wB, invMB;
    gatherBodyVels8AVX2(c.bodyIndexA, bodies, c.readMaskA, vAx, vAy, wA, invMA);
    gatherBodyVels8AVX2(c.bodyIndexB, bodies, c.readMaskB, vBx, vBy, wB, invMB);
    const __m256 invIA = _mm256_load_ps(c.invIA);
    const __m256 invIB = _mm256_load_ps(c.invIB);

    const __m256 nX = _mm256_load_ps(c.normalX);
    const __m256 nY = _mm256_load_ps(c.normalY);
    const __m256 rest = _mm256_load_ps(cold.restitution);

    const __m256 dvX = _mm256_sub_ps(vBx, vAx);
    const __m256 dvY = _mm256_sub_ps(vBy, vAy);
    __m256 dvN = _mm256_fmadd_ps(dvX, nX, _mm256_mul_ps(dvY, nY));
    const __m256 invMSum = _mm256_add_ps(invMA, invMB);
    __m256 totalN = _mm256_setzero_ps();

    bool bounced = bouncePointSoftAVX2(dvN, wA, wB, totalN, invMSum, invIA, invIB, rest,
                                       negThreshold, c.points[0], cold.relVel[0]);
    if (c.twoPointMask != 0) {
        bounced |= bouncePointSoftAVX2(dvN, wA, wB, totalN, invMSum, invIA, invIB, rest,
                                       negThreshold, c.points[1], cold.relVel[1]);
    }

    if (bounced) {
        const __m256 impX = _mm256_mul_ps(totalN, nX);
        const __m256 impY = _mm256_mul_ps(totalN, nY);
        applyAndScatterLinearImpulse8AVX2(c, bodies, vAx, vAy, wA, invMA, vBx, vBy, wB, invMB, impX,
                                          impY);
    }
}

// Target-attributed range wrappers keep the inner loop inside AVX2+FMA codegen so kernels inline
// without per-block calls or vzeroupper transitions and SoftStepParams broadcasts hoist out of
// loops.
template <typename BodyStateT>
__attribute__((target("avx2,fma"))) void applyWarmStartWide8RangeAVX2(const WideConstraint8* blocks,
                                                                      size_t begin, size_t end,
                                                                      BodyStateT* bodies) noexcept {
    for (size_t i = begin; i < end; ++i) {
        applyWarmStartWide8AVX2(blocks[i], bodies);
    }
}

template <bool UseBias, typename BodyStateT, typename ParamsT>
__attribute__((target("avx2,fma"))) void solveWide8SoftRangeAVX2(WideConstraint8* blocks,
                                                                 size_t begin, size_t end,
                                                                 BodyStateT* bodies,
                                                                 const ParamsT& params) noexcept {
    const __m256 zero = _mm256_setzero_ps();
    const SoftStepBroadcast8 broadcast{
        UseBias ? _mm256_set1_ps(params.invH) : zero,
        UseBias ? _mm256_set1_ps(params.biasRate) : zero,
        UseBias ? _mm256_set1_ps(params.massScale) : zero,
        UseBias ? _mm256_set1_ps(params.impulseScale) : zero,
        UseBias ? _mm256_set1_ps(params.negMaxPushSpeed) : zero,
        UseBias ? _mm256_set1_ps(params.slop) : zero,
    };
    for (size_t i = begin; i < end; ++i) {
        solveWide8SoftAVX2<UseBias>(blocks[i], bodies, broadcast);
    }
}

template <typename BodyStateT, typename ParamsT>
__attribute__((target("avx2,fma"))) void applyRestitutionWide8RangeAVX2(
    const WideConstraint8* blocks, const WideConstraint8Cold* colds, size_t begin, size_t end,
    BodyStateT* bodies, const ParamsT& params) noexcept {
    const __m256 negThreshold = _mm256_set1_ps(-params.restitutionThreshold);
    for (size_t i = begin; i < end; ++i) {
        applyRestitutionWide8AVX2(blocks[i], colds[i], bodies, negThreshold);
    }
}

#endif  // PLATFORMATOR_HAS_RUNTIME_AVX2
}  // namespace platformator_solver_simd
