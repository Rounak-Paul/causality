// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* ca_resolved_style.h — Ca_ResolvedStyle: the merged output of CSS cascade
   resolution for one node. Deliberately dependency-free (only stdint/
   stdbool) so it can be included from both style.h (the resolver) and
   ca_internal.h (Ca_Node's per-node resolved-style cache) without a
   circular include — style.h already depends on ca_internal.h for Ca_Node. */
#pragma once

#include <stdint.h>
#include <stdbool.h>

/* Matches every animatable property in `transition-property: all`. */
#define CA_MOTION_ALL 0x7FFF

/* One resolved timing function: kind is a Ca_Easing value, bezier its control points. */
typedef struct {
    int   kind;
    float bezier[4];
} Ca_EasingDef;

/* Transition and animation lists as written in CSS. Each is a handle into
   the pool of motion_lists.h (0 = the list is empty or was never written);
   a shorter list repeats cyclically against the longest (see ca_motion_store). */
typedef struct {
    uint32_t transition_property;   /* item: Ca_CssPropId, a CA_MOTION_GROUP_*, CA_MOTION_ALL or 0 = none */
    uint32_t transition_duration;
    uint32_t transition_delay;
    uint32_t transition_timing;
    float    stretch;               /* transition-stretch */

    uint32_t anim_name;             /* item: ca_css_name_hash of the @keyframes name; 0 = none */
    uint32_t anim_duration;
    uint32_t anim_delay;
    uint32_t anim_timing;
    uint32_t anim_iterations;
    uint32_t anim_direction;
    uint32_t anim_fill;
    uint32_t anim_play_state;
} Ca_MotionLists;

/* Transition-property groups: shorthand names that cover several animatable properties. */
enum {
    CA_MOTION_GROUP_PADDING      = -1,
    CA_MOTION_GROUP_MARGIN       = -2,
    CA_MOTION_GROUP_BORDER       = -3,
    CA_MOTION_GROUP_BORDER_COLOR = -4,
    CA_MOTION_GROUP_BORDER_WIDTH = -5,
    CA_MOTION_GROUP_BACKGROUND   = -6,
};

typedef struct {
    uint64_t set_mask;    /* bitmask of which CA_CSS_PROP_* (low 64) were set by CSS */
    uint64_t set_mask2;   /* bitmask for props 64..127 */
    uint64_t set_mask3;   /* bitmask for props 128..191 */

    /* Sizing */
    float    width, height;
    bool     width_pct, height_pct;   /* true when value is a percentage */
    float    min_width, max_width, min_height, max_height;
    float    left, right, top, bottom;
    bool     left_pct, right_pct, top_pct, bottom_pct;
    int      position;
    /* Spacing */
    float    padding[4];     /* top, right, bottom, left */
    float    margin[4];
    float    gap, row_gap, column_gap;
    float    translate_x, translate_y;
    /* Visual */
    float    border_radius;
    float    border_radius_tl, border_radius_tr, border_radius_br, border_radius_bl;
    float    opacity;
    /* Typography */
    float    font_size;
    float    line_height;
    float    letter_spacing;
    float    word_spacing;
    bool     font_bold;
    /* Flex */
    float    flex_grow, flex_shrink;
    float    flex_basis;
    int      flex_order;
    /* Colors */
    uint32_t background_color;
    uint32_t color;
    /* Layout keywords */
    int      display;
    int      flex_direction;
    int      flex_wrap;
    int      align_items;
    int      align_self;
    int      align_content;
    int      justify_content;
    int      justify_self;
    int      overflow_x, overflow_y;
    int      text_align;
    int      text_decoration;   /* CA_TEXT_DECORATION_* line flags */
    int      text_decoration_style; /* CA_TEXT_DECORATION_STYLE_* */
    uint32_t text_decoration_color; /* RRGGBBAA; 0 = currentColor */
    int      text_transform;
    int      white_space;
    int      font_weight;
    int      font_style;
    int      visibility;
    int      cursor;
    int      pointer_events;
    int      text_overflow;
    int      user_select;
    int      scroll_behavior;
    int      box_sizing;
    /* Motion: transition and animation lists as written in CSS. Each
       property is its own comma list; a shorter list repeats cyclically
       against the longest (see ca_motion_store). */
    Ca_MotionLists motion;
    /* Border — uniform */
    float    border_width;
    uint32_t border_color;
    int      border_style;
    /* Border — per-side (using submodule short-name convention) */
    float    border_top_w, border_right_w, border_bottom_w, border_left_w;
    uint32_t border_top_c, border_right_c, border_bottom_c, border_left_c;
    int      border_top_style, border_right_style, border_bottom_style, border_left_style;
    /* Outline */
    float    outline_width;
    uint32_t outline_color;
    int      outline_style;
    float    outline_offset;
    float        glow_radius;
    uint32_t     glow_color;
    /* Box shadow */
    float    shadow_offset_x, shadow_offset_y;
    float    shadow_blur;
    uint32_t shadow_color;
    bool     shadow_inset;
    /* Z-index */
    int      z_index;
    /* Text wrapping */
    int      text_wrap;
    /* Aspect ratio */
    float    aspect_ratio;
    /* Gradient background */
    uint8_t  gradient_type;    /* CA_DRAW_MODE_LINEAR_GRAD / CA_DRAW_MODE_RADIAL_GRAD, 0=none */
    uint32_t gradient_color2;  /* end color stop (RRGGBBAA) */
    float    gradient_angle;   /* degrees for linear-gradient */
    float    gradient_cx, gradient_cy; /* radial center 0..1 */
    float    scrollbar_width;
    uint32_t scrollbar_track_color;
    uint32_t scrollbar_thumb_color;
    uint32_t scrollbar_thumb_active_color;
    float    scrollbar_radius;
    float    scrollbar_track_border_width;
    uint32_t scrollbar_track_border_top_color;
    uint32_t scrollbar_track_border_right_color;
    uint32_t scrollbar_track_border_bottom_color;
    uint32_t scrollbar_track_border_left_color;
    float    scrollbar_thumb_border_width;
    uint32_t scrollbar_thumb_border_top_color;
    uint32_t scrollbar_thumb_border_right_color;
    uint32_t scrollbar_thumb_border_bottom_color;
    uint32_t scrollbar_thumb_border_left_color;
    /* Backdrop filter */
    float    backdrop_blur;
    uint32_t mask_image;      /* mask handle (mask.h), 0 = none */
    uint32_t backdrop_cutout; /* cutout handle (mask.h), 0 = none */
    uint32_t ambient_light;   /* ambient handle (mask.h), 0 = none */
} Ca_ResolvedStyle;
