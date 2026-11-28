// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* style.c — CSS style resolution, specificity calculation, and cascade */
#include "style.h"

#include <math.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

static const char CA_SYSTEM_STYLES_CSS[] =
    ":root {"
    "  --ca-bg-void: #242424; --ca-bg-base: #0d0d0d; --ca-bg-elevated: #191919;"
    "  --ca-bg-surface: #272727; --ca-bg-overlay: #444444; --ca-separator: #363636;"
    "  --ca-text-bright: #d9d9d9; --ca-text-medium: #bebebe; --ca-text-muted: #989898; --ca-text-dim: #7c7c7c;"
    "  --ca-accent: #999999; --ca-on-accent: #0d0d0d;"
    "  --ca-success: #80b380; --ca-warning: #ccb366; --ca-danger: #cc6666; --ca-on-danger: #0d0d0d;"
    "}"
    "hr { background: var(--ca-bg-surface); }"
    "select { background: var(--ca-bg-base); }"
    "tab { padding: 0px 8px; text-align: center; color: var(--ca-text-dim); }"
    "tab.active { background: var(--ca-bg-overlay); color: var(--ca-text-bright); }"
    ".ca-titlebar { padding: 0px 8px; background: var(--ca-bg-elevated); color: var(--ca-text-bright); border-bottom-width: 1px; border-bottom-color: var(--ca-separator); }"
    ".ca-titlebar-menu { height: 100%; align-items: center; background: transparent; }"
    ".ca-titlebar-menu-item { height: 100%; padding: 0px 10px; align-items: center; color: var(--ca-text-muted); background: transparent; font-size: 13px; }"
    ".ca-titlebar-menu-item:hover { background: var(--ca-bg-surface); color: var(--ca-text-bright); }"
    ".ca-titlebar-drag { height: 100%; align-items: center; justify-content: center; background: transparent; }"
    ".ca-titlebar-title { color: var(--ca-text-medium); font-size: 13px; font-weight: bold; text-align: center; }"
    ".ca-titlebar-controls { height: 100%; gap: 2px; align-items: center; }"
    ".ca-titlebar-control { width: 32px; height: 24px; color: var(--ca-text-muted); background: transparent; border-width: 0px; border-radius: 3px; font-size: 12px; text-align: center; }"
    ".ca-titlebar-control:hover { background: var(--ca-bg-surface); color: var(--ca-text-bright); }"
    ".ca-titlebar-close:hover { background: var(--ca-danger); color: var(--ca-on-danger); }"
    ".ca-menubar-popup { background: var(--ca-bg-elevated); color: var(--ca-text-bright); border-radius: 4px; }"
    ".ca-overlay-hover { background: var(--ca-bg-surface); border-radius: 3px; }"
    ".ca-overlay-selected { background: var(--ca-bg-overlay); color: var(--ca-text-bright); }"
    ".ca-ng-canvas { background: var(--ca-bg-void); }"
    ".ca-ng-grid { background: var(--ca-bg-surface); }"
    ".ca-ng-grid.major { background: var(--ca-separator); }"
    ".ca-ng-node { background: var(--ca-bg-elevated); border-color: var(--ca-separator); shadow-color: rgba(0, 0, 0, 0.45); }"
    ".ca-ng-node:hover { border-color: var(--ca-text-dim); }"
    ".ca-ng-node.selected { border-color: var(--ca-accent); }"
    ".ca-ng-header-fill { background: var(--ca-bg-surface); }"
    ".ca-ng-title { color: var(--ca-text-bright); }"
    ".ca-ng-title-stub { background: var(--ca-text-muted); }"
    ".ca-ng-pin { background: var(--ca-text-medium); }"
    ".ca-ng-pin.open { background: transparent; border-color: var(--ca-text-medium); }"
    ".ca-ng-pin.target { background: var(--ca-accent); border-color: var(--ca-accent); }"
    ".ca-ng-pin-hit { background: transparent; }"
    ".ca-ng-badge { color: var(--ca-text-muted); }"
    ".ca-ng-link { background: var(--ca-accent); }"
    ".ca-ng-box { background: transparent; border-color: var(--ca-accent); }"
    ".ca-ng-pin-label { color: var(--ca-text-medium); }"
    ".ca-ng-pin-stub { background: var(--ca-text-dim); }"
    ".ca-ng-separator { background: var(--ca-separator); }"
    ".ca-ng-wire { background: var(--ca-text-muted); }"
    ".ca-ng-wire.dimmed { opacity: 0.3; }"
    ".ca-dock-root { flex-grow: 1; width: 100%; height: 100%; overflow: hidden; }"
    ".ca-dock-host { flex-grow: 1; width: 100%; height: 100%; background: var(--ca-bg-base); overflow: hidden; }"
    ".ca-dock-group { flex-grow: 1; min-width: 0px; min-height: 0px; background: var(--ca-bg-base); overflow: hidden; }"
    ".ca-dock-tabs { width: 100%; height: 28px; flex-shrink: 0; gap: 2px; padding: 2px 2px 0px 2px; align-items: stretch; background: var(--ca-bg-elevated); overflow: hidden; }"
    ".ca-dock-tab { padding: 0px 10px; color: var(--ca-text-dim); border-top-left-radius: 4px; border-top-right-radius: 4px; }"
    ".ca-dock-tab:hover { color: var(--ca-text-bright); background: var(--ca-bg-surface); }"
    ".ca-dock-tab.active, .ca-dock-tab.active:hover { color: var(--ca-text-bright); background: var(--ca-bg-base); }"
    ".ca-dock-content { flex-grow: 1; width: 100%; overflow: hidden; }"
    ".ca-fb { width: 100%; height: 100%; padding: 12px; gap: 8px; background: var(--ca-bg-void); }"
    ".ca-fb-bar { width: 100%; gap: 6px; align-items: center; flex-shrink: 0; }"
    ".ca-fb-path { flex-grow: 1; flex-basis: 1px; min-width: 0px; }"
    ".ca-fb-icon { width: 30px; height: 28px; padding: 0px; flex-shrink: 0; text-align: center; color: var(--ca-text-medium); background: var(--ca-bg-surface); }"
    ".ca-fb-icon:hover { color: var(--ca-text-bright); background: var(--ca-bg-overlay); }"
    ".ca-fb-button { height: 28px; padding: 0px 14px; flex-shrink: 0; color: var(--ca-text-bright); background: var(--ca-bg-surface); }"
    ".ca-fb-button:hover { background: var(--ca-bg-overlay); }"
    ".ca-fb-button.ca-fb-primary { color: var(--ca-on-accent); background: var(--ca-accent); }"
    ".ca-fb-list { width: 100%; flex-grow: 1; flex-basis: 1px; min-height: 0px; overflow-y: auto; gap: 0px; background: var(--ca-bg-base); border-width: 1px; border-color: var(--ca-separator); border-radius: 4px; }"
    ".ca-fb-row { width: 100%; height: 26px; flex-shrink: 0; padding: 4px 10px; gap: 8px; justify-content: space-between; background: transparent; }"
    ".ca-fb-row:hover { background: var(--ca-bg-surface); }"
    ".ca-fb-row.selected { background: var(--ca-bg-overlay); }"
    ".ca-fb-label { color: var(--ca-text-bright); }"
    ".ca-fb-muted { color: var(--ca-text-muted); }"
    ".ca-fb-footer { width: 100%; height: 40px; flex-shrink: 0; gap: 8px; align-items: center; }"
    ".ca-fb-summary { flex-grow: 1; flex-basis: 1px; min-width: 0px; color: var(--ca-text-muted); font-size: 12px; }"
    ".ca-dock-group.ca-dock-empty { background: var(--ca-bg-void); }"
    ".ca-dock-panel { flex-grow: 1; width: 100%; height: 100%; overflow: hidden; }"
    ".ca-dock-overlay { background: transparent; }"
    ".ca-dock-target { background: var(--ca-bg-elevated); border: 1px solid var(--ca-separator); border-radius: 6px; opacity: 0.96; }"
    ".ca-dock-target.hot { background: var(--ca-bg-surface); border: 1px solid var(--ca-accent); }"
    ".ca-dock-target-glyph { background: var(--ca-text-dim); border-radius: 2px; }"
    ".ca-dock-target-glyph.hot { background: var(--ca-accent); }"
    ".ca-dock-preview { background: var(--ca-accent); opacity: 0.28; border: 1px solid var(--ca-accent); border-radius: 6px; }";

Ca_Stylesheet *ca_style_create_system_stylesheet(void)
{
    return ca_css_parse(CA_SYSTEM_STYLES_CSS);
}

/* ============================================================
   ELEMENT TYPE NAMES
   ============================================================ */

static const char *s_elem_names[CA_ELEM_COUNT] = {
    [CA_ELEM_DIV]       = "div",
    [CA_ELEM_TEXT]      = "text",
    [CA_ELEM_BUTTON]    = "button",
    [CA_ELEM_INPUT]     = "input",
    [CA_ELEM_H1]        = "h1",
    [CA_ELEM_H2]        = "h2",
    [CA_ELEM_H3]        = "h3",
    [CA_ELEM_H4]        = "h4",
    [CA_ELEM_H5]        = "h5",
    [CA_ELEM_H6]        = "h6",
    [CA_ELEM_HR]        = "hr",
    [CA_ELEM_SPACER]    = "spacer",
    [CA_ELEM_LIST]      = "list",
    [CA_ELEM_LI]        = "li",
    [CA_ELEM_CHECKBOX]  = "checkbox",
    [CA_ELEM_RADIO]     = "radio",
    [CA_ELEM_SLIDER]    = "slider",
    [CA_ELEM_TOGGLE]    = "toggle",
    [CA_ELEM_PROGRESS]  = "progress",
    [CA_ELEM_SELECT]    = "select",
    [CA_ELEM_TABBAR]    = "tabbar",
    [CA_ELEM_TAB]       = "tab",
    [CA_ELEM_TREE]      = "tree",
    [CA_ELEM_TREENODE]  = "treenode",
    [CA_ELEM_TABLE]     = "table",
    [CA_ELEM_TABLE_ROW] = "tr",
    [CA_ELEM_TABLE_CELL]= "td",
    [CA_ELEM_TOOLTIP]   = "tooltip",
    [CA_ELEM_CTXMENU]   = "contextmenu",
    [CA_ELEM_MODAL]     = "modal",
    [CA_ELEM_SPLITTER]  = "splitter",
    [CA_ELEM_IMAGE]     = "image",
    [CA_ELEM_COLOR_PICKER] = "colorpicker",
};

