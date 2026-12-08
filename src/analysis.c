#include "analysis.h"

#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <windows.h>

HgFrameStatus analysis_hg_add_frame(HgAverage *average, const CameraView *frame)
{
    if (average->count >= HG_AVERAGE_FRAMES || frame->generation <= average->generation)
        return HG_FRAME_IGNORED;
    average->generation = frame->generation;
    if (average->exposure_us != frame->frame_exposure_us) {
        memset(average->sum, 0, sizeof(average->sum));
        average->count = 0;
        average->exposure_us = frame->frame_exposure_us;
    }
    if (frame->saturated || frame->full_scale) return HG_FRAME_SATURATED;
    for (int i = 0; i < CCD_POINTS; ++i) average->sum[i] += frame->samples[i];
    ++average->count;
    return HG_FRAME_ACCEPTED;
}

void analysis_hg_mean(const HgAverage *average, uint16_t samples[CCD_POINTS])
{
    for (int i = 0; i < CCD_POINTS; ++i)
        samples[i] = (uint16_t)((average->sum[i] + HG_AVERAGE_FRAMES / 2) / HG_AVERAGE_FRAMES);
}

const double hg_standard_wavelengths[HG_STANDARD_COUNT] = {
    579.066, 576.960, 546.074, 435.833, 407.783, 404.656
};

const int hg_preset_pixels[HG_STANDARD_COUNT] = {
    2085, 2061, 1720, 497, 185, 151
};

static int clamp_threshold(int light_threshold)
{
    if (light_threshold < 10) return 10;
    if (light_threshold > 60000) return 60000;
    return light_threshold;
}

static uint16_t estimate_dark_baseline(const uint16_t samples[CCD_POINTS])
{
    /* Find the 10th percentile using the high byte, then the low byte. */
    unsigned buckets[256] = {0};
    for (int i = 0; i < CCD_POINTS; ++i) ++buckets[samples[i] >> 8];
    unsigned rank = CCD_POINTS / 10, high = 0;
    while (rank >= buckets[high]) rank -= buckets[high++];
    memset(buckets, 0, sizeof(buckets));
    for (int i = 0; i < CCD_POINTS; ++i)
        if ((unsigned)(samples[i] >> 8) == high) ++buckets[samples[i] & 0xff];
    unsigned low = 0;
    while (rank >= buckets[low]) rank -= buckets[low++];
    return (uint16_t)((high << 8) | low);
}

static double parabolic_subpixel_0based(const uint16_t samples[CCD_POINTS], int idx)
{
    if (idx <= 0 || idx >= CCD_POINTS - 1) return (double)idx;
    double ym = (double)samples[idx - 1];
    double y0 = (double)samples[idx];
    double yp = (double)samples[idx + 1];
    double denom = 2.0 * (2.0 * y0 - ym - yp);
    if (denom <= 1e-6) return (double)idx;
    double delta = (yp - ym) / denom;
    if (delta < -0.5) delta = -0.5;
    if (delta > 0.5) delta = 0.5;
    return (double)idx + delta;
}

