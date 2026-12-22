// Content-stream interpreter (M1: immediate mode onto a Canvas; the display list comes with M3).
#pragma once
#include "../doc/document.hpp"
#include "../render/raster.hpp"

namespace parrocha {

struct RenderStats {
    u64 ops = 0, fills = 0, strokes = 0, clips = 0, forms = 0, skipped = 0, images = 0;
};

// Draws the page into `cv` (already sized). `base` maps default user space to device pixels.
Result<RenderStats> draw_page(Document &doc, const PageInfo &page, const Mat &base, Canvas &cv);
// Tile render path (PARROCHA_TILES=1): `cv` must have logical page dimensions and a storage viewport
// (Canvas::view_x0/view_y0/view_w/view_h); replays only the plan ops that can touch the viewport, or
// interprets the page directly for unretainable content. Output equals the crop of a full-page draw.
Result<RenderStats> draw_page_tile(Document &doc, const PageInfo &page, const Mat &base, Canvas &cv);

// Counters for the retained-plan path (PARROCHA_RETAIN=1): how many page draws replayed a retained plan
// (skipping lex+interpret) and how many went through interpretation. Exposed for tests and tracing.
u64 plan_replay_count();
u64 plan_interpret_count();

}  // namespace parrocha
