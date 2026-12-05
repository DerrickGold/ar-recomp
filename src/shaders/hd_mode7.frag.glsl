#version 450

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D packet;
layout(set = 2, binding = 1) uniform sampler2D artwork;
layout(std140, set = 3, binding = 0) uniform Mode7Context {
    vec4 extent; // overlay width, height, scale, number of captured rows
    vec4 canvas; // fixed-point origin, then fixed-point extent
    vec4 art;    // texture width and height, native-art replacement flag, wrap flag
} settings;

// Layout and bit fields from snesrecomp/runner/mode7_packet.h.
const uint kVramWords = 16384u;
const uint kLineWords = 144u;
const uint kPaletteOffset = 16u;
const uint kMain = 1u << 17;
const uint kSub = 1u << 18;
const uint kClip = 1u << 19;
const uint kMainMath = 1u << 20;
const uint kBgMath = 1u << 21;
const uint kSubBackdrop = 1u << 22;

uint word(uint index) {
    uvec4 lanes = uvec4(round(texelFetch(packet, ivec2(index & 255u, index >> 8), 0) * 255.0));
    return lanes.x | (lanes.y << 8) | (lanes.z << 16) | (lanes.w << 24);
}

uint vram(uint index) {
    return (word(index >> 1) >> ((index & 1u) * 16u)) & 65535u;
}

uint texel(uvec2 point, uint flags) {
    uint tile = 0u;
    if ((flags & 8u) != 0u && (point.x | point.y) > 0x3ffffu) {
        if ((flags & 16u) == 0u) return 0u;
    } else {
        tile = vram(((point.y >> 11) & 127u) * 128u + ((point.x >> 11) & 127u)) & 255u;
    }
    return vram(tile * 64u + ((point.y >> 8) & 7u) * 8u + ((point.x >> 8) & 7u)) >> 8;
}

ivec3 unpack(uint color) {
    return ivec3(uvec3(color, color >> 5, color >> 10) & 31u);
}

ivec3 expand(ivec3 color) { return (color << 3) | (color >> 2); }

ivec3 colorMath(ivec3 first, ivec3 second, uint flags, bool halfColor, int maximum) {
    ivec3 result = (flags & 128u) != 0u ? first - second : first + second;
    if (halfColor) result /= 2;
    return clamp(result, ivec3(0), ivec3(maximum));
}

ivec3 nativeColor(uint flags, uint control, uint colors, uint fixedAndBrightness,
                  uint bg, bool mainBG, bool subBG) {
    bool addSub = (flags & 32u) != 0u;
    bool useSub = addSub && (subBG || (control & kSubBackdrop) == 0u);
    bool math = (control & (mainBG ? kBgMath : kMainMath)) != 0u;
    ivec3 rgb = (control & kClip) != 0u ? ivec3(0) : unpack(mainBG ? bg : colors);
    if (math) {
        ivec3 other = unpack(useSub ? (subBG ? bg : colors >> 16) : fixedAndBrightness);
        rgb = colorMath(rgb, other, flags, (flags & 64u) != 0u && (useSub || !addSub), 31);
    }
    return expand(rgb) * int(fixedAndBrightness >> 16) / 15;
}

uvec2 samplePoint(uvec2 center, ivec2 stepX, ivec2 stepY, ivec2 subpixel, int scale, uint flags) {
    int size = 2 * scale;
    ivec2 fraction = 2 * subpixel + 1 - ivec2((flags & 2u) != 0u ? size : 0,
                                              (flags & 4u) != 0u ? size : 0);
    return center + uvec2((stepX * fraction.x + stepY * fraction.y) / size);
}

bool artCoordinate(uvec2 point, out uvec2 local) {
    if (settings.art.w != 0.0) point &= 0x3ffffu;
    local = point - uvec2(settings.canvas.xy);
    return all(lessThan(local, uvec2(settings.canvas.zw)));
}