const char *ca_elem_type_name(Ca_ElementType type)
{
    if (type >= 0 && type < CA_ELEM_COUNT)
        return s_elem_names[type];
    return "";
}

/* ============================================================
   CLASS MATCHING HELPERS
   ============================================================ */

/* Check if node's space-separated class string contains a given class */
static bool has_class(const char *class_str, const char *cls)
{
    if (!class_str || !cls || cls[0] == '\0') return false;

    int cls_len = (int)strlen(cls);
    const char *p = class_str;

    while (*p) {
        /* Skip whitespace */
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        /* Find end of current token */
        const char *start = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        int token_len = (int)(p - start);

        if (token_len == cls_len && strncmp(start, cls, cls_len) == 0)
            return true;
    }
    return false;
}

/* ============================================================
   POSITION-DEPENDENT SELECTOR CLASSIFICATION (parse-time, once)
   ============================================================
   See the position-dependent selector classification notes in css.h.
   Called once from ca_css_parse() after all rules are parsed. */

static bool pseudo_is_structural(Ca_CssPseudoKind kind)
{
    switch (kind) {
        case CA_CSS_PSEUDO_FIRST_CHILD:
        case CA_CSS_PSEUDO_LAST_CHILD:
        case CA_CSS_PSEUDO_ONLY_CHILD:
        case CA_CSS_PSEUDO_FIRST_OF_TYPE:
        case CA_CSS_PSEUDO_LAST_OF_TYPE:
        case CA_CSS_PSEUDO_NTH_CHILD:
        case CA_CSS_PSEUDO_NTH_LAST_CHILD:
        case CA_CSS_PSEUDO_EMPTY:
            return true;
        case CA_CSS_PSEUDO_ROOT:
            /* NOT structural despite being a "positional" pseudo-class in
               spirit: :root matches exactly one specific node (the node
               with no parent) and nothing else ever can, for that node's
               entire lifetime. It never flips for a fixed node the way
               :first-child/:nth-child do as siblings are added/removed —
               so caching a :root rule's contribution is exactly as safe
               as caching any plain class selector. This one is common
               (virtually every stylesheet has a :root {} for CSS custom
               properties, see ROOT_VARS_CSS in ed_style.c) and previously
               being misclassified as structural-with-no-class defeated the
               entire per-node cache stylesheet-wide via
               pos_dep_classless_selector_exists — a real bug, not a
               theoretical one. */
            return false;
        case CA_CSS_PSEUDO_NOT:
            /* :not(:first-child) etc. is itself structural. */
            return false; /* not_pseudo checked separately by caller */
        default:
            return false;
    }
}

static void stylesheet_add_pos_dep_class(Ca_Stylesheet *ss, const char *cls)
{
    if (!cls || !cls[0]) return;
    for (int i = 0; i < ss->pos_dep_class_count; i++)
        if (strncmp(ss->pos_dep_classes[i], cls, CA_CSS_CLASS_NAME_MAX) == 0)
            return; /* already recorded */
    char entry[CA_CSS_CLASS_NAME_MAX] = {0};
    snprintf(entry, sizeof(entry), "%s", cls);
    if (!ca_dyn_array_push(&ss->pos_dep_class_storage, entry)) {
        ss->pos_dep_classless_selector_exists = true;
        return;
    }
    ss->pos_dep_classes = ss->pos_dep_class_storage.data;
    ss->pos_dep_class_count = (int)ss->pos_dep_class_storage.count;
}

/* Scans every rule's selectors for structural pseudo-classes or multi-part
   (combinator) chains and records which classes make a node "unsafe to
   cache" — see the per-node fast path in apply_css(). */
void ca_style_classify_position_dependent(Ca_Stylesheet *ss)
{
    if (!ss) return;
    ca_dyn_array_clear(&ss->pos_dep_class_storage);
    ss->pos_dep_classes = NULL;
    ss->pos_dep_class_count = 0;
    ss->pos_dep_classless_selector_exists = false;

    for (int r = 0; r < ss->rule_count; r++) {
        Ca_CssRule *rule = &ss->rules[r];
        for (int s = 0; s < rule->selector_count; s++) {
            Ca_CssSelector *sel = &rule->selectors[s];
            if (sel->part_count == 0) continue;

            /* Any combinator chain (part_count > 1) makes the match depend
               on ancestor/sibling nodes outside this node's own state. */
            bool position_dependent = sel->part_count > 1;

            const Ca_CssSimpleSel *subject = &sel->parts[sel->part_count - 1];
            for (int ps = 0; ps < subject->pseudo_count && !position_dependent; ps++) {
                const Ca_CssPseudo *pc = &subject->pseudos[ps];
                if (pseudo_is_structural(pc->kind))
                    position_dependent = true;
                else if (pc->kind == CA_CSS_PSEUDO_NOT && pseudo_is_structural(pc->not_pseudo))
                    position_dependent = true;
            }
            if (!position_dependent) continue;

            if (subject->class_count == 0) {
                /* Bare element/id/pseudo subject — can't name a class to
                   quarantine, so disable caching stylesheet-wide. Matches
                   ed_style.c's actual usage today (all structural rules
                   target a specific class), so this is a safety net for
                   future CSS, not a path expected to trigger currently. */
                ss->pos_dep_classless_selector_exists = true;
                continue;
            }
            for (int c = 0; c < subject->class_count; c++)
                stylesheet_add_pos_dep_class(ss, subject->classes[c]);
        }
    }
}

bool ca_style_node_is_cacheable(const Ca_Stylesheet *ss, const char *classes)
{
    if (!ss) return true;
    if (ss->pos_dep_classless_selector_exists) return false;
    for (int i = 0; i < ss->pos_dep_class_count; i++)
        if (has_class(classes, ss->pos_dep_classes[i]))
            return false;
    return true;
}

/* ============================================================
   PSEUDO-CLASS STATE QUERIES
   ============================================================ */

static bool node_is_hovered(Ca_Node *n)
{
    /* CSS spec: :hover matches the hovered element AND all of its ancestors.
       Walk up from window->hovered_node looking for n. */
    if (!n || !n->window) return false;
    Ca_Node *h = n->window->hovered_node;
    while (h) { if (h == n) return true; h = h->parent; }
    return false;
}
static bool node_is_focused(Ca_Node *n)
{
    return n && n->window && n->window->focused_node == n;
}
static bool node_is_focus_within(Ca_Node *n)
{
    if (!n || !n->window) return false;
    Ca_Node *f = n->window->focused_node;
    while (f) { if (f == n) return true; f = f->parent; }
    return false;
}
static bool node_is_active(Ca_Node *n)
{
    /* CSS spec: :active matches the activated element and its ancestors.
       Approximated here as the drag-target chain. */
    if (!n || !n->window) return false;
    Ca_Node *d = n->window->drag_node;
    while (d) { if (d == n) return true; d = d->parent; }
    return false;
}
static bool node_is_disabled(Ca_Node *n)
{
    return n && n->desc.disabled;
}

/* Returns 1-based child index, or 0 if no parent. */
static int node_child_index(Ca_Node *n)
{
    if (!n || !n->parent) return 0;
    for (uint32_t i = 0; i < n->parent->child_count; ++i) {
        if (n->parent->children[i] == n) return (int)(i + 1);
    }
    return 0;
}
static int node_sibling_count(Ca_Node *n)
{
    if (!n || !n->parent) return 1;
    return (int)n->parent->child_count;
}

/* :nth-child(An+B) match for a 1-based index. */
static bool nth_matches(int idx, int a, int b)
{
    if (idx <= 0) return false;
    if (a == 0) return idx == b;
    int diff = idx - b;
    if ((diff % a) != 0) return false;
    return (diff / a) >= 0;
}

/* Forward decl for :not(simple) handling. */
static bool match_pseudo(const Ca_CssPseudo *ps,
                         Ca_Node *node,
                         Ca_ElementType elem_type);

