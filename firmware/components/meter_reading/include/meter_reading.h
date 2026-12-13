#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// One intermediate scale point: at this needle angle the dial reads
// this value. Intermediates sit strictly between the endpoints.
typedef struct {
    float angle;
    float value;
} meter_scale_point_t;

// Needle angle -> reading for one analog ROI. Angles are degrees (0 = up,
// clockwise). The scale runs from min_angle to max_angle clockwise
// (counterclockwise with ccw); min_angle == max_angle is a full
// revolution, as on utility-meter dials (min_value 0, max_value 10).
// With intermediates, interpolation is piecewise-linear through them;
// count 0 (or invalid points) falls back to the plain two-point line.
typedef struct {
    float min_angle;
    float max_angle;
    float min_value;
    float max_value;
    bool ccw;
    const meter_scale_point_t *intermediates;
    int intermediate_count;
} meter_analog_scale_t;

// A needle in the dead zone of a partial scale snaps to the nearer end.
float meter_analog_value(const meter_analog_scale_t *scale, float angle);

typedef struct {
    // Digit wheels give one value 0-9 (NAN when ambiguous, "N"); dials
    // and 100-class digits give a continuous 0-10 value.
    bool continuous;
    float value;
    // Power of ten this position reads: 0 = units, 1 = tens, -1 = tenths.
    int place;
} meter_position_t;

// Combines positions into one reading from their place values, ordered
// most significant first. A continuous position's digit is taken
// consistent with the position one place below it (a needle just short of
// 3 while the lower dial shows 9.6 reads 2, not 3), and the lowest
// position keeps its fraction -- so a single analog ROI yields its mapped
// value unchanged. False when any value is NAN or count is 0.
bool meter_compose(const meter_position_t *positions, int count, double *out_value);

#ifdef __cplusplus
}
#endif