void analysis_measure(const uint16_t samples[CCD_POINTS], bool has_frame,
                      const Calibration *cal, bool cal_matched,
                      int light_threshold, RealtimeReading *out)
{
    *out = (RealtimeReading){0};
    if (!has_frame || !samples) return;

    int threshold = clamp_threshold(light_threshold);
    uint16_t baseline = estimate_dark_baseline(samples);

    int peak_idx = 0;
    uint16_t peak_raw = samples[0];
    for (int i = 1; i < CCD_POINTS; ++i) {
        if (samples[i] > peak_raw) {
            peak_raw = samples[i];
            peak_idx = i;
        }
    }

    bool saturated = (peak_raw == UINT16_MAX);
    double center_0 = (double)peak_idx;
    if (saturated) {
        int left_p = peak_idx, right_p = peak_idx;
        while (left_p > 0 && samples[left_p - 1] >= UINT16_MAX - 2) --left_p;
        while (right_p + 1 < CCD_POINTS && samples[right_p + 1] >= UINT16_MAX - 2) ++right_p;
        center_0 = 0.5 * (double)(left_p + right_p);
        peak_idx = (int)lround(center_0);
    } else {
        center_0 = parabolic_subpixel_0based(samples, peak_idx);
    }

    double net_peak = (double)peak_raw - (double)baseline;
    bool calibrated = cal_matched && cal && cal->valid;
    out->has_frame = true;
    out->baseline = baseline;
    out->peak_raw = peak_raw;
    out->net_peak = net_peak > 0.0 ? net_peak : 0.0;
    out->peak_pixel = peak_idx + 1;
    out->peak_center_px = center_0 + 1.0;
    out->saturated_peak = saturated;
    out->calibrated = calibrated;

    if (net_peak < (double)threshold) {
        out->illuminated = false;
        return;
    }

    out->illuminated = true;
    if (calibrated) out->peak_nm = calibration_at(cal, center_0);

    if (saturated) return;

    double half_level = (double)baseline + 0.5 * net_peak;
    int l = peak_idx;
    while (l >= 0 && (double)samples[l] > half_level) --l;
    int r = peak_idx;
    while (r < CCD_POINTS && (double)samples[r] > half_level) ++r;

    if (l < 0 || r >= CCD_POINTS || l >= peak_idx || r <= peak_idx) return;

    double yl0 = (double)samples[l], yl1 = (double)samples[l + 1];
    double left_0 = (yl1 > yl0) ? (double)l + (half_level - yl0) / (yl1 - yl0) : (double)l;

    double yr0 = (double)samples[r - 1], yr1 = (double)samples[r];
    double right_0 = (yr0 > yr1) ? (double)(r - 1) + (yr0 - half_level) / (yr0 - yr1) : (double)r;

    if (right_0 <= left_0 + 0.2) return;

    out->has_fwhm = true;
    out->fwhm_px = right_0 - left_0;
    if (calibrated) {
        double nm_left = calibration_at(cal, left_0);
        double nm_right = calibration_at(cal, right_0);
        double fwhm_nm = fabs(nm_right - nm_left);
        if (isfinite(fwhm_nm) && fwhm_nm > 1e-7 && out->peak_nm > 0.0) {
            out->fwhm_nm = fwhm_nm;
            out->resolving_power_r = out->peak_nm / fwhm_nm;
            out->has_resolving_power = isfinite(out->resolving_power_r) && out->resolving_power_r > 0.0;
        }
    }
}