static bool match_pseudo(const Ca_CssPseudo *ps,
                         Ca_Node *node,
                         Ca_ElementType elem_type)
{
    switch (ps->kind) {
        case CA_CSS_PSEUDO_NONE:         return true;
        case CA_CSS_PSEUDO_HOVER:        return node_is_hovered(node);
        case CA_CSS_PSEUDO_ACTIVE:       return node_is_active(node);
        case CA_CSS_PSEUDO_FOCUS:        return node_is_focused(node);
        case CA_CSS_PSEUDO_FOCUS_WITHIN: return node_is_focus_within(node);
        case CA_CSS_PSEUDO_DISABLED:     return node_is_disabled(node);
        case CA_CSS_PSEUDO_ENABLED:      return !node_is_disabled(node);
        case CA_CSS_PSEUDO_CHECKED:
            /* Widget-specific. Without dragging widget headers into style.c
               we expose this through a single bit on Ca_NodeDesc later;
               for now default to false. */
            return false;
        case CA_CSS_PSEUDO_FIRST_CHILD:  return node_child_index(node) == 1;
        case CA_CSS_PSEUDO_LAST_CHILD:
            return node_child_index(node) == node_sibling_count(node) &&
                   node_child_index(node) > 0;
        case CA_CSS_PSEUDO_ONLY_CHILD:   return node_sibling_count(node) == 1 && node->parent;
        case CA_CSS_PSEUDO_FIRST_OF_TYPE:
        case CA_CSS_PSEUDO_LAST_OF_TYPE:
        {
            /* Walk siblings of the same elem_type. */
            if (!node || !node->parent) return false;
            int first = -1, last = -1, my = -1;
            for (uint32_t i = 0; i < node->parent->child_count; ++i) {
                Ca_Node *c = node->parent->children[i];
                if (c && c->elem_type == (int)elem_type) {
                    if (first < 0) first = (int)i;
                    last = (int)i;
                    if (c == node) my = (int)i;
                }
            }
            if (ps->kind == CA_CSS_PSEUDO_FIRST_OF_TYPE) return my == first && my >= 0;
            return my == last && my >= 0;
        }
        case CA_CSS_PSEUDO_NTH_CHILD:
            return nth_matches(node_child_index(node), ps->a, ps->b);
        case CA_CSS_PSEUDO_NTH_LAST_CHILD: {
            int idx = node_child_index(node);
            int n   = node_sibling_count(node);
            if (idx <= 0) return false;
            return nth_matches(n - idx + 1, ps->a, ps->b);
        }
        case CA_CSS_PSEUDO_ROOT:  return node && node->parent == NULL;
        case CA_CSS_PSEUDO_EMPTY: return node && node->child_count == 0;
        case CA_CSS_PSEUDO_NOT: {
            /* Inline simple selector against this node. */
            const char *ename = ca_elem_type_name(elem_type);
            if (ps->not_element[0] && ps->not_element[0] != '*') {
                if (strcasecmp(ps->not_element, ename) != 0)
                    return true; /* doesn't match — :not is true */
            }
            if (ps->not_id[0]) {
                if (node->id[0] == '\0' || strcasecmp(ps->not_id, node->id) != 0)
                    return true;
            }
            if (ps->not_class[0]) {
                if (!has_class(node->classes, ps->not_class))
                    return true;
            }
            if (ps->not_pseudo != CA_CSS_PSEUDO_NONE) {
                Ca_CssPseudo inner = {0};
                inner.kind = ps->not_pseudo;
                if (!match_pseudo(&inner, node, elem_type))
                    return true;
            }
            /* If we got here, every simple component inside :not() matched
               — so the negation is false (only if at least one component
               was specified). */
            bool had_any = ps->not_element[0] || ps->not_id[0] ||
                           ps->not_class[0] || ps->not_pseudo != CA_CSS_PSEUDO_NONE;
            return !had_any ? true : false;
        }
    }
    return false;
}

/* ============================================================
   SIMPLE SELECTOR MATCHING
   ============================================================ */

/* Match a simple selector against a single node (including pseudo-classes). */
static bool match_simple(const Ca_CssSimpleSel *sel,
                         Ca_Node *node,
                         Ca_ElementType elem_type,
                         const char *classes,
                         const char *id)
{
    /* Element match */
    if (sel->element[0] != '\0' && sel->element[0] != '*') {
        const char *ename = ca_elem_type_name(elem_type);
        if (strcasecmp(sel->element, ename) != 0)
            return false;
    }

    /* ID match */
    if (sel->id[0] != '\0') {
        if (!id || id[0] == '\0' || strcasecmp(sel->id, id) != 0)
            return false;
    }

    /* All class selectors must match */
    for (int i = 0; i < sel->class_count; ++i) {
        if (!has_class(classes, sel->classes[i]))
            return false;
    }

    /* All pseudo-classes must match */
    for (int i = 0; i < sel->pseudo_count; ++i) {
        if (!match_pseudo(&sel->pseudos[i], node, elem_type))
            return false;
    }

    /* At least one of element, id, class, or pseudo must be specified */
    if (sel->element[0] == '\0' && sel->id[0] == '\0' &&
        sel->class_count == 0 && sel->pseudo_count == 0)
        return false;

    return true;
}

/* ============================================================
   COMPOUND SELECTOR MATCHING (with combinators)
   ============================================================ */

/* Match a compound selector against a node, walking up the parent chain.
   parts[0] is the leftmost (ancestor), parts[part_count-1] is the subject.
   The subject must match the given node. */
static bool match_selector(const Ca_CssSelector *sel,
                           Ca_Node *node,
                           Ca_ElementType elem_type,
                           const char *classes)
{
    if (sel->part_count == 0) return false;

    /* The subject is the last part — must match the current node */
    int idx = sel->part_count - 1;
    if (!match_simple(&sel->parts[idx], node, elem_type, classes, node->id))
        return false;

    if (idx == 0) return true; /* Only one part, no ancestors to check */

    /* Walk backwards through the selector chain, matching ancestors/siblings */
    Ca_Node *cur = node;
    idx--;

    while (idx >= 0) {
        Ca_CssCombinator comb = sel->parts[idx + 1].combinator;

        if (comb == CA_CSS_COMB_CHILD) {
            cur = cur->parent;
            if (!cur) return false;
            if (!match_simple(&sel->parts[idx], cur,
                              (Ca_ElementType)cur->elem_type, cur->classes, cur->id))
                return false;
            idx--;
        } else if (comb == CA_CSS_COMB_NEXT_SIBLING) {
            /* Immediately preceding sibling. */
            if (!cur->parent) return false;
            Ca_Node *prev = NULL;
            for (uint32_t i = 0; i < cur->parent->child_count; ++i) {
                if (cur->parent->children[i] == cur) break;
                prev = cur->parent->children[i];
            }
            if (!prev) return false;
            if (!match_simple(&sel->parts[idx], prev,
                              (Ca_ElementType)prev->elem_type, prev->classes, prev->id))
                return false;
            cur = prev;
            idx--;
        } else if (comb == CA_CSS_COMB_SUBSEQ_SIBLING) {
            /* Any preceding sibling. */
            if (!cur->parent) return false;
            bool found = false;
            Ca_Node *match = NULL;
            for (uint32_t i = 0; i < cur->parent->child_count; ++i) {
                Ca_Node *c = cur->parent->children[i];
                if (c == cur) break;
                if (match_simple(&sel->parts[idx], c,
                                 (Ca_ElementType)c->elem_type, c->classes, c->id)) {
                    found = true; match = c;
                }
            }
            if (!found) return false;
            cur = match;
            idx--;
        } else {
            /* Descendant combinator (default) — walk up until a match. */
            cur = cur->parent;
            bool found = false;
            while (cur) {
                if (match_simple(&sel->parts[idx], cur,
                                 (Ca_ElementType)cur->elem_type, cur->classes, cur->id)) {
                    found = true;
                    break;
                }
                cur = cur->parent;
            }
            if (!found) return false;
            idx--;
        }
    }

    return (idx < 0);
}

/* ============================================================
   SPECIFICITY
   ============================================================ */

/* Returns specificity as a single comparable integer.
   Format: (id_count << 20) | ((class_count + pseudo_count) << 10) | element_count
   This is the standard CSS (a,b,c) tuple packed into bits. */
static int calc_specificity(const Ca_CssSelector *sel)
{
    int ids      = 0;
    int elements = 0;
    int classes  = 0;

    for (int i = 0; i < sel->part_count; ++i) {
        const Ca_CssSimpleSel *part = &sel->parts[i];
        if (part->element[0] != '\0' && part->element[0] != '*')
            elements++;
        if (part->id[0] != '\0')
            ids++;
        classes += part->class_count;
        classes += part->pseudo_count;
    }

    return (ids << 20) | (classes << 10) | elements;
}

/* ============================================================
   CASCADE — resolve matching rules
   ============================================================ */

/* A matched rule entry for sorting */
typedef struct {
    int specificity;
    int source_order;
    const Ca_CssDecl *decls;
    int decl_count;
} MatchedRule;

static int compare_matched(const void *a, const void *b)
{
    const MatchedRule *ma = (const MatchedRule *)a;
    const MatchedRule *mb = (const MatchedRule *)b;
    /* Lower specificity first, then lower source_order first */
    if (ma->specificity != mb->specificity)
        return ma->specificity - mb->specificity;
    return ma->source_order - mb->source_order;
}

static float css_val_to_px(const Ca_CssValue *v)
{
    if (v->type == CA_CSS_VAL_PX || v->type == CA_CSS_VAL_NUMBER)
        return v->number;
    if (v->type == CA_CSS_VAL_PERCENT)
        return v->number; /* stored as percentage, layout will interpret */
    return 0.0f;
}

static const Ca_CssValue *find_root_var(const Ca_Stylesheet *ss, const char *name)
{
    for (int i = 0; i < ss->var_count; ++i)
        if (strcmp(ss->vars[i].name, name) == 0) return &ss->vars[i].value;
    return NULL;
}

/* Bounds var() chains so a self-referencing variable cannot loop. */
#define CA_VAR_MAX_DEPTH 8

Ca_CssValue ca_style_lookup_var(const Ca_VarScope *scope, const char *name)
{
    Ca_CssValue none = {0};
    for (int depth = 0; name && depth < CA_VAR_MAX_DEPTH; ++depth) {
        const Ca_Stylesheet *owner = NULL;
        const Ca_CssValue *value = NULL;
        for (int i = 0; i < scope->count && !value; ++i) {
            if (!scope->sheets[i]) continue;
            value = find_root_var(scope->sheets[i], name);
            owner = scope->sheets[i];
        }
        if (!value) return none;
        if (value->type != CA_CSS_VAL_VAR) return *value;
        name = ca_css_str(owner, value->keyword);
    }
    return none;
}

/* Resolve a declaration value, substituting var() through the whole scope. */
Ca_CssValue ca_style_resolve_value(const Ca_VarScope *scope, const Ca_Stylesheet *ss,
                                   const Ca_CssValue *in)
{
    if (in->type != CA_CSS_VAL_VAR) return *in;
    return ca_style_lookup_var(scope, ca_css_str(ss, in->keyword));
}

