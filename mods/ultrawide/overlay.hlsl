// SPDX-License-Identifier: GPL-3.0-or-later
// Decides whether the UI plane carries a fullscreen overlay (a screen fade, photo mode's dimming)
// this frame. Drawn as one pixel into an R32_UINT target; the value then predicates the draws that
// fill the gaps between the HUD strips. The normal HUD leaves the plane's corners clear.

Texture2D<float4> ui : register(t0);

float4 vs(uint id : SV_VertexID) : SV_Position {
    const float2 corner = float2((id << 1) & 2, id & 2);
    return float4(corner * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// Which parts of the plane hold anything: one cell per column block and row band, 1 when any of its
// sampled texels is visible. Read back on the CPU, it moves each strip boundary into a clear column.
static const uint occupancy_columns = 256;
static const uint occupancy_bands = 60;

uint occupancy(float4 position : SV_Position) : SV_Target {
    uint width, height;
    ui.GetDimensions(width, height);
    const uint2 cell = uint2(position.xy);
    const uint x0 = cell.x * width / occupancy_columns;
    const uint x1 = (cell.x + 1) * width / occupancy_columns;
    const uint y0 = cell.y * height / occupancy_bands;
    const uint y1 = (cell.y + 1) * height / occupancy_bands;
    [loop] for (uint y = y0; y < y1; y += 2) {
        [loop] for (uint x = x0; x < x1; x += 2) {
            if (ui.Load(int3(x, y, 0)).a > 1.0 / 64.0) return 1u;
        }
    }
    return 0u;
}

uint ps() : SV_Target {
    uint width, height;
    ui.GetDimensions(width, height);
    const int right = int(width) - 3;
    const int bottom = int(height) - 3;
    const float covered = min(min(ui.Load(int3(2, 2, 0)).a, ui.Load(int3(right, 2, 0)).a),
                              min(ui.Load(int3(2, bottom, 0)).a, ui.Load(int3(right, bottom, 0)).a));
    return covered > 1.0 / 64.0 ? 1u : 0u;
}
