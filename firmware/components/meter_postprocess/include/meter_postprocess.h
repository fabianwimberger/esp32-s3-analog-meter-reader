#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Last-accepted-reading post-processing (the AI-on-the-edge-device
// [PostProcessing] block, minus the multi-number history we don't need).
// Only one value is remembered: the last reading that passed the gates.
typedef struct {
    // Gate every reading against the last accepted one. Off means the
    // stored value is still kept for the rollover check but otherwise
    // unused.
    bool use_previous;
    // Rollover check: a digit may only step up once the position below it
    // actually crossed 9 -> 0 (117.5 -> 118.5 is rejected while the
    // decimals still read .5).
    bool check_digit_increase;
    bool allow_negative_rate;
    // 0 disables. Absolute change allowed between two accepted readings.
    double max_rate;
    // 0 disables. Changes within this (in reading units) are ignored and
    // the previous value is kept, damping last-digit jitter.
    double change_rate_threshold;
    // 0 disables. A stored value older than this at startup is not used
    // (a meter that sat powered off for a week may have moved).
    uint32_t pre_value_age_s;
} meter_postprocess_config_t;

typedef struct {
    bool valid;
    double value;
    // Unix seconds when `value` was accepted; 0 when the clock is unknown.
    int64_t timestamp;
} meter_postprocess_state_t;

typedef enum {
    // No usable previous value: taken as the new baseline.
    METER_PP_BASELINE = 0,
    // Passed every gate; state now holds this value.
    METER_PP_ACCEPTED,
    // Within change_rate_threshold: the previous value is kept.
    METER_PP_UNCHANGED,
    // Larger change than max_rate between accepted readings.
    METER_PP_RATE_TOO_HIGH,
    // Decreased while allow_negative_rate is off.
    METER_PP_NEGATIVE_RATE,
} meter_postprocess_status_t;

const char *meter_postprocess_status_name(meter_postprocess_status_t status);

// True when the caller should treat *out_value as the meter's reading:
// baseline, accepted or unchanged. False for a rejected reading, where
// *out_value is still the last accepted value for display.
bool meter_postprocess_status_accepted(meter_postprocess_status_t status);

// Digit at 10^place of a reading (0 below its integer part), truncated
// toward zero. Used to fill an ambiguous digit from the previous value.
double meter_postprocess_digit_at(double value, int place);

// Rollover check against `previous`. `lowest_continuous` means the least
// significant position is an analog needle or 100-class digit, so there
// is a fractional position below the ones digit to check against.
double meter_postprocess_rollover(double input, bool lowest_continuous, double previous);

// Applies the gates to one freshly composed reading and advances `state`.
// `now_s` is the current Unix time (0 if unknown). `out_value` receives
// the value to report, which on a rejection is `state->value`.
// `out_rollover_adjusted` (may be NULL) reports whether the
// digit-increase check changed the value.
meter_postprocess_status_t meter_postprocess_apply(const meter_postprocess_config_t *cfg,
                                                   meter_postprocess_state_t *state, double input,
                                                   int64_t now_s, bool lowest_continuous, double *out_value,
                                                   bool *out_rollover_adjusted);

// Everything a status line needs. `raw_text` is the reading with a
// mid-roll "N" preserved (e.g. "11N.432"), `reported_value` the value
// actually published (the previous one on a rejection).
typedef struct {
    bool value_valid;
    bool n_filled;
    bool rollover_adjusted;
    meter_postprocess_status_t status;
    const char *raw_text;
    double reported_value;
} meter_postprocess_report_t;

// One-line status for the reading, published to Home Assistant's
// diagnostic Status entity and returned by /classify. "no error" when
// everything is clean; otherwise the reasons that fired, joined, with
// the raw read and the published value, e.g.
// "N filled - Read: 11N.432 - Published: 117.432" or
// "Neg. Rate - Read: 11.432 - Published: 117.432". Always NUL-terminates.
void meter_postprocess_status_text(const meter_postprocess_report_t *report, char *buf, size_t buf_len);