/* Applies one already-resolved (var()-expanded) CSS declaration to a
   Ca_ResolvedStyle, setting its set_mask bit. Shared by style_resolve_sheet
   (the normal class/selector cascade) and ca_style_apply_inline (a
   style="..." attribute's declarations, applied as an always-uncached
   final pass — see that function's own comment for why inline styles are
   never folded into the per-node style cache the way class-based rules
   are). Extracted verbatim from style_resolve_sheet's own inline switch;
   behavior for the existing cascade path is unchanged. */
static inline void style_mark_set(Ca_ResolvedStyle *out, Ca_CssPropId prop)
{
    const int p = (int)prop;
    if (p < 64)
        out->set_mask  |= (1ULL << p);
    else if (p < 128)
        out->set_mask2 |= (1ULL << (p - 64));
    else if (p < 192)
        out->set_mask3 |= (1ULL << (p - 128));
}

bool ca_style_prop_is_set(const Ca_ResolvedStyle *style, Ca_CssPropId prop)
{
    const int p = (int)prop;
    if (!style || p < 0) return false;
    if (p < 64)  return (style->set_mask  & (1ULL << p)) != 0;
    if (p < 128) return (style->set_mask2 & (1ULL << (p - 64))) != 0;
    if (p < 192) return (style->set_mask3 & (1ULL << (p - 128))) != 0;
    return false;
}

