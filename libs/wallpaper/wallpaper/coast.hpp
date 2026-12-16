// The coastline wallpaper: a far-out view of a still water body and its shore, drawn as
// vectors. The coast, the sand, the water's depth bands and the road are 90-degree shapes on a
// grid whose every corner is rounded by the system's window corner radius (frameRadiusPx), so
// the wallpaper shares the windows' shape. Grass, sand and water sit on three levels; trees
// (stacked concentric circles), street lamps and two buildings stand on the grass, and
// everything casts a shadow by its height. Night swaps the palette and lights the lamps and
// the windows.
//
// A perspective camera (yaw, pitch, roll, field of view; see camera.hpp) looks at it.
//
// Two steps: generate() rolls the geometry for a seed, a size and a camera (deterministic: the
// camera decides how much ground is in view), paint() draws it on any SkCanvas (a raster
// surface, or SkSVGCanvas for a vector file: every shape is projected before drawing, so the
// file holds plain paths). Day/night, the corner radius and the light only affect paint(), so
// they redraw without re-rolling the scene.
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

class SkCanvas;

namespace sw::wallpaper {

struct Params {
    uint64_t seed = 1;
    int width = 2560, height = 1600;  // output pixels
    float radiusPx = 18.f;            // corner radius (Settings > Windows > Frame), output pixels
    bool night = false;               // the dark theme
    float cameraPitchDeg = 42.f;      // 0 = straight down; larger tips the view toward the horizon
    float cameraYawDeg = 20.f;        // heading: 0 looks north (land ahead), 90 east, 180 from the land
    float cameraRollDeg = 0.f;        // turns the picture round the view axis
    float fovDeg = 40.f;              // vertical field of view: 10 = nearly flat, 90 = strong perspective
    float lightAzimuthDeg = 135.f;    // where the light comes from on the map: 0 east, 90 north, 180 west
    float lightElevationDeg = 40.f;   // the light's height above the horizon (lower = longer shadows)
    float contrast = 1.f;             // 1 = the palette as designed; lower = softer, higher = punchier
    float cell = 0.f;                 // grid cell in pixels; 0 = from the size (about min(w, h) / 26)
    bool softShadows = true;          // blurred shadow edges (false for SVG: it drops mask filters)
};

// A boolean cell grid (x across, y down); world origin at the grid's top-left cell corner.
struct Grid {
    int cols = 0, rows = 0;
    std::vector<uint8_t> v;
    bool at(int x, int y) const { return x >= 0 && y >= 0 && x < cols && y < rows && v[size_t(y) * cols + x]; }
    void set(int x, int y, bool b) { if (x >= 0 && y >= 0 && x < cols && y < rows) v[size_t(y) * cols + x] = b; }
};

struct Tree {
    float x, y;      // ground centre, world pixels
    float r;         // base radius
    float h;         // height
    int layers;      // stacked circles
    int tone;        // palette variant 0..2
};

struct Lamp {
    float x, y;      // ground point of the pole
    float h;         // pole height
};

struct Building {
    float x, y, w, d;  // ground footprint (left, top, width, depth)
    float h;           // height
    int floors;        // rows of front windows
    uint64_t lights;   // which windows are lit at night (bit per window)
};

struct Scene {
    Params gen;                    // the params it was generated with (size, seed, cell)
    float cell = 0;                // cell size, world pixels
    float originX = 0, originY = 0;// world position of cell (0, 0)
    std::vector<std::pair<float, float>> view;  // the ground in view (world, convex, with a margin)
    Grid grass, sand;              // land levels (grass inside sand)
    std::vector<Grid> depth;       // water bands, shallowest first (each contains the next's inside)
    std::vector<Grid> meadows;     // lighter grass patches
    std::vector<std::pair<int, int>> road;  // road centre line, cell coordinates, 90-degree turns only
    std::vector<std::vector<std::pair<int, int>>> spurs;  // short drives to the buildings
    std::vector<Tree> trees;
    std::vector<Lamp> lamps;
    std::vector<Building> buildings;
};

Scene generate(const Params &p);
void paint(SkCanvas *canvas, const Scene &scene, const Params &p);

}  // namespace sw::wallpaper
