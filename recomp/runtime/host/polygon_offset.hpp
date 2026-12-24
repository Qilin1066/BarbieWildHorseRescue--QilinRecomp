// A draw's polygon offset from D3D's render states (XDK 5558's numbering):
// D3DRS_ZBIAS (149), or the NV2A's own offset as the simple states set it:
// POLYGONOFFSETZSLOPESCALE (77) and POLYGONOFFSETZOFFSET (78), floats, and
// the enables POINTOFFSETENABLE (79), WIREFRAMEOFFSETENABLE (80) and
// SOLIDOFFSETENABLE (81). Those go to the GPU as they're set, as
// glPolygonOffset's factor and units and its GL_POLYGON_OFFSET_POINT, _LINE
// and _FILL: an offset for polygons only (triangles, quads, the polygon),
// enabled by the one of the three their fill mode (D3DRS_FILLMODE) names.
// The renderer read only ZBias, so a decal or shadow the game lifted off
// its surface with these states drew into it (z-fighting).
#pragma once
#include <bit>
#include <cmath>
#include <cstdint>

namespace qilin::host::polygon_offset {

struct Offset {
    float bias = 0, slope = 0;  // as gfx::DrawCmd's depth_bias, depth_slope
};

// `prim` the D3DPRIMITIVETYPE (1 points, 2-4 lines, 5 on polygons), `fill`
// D3DRS_FILLMODE (0x1B00 point, 0x1B01 wireframe, 0x1B02 solid). A z-bias
// wins, as SetRenderState_ZBias (0x171660) gives the GPU: factor -ZBias/4,
// units -ZBias, for every primitive.
inline Offset for_draw(int32_t zbias, uint32_t slope_scale_bits, uint32_t offset_bits, uint32_t point_on, uint32_t wire_on,
                       uint32_t solid_on, uint32_t fill, uint32_t prim) {
    Offset o;
    if (zbias) {
        o.bias = -float(zbias);
        o.slope = -float(zbias) * 0.25f;
        return o;
    }
    if (prim < 5) return o;
    const uint32_t on = fill == 0x1B00u ? point_on : fill == 0x1B01u ? wire_on : solid_on;
    if (!on) return o;
    const float slope = std::bit_cast<float>(slope_scale_bits), units = std::bit_cast<float>(offset_bits);
    if (std::isfinite(slope)) o.slope = slope;
    if (std::isfinite(units)) o.bias = units;
    return o;
}

}  // namespace qilin::host::polygon_offset