void ca_style_apply_one_declaration(Ca_ResolvedStyle *out, Ca_CssPropId prop,
                                    const Ca_CssValue *val)
{
    style_mark_set(out, prop);

    switch (prop) {
        case CA_CSS_PROP_WIDTH:
            out->width = css_val_to_px(val);
            out->width_pct = (val->type == CA_CSS_VAL_PERCENT);
            break;
        case CA_CSS_PROP_HEIGHT:
            out->height = css_val_to_px(val);
            out->height_pct = (val->type == CA_CSS_VAL_PERCENT);
            break;
        case CA_CSS_PROP_MIN_WIDTH:        out->min_width       = css_val_to_px(val); break;
        case CA_CSS_PROP_MAX_WIDTH:        out->max_width       = css_val_to_px(val); break;
        case CA_CSS_PROP_MIN_HEIGHT:       out->min_height      = css_val_to_px(val); break;
        case CA_CSS_PROP_MAX_HEIGHT:       out->max_height      = css_val_to_px(val); break;
        case CA_CSS_PROP_POSITION:
            if (val->type == CA_CSS_VAL_KEYWORD) out->position = val->keyword;
            break;
        case CA_CSS_PROP_LEFT:
            out->left = css_val_to_px(val); out->left_pct = val->type == CA_CSS_VAL_PERCENT; break;
        case CA_CSS_PROP_RIGHT:
            out->right = css_val_to_px(val); out->right_pct = val->type == CA_CSS_VAL_PERCENT; break;
        case CA_CSS_PROP_TOP:
            out->top = css_val_to_px(val); out->top_pct = val->type == CA_CSS_VAL_PERCENT; break;
        case CA_CSS_PROP_BOTTOM:
            out->bottom = css_val_to_px(val); out->bottom_pct = val->type == CA_CSS_VAL_PERCENT; break;
        case CA_CSS_PROP_PADDING_TOP:      out->padding[0]      = css_val_to_px(val); break;
        case CA_CSS_PROP_PADDING_RIGHT:    out->padding[1]      = css_val_to_px(val); break;
        case CA_CSS_PROP_PADDING_BOTTOM:   out->padding[2]      = css_val_to_px(val); break;
        case CA_CSS_PROP_PADDING_LEFT:     out->padding[3]      = css_val_to_px(val); break;
        case CA_CSS_PROP_MARGIN_TOP:       out->margin[0]       = css_val_to_px(val); break;
        case CA_CSS_PROP_MARGIN_RIGHT:     out->margin[1]       = css_val_to_px(val); break;
        case CA_CSS_PROP_MARGIN_BOTTOM:    out->margin[2]       = css_val_to_px(val); break;
        case CA_CSS_PROP_MARGIN_LEFT:      out->margin[3]       = css_val_to_px(val); break;
        case CA_CSS_PROP_GAP:              out->gap             = css_val_to_px(val); break;
        case CA_CSS_PROP_BORDER_RADIUS:    out->border_radius   = css_val_to_px(val); break;
        case CA_CSS_PROP_OPACITY:          out->opacity         = val->number;        break;
        case CA_CSS_PROP_FONT_SIZE:        out->font_size       = css_val_to_px(val); break;
        case CA_CSS_PROP_FONT_WEIGHT:
            if (val->type == CA_CSS_VAL_NUMBER) {
                out->font_weight = (int)val->number;
                out->font_bold   = (val->number >= 700.0f);
            } else if (val->type == CA_CSS_VAL_KEYWORD) {
                out->font_bold   = (val->keyword != 0);
                out->font_weight = out->font_bold ? 700 : 400;
            }
            break;
        case CA_CSS_PROP_TEXT_ALIGN:
            if (val->type == CA_CSS_VAL_KEYWORD)
                out->text_align = val->keyword;
            break;
        case CA_CSS_PROP_FLEX_GROW:        out->flex_grow       = val->number;        break;
        case CA_CSS_PROP_FLEX_SHRINK:      out->flex_shrink     = val->number;        break;
        case CA_CSS_PROP_BACKGROUND_COLOR:
            if (val->type == CA_CSS_VAL_COLOR)
                out->background_color = val->color;
            break;
        case CA_CSS_PROP_COLOR:
            if (val->type == CA_CSS_VAL_COLOR)
                out->color = val->color;
            break;
        case CA_CSS_PROP_DISPLAY:
            if (val->type == CA_CSS_VAL_KEYWORD)
                out->display = val->keyword;
            break;
        case CA_CSS_PROP_FLEX_DIRECTION:
            if (val->type == CA_CSS_VAL_KEYWORD)
                out->flex_direction = val->keyword;
            break;
        case CA_CSS_PROP_FLEX_WRAP:
            if (val->type == CA_CSS_VAL_KEYWORD)
                out->flex_wrap = val->keyword;
            break;
        case CA_CSS_PROP_ALIGN_ITEMS:
            if (val->type == CA_CSS_VAL_KEYWORD)
                out->align_items = val->keyword;
            break;
        case CA_CSS_PROP_JUSTIFY_CONTENT:
            if (val->type == CA_CSS_VAL_KEYWORD)
                out->justify_content = val->keyword;
            break;
        case CA_CSS_PROP_OVERFLOW_X:
            if (val->type == CA_CSS_VAL_KEYWORD)
                out->overflow_x = val->keyword;
            break;
        case CA_CSS_PROP_OVERFLOW_Y:
            if (val->type == CA_CSS_VAL_KEYWORD)
                out->overflow_y = val->keyword;
            break;
        case CA_CSS_PROP_OVERFLOW:
            if (val->type == CA_CSS_VAL_KEYWORD) {
                out->overflow_x = val->keyword;
                out->overflow_y = val->keyword;
                out->set_mask |= (1ULL << (int)CA_CSS_PROP_OVERFLOW_X) |
                                 (1ULL << (int)CA_CSS_PROP_OVERFLOW_Y);
            }
            break;
        case CA_CSS_PROP_SCROLLBAR_WIDTH:
            out->scrollbar_width = css_val_to_px(val); break;
        case CA_CSS_PROP_SCROLLBAR_TRACK_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_track_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_THUMB_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_thumb_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_THUMB_ACTIVE_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_thumb_active_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_RADIUS:
            out->scrollbar_radius = css_val_to_px(val); break;
        case CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_WIDTH:
            out->scrollbar_track_border_width = css_val_to_px(val); break;
        case CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_TOP_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_track_border_top_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_RIGHT_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_track_border_right_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_BOTTOM_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_track_border_bottom_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_LEFT_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_track_border_left_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_WIDTH:
            out->scrollbar_thumb_border_width = css_val_to_px(val); break;
        case CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_TOP_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_thumb_border_top_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_RIGHT_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_thumb_border_right_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_BOTTOM_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_thumb_border_bottom_color = val->color;
            break;
        case CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_LEFT_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->scrollbar_thumb_border_left_color = val->color;
            break;
        /* List carriers: keyword is the handle of an interned list (see css.h). */
        case CA_CSS_PROP_TRANSITION_PROPERTY: out->motion.transition_property = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_TRANSITION_DURATION: out->motion.transition_duration = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_TRANSITION_DELAY:    out->motion.transition_delay    = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_TRANSITION_TIMING:   out->motion.transition_timing   = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_ANIMATION_NAME:       out->motion.anim_name       = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_ANIMATION_DURATION:   out->motion.anim_duration   = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_ANIMATION_DELAY:      out->motion.anim_delay      = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_ANIMATION_TIMING:     out->motion.anim_timing     = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_ANIMATION_ITERATIONS: out->motion.anim_iterations = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_ANIMATION_DIRECTION:  out->motion.anim_direction  = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_ANIMATION_FILL:       out->motion.anim_fill       = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_ANIMATION_PLAY_STATE: out->motion.anim_play_state = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_MASK_IMAGE: out->mask_image = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_BACKDROP_CUTOUT: out->backdrop_cutout = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_AMBIENT_LIGHT: out->ambient_light = (uint32_t)val->keyword; break;
        case CA_CSS_PROP_TRANSITION_STRETCH:
            out->motion.stretch = fmaxf(css_val_to_px(val), 0.0f);
            break;
        case CA_CSS_PROP_BORDER_WIDTH: {
            float w = css_val_to_px(val);
            out->border_width   = w;
            out->border_top_w   = w;
            out->border_right_w = w;
            out->border_bottom_w = w;
            out->border_left_w  = w;
            style_mark_set(out, CA_CSS_PROP_BORDER_TOP_WIDTH);
            style_mark_set(out, CA_CSS_PROP_BORDER_RIGHT_WIDTH);
            style_mark_set(out, CA_CSS_PROP_BORDER_BOTTOM_WIDTH);
            style_mark_set(out, CA_CSS_PROP_BORDER_LEFT_WIDTH);
            break;
        }
        case CA_CSS_PROP_BORDER_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) {
                out->border_color   = val->color;
                out->border_top_c   = val->color;
                out->border_right_c = val->color;
                out->border_bottom_c = val->color;
                out->border_left_c  = val->color;
                style_mark_set(out, CA_CSS_PROP_BORDER_TOP_COLOR);
                style_mark_set(out, CA_CSS_PROP_BORDER_RIGHT_COLOR);
                style_mark_set(out, CA_CSS_PROP_BORDER_BOTTOM_COLOR);
                style_mark_set(out, CA_CSS_PROP_BORDER_LEFT_COLOR);
            }
            break;
        case CA_CSS_PROP_BORDER_TOP_WIDTH:
            out->border_top_w = css_val_to_px(val); break;
        case CA_CSS_PROP_BORDER_TOP_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->border_top_c = val->color;
            break;
        case CA_CSS_PROP_BORDER_RIGHT_WIDTH:
            out->border_right_w = css_val_to_px(val); break;
        case CA_CSS_PROP_BORDER_RIGHT_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->border_right_c = val->color;
            break;
        case CA_CSS_PROP_BORDER_BOTTOM_WIDTH:
            out->border_bottom_w = css_val_to_px(val); break;
        case CA_CSS_PROP_BORDER_BOTTOM_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->border_bottom_c = val->color;
            break;
        case CA_CSS_PROP_BORDER_LEFT_WIDTH:
            out->border_left_w = css_val_to_px(val); break;
        case CA_CSS_PROP_BORDER_LEFT_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->border_left_c = val->color;
            break;
        case CA_CSS_PROP_BOX_SHADOW:
            /* Two decls are emitted per box-shadow shorthand:
               Decl A (keyword=0): type=COLOR — color=shadow_color,
                                   keyword packs offset_x (upper 16 bits) and
                                   offset_y (lower 16 bits) as signed int16.
               Decl B (keyword=1|2): type=NUMBER — number=blur radius; bit 1
                                   (value 2) marks an `inset` shadow. */
            if (val->type == CA_CSS_VAL_NUMBER) {
                out->shadow_blur  = val->number;
                out->shadow_inset = (val->keyword & 2) != 0;
            } else {
                out->shadow_color    = val->color;
                int16_t ox = (int16_t)((uint32_t)val->keyword >> 16);
                int16_t oy = (int16_t)((uint32_t)val->keyword & 0xFFFF);
                out->shadow_offset_x = (float)ox;
                out->shadow_offset_y = (float)oy;
            }
            break;
        case CA_CSS_PROP_Z_INDEX:
            out->z_index = (int)val->number; break;
        case CA_CSS_PROP_TEXT_OVERFLOW:
            if (val->type == CA_CSS_VAL_KEYWORD) out->text_overflow = val->keyword;
            break;

        case CA_CSS_PROP_TEXT_WRAP:
            if (val->type == CA_CSS_VAL_KEYWORD)
                out->text_wrap = (val->keyword == CA_CSS_WRAP_WRAP) ? 1 : 0;
            break;

        /* New CSS3 properties */
        case CA_CSS_PROP_TRANSLATE_X: out->translate_x = css_val_to_px(val); break;
        case CA_CSS_PROP_TRANSLATE_Y: out->translate_y = css_val_to_px(val); break;
        case CA_CSS_PROP_ROW_GAP:    out->row_gap    = css_val_to_px(val); break;
        case CA_CSS_PROP_COLUMN_GAP: out->column_gap = css_val_to_px(val); break;
        case CA_CSS_PROP_ALIGN_SELF:
            if (val->type == CA_CSS_VAL_KEYWORD) out->align_self = val->keyword;
            break;
        case CA_CSS_PROP_ALIGN_CONTENT:
            if (val->type == CA_CSS_VAL_KEYWORD) out->align_content = val->keyword;
            break;
        case CA_CSS_PROP_JUSTIFY_SELF:
            if (val->type == CA_CSS_VAL_KEYWORD) out->justify_self = val->keyword;
            break;
        case CA_CSS_PROP_FLEX_BASIS:  out->flex_basis = css_val_to_px(val); break;
        case CA_CSS_PROP_ORDER:       out->flex_order = (int)val->number;   break;
        case CA_CSS_PROP_BORDER_TOP_LEFT_RADIUS:
            out->border_radius_tl = css_val_to_px(val); break;
        case CA_CSS_PROP_BORDER_TOP_RIGHT_RADIUS:
            out->border_radius_tr = css_val_to_px(val); break;
        case CA_CSS_PROP_BORDER_BOTTOM_RIGHT_RADIUS:
            out->border_radius_br = css_val_to_px(val); break;
        case CA_CSS_PROP_BORDER_BOTTOM_LEFT_RADIUS:
            out->border_radius_bl = css_val_to_px(val); break;
        case CA_CSS_PROP_VISIBILITY:
            if (val->type == CA_CSS_VAL_KEYWORD) out->visibility = val->keyword;
            break;
        case CA_CSS_PROP_FONT_STYLE:
            if (val->type == CA_CSS_VAL_KEYWORD) out->font_style = val->keyword;
            break;
        case CA_CSS_PROP_LINE_HEIGHT:  out->line_height   = css_val_to_px(val); break;
        case CA_CSS_PROP_LETTER_SPACING: out->letter_spacing = css_val_to_px(val); break;
        case CA_CSS_PROP_WORD_SPACING:   out->word_spacing  = css_val_to_px(val); break;
        case CA_CSS_PROP_TEXT_DECORATION:
            if (val->type == CA_CSS_VAL_NUMBER) out->text_decoration = (int)val->number;
            break;
        case CA_CSS_PROP_TEXT_DECORATION_COLOR:
            if (val->type == CA_CSS_VAL_COLOR)              out->text_decoration_color = val->color;
            else if (val->type == CA_CSS_VAL_CURRENT_COLOR) out->text_decoration_color = 0u;
            break;
        case CA_CSS_PROP_TEXT_DECORATION_STYLE:
            if (val->type != CA_CSS_VAL_KEYWORD) break;
            switch (val->keyword) {
            case CA_CSS_TEXT_DECORATION_STYLE_DOUBLE: out->text_decoration_style = CA_TEXT_DECORATION_STYLE_DOUBLE; break;
            case CA_CSS_TEXT_DECORATION_STYLE_DOTTED: out->text_decoration_style = CA_TEXT_DECORATION_STYLE_DOTTED; break;
            case CA_CSS_TEXT_DECORATION_STYLE_DASHED: out->text_decoration_style = CA_TEXT_DECORATION_STYLE_DASHED; break;
            case CA_CSS_TEXT_DECORATION_STYLE_WAVY:   out->text_decoration_style = CA_TEXT_DECORATION_STYLE_WAVY;   break;
            default:                                  out->text_decoration_style = CA_TEXT_DECORATION_STYLE_SOLID;  break;
            }
            break;
        case CA_CSS_PROP_TEXT_TRANSFORM:
            if (val->type == CA_CSS_VAL_KEYWORD) out->text_transform = val->keyword;
            break;
        case CA_CSS_PROP_WHITE_SPACE:
            if (val->type == CA_CSS_VAL_KEYWORD) out->white_space = val->keyword;
            break;
        case CA_CSS_PROP_BORDER_STYLE:
            if (val->type == CA_CSS_VAL_KEYWORD) out->border_style = val->keyword;
            break;
        case CA_CSS_PROP_BORDER_TOP_STYLE:
            if (val->type == CA_CSS_VAL_KEYWORD) out->border_top_style = val->keyword;
            break;
        case CA_CSS_PROP_BORDER_RIGHT_STYLE:
            if (val->type == CA_CSS_VAL_KEYWORD) out->border_right_style = val->keyword;
            break;
        case CA_CSS_PROP_BORDER_BOTTOM_STYLE:
            if (val->type == CA_CSS_VAL_KEYWORD) out->border_bottom_style = val->keyword;
            break;
        case CA_CSS_PROP_BORDER_LEFT_STYLE:
            if (val->type == CA_CSS_VAL_KEYWORD) out->border_left_style = val->keyword;
            break;
        case CA_CSS_PROP_OUTLINE_WIDTH:  out->outline_width  = css_val_to_px(val); break;
        case CA_CSS_PROP_OUTLINE_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->outline_color = val->color;
            break;
        case CA_CSS_PROP_OUTLINE_STYLE:
            if (val->type == CA_CSS_VAL_KEYWORD) out->outline_style = val->keyword;
            break;
        case CA_CSS_PROP_OUTLINE_OFFSET:   out->outline_offset   = css_val_to_px(val); break;
        case CA_CSS_PROP_SHADOW_OFFSET_X:  out->shadow_offset_x  = css_val_to_px(val); break;
        case CA_CSS_PROP_SHADOW_OFFSET_Y:  out->shadow_offset_y  = css_val_to_px(val); break;
        case CA_CSS_PROP_GLOW_RADIUS: out->glow_radius = css_val_to_px(val); break;
        case CA_CSS_PROP_GLOW_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->glow_color = val->color;
            break;
        case CA_CSS_PROP_SHADOW_BLUR:      out->shadow_blur      = css_val_to_px(val); break;
        case CA_CSS_PROP_SHADOW_COLOR:
            if (val->type == CA_CSS_VAL_COLOR) out->shadow_color = val->color;
            break;
        case CA_CSS_PROP_ASPECT_RATIO:   out->aspect_ratio   = val->number;        break;
        case CA_CSS_PROP_BOX_SIZING:
            if (val->type == CA_CSS_VAL_KEYWORD) out->box_sizing = val->keyword;
            break;
        case CA_CSS_PROP_CURSOR:
            if (val->type == CA_CSS_VAL_KEYWORD) out->cursor = val->keyword;
            break;
        case CA_CSS_PROP_POINTER_EVENTS:
            if (val->type == CA_CSS_VAL_KEYWORD) out->pointer_events = val->keyword;
            break;
        case CA_CSS_PROP_USER_SELECT:
            if (val->type == CA_CSS_VAL_KEYWORD) out->user_select = val->keyword;
            break;
        case CA_CSS_PROP_SCROLL_BEHAVIOR:
            if (val->type == CA_CSS_VAL_KEYWORD) out->scroll_behavior = val->keyword;
            break;
        case CA_CSS_PROP_BACKGROUND:
            /* Gradient start color; draw_mode encoded in keyword field (2=linear, 3=radial) */
            if (val->type == CA_CSS_VAL_COLOR) {
                out->background_color = val->color;
                out->gradient_type = (uint8_t)val->keyword;
            }
            break;
        case CA_CSS_PROP_GRADIENT_COLOR2:
            if (val->type == CA_CSS_VAL_COLOR) out->gradient_color2 = val->color;
            break;
        case CA_CSS_PROP_GRADIENT_ANGLE:
            if (val->type == CA_CSS_VAL_NUMBER) out->gradient_angle = val->number;
            break;
        case CA_CSS_PROP_GRADIENT_CX:
            if (val->type == CA_CSS_VAL_NUMBER) out->gradient_cx = val->number;
            break;
        case CA_CSS_PROP_GRADIENT_CY:
            if (val->type == CA_CSS_VAL_NUMBER) out->gradient_cy = val->number;
            break;
        case CA_CSS_PROP_BACKDROP_FILTER:
            if (val->type == CA_CSS_VAL_NUMBER) out->backdrop_blur = val->number;
            break;
        default: break;
    }
}

