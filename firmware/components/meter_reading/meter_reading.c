#include "meter_reading.h"

#include <math.h>
#include <stddef.h>

static double wrap(double x, double period)
{
    double r = fmod(x, period);
    return r < 0.0 ? r + period : r;
}

float meter_analog_value(const meter_analog_scale_t *scale, float angle)
{
    double sweep = wrap(scale->ccw ? scale->min_angle - scale->max_angle : scale->max_angle - scale->min_angle,
                        360.0);
    if (sweep == 0.0) {
        sweep = 360.0;
    }
    double delta = wrap(scale->ccw ? scale->min_angle - angle : angle - scale->min_angle, 360.0);
    if (delta > sweep) {
        delta = (delta - sweep) < (360.0 - delta) ? sweep : 0.0;
    }

    if (scale->intermediates != NULL && scale->intermediate_count > 0 && scale->max_value != scale->min_value) {
        // Piecewise-linear through the intermediates, in directed offset
        // space from min_angle. Validate all points first (offsets
        // strictly increasing inside the sweep, values monotonic in
        // travel order, endpoint strictly beyond the last point); any
        // invalid point abandons the piecewise path for the two-point
        // line, matching config normalize dropping such points.
        double dir = scale->max_value > scale->min_value ? 1.0 : -1.0;
        double prev_offset = 0.0;
        double prev_value = scale->min_value;
        bool valid = true;
        for (int i = 0; i < scale->intermediate_count; i++) {
            const meter_scale_point_t *p = &scale->intermediates[i];
            double off = wrap(scale->ccw ? scale->min_angle - p->angle : p->angle - scale->min_angle, 360.0);
            if (!(off > prev_offset && off < sweep) || (p->value - prev_value) * dir <= 0.0) {
                valid = false;
                break;
            }
            prev_offset = off;
            prev_value = p->value;
        }
        if (valid && (scale->max_value - prev_value) * dir <= 0.0) {
            valid = false;
        }
        if (valid) {
            prev_offset = 0.0;
            prev_value = scale->min_value;
            for (int i = 0; i < scale->intermediate_count; i++) {
                const meter_scale_point_t *p = &scale->intermediates[i];
                double off = wrap(scale->ccw ? scale->min_angle - p->angle : p->angle - scale->min_angle, 360.0);
                if (delta <= off) {
                    return (float)(prev_value + (p->value - prev_value) * (delta - prev_offset) /
                                                  (off - prev_offset));
                }
                prev_offset = off;
                prev_value = p->value;
            }
            return (float)(prev_value + (scale->max_value - prev_value) * (delta - prev_offset) /
                                          (sweep - prev_offset));
        }
    }
    return (float)(scale->min_value + (scale->max_value - scale->min_value) * delta / sweep);
}

bool meter_compose(const meter_position_t *positions, int count, double *out_value)
{
    if (count <= 0) {
        return false;
    }

    // Least significant first: `lower` is the value of the positions
    // already processed, as a fraction of the current place, so a
    // continuous digit can be kept consistent with the place below it.
    double total = 0.0;
    double lower = 0.0;
    int prev_place = 0;
    bool have_lower = false;
    for (int k = count - 1; k >= 0; k--) {
        double v = positions[k].value;
        if (isnan(v)) {
            return false;
        }
        double place = pow(10.0, (double)positions[k].place);
        if (!have_lower) {
            total += v * place;
            lower = v;
            prev_place = positions[k].place;
            have_lower = true;
            continue;
        }
        // The correction assumes each position is one place below the
        // next; a gap (a place with no window) has no lower neighbour to
        // borrow from, so the digit stands as read.
        int gap = positions[k].place - prev_place;
        double digit = positions[k].continuous && gap == 1 ? wrap(round(v - lower / 10.0), 10.0) : v;
        total += digit * place;
        lower = gap == 1 ? digit + lower / 10.0 : digit;
        prev_place = positions[k].place;
    }
    *out_value = total;
    return true;
}