int analysis_find_peaks(const uint16_t samples[CCD_POINTS], int light_threshold,
                        DetectedPeak *peaks, int max_peaks)
{
    if (!samples || !peaks || max_peaks <= 0) return 0;
    int threshold = clamp_threshold(light_threshold);
    uint16_t baseline = estimate_dark_baseline(samples);

    uint16_t global_max = 0;
    for (int i = 0; i < CCD_POINTS; ++i) {
        if (samples[i] > global_max) global_max = samples[i];
    }
    double net_max = (double)global_max - (double)baseline;
    if (net_max < (double)threshold) return 0;

    /* 3-point binomial smoothing is used strictly for candidate locus detection. */
    double smooth[CCD_POINTS];
    smooth[0] = (double)samples[0];
    smooth[CCD_POINTS - 1] = (double)samples[CCD_POINTS - 1];
    for (int i = 1; i < CCD_POINTS - 1; ++i) {
        smooth[i] = 0.25 * (double)samples[i - 1] + 0.5 * (double)samples[i] + 0.25 * (double)samples[i + 1];
    }

    double min_prominence = fmax(0.5 * (double)threshold, 0.032 * net_max);
    DetectedPeak candidates[96];
    int cand_count = 0;

    for (int i = 5; i < CCD_POINTS - 5; ++i) {
        double v = smooth[i];
        if (v - (double)baseline < (double)threshold) continue;

        bool local_max = true;
        for (int j = i - 5; j <= i + 5; ++j) {
            if (j == i) continue;
            if (smooth[j] > v || (j < i && smooth[j] == v)) {
                local_max = false;
                break;
            }
        }
        if (!local_max) continue;

        int raw_idx = i;
        if (samples[i - 1] > samples[raw_idx]) raw_idx = i - 1;
        if (samples[i + 1] > samples[raw_idx]) raw_idx = i + 1;
        if ((double)samples[raw_idx] - (double)baseline < (double)threshold) continue;

        int win_l = raw_idx > 48 ? raw_idx - 48 : 0;
        int win_r = raw_idx + 48 < CCD_POINTS - 1 ? raw_idx + 48 : CCD_POINTS - 1;
        double min_l = smooth[raw_idx], min_r = smooth[raw_idx];
        for (int k = win_l; k < raw_idx; ++k) {
            if (smooth[k] < min_l) min_l = smooth[k];
        }
        for (int k = raw_idx + 1; k <= win_r; ++k) {
            if (smooth[k] < min_r) min_r = smooth[k];
        }
        double valley = fmax((double)baseline, fmax(min_l, min_r));
        double prominence = (double)samples[raw_idx] - valley;
        if (prominence < min_prominence || samples[raw_idx] == UINT16_MAX) continue;

        /* Hg features must be isolated and narrow. The visible yellow doublet
           is about 23 pixels apart with the instrument preset. */
        double half = valley + prominence * 0.5;
        int left = raw_idx, right = raw_idx;
        while (left > win_l && samples[left] > half) --left;
        while (right < win_r && samples[right] > half) ++right;
        if (left == win_l || right == win_r || right - left < 3 || right - left > 24)
            continue;

        if (cand_count > 0 && raw_idx - (candidates[cand_count - 1].pixel - 1) < 6) {
            if (prominence > candidates[cand_count - 1].prominence) {
                candidates[cand_count - 1] = (DetectedPeak){
                    .pixel = raw_idx + 1,
                    .subpixel = parabolic_subpixel_0based(samples, raw_idx) + 1.0,
                    .prominence = prominence,
                    .raw = samples[raw_idx]
                };
            }
            continue;
        }

        if (cand_count < (int)_countof(candidates)) {
            candidates[cand_count++] = (DetectedPeak){
                .pixel = raw_idx + 1,
                .subpixel = parabolic_subpixel_0based(samples, raw_idx) + 1.0,
                .prominence = prominence,
                .raw = samples[raw_idx]
            };
        }
    }

    int limit = max_peaks < ANALYSIS_MAX_PEAKS ? max_peaks : ANALYSIS_MAX_PEAKS;
    if (cand_count > limit) {
        /* Keep the highest-prominence peaks, then restore ascending pixel order. */
        for (int i = 0; i < cand_count - 1; ++i) {
            for (int j = i + 1; j < cand_count; ++j) {
                if (candidates[j].prominence > candidates[i].prominence) {
                    DetectedPeak tmp = candidates[i];
                    candidates[i] = candidates[j];
                    candidates[j] = tmp;
                }
            }
        }
        cand_count = limit;
        for (int i = 0; i < cand_count - 1; ++i) {
            for (int j = i + 1; j < cand_count; ++j) {
                if (candidates[j].pixel < candidates[i].pixel) {
                    DetectedPeak tmp = candidates[i];
                    candidates[i] = candidates[j];
                    candidates[j] = tmp;
                }
            }
        }
    }

    memcpy(peaks, candidates, (size_t)cand_count * sizeof(DetectedPeak));
    return cand_count;
}

typedef struct {
    double wavelength;
    int orig_row;
} SortedRef;

