#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RK_PRIM_POINT  0
#define RK_PRIM_LINE   1
#define RK_PRIM_CIRCLE 2
#define RK_PRIM_ARC    3

#define RK_MIRROR_NONE    0
#define RK_MIRROR_X_COORD 1
#define RK_MIRROR_Y_COORD 2

#define RK_EDGE_RAW       0
#define RK_EDGE_ON_PATH   1
#define RK_EDGE_OUTSIDE   2
#define RK_EDGE_INSIDE    3

#define RK_GAP_NONE       0
#define RK_GAP_TOP_BOTTOM 1
#define RK_GAP_LEFT_RIGHT 2
#define RK_GAP_FOUR_SIDES 3

#define RK_FILE_AUTO      0
#define RK_FILE_COPPER    1
#define RK_FILE_EDGE      2
#define RK_FILE_DRILL     3

typedef struct RkInputFile {
    const char* path_utf8;
    int32_t kind;
} RkInputFile;

typedef struct RkOptions {
    int32_t mirror_axis;
    int32_t isolation_enabled;
    double tool_diameter;
    int32_t isolation_passes;
    double isolation_overlap;
    double simplify_tolerance;
    int32_t drill_as_points;
    int32_t auto_origin;
    int32_t edge_cut_mode;
    double edge_tool_diameter;
    double edge_margin;
    int32_t edge_gap_mode;
    double edge_gap_size;
    double mill_hole_min_diameter;
} RkOptions;

typedef struct RkCuttingParams {
    int32_t copper_spindle;
    double copper_feed;
    double copper_zfeed;
    double copper_r;
    double copper_zcut;
    int32_t edge_spindle;
    double edge_feed;
    double edge_zfeed;
    double edge_r;
    double edge_deep_final;
    double edge_zstep;
    int32_t drill_spindle;
    double drill_feed;
    double drill_r;
    double drill_z;
    int32_t drill_circle;
} RkCuttingParams;

typedef struct RkPrimitive {
    int32_t kind;
    char layer[64];
    double x1;
    double y1;
    double x2;
    double y2;
    double r;
    double start_deg;
    double end_deg;
} RkPrimitive;

typedef struct RkDocument {
    RkPrimitive* primitives;
    size_t count;
    size_t capacity;
    double origin_x;
    double origin_y;
    int32_t has_origin;
    char* warnings_utf8;
} RkDocument;

RkOptions rk_default_options(void);
RkCuttingParams rk_default_cutting_params(void);

int32_t rk_load_file(
    const char* path_utf8,
    RkDocument* out_doc,
    char* err_buf,
    size_t err_buf_len
);

int32_t rk_load_files(
    const char* const* paths_utf8,
    size_t path_count,
    const RkOptions* options,
    RkDocument* out_doc,
    char* err_buf,
    size_t err_buf_len
);

int32_t rk_load_inputs(
    const RkInputFile* inputs,
    size_t input_count,
    const RkOptions* options,
    RkDocument* out_doc,
    char* err_buf,
    size_t err_buf_len
);

void rk_free_document(RkDocument* doc);

int32_t rk_export_nci_files(
    const char* output_dir_utf8,
    const char* ncl_name_utf8,
    const char* const* layers_utf8,
    size_t layer_count,
    const RkCuttingParams* params,
    char* err_buf,
    size_t err_buf_len
);

int32_t rk_export_nci_files_ex(
    const char* output_dir_utf8,
    const char* ncl_name_utf8,
    const char* file_prefix_utf8,
    const char* const* layers_utf8,
    size_t layer_count,
    const RkCuttingParams* params,
    char* err_buf,
    size_t err_buf_len
);

typedef struct RkGbrJobInfo {
    char copper_top[260];
    char copper_bottom[260];
    char profile[260];
    double board_thickness_mm;
    int32_t has_board_thickness;
} RkGbrJobInfo;

int32_t rk_parse_gbrjob(
    const char* path_utf8,
    RkGbrJobInfo* out_info,
    char* err_buf,
    size_t err_buf_len
);

#ifdef __cplusplus
}
#endif
