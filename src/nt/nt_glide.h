// SPDX-License-Identifier: GPL-2.0-or-later
// What GLIDE2X.DLL of NeoXP (tools/nt_glide_driver.cpp) asks of
// \Device\NeoGlide (nt_glide.cpp). Both are built with this file; addresses
// are the program's.
#pragma once
#include "../win98_glide_exports.h"
namespace NeoGlide
{
constexpr unsigned Code = 0x80002004u;    // the one question: a CallBlock; the answer of its function
constexpr unsigned Capacity = 2048;       // calls that wait
constexpr unsigned VertexWords = 15, MostVertices = 64, TextureWords = 5;
constexpr unsigned DataWords = Capacity * 3 * VertexWords;    // what their pointers lead to
struct Command { unsigned ordinal, args[7]; };
struct CallBlock { unsigned commands, count, ordinal, arguments; };    // ordinal 0: only what waited
// Modes of the screen by GR_RESOLUTION_, all but 1600 by 1200, which the
// display driver does not have.
struct Resolution { unsigned number, width, height; };
constexpr Resolution Resolutions[] = {{0, 320, 200}, {1, 320, 240}, {2, 400, 256}, {3, 512, 384}, {4, 640, 200},
                                      {5, 640, 350}, {6, 640, 400}, {7, 640, 480}, {8, 800, 600}, {9, 960, 720},
                                      {10, 856, 480}, {11, 512, 256}, {12, 1024, 768}, {13, 1280, 1024}, {15, 400, 300}};
constexpr unsigned ArgumentWords(unsigned ordinal)
{
    for (const auto &entry : Win98Glide::Exports)
        if (entry.ordinal == ordinal)
            return entry.argument_bytes / 4;
    return 0;
}
// How a call can wait in the list: its answer is nothing, and what it points
// to is known and goes along.
enum class Wait { No, Values, Vertices, Polygon, Indexed, Texture };
constexpr Wait Waits(unsigned ordinal)
{
    using namespace Win98Glide;
    switch (ordinal)
    {
    case grAlphaBlendFunction: case grAlphaCombine: case grAlphaControlsITRGBLighting: case grAlphaTestFunction:
    case grAlphaTestReferenceValue: case grBufferClear: case grChromakeyMode: case grChromakeyValue: case grClipWindow:
    case grColorCombine: case grColorMask: case grConstantColorValue4: case grConstantColorValue: case grCullMode:
    case grDepthBiasLevel: case grDepthBufferFunction: case grDepthBufferMode: case grDepthMask: case grDisableAllEffects:
    case grDitherMode: case grFogColorValue: case grFogMode: case grHints: case grRenderBuffer: case grTexClampMode:
    case grTexCombine: case grTexCombineFunction: case grTexDetailControl: case grTexFilterMode: case grTexLodBiasValue:
    case grTexMipMapMode: case grTexNCCTable: case guAlphaSource: case guColorCombineFunction: case guTexCombineFunction:
        return Wait::Values;
    case grDrawLine: case grDrawPoint: case grDrawTriangle: case guDrawTriangleWithClip: return Wait::Vertices;
    case grDrawPolygonVertexList: case grDrawPlanarPolygonVertexList: return Wait::Polygon;
    case grDrawPolygon: case grDrawPlanarPolygon: return Wait::Indexed;    // waits as grDrawPolygonVertexList
    case grTexSource: return Wait::Texture;
    default: return Wait::No;
    }
}
} // namespace NeoGlide