/* Resolve one cascade origin, optionally preserving an earlier origin. */
static void style_resolve_sheet(Ca_Stylesheet *ss,
                                const Ca_VarScope *scope,
                                Ca_Node *node,
                                Ca_ElementType elem_type,
                                const char *classes,
                                Ca_ResolvedStyle *out,
                                bool clear_output)
{
    if (clear_output)
        memset(out, 0, sizeof(*out));
    if (!ss) return;

    /* Collect all matching rules */
    Ca_DynArray matched_storage = CA_DYN_ARRAY_INIT(MatchedRule);
    if (!ca_dyn_array_resize(&matched_storage, (size_t)ss->rule_count)) return;
    MatchedRule *matched = matched_storage.data;
    int match_count = 0;

    for (int r = 0; r < ss->rule_count; ++r) {
        Ca_CssRule *rule = &ss->rules[r];

        for (int s = 0; s < rule->selector_count; ++s) {
            if (match_selector(&rule->selectors[s], node, elem_type, classes)) {
                matched[match_count].specificity  = calc_specificity(&rule->selectors[s]);
                matched[match_count].source_order = rule->source_order;
                matched[match_count].decls        = rule->decls;
                matched[match_count].decl_count   = rule->decl_count;
                match_count++;
                break; /* One match per rule is enough */
            }
        }
    }

    if (match_count == 0) {
        ca_dyn_array_destroy(&matched_storage);
        return;
    }

    /* Sort by specificity (ascending) then source order (ascending).
       Later entries override earlier ones, which is correct CSS cascade. */
    qsort(matched, match_count, sizeof(MatchedRule), compare_matched);

    /* Two passes:
       1. Apply non-important declarations.
       2. Apply important declarations (which override).
       Within each pass, the matched-rule order (spec asc, source asc) makes
       later applications win. This matches the CSS cascade rules for
       non-stratified origin (author-only sheets). */
    for (int pass = 0; pass < 2; ++pass) {
    for (int m = 0; m < match_count; ++m) {
        for (int d = 0; d < matched[m].decl_count; ++d) {
            const Ca_CssDecl *decl = &matched[m].decls[d];
            if ((pass == 0 && decl->important) ||
                (pass == 1 && !decl->important))
                continue;
            Ca_CssPropId prop = decl->prop;
            Ca_CssValue resolved = ca_style_resolve_value(scope, ss, &decl->value);
            const Ca_CssValue *val = &resolved;

            if (val->type == CA_CSS_VAL_NONE) continue;

            ca_style_apply_one_declaration(out, prop, val);
        }
    }
    } /* end pass loop */
    ca_dyn_array_destroy(&matched_storage);
}

void ca_style_resolve_layers(Ca_Stylesheet *defaults,
                             Ca_Stylesheet *author,
                             Ca_Node *node,
                             Ca_ElementType elem_type,
                             const char *classes,
                             Ca_ResolvedStyle *out)
{
    Ca_Stylesheet *scoped = NULL;
    for (Ca_Node *ancestor = node; ancestor && !scoped; ancestor = ancestor->parent)
        scoped = ancestor->scoped_stylesheet;
    const Ca_VarScope scope = { { scoped, author, defaults }, 3 };
    /* Per-node resolved-style cache: if this node's classes and
       hover/active/focus/focus_within/disabled state are identical to the
       previous call, and neither stylesheet has a position-dependent
       selector that could match this node differently based on external
       (sibling/ancestor) state, the previously resolved style is still
       exactly correct — skip both O(rules) scans entirely. This is safe
       specifically because ca_style_node_is_cacheable() is conservative:
       any selector using a structural pseudo-class or a combinator chain
       disqualifies the classes it targets (or the whole stylesheet, if it
       can't be attributed to specific classes) from being cached at all,
       so a cache hit here can only ever occur for node/state-local rules
       that this exact fingerprint fully determines. */
    if (node) {
        bool hover        = node_is_hovered(node);
        bool active       = node_is_active(node);
        bool focus        = node_is_focused(node);
        bool focus_within = node_is_focus_within(node);
        bool disabled     = node_is_disabled(node);

        bool cacheable = ca_style_node_is_cacheable(defaults, classes) &&
                         ca_style_node_is_cacheable(author, classes) &&
                         ca_style_node_is_cacheable(scoped, classes);

        if (cacheable && node->style_cache_valid &&
            node->style_cache_hover        == hover &&
            node->style_cache_active       == active &&
            node->style_cache_focus        == focus &&
            node->style_cache_focus_within == focus_within &&
            node->style_cache_disabled     == disabled &&
            node->style_cache_scoped_stylesheet == scoped &&
            strncmp(node->style_cache_classes, classes ? classes : "",
                    CA_NODE_CLASS_MAX) == 0)
        {
            *out = node->style_cache;
            return;
        }

        style_resolve_sheet(defaults, &scope, node, elem_type, classes, out, true);
        style_resolve_sheet(author, &scope, node, elem_type, classes, out, false);
        style_resolve_sheet(scoped, &scope, node, elem_type, classes, out, false);

        if (cacheable) {
            node->style_cache               = *out;
            snprintf(node->style_cache_classes, CA_NODE_CLASS_MAX, "%s",
                     classes ? classes : "");
            node->style_cache_hover         = hover;
            node->style_cache_active        = active;
            node->style_cache_focus         = focus;
            node->style_cache_focus_within  = focus_within;
            node->style_cache_disabled      = disabled;
            node->style_cache_scoped_stylesheet = scoped;
            node->style_cache_valid         = true;
        } else {
            node->style_cache_valid = false;
        }
        return;
    }

    style_resolve_sheet(defaults, &scope, node, elem_type, classes, out, true);
    style_resolve_sheet(author, &scope, node, elem_type, classes, out, false);
    style_resolve_sheet(scoped, &scope, node, elem_type, classes, out, false);
}

/* ============================================================
   APPLY STYLE TO NODE DESC
   ============================================================ */

#define STYLE_SET(prop) ca_style_prop_is_set(style, (prop))

