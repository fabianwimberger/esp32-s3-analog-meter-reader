#include "meter_postprocess.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

const char *meter_postprocess_status_name(meter_postprocess_status_t status)
{
    switch (status) {
    case METER_PP_BASELINE:
        return "baseline";
    case METER_PP_ACCEPTED:
        return "accepted";
    case METER_PP_UNCHANGED:
        return "unchanged";
    case METER_PP_RATE_TOO_HIGH:
        return "rate_too_high";
    case METER_PP_NEGATIVE_RATE:
        return "negative_rate";
    }
    return "unknown";
}

bool meter_postprocess_status_accepted(meter_postprocess_status_t status)
{
    return status == METER_PP_BASELINE || status == METER_PP_ACCEPTED || status == METER_PP_UNCHANGED;
}

static void reason_add(char *reason, size_t len, const char *part, bool *first)
{
    if (!*first) {
        strncat(reason, " + ", len - strlen(reason) - 1);
    }
    strncat(reason, part, len - strlen(reason) - 1);
    *first = false;
}

// Up to 4 decimals, trailing zeros trimmed, so a value prints the way it
// was published rather than padded to a fixed width.
static void format_value(double value, char *out, size_t len)
{
    snprintf(out, len, "%.4f", value);
    char *dot = strchr(out, '.');
    if (dot == NULL) {
        return;
    }
    char *end = out + strlen(out) - 1;
    while (end > dot && *end == '0') {
        *end-- = '\0';
    }
    if (end == dot) {
        *end = '\0';
    }
}

void meter_postprocess_status_text(const meter_postprocess_report_t *report, char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0) {
        return;
    }
    const char *raw = report->raw_text != NULL && report->raw_text[0] != '\0' ? report->raw_text : "?";

    if (!report->value_valid) {
        snprintf(buf, buf_len, "No value - Read: %s", raw);
        return;
    }

    char reason[64] = "";
    bool first = true;
    if (report->n_filled) {
        reason_add(reason, sizeof(reason), "N filled", &first);
    }
    if (report->rollover_adjusted) {
        reason_add(reason, sizeof(reason), "Rollover", &first);
    }
    if (report->status == METER_PP_NEGATIVE_RATE) {
        reason_add(reason, sizeof(reason), "Neg. Rate", &first);
    } else if (report->status == METER_PP_RATE_TOO_HIGH) {
        reason_add(reason, sizeof(reason), "Rate too high", &first);
    } else if (report->status == METER_PP_UNCHANGED) {
        reason_add(reason, sizeof(reason), "Jitter held", &first);
    } else if (report->status == METER_PP_BASELINE) {
        reason_add(reason, sizeof(reason), "Baseline", &first);
    }

    if (first) {
        snprintf(buf, buf_len, "no error");
    } else {
        char value_text[24];
        format_value(report->reported_value, value_text, sizeof(value_text));
        snprintf(buf, buf_len, "%s - Read: %s - Published: %s", reason, raw, value_text);
    }
}

// Digit at 10^place, truncated toward zero like upstream's (int) cast.
// The epsilon absorbs binary floating point: 118.5 / 0.1 lands a hair
// below 1185, and a bare floor would report the tenths as 4.
double meter_postprocess_digit_at(double value, int place)
{
    return fmod(floor(fabs(value) / pow(10.0, (double)place) + 1e-6), 10.0);
}

double meter_postprocess_rollover(double input, bool lowest_continuous, double previous)
{
    if (input <= 0.0 || previous < 0.0) {
        return input;
    }
    // Without a continuous lowest position there is nothing below the
    // ones digit to have rolled over, so the check starts at the tens.
    int pot_max = (int)log10(input) + 1;
    for (int pot = lowest_continuous ? 0 : 1; pot <= pot_max; pot++) {
        double lower_now = meter_postprocess_digit_at(input, pot - 1);
        double lower_old = meter_postprocess_digit_at(previous, pot - 1);
        double now_digit = meter_postprocess_digit_at(input, pot);
        double old_digit = meter_postprocess_digit_at(previous, pot);

        if (lower_old <= lower_now) {
            // The position below did not cross 9 -> 0, so this digit
            // cannot have stepped up: put the old one back.
            if (now_digit != old_digit) {
                input += (old_digit - now_digit) * pow(10.0, (double)pot);
            }
        } else if (now_digit == old_digit) {
            // The position below did cross 9 -> 0, so this digit must
            // have stepped up: add the missing one.
            input += pow(10.0, (double)pot);
        }
    }
    return input;
}

meter_postprocess_status_t meter_postprocess_apply(const meter_postprocess_config_t *cfg,
                                                   meter_postprocess_state_t *state, double input,
                                                   int64_t now_s, bool lowest_continuous, double *out_value,
                                                   bool *out_rollover_adjusted)
{
    bool have_previous = state->valid;
    if (have_previous && cfg->pre_value_age_s > 0 && now_s > 0 && state->timestamp > 0 &&
        now_s - state->timestamp > (int64_t)cfg->pre_value_age_s) {
        have_previous = false;
    }

    *out_value = input;
    if (out_rollover_adjusted != NULL) {
        *out_rollover_adjusted = false;
    }
    if (!have_previous) {
        state->valid = true;
        state->value = input;
        state->timestamp = now_s;
        return METER_PP_BASELINE;
    }

    double candidate = input;
    bool rollover_adjusted = false;
    if (cfg->check_digit_increase) {
        candidate = meter_postprocess_rollover(candidate, lowest_continuous, state->value);
        rollover_adjusted = candidate != input;
    }
    if (out_rollover_adjusted != NULL) {
        *out_rollover_adjusted = rollover_adjusted;
    }

    if (cfg->use_previous) {
        if (cfg->change_rate_threshold > 0.0 &&
            fabs(candidate - state->value) <= cfg->change_rate_threshold) {
            *out_value = state->value;
            state->timestamp = now_s;
            return METER_PP_UNCHANGED;
        }
        if (!cfg->allow_negative_rate && candidate < state->value) {
            *out_value = state->value;
            return METER_PP_NEGATIVE_RATE;
        }
        if (cfg->max_rate > 0.0 && fabs(candidate - state->value) > cfg->max_rate) {
            *out_value = state->value;
            return METER_PP_RATE_TOO_HIGH;
        }
    }

    state->value = candidate;
    state->timestamp = now_s;
    *out_value = candidate;
    return METER_PP_ACCEPTED;
}