vec4 artColor(uint flags, uint control, uint colors, uint fixedAndBrightness,
             uvec2 center, uvec2 point) {
    uvec2 local, centerLocal;
    bool covered = artCoordinate(point, local);
    if (!covered && !artCoordinate(center, centerLocal)) return vec4(0.0);
    ivec4 artRGBA = ivec4(0);
    if (covered) {
        uvec2 texelIndex = local * uvec2(settings.art.xy) / uvec2(settings.canvas.zw);
        artRGBA = ivec4(round(texelFetch(artwork, ivec2(texelIndex), 0) * 255.0));
    }
    ivec3 under = ivec3(0);
    if (artRGBA.a != 255)
        under = nativeColor(flags, control, colors, fixedAndBrightness, 0u, false, false);
    if (artRGBA.a == 0) return vec4(vec3(under) / 255.0, 1.0);
    bool mainBG = (control & kMain) != 0u, subBG = (control & kSub) != 0u;
    bool addSub = (flags & 32u) != 0u;
    bool useSub = addSub && (subBG || (control & kSubBackdrop) == 0u);
    bool math = (control & (mainBG ? kBgMath : kMainMath)) != 0u;
    ivec3 rgb;
    if (!mainBG && !(math && useSub && subBG)) {
        rgb = nativeColor(flags, control, colors, fixedAndBrightness, 0u, false, false);
    } else {
        rgb = (control & kClip) != 0u ? ivec3(0) : mainBG ? artRGBA.rgb : expand(unpack(colors));
        if (math) {
            ivec3 other = useSub && subBG ? artRGBA.rgb :
                expand(unpack(useSub ? colors >> 16 : fixedAndBrightness));
            rgb = colorMath(rgb, other, flags, (flags & 64u) != 0u && (useSub || !addSub), 255);
        }
        rgb = rgb * int(fixedAndBrightness >> 16) / 15;
    }
    if (artRGBA.a != 255) rgb = (rgb * artRGBA.a + under * (255 - artRGBA.a) + 127) / 255;
    return vec4(vec3(rgb) / 255.0, 1.0);
}

void main() {
    o_color = vec4(0.0);
    if (settings.extent.z == 0.0) return;
    ivec2 pixel = ivec2(v_uv * settings.extent.xy) * (settings.art.z == 0.0 ? 2 : 1);
    int scale = int(settings.extent.z);
    ivec2 cell = pixel / scale;
    if (cell.y >= int(settings.extent.w)) return;
    uint line = kVramWords + uint(cell.y) * kLineWords;
    uint flags = word(line);
    if ((flags & 1u) == 0u) return;
    uint x = uint(cell.x), first = word(line + 11u), end = word(line + 12u);
    uint control, colors;
    if (x >= first && x < end) {
        uint address = word(line + 13u) + (x - first) * 2u;
        control = word(address);
        colors = word(address + 1u);
    } else {
        if ((flags & 256u) == 0u) return;
        uint origin = word(line + 10u);
        if (x < origin || x >= origin + 256u) return;
        control = word(line + 8u) | (x - origin);
        colors = word(line + 9u);
    }
    if ((control & (1u << 16)) == 0u) return;
    uint fixedAndBrightness = word(line + 1u);
    int sourceX = int(control << 16) >> 16;
    ivec2 stepX = ivec2(word(line + 4u), word(line + 5u));
    ivec2 stepY = ivec2(word(line + 6u), word(line + 7u));
    uvec2 center = uvec2(word(line + 2u), word(line + 3u)) + uvec2(stepX * sourceX);
    ivec2 subpixel = pixel % scale;
    if (settings.art.z != 0.0) {
        o_color = artColor(flags, control, colors, fixedAndBrightness, center,
            samplePoint(center, stepX, stepY, subpixel, scale, flags));
        return;
    }
    ivec2 quadrant = subpixel & ivec2(~1);
    ivec3 sum = ivec3(0);
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
        uint index = texel(samplePoint(center, stepX, stepY, quadrant + ivec2(x, y), scale, flags), flags);
        uint bg = (word(line + kPaletteOffset + (index >> 1)) >> ((index & 1u) * 16u)) & 65535u;
        sum += nativeColor(flags, control, colors, fixedAndBrightness, bg,
            index != 0u && (control & kMain) != 0u, index != 0u && (control & kSub) != 0u);
    }
    o_color = vec4(vec3(sum / 4) / 255.0, 1.0);
}