void ca_style_apply_to_node(const Ca_ResolvedStyle *style,
                            Ca_NodeDesc *nd,
                            uint32_t *out_color)
{
    if (!style || (style->set_mask == 0 && style->set_mask2 == 0 && style->set_mask3 == 0)) return;

    /* display: none collapses the node immediately */
    if (STYLE_SET(CA_CSS_PROP_DISPLAY) && style->display == CA_CSS_DISPLAY_NONE) {
        nd->hidden = true;
        return;
    }

    /* Sizing — CSS fills if NodeDesc is 0 (auto) */
    if (nd->width  <= 0.0f && STYLE_SET(CA_CSS_PROP_WIDTH))  { nd->width  = style->width;  nd->width_pct  = style->width_pct;  }
    if (nd->height <= 0.0f && STYLE_SET(CA_CSS_PROP_HEIGHT)) { nd->height = style->height; nd->height_pct = style->height_pct; }
    if (nd->min_w  <= 0.0f && STYLE_SET(CA_CSS_PROP_MIN_WIDTH))  nd->min_w = style->min_width;
    if (nd->max_w  <= 0.0f && STYLE_SET(CA_CSS_PROP_MAX_WIDTH))  nd->max_w = style->max_width;
    if (nd->min_h  <= 0.0f && STYLE_SET(CA_CSS_PROP_MIN_HEIGHT)) nd->min_h = style->min_height;
    if (nd->max_h  <= 0.0f && STYLE_SET(CA_CSS_PROP_MAX_HEIGHT)) nd->max_h = style->max_height;
    if (STYLE_SET(CA_CSS_PROP_POSITION)) nd->position = (uint8_t)style->position;
    if (STYLE_SET(CA_CSS_PROP_LEFT)) {
        nd->pos_x = style->left; nd->position_offsets |= 1u;
        if (style->left_pct) nd->position_percent |= 1u;
    }
    if (STYLE_SET(CA_CSS_PROP_RIGHT)) {
        nd->pos_right = style->right; nd->position_offsets |= 2u;
        if (style->right_pct) nd->position_percent |= 2u;
    }
    if (STYLE_SET(CA_CSS_PROP_TOP)) {
        nd->pos_y = style->top; nd->position_offsets |= 4u;
        if (style->top_pct) nd->position_percent |= 4u;
    }
    if (STYLE_SET(CA_CSS_PROP_BOTTOM)) {
        nd->pos_bottom = style->bottom; nd->position_offsets |= 8u;
        if (style->bottom_pct) nd->position_percent |= 8u;
    }

    /* Padding — CSS fills if zero */
    if (nd->padding_top    <= 0.0f && STYLE_SET(CA_CSS_PROP_PADDING_TOP))    nd->padding_top    = style->padding[0];
    if (nd->padding_right  <= 0.0f && STYLE_SET(CA_CSS_PROP_PADDING_RIGHT))  nd->padding_right  = style->padding[1];
    if (nd->padding_bottom <= 0.0f && STYLE_SET(CA_CSS_PROP_PADDING_BOTTOM)) nd->padding_bottom = style->padding[2];
    if (nd->padding_left   <= 0.0f && STYLE_SET(CA_CSS_PROP_PADDING_LEFT))   nd->padding_left   = style->padding[3];

    /* Margin — CSS fills if zero */
    if (nd->margin_top    <= 0.0f && STYLE_SET(CA_CSS_PROP_MARGIN_TOP))    nd->margin_top    = style->margin[0];
    if (nd->margin_right  <= 0.0f && STYLE_SET(CA_CSS_PROP_MARGIN_RIGHT))  nd->margin_right  = style->margin[1];
    if (nd->margin_bottom <= 0.0f && STYLE_SET(CA_CSS_PROP_MARGIN_BOTTOM)) nd->margin_bottom = style->margin[2];
    if (nd->margin_left   <= 0.0f && STYLE_SET(CA_CSS_PROP_MARGIN_LEFT))   nd->margin_left   = style->margin[3];

    /* Opacity — 0 means not set, default is 1.0 */
    if (nd->opacity <= 0.0f && STYLE_SET(CA_CSS_PROP_OPACITY))
        nd->opacity = style->opacity;

    /* Gap — prefer row/column, fall back to uniform gap */
    if (nd->gap        <= 0.0f && STYLE_SET(CA_CSS_PROP_GAP))        nd->gap        = style->gap;
    if (STYLE_SET(CA_CSS_PROP_TRANSLATE_X)) nd->translate_x = style->translate_x;
    if (STYLE_SET(CA_CSS_PROP_TRANSLATE_Y)) nd->translate_y = style->translate_y;
    if (nd->row_gap    <= 0.0f && STYLE_SET(CA_CSS_PROP_ROW_GAP))    nd->row_gap    = style->row_gap;
    if (nd->column_gap <= 0.0f && STYLE_SET(CA_CSS_PROP_COLUMN_GAP)) nd->column_gap = style->column_gap;

    /* Border radius — uniform and per-corner */
    if (nd->corner_radius <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_RADIUS))
        nd->corner_radius = style->border_radius;
    if (nd->border_radius_tl <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_TOP_LEFT_RADIUS)) {
        nd->border_radius_tl = style->border_radius_tl;
        nd->corner_radii_set |= CA_CORNER_RADIUS_TL_SET;
    }
    if (nd->border_radius_tr <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_TOP_RIGHT_RADIUS)) {
        nd->border_radius_tr = style->border_radius_tr;
        nd->corner_radii_set |= CA_CORNER_RADIUS_TR_SET;
    }
    if (nd->border_radius_br <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_BOTTOM_RIGHT_RADIUS)) {
        nd->border_radius_br = style->border_radius_br;
        nd->corner_radii_set |= CA_CORNER_RADIUS_BR_SET;
    }
    if (nd->border_radius_bl <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_BOTTOM_LEFT_RADIUS)) {
        nd->border_radius_bl = style->border_radius_bl;
        nd->corner_radii_set |= CA_CORNER_RADIUS_BL_SET;
    }

    /* Background color — 0 = transparent = not set.
       Gradient background (CA_CSS_PROP_BACKGROUND) also writes background_color
       for the start stop, so both properties feed nd->background. */
    if (nd->background == 0) {
        if (STYLE_SET(CA_CSS_PROP_BACKGROUND_COLOR))
            nd->background = style->background_color;
        else if (STYLE_SET(CA_CSS_PROP_BACKGROUND) && style->gradient_type != 0)
            nd->background = style->background_color;
    }

    /* Gradient parameters */
    if (nd->gradient_type == 0 && style->gradient_type != 0) {
        nd->gradient_type   = style->gradient_type;
        nd->gradient_color2 = style->gradient_color2;
        nd->gradient_angle  = style->gradient_angle;
        nd->gradient_cx     = style->gradient_cx;
        nd->gradient_cy     = style->gradient_cy;
    }

    /* Direction from flex-direction */
    if (STYLE_SET(CA_CSS_PROP_FLEX_DIRECTION)) {
        switch (style->flex_direction) {
            case CA_CSS_FLEX_ROW:
            case CA_CSS_FLEX_ROW_REVERSE:
                nd->direction = CA_DIR_ROW; break;
            case CA_CSS_FLEX_COLUMN:
            case CA_CSS_FLEX_COLUMN_REVERSE:
                nd->direction = CA_DIR_COLUMN; break;
        }
    }

    /* Alignment */
    if (STYLE_SET(CA_CSS_PROP_ALIGN_ITEMS)) {
        switch (style->align_items) {
            case CA_CSS_ALIGN_FLEX_START: nd->align_items = CA_ALIGN_START;   break;
            case CA_CSS_ALIGN_CENTER:     nd->align_items = CA_ALIGN_CENTER;  break;
            case CA_CSS_ALIGN_FLEX_END:   nd->align_items = CA_ALIGN_END;     break;
            case CA_CSS_ALIGN_STRETCH:    nd->align_items = CA_ALIGN_STRETCH; break;
        }
    }
    if (STYLE_SET(CA_CSS_PROP_ALIGN_SELF)) {
        switch (style->align_self) {
            case CA_CSS_ALIGN_FLEX_START: nd->align_self = CA_ALIGN_START;   break;
            case CA_CSS_ALIGN_CENTER:     nd->align_self = CA_ALIGN_CENTER;  break;
            case CA_CSS_ALIGN_FLEX_END:   nd->align_self = CA_ALIGN_END;     break;
            case CA_CSS_ALIGN_STRETCH:    nd->align_self = CA_ALIGN_STRETCH; break;
        }
    }
    if (STYLE_SET(CA_CSS_PROP_ALIGN_CONTENT))
        nd->align_content = (Ca_Align)style->align_content;
    if (STYLE_SET(CA_CSS_PROP_JUSTIFY_CONTENT)) {
        switch (style->justify_content) {
            case CA_CSS_ALIGN_FLEX_START: nd->justify_content = CA_ALIGN_START;  break;
            case CA_CSS_ALIGN_CENTER:     nd->justify_content = CA_ALIGN_CENTER; break;
            case CA_CSS_ALIGN_FLEX_END:   nd->justify_content = CA_ALIGN_END;    break;
            default:                      nd->justify_content = (Ca_Align)style->justify_content; break;
        }
    }

    /* Overflow — map CSS keyword enum to internal 0-3 values */
    if (STYLE_SET(CA_CSS_PROP_OVERFLOW_X)) {
        switch (style->overflow_x) {
            case CA_CSS_OVERFLOW_HIDDEN:  nd->overflow_x = 1; break;
            case CA_CSS_OVERFLOW_SCROLL:  nd->overflow_x = 2; break;
            case CA_CSS_OVERFLOW_AUTO:    nd->overflow_x = 3; break;
            default:                      nd->overflow_x = 0; break;
        }
    }
    if (STYLE_SET(CA_CSS_PROP_OVERFLOW_Y)) {
        switch (style->overflow_y) {
            case CA_CSS_OVERFLOW_HIDDEN:  nd->overflow_y = 1; break;
            case CA_CSS_OVERFLOW_SCROLL:  nd->overflow_y = 2; break;
            case CA_CSS_OVERFLOW_AUTO:    nd->overflow_y = 3; break;
            default:                      nd->overflow_y = 0; break;
        }
    }

    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_WIDTH)) {
        nd->scrollbar_width = style->scrollbar_width;
        nd->scrollbar_width_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_TRACK_COLOR)) {
        nd->scrollbar_track_color = style->scrollbar_track_color;
        nd->scrollbar_track_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_THUMB_COLOR)) {
        nd->scrollbar_thumb_color = style->scrollbar_thumb_color;
        nd->scrollbar_thumb_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_THUMB_ACTIVE_COLOR)) {
        nd->scrollbar_thumb_active_color = style->scrollbar_thumb_active_color;
        nd->scrollbar_thumb_active_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_RADIUS)) {
        nd->scrollbar_radius = style->scrollbar_radius;
        nd->scrollbar_radius_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_WIDTH)) {
        nd->scrollbar_track_border_width = style->scrollbar_track_border_width;
        nd->scrollbar_track_border_width_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_TOP_COLOR)) {
        nd->scrollbar_track_border_top_color = style->scrollbar_track_border_top_color;
        nd->scrollbar_track_border_top_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_RIGHT_COLOR)) {
        nd->scrollbar_track_border_right_color = style->scrollbar_track_border_right_color;
        nd->scrollbar_track_border_right_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_BOTTOM_COLOR)) {
        nd->scrollbar_track_border_bottom_color = style->scrollbar_track_border_bottom_color;
        nd->scrollbar_track_border_bottom_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_LEFT_COLOR)) {
        nd->scrollbar_track_border_left_color = style->scrollbar_track_border_left_color;
        nd->scrollbar_track_border_left_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_WIDTH)) {
        nd->scrollbar_thumb_border_width = style->scrollbar_thumb_border_width;
        nd->scrollbar_thumb_border_width_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_TOP_COLOR)) {
        nd->scrollbar_thumb_border_top_color = style->scrollbar_thumb_border_top_color;
        nd->scrollbar_thumb_border_top_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_RIGHT_COLOR)) {
        nd->scrollbar_thumb_border_right_color = style->scrollbar_thumb_border_right_color;
        nd->scrollbar_thumb_border_right_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_BOTTOM_COLOR)) {
        nd->scrollbar_thumb_border_bottom_color = style->scrollbar_thumb_border_bottom_color;
        nd->scrollbar_thumb_border_bottom_color_set = true;
    }
    if (STYLE_SET(CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_LEFT_COLOR)) {
        nd->scrollbar_thumb_border_left_color = style->scrollbar_thumb_border_left_color;
        nd->scrollbar_thumb_border_left_color_set = true;
    }

    /* Flex grow/shrink/basis */
    if (nd->flex_grow   <= 0.0f && STYLE_SET(CA_CSS_PROP_FLEX_GROW))   nd->flex_grow   = style->flex_grow;
    if (nd->flex_shrink <= 0.0f && STYLE_SET(CA_CSS_PROP_FLEX_SHRINK)) nd->flex_shrink = style->flex_shrink;
    if (nd->flex_basis  <= 0.0f && STYLE_SET(CA_CSS_PROP_FLEX_BASIS))  nd->flex_basis  = style->flex_basis;
    if (nd->flex_order  == 0    && STYLE_SET(CA_CSS_PROP_ORDER))        nd->flex_order  = style->flex_order;

    /* Flex wrap */
    if (nd->flex_wrap == 0 && STYLE_SET(CA_CSS_PROP_FLEX_WRAP)) {
        if (style->flex_wrap == CA_CSS_WRAP_WRAP) nd->flex_wrap = 1;
    }

    /* Font */
    if (nd->font_size     <= 0.0f && STYLE_SET(CA_CSS_PROP_FONT_SIZE))     nd->font_size     = style->font_size;
    if (nd->line_height   <= 0.0f && STYLE_SET(CA_CSS_PROP_LINE_HEIGHT))   nd->line_height   = style->line_height;
    if (nd->letter_spacing == 0.0f && STYLE_SET(CA_CSS_PROP_LETTER_SPACING)) nd->letter_spacing = style->letter_spacing;
    if (nd->word_spacing   == 0.0f && STYLE_SET(CA_CSS_PROP_WORD_SPACING))   nd->word_spacing   = style->word_spacing;
    if (STYLE_SET(CA_CSS_PROP_FONT_WEIGHT)) {
        nd->font_bold   = style->font_bold;
        nd->font_weight = (uint8_t)(style->font_weight > 255 ? 255 : style->font_weight);
    }
    if (STYLE_SET(CA_CSS_PROP_FONT_STYLE)) nd->font_style = (uint8_t)style->font_style;

    /* Text */
    if (STYLE_SET(CA_CSS_PROP_TEXT_ALIGN)) {
        switch (style->text_align) {
            case CA_CSS_TEXT_ALIGN_LEFT:   nd->text_align = 0; break;
            case CA_CSS_TEXT_ALIGN_CENTER: nd->text_align = 1; break;
            case CA_CSS_TEXT_ALIGN_RIGHT:  nd->text_align = 2; break;
        }
    }
    if (STYLE_SET(CA_CSS_PROP_TEXT_DECORATION)) nd->text_decoration = (uint8_t)style->text_decoration;
    if (STYLE_SET(CA_CSS_PROP_TEXT_DECORATION_STYLE))
        nd->text_decoration_style = (uint8_t)style->text_decoration_style;
    if (STYLE_SET(CA_CSS_PROP_TEXT_DECORATION_COLOR))
        nd->text_decoration_color = style->text_decoration_color;
    if (STYLE_SET(CA_CSS_PROP_TEXT_TRANSFORM))  nd->text_transform  = (uint8_t)style->text_transform;
    if (STYLE_SET(CA_CSS_PROP_WHITE_SPACE))     nd->white_space     = (uint8_t)style->white_space;
    if (nd->text_wrap == 0 && STYLE_SET(CA_CSS_PROP_TEXT_WRAP))
        nd->text_wrap = (uint8_t)style->text_wrap;

    /* Text/foreground color — output separately */
    if (out_color && *out_color == 0 && STYLE_SET(CA_CSS_PROP_COLOR))
        *out_color = style->color;

    /* Visibility */
    if (STYLE_SET(CA_CSS_PROP_VISIBILITY))
        nd->visibility_hidden = (style->visibility != 0);

    /* Aspect ratio */
    if (nd->aspect_ratio <= 0.0f && STYLE_SET(CA_CSS_PROP_ASPECT_RATIO))
        nd->aspect_ratio = style->aspect_ratio;

    /* Box sizing */
    if (STYLE_SET(CA_CSS_PROP_BOX_SIZING))
        nd->box_sizing = (uint8_t)style->box_sizing;

    /* Interaction */
    if (STYLE_SET(CA_CSS_PROP_CURSOR))         nd->cursor         = (uint8_t)style->cursor;
    if (STYLE_SET(CA_CSS_PROP_POINTER_EVENTS)) nd->pointer_events = (uint8_t)style->pointer_events;
    if (STYLE_SET(CA_CSS_PROP_TEXT_OVERFLOW)) nd->text_ellipsis = style->text_overflow != 0;
    if (STYLE_SET(CA_CSS_PROP_USER_SELECT))    nd->user_select    = (uint8_t)style->user_select;

    /* Border — uniform */
    if (nd->border_width <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_WIDTH))
        nd->border_width = style->border_width;
    if (nd->border_color == 0 && STYLE_SET(CA_CSS_PROP_BORDER_COLOR))
        nd->border_color = style->border_color;
    /* Border — per-side */
    if (nd->border_top_w    <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_TOP_WIDTH))    nd->border_top_w    = style->border_top_w;
    if (nd->border_top_c    == 0    && STYLE_SET(CA_CSS_PROP_BORDER_TOP_COLOR))    nd->border_top_c    = style->border_top_c;
    if (nd->border_right_w  <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_RIGHT_WIDTH))  nd->border_right_w  = style->border_right_w;
    if (nd->border_right_c  == 0    && STYLE_SET(CA_CSS_PROP_BORDER_RIGHT_COLOR))  nd->border_right_c  = style->border_right_c;
    if (nd->border_bottom_w <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_BOTTOM_WIDTH)) nd->border_bottom_w = style->border_bottom_w;
    if (nd->border_bottom_c == 0    && STYLE_SET(CA_CSS_PROP_BORDER_BOTTOM_COLOR)) nd->border_bottom_c = style->border_bottom_c;
    if (nd->border_left_w   <= 0.0f && STYLE_SET(CA_CSS_PROP_BORDER_LEFT_WIDTH))   nd->border_left_w   = style->border_left_w;
    if (nd->border_left_c   == 0    && STYLE_SET(CA_CSS_PROP_BORDER_LEFT_COLOR))   nd->border_left_c   = style->border_left_c;
    /* Per-side fallback to uniform border */
    if (style->border_width > 0.0f) {
        if (nd->border_top_w    <= 0.0f) nd->border_top_w    = style->border_width;
        if (nd->border_right_w  <= 0.0f) nd->border_right_w  = style->border_width;
        if (nd->border_bottom_w <= 0.0f) nd->border_bottom_w = style->border_width;
        if (nd->border_left_w   <= 0.0f) nd->border_left_w   = style->border_width;
    }
    if (style->border_color != 0) {
        if (nd->border_top_c    == 0) nd->border_top_c    = style->border_color;
        if (nd->border_right_c  == 0) nd->border_right_c  = style->border_color;
        if (nd->border_bottom_c == 0) nd->border_bottom_c = style->border_color;
        if (nd->border_left_c   == 0) nd->border_left_c   = style->border_color;
    }

    /* Outline */
    if (nd->outline_width  <= 0.0f && STYLE_SET(CA_CSS_PROP_OUTLINE_WIDTH))  nd->outline_width  = style->outline_width;
    if (nd->outline_color  == 0    && STYLE_SET(CA_CSS_PROP_OUTLINE_COLOR))  nd->outline_color  = style->outline_color;
    if (nd->outline_offset == 0.0f && STYLE_SET(CA_CSS_PROP_OUTLINE_OFFSET)) nd->outline_offset = style->outline_offset;

    /* Box shadow — last rule wins (same as rest of cascade).
     * Both box-shadow shorthand and individual shadow-* properties write
     * into the same style struct fields, so they compose naturally. */
    if (STYLE_SET(CA_CSS_PROP_BOX_SHADOW)) {
        nd->shadow_offset_x = style->shadow_offset_x;
        nd->shadow_offset_y = style->shadow_offset_y;
        nd->shadow_blur     = style->shadow_blur;
        nd->shadow_color    = style->shadow_color;
        nd->shadow_inset    = style->shadow_inset;
    }
    if (STYLE_SET(CA_CSS_PROP_SHADOW_OFFSET_X)) nd->shadow_offset_x = style->shadow_offset_x;
    if (STYLE_SET(CA_CSS_PROP_SHADOW_OFFSET_Y)) nd->shadow_offset_y = style->shadow_offset_y;
    if (STYLE_SET(CA_CSS_PROP_SHADOW_BLUR))     nd->shadow_blur     = style->shadow_blur;
    if (STYLE_SET(CA_CSS_PROP_SHADOW_COLOR))    nd->shadow_color    = style->shadow_color;
    if (STYLE_SET(CA_CSS_PROP_GLOW_RADIUS)) nd->glow_radius = style->glow_radius;
    if (STYLE_SET(CA_CSS_PROP_GLOW_COLOR)) nd->glow_color = style->glow_color;

    /* Backdrop filter — last rule wins */
    if (STYLE_SET(CA_CSS_PROP_BACKDROP_FILTER)) nd->backdrop_blur = style->backdrop_blur;
    if (STYLE_SET(CA_CSS_PROP_MASK_IMAGE)) nd->mask_image = style->mask_image;
    if (STYLE_SET(CA_CSS_PROP_BACKDROP_CUTOUT)) nd->backdrop_cutout = style->backdrop_cutout;
    if (STYLE_SET(CA_CSS_PROP_AMBIENT_LIGHT)) nd->ambient_light = style->ambient_light;

    /* Z-index */
    if (nd->z_index == 0 && STYLE_SET(CA_CSS_PROP_Z_INDEX))
        nd->z_index = (int16_t)style->z_index;
}
