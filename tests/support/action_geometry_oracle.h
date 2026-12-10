#ifndef AR_ACTION_GEOMETRY_ORACLE_H
#define AR_ACTION_GEOMETRY_ORACLE_H

/* Shared topology and visual summary for native effect recipe fixtures. */
#include "action/action_effect_render.h"
#include "test_assert.h"

#include <math.h>
#include <stdio.h>


typedef struct ActionGeometryOracle {
  uint32_t topology;
  unsigned vertices;
  double sum[6];
} ActionGeometryOracle;

static inline uint32_t ActionGeometryOracle_Hash(uint32_t hash, uint32_t word) {
  return (hash ^ word) * UINT32_C(16777619);
}

static inline void ActionGeometryOracle_Record(ActionGeometryOracle *oracle, unsigned layer,
    const ActionSceneEffectRenderBatch *batch) {
  uint32_t hash = ActionGeometryOracle_Hash(oracle->topology, layer);
  hash = ActionGeometryOracle_Hash(hash, (uint32_t)batch->vertex_count);
  hash = ActionGeometryOracle_Hash(hash, (uint32_t)batch->index_count);
  for (int i = 0; i < batch->index_count; ++i)
    hash = ActionGeometryOracle_Hash(hash, (uint32_t)batch->indices[i]);
  oracle->topology = hash;
  oracle->vertices += (unsigned)batch->vertex_count;
  for (int i = 0; i < batch->vertex_count; ++i) {
    const ArRenderVertex2D *v = &batch->vertices[i];
    oracle->sum[0] += v->position.x;
    oracle->sum[1] += v->position.y;
    oracle->sum[2] += v->color.r;
    oracle->sum[3] += v->color.g;
    oracle->sum[4] += v->color.b;
    oracle->sum[5] += v->color.a;
  }
}

typedef struct ActionGeometryExpectation {
  uint32_t topology;
  unsigned vertices;
  double mean[6];
} ActionGeometryExpectation;

/* Keep topology exact across platforms. Small floating-point differences
 * from FMA and libm must stay well below a visible geometry or color change. */
static inline void ActionGeometryOracle_Check(const ActionGeometryOracle *actual,
    const ActionGeometryExpectation *expected) {
  assert(actual->topology == expected->topology);
  assert(actual->vertices == expected->vertices && actual->vertices != 0);
  for (unsigned i = 0; i < 6; ++i) {
    const double mean = actual->sum[i] / actual->vertices;
    const double tolerance = i < 2 ? 0.0001 : 0.000001;
    if (fabs(mean - expected->mean[i]) > tolerance) {
      fprintf(stderr, "Geometry channel %u mean %.9f, expected %.9f\n",
          i, mean, expected->mean[i]);
    }
    assert(fabs(mean - expected->mean[i]) <= tolerance);
  }
}

#endif /* AR_ACTION_GEOMETRY_ORACLE_H */
