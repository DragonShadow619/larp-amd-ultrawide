// SPDX-License-Identifier: GPL-3.0-or-later
// The spread HUD, built on the GPU in the frame it is shown. After the occupancy map (overlay.hlsl):
//   choose  one pixel per band of rows and boundary: where the strips meet, in a clear column near
//           the nominal boundary; the same rule as place_seam in ultrawide.cpp
//   remap   the UI plane rearranged into a wider image: the left and right strips moved out, the
//           center in place, the gaps between them filled or left clear
// CNF then draws that image over the HUD's width with its own pipeline.

Texture2D<float4> ui : register(t0);
Texture2D<uint> cells : register(t1);
Texture2D<float> seams : register(t2);

cbuffer Layout : register(b0) {
    float nominal_left;
    float nominal_right;
    float lowest_left;
    float highest_left;
    float lowest_right;
    float highest_right;
    float shift; // Texels each side strip moves out by.
    uint mode;   // Bit 0: the boundaries stay at their nominal place. Bits 1-2: the gap fill (0 auto, 1 always, 2 never).
};

static const uint occupancy_columns = 256;
static const uint occupancy_bands = 60;
static const float visible = 1.0 / 64.0;

bool filled(int band, uint column) {
    return band >= 0 && band < int(occupancy_bands) && cells.Load(int3(column, band, 0)) != 0;
}

// The filled band nearest above (step -1) or below (step 1) a band, within two clear bands, or -1.
int near_filled(int band, int step, uint column) {
    for (int d = 1; d <= 3; ++d) {
        if (filled(band + step * d, column)) return band + step * d;
    }
    return -1;
}

float choose(float4 position : SV_Position) : SV_Target {
    const int band = int(position.x);
    const bool right = position.y >= 1.0;
    const float nominal = right ? nominal_right : nominal_left;
    if (mode & 1) return nominal;
    const uint column = min(uint(nominal * occupancy_columns), occupancy_columns - 1);

    // The group this band belongs to: filled bands at the nominal column, joined across up to two
    // clear bands, and the clear bands between them.
    int first, last;
    if (filled(band, column)) {
        first = band;
        last = band;
    } else {
        const int above = near_filled(band, -1, column);
        const int below = near_filled(band, 1, column);
        if (above < 0 || below < 0 || below - above - 1 > 2) return nominal;
        first = above;
        last = below;
    }
    [loop] for (int up = near_filled(first, -1, column); up >= 0; up = near_filled(first, -1, column)) first = up;
    [loop] for (int down = near_filled(last, 1, column); down >= 0; down = near_filled(last, 1, column)) last = down;

    const float lowest = right ? lowest_right : lowest_left;
    const float highest = right ? highest_right : highest_left;
    const uint from = uint(ceil(lowest * occupancy_columns));
    const uint to = min(uint(floor(highest * occupancy_columns)), occupancy_columns - 1);
    float best = nominal;
    float distance = 2.0;
    [loop] for (uint x = from; x <= to; ++x) {
        bool clear = true;
        [loop] for (int b = first; b <= last && clear; ++b) clear = !filled(b, x);
        const float place = (x + 0.5) / occupancy_columns;
        if (clear && abs(place - nominal) < distance) {
            best = place;
            distance = abs(place - nominal);
        }
    }
    return best;
}

float4 gap(int seam, int x, int y, uint width, float center) {
    const uint fill = (mode >> 1) & 3;
    if (fill == 2) return 0;
    if (fill == 1) return ui.Load(int3(x < center ? 6 : int(width) - 7, y, 0));
    // Fill only what continues across the whole row: a screen fade or a dimming layer. A boundary
    // that had to cut through an element leaves the gap clear rather than smearing the element.
    const float4 across = ui.Load(int3(clamp(seam, 0, int(width) - 1), y, 0));
    if (across.a <= visible) return 0;
    const bool fixed = (mode & 1) != 0;
    const bool edges = ui.Load(int3(4, y, 0)).a > visible && ui.Load(int3(int(width) - 5, y, 0)).a > visible;
    return fixed || edges ? across : 0;
}

float4 remap(float4 position : SV_Position) : SV_Target {
    uint width, height;
    ui.GetDimensions(width, height);
    const int x = int(position.x);
    const int y = int(position.y);
    const uint band = min(uint(y) * occupancy_bands / height, occupancy_bands - 1);
    const float left = seams.Load(int3(band, 0, 0)) * width;
    const float right = seams.Load(int3(band, 1, 0)) * width;
    const float center = width * 0.5 + shift;
    const float place = x + 0.5;
    if (place < left) return ui.Load(int3(x, y, 0));
    if (place < left + shift) return gap(int(left), x, y, width, center);
    if (place < right + shift) return place - shift >= left ? ui.Load(int3(int(floor(place - shift)), y, 0)) : 0;
    if (place < right + 2.0 * shift) return gap(int(right), x, y, width, center);
    return ui.Load(int3(min(int(floor(place - 2.0 * shift)), int(width) - 1), y, 0));
}