bool analysis_hg_auto_calibrate(const uint16_t samples[CCD_POINTS], int light_threshold,
                                const double *ref_wavelengths, int ref_count,
                                double single_target_nm, const Calibration *current_cal,
                                const wchar_t *model, const wchar_t *serial,
                                Calibration *out_cal, HgCalResult *result,
                                const wchar_t **error)
{
    HgCalResult local_res = {0};
    if (!result) result = &local_res;
    *result = (HgCalResult){0};

    if (!samples || !out_cal || !error) return false;

    RealtimeReading reading;
    analysis_measure(samples, true, current_cal, current_cal && current_cal->valid, light_threshold, &reading);
    if (!reading.illuminated) {
        *error = L"未检测到有效汞灯光照，请打开光源或调大曝光时间。";
        return false;
    }

    DetectedPeak peaks[16];
    int peak_count = analysis_find_peaks(samples, light_threshold, peaks, (int)_countof(peaks));

    if (isfinite(single_target_nm) && single_target_nm > 0.0) {
        int strongest = -1;
        for (int k = 0; k < peak_count; ++k)
            if (strongest < 0 || peaks[k].raw > peaks[strongest].raw) strongest = k;
        if (strongest < 0 || reading.saturated_peak) {
            *error = L"未找到可用于单峰对准的清晰窄峰，请检查光路和曝光。";
            return false;
        }
        const DetectedPeak *anchor = &peaks[strongest];
        if (!calibration_align_target(out_cal, &result->fit, current_cal, model, serial,
                                      anchor->subpixel, single_target_nm, error)) return false;
        result->single_target_mode = true;
        result->matched_count = 1;
        result->anchor_pixel = anchor->pixel;
        result->anchor_center_px = anchor->subpixel;
        result->target_nm = single_target_nm;
        for (int row = 0; ref_wavelengths && row < ref_count && row < HG_STANDARD_COUNT; ++row)
            if (fabs(ref_wavelengths[row] - single_target_nm) < 0.0005)
                result->row_pixels[row] = anchor->pixel;
        return true;
    }

    /* Mode A: Multi-peak mercury lamp auto-identification against reference wavelengths. */
    SortedRef refs[HG_STANDARD_COUNT];
    int m = 0;
    int max_rows = ref_count > HG_STANDARD_COUNT ? HG_STANDARD_COUNT : ref_count;
    if (ref_wavelengths && max_rows > 0) {
        for (int i = 0; i < max_rows; ++i) {
            double w = ref_wavelengths[i];
            if (!isfinite(w) || w <= 0.0) continue;
            bool dup = false;
            for (int j = 0; j < m; ++j) {
                if (fabs(refs[j].wavelength - w) < 1e-4) {
                    dup = true;
                    break;
                }
            }
            if (!dup && m < HG_STANDARD_COUNT) {
                refs[m++] = (SortedRef){ .wavelength = w, .orig_row = i };
            }
        }
    }
    if (m < 3) {
        /* Fallback to standard 6 Hg wavelengths if table was cleared. */
        m = HG_STANDARD_COUNT;
        for (int i = 0; i < HG_STANDARD_COUNT; ++i) {
            refs[i] = (SortedRef){ .wavelength = hg_standard_wavelengths[i], .orig_row = i };
        }
    }
    for (int i = 0; i < m - 1; ++i) {
        for (int j = i + 1; j < m; ++j) {
            if (refs[j].wavelength < refs[i].wavelength) {
                SortedRef tmp = refs[i];
                refs[i] = refs[j];
                refs[j] = tmp;
            }
        }
    }

    const int min_required = 3;
    if (peak_count < min_required) {
        *error = L"实测光谱中的窄带特征峰不足（需至少 3 条汞灯谱线，或在底部横轴指定单峰目标波长）。";
        return false;
    }

    int best_assignment[HG_STANDARD_COUNT];
    for (int i = 0; i < HG_STANDARD_COUNT; ++i) best_assignment[i] = -1;
    int best_matched = 0;
    double best_rms = INFINITY;
    double alternate_rms = INFINITY;
    int direction = 0;
    if (current_cal && calibration_matches(current_cal, model, serial))
        direction = current_cal->nm[0] < current_cal->nm[CCD_POINTS - 1] ? 1 : -1;

    for (int r1 = 0; r1 < m - 1; ++r1) {
        for (int r2 = r1 + 1; r2 < m; ++r2) {
            double dw = refs[r2].wavelength - refs[r1].wavelength;
            if (m >= 3 && dw < 20.0) continue;

            for (int k1 = 0; k1 < peak_count; ++k1) {
                for (int k2 = 0; k2 < peak_count; ++k2) {
                    if (k1 == k2) continue;
                    int dp = peaks[k2].pixel - peaks[k1].pixel;
                    if (abs(dp) < 40) continue;

                    double slope = dw / (double)dp;
                    if ((direction > 0 && slope < 0.0) || (direction < 0 && slope > 0.0)) continue;
                    if (fabs(slope) < 0.025 || fabs(slope) > 0.30) continue;
                    double intercept = refs[r1].wavelength - slope * (double)peaks[k1].pixel;
                    double nm_start = intercept + slope * 1.0;
                    double nm_end = intercept + slope * (double)CCD_POINTS;
                    if (nm_start <= 80.0 || nm_end <= 80.0 || nm_start > 1600.0 || nm_end > 1600.0) continue;

                    int assign[HG_STANDARD_COUNT];
                    bool used_peak[16] = {0};
                    int matched = 0;
                    int prev_px = slope > 0.0 ? -1 : (CCD_POINTS + 2);

                    for (int r = 0; r < m; ++r) {
                        assign[r] = -1;
                        int best_k = -1;
                        double best_err = 0.72;
                        for (int k = 0; k < peak_count; ++k) {
                            if (used_peak[k]) continue;
                            if (slope > 0.0 ? (peaks[k].pixel <= prev_px) : (peaks[k].pixel >= prev_px))
                                continue;
                            double pred_nm = intercept + slope * (double)peaks[k].pixel;
                            double err = fabs(pred_nm - refs[r].wavelength);
                            if (err < best_err) {
                                best_err = err;
                                best_k = k;
                            }
                        }
                        if (best_k >= 0) {
                            assign[r] = best_k;
                            used_peak[best_k] = true;
                            prev_px = peaks[best_k].pixel;
                            ++matched;
                        }
                    }

                    if (matched < min_required || matched < best_matched) continue;
                    if (matched == best_matched && !memcmp(assign, best_assignment, (size_t)m * sizeof(*assign))) continue;

                    ReferencePoint pts[HG_STANDARD_COUNT];
                    int pc = 0;
                    for (int r = 0; r < m; ++r) {
                        if (assign[r] >= 0) {
                            pts[pc++] = (ReferencePoint){
                                .pixel = peaks[assign[r]].pixel,
                                .wavelength = refs[r].wavelength
                            };
                        }
                    }

                    LinearFit cand_fit;
                    const wchar_t *fit_err = NULL;
                    if (!calibration_fit(NULL, &cand_fit, model, serial, pts, pc, &fit_err))
                        continue;
                    if (pc >= 3 && cand_fit.r_squared < 0.9990) continue;

                    double max_res = 0.0, sum_sq = 0.0;
                    for (int c = 0; c < pc; ++c) {
                        double res = fabs(pts[c].wavelength - (cand_fit.intercept + cand_fit.slope * (double)pts[c].pixel));
                        if (res > max_res) max_res = res;
                        sum_sq += res * res;
                    }
                    if (pc >= 3 && max_res > 0.40) continue;

                    double rms = sqrt(sum_sq / (double)pc);
                    if (matched > best_matched || rms < best_rms) {
                        alternate_rms = matched > best_matched ? INFINITY : best_rms;
                        best_rms = rms;
                        best_matched = matched;
                        memcpy(best_assignment, assign, (size_t)m * sizeof(*assign));
                    } else {
                        alternate_rms = fmin(alternate_rms, rms);
                    }
                }
            }
        }
    }

    if (best_matched < min_required) {
        *error = L"未能匹配到符合汞灯特征间距的谱峰，请确认汞灯已照亮狭缝或指定单峰目标波长。";
        return false;
    }

    if (alternate_rms <= best_rms + 0.04) {
        *error = L"找到多组近似的汞灯谱线匹配，请调整光路或指定单峰目标。";
        return false;
    }

    /* Order matched points in original table row order so saved references match user's table. */
    ReferencePoint final_pts[HG_STANDARD_COUNT];
    int final_count = 0;
    for (int row = 0; row < max_rows; ++row) {
        for (int r = 0; r < m; ++r) {
            if (refs[r].orig_row == row && best_assignment[r] >= 0) {
                int px = peaks[best_assignment[r]].pixel;
                result->row_pixels[row] = px;
                final_pts[final_count++] = (ReferencePoint){ .pixel = px, .wavelength = refs[r].wavelength };
                break;
            }
        }
    }
    if (final_count < best_matched) {
        final_count = 0;
        for (int r = 0; r < m; ++r) {
            if (best_assignment[r] >= 0) {
                int px = peaks[best_assignment[r]].pixel;
                if (refs[r].orig_row >= 0 && refs[r].orig_row < HG_STANDARD_COUNT)
                    result->row_pixels[refs[r].orig_row] = px;
                final_pts[final_count++] = (ReferencePoint){ .pixel = px, .wavelength = refs[r].wavelength };
            }
        }
    }

    LinearFit final_fit = {0};
    if (!calibration_fit(out_cal, &final_fit, model, serial, final_pts, final_count, error))
        return false;

    out_cal->source = CAL_AUTO_HG;
    result->single_target_mode = false;
    result->matched_count = final_count;
    result->fit = final_fit;
    return true;
}
