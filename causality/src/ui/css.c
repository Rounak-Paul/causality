// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* css.c — CSS tokenizer + recursive descent parser */
#include "css.h"
#include "style.h"
#include "motion_lists.h"
#include "mask.h"
#include "causality_config.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ============================================================
   TOKENIZER
   ============================================================ */

typedef enum {
    TOK_EOF = 0,
    TOK_IDENT,
    TOK_HASH,       /* #rrggbb / #rgb */
    TOK_NUMBER,     /* e.g. 10, 10.5 */
    TOK_DIMENSION,  /* number + unit, e.g. 10px, 50% */
    TOK_STRING,
    TOK_COLON,
    TOK_SEMICOLON,
    TOK_COMMA,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_DOT,
    TOK_STAR,
    TOK_GT,
    TOK_PLUS,       /* '+' — sibling combinator or sign */
    TOK_TILDE,      /* '~' — sibling combinator */
    TOK_BANG,       /* '!' — introduces `important` */
    TOK_MINUS,      /* '-' — only emitted in selector-context: --vars start with -- */
    TOK_DBLDASH,    /* '--' — start of a custom-property name */
    TOK_WS,         /* significant whitespace (descendant combinator) */
    TOK_FUNCTION,   /* ident( — e.g. rgb( */
    TOK_AT,         /* '@' — introduces an at-rule (@media, @font-face,
                        @import, @keyframes, etc.). None of these are
                        implemented; see skip_at_rule in the top-level
                        parse loop — they are recognized only so they
                        can be skipped without aborting the rest of the
                        stylesheet. */
} TokType;

typedef struct {
    TokType type;
    char    text[256];
    float   number;
    char    unit[16];
} Token;

typedef struct {
    const char *src;
    int         pos;
    int         len;
} Lexer;

static void lexer_init(Lexer *lex, const char *src)
{
    lex->src = src;
    lex->pos = 0;
    lex->len = (int)strlen(src);
}

static char peek(const Lexer *lex)
{
    return (lex->pos < lex->len) ? lex->src[lex->pos] : '\0';
}

static char advance(Lexer *lex)
{
    if (lex->pos < lex->len) return lex->src[lex->pos++];
    return '\0';
}

static void skip_comment(Lexer *lex)
{
    /* Already consumed '/' — check for '*' */
    if (peek(lex) == '*') {
        advance(lex);
        while (lex->pos < lex->len) {
            if (lex->src[lex->pos] == '*' && lex->pos + 1 < lex->len &&
                lex->src[lex->pos + 1] == '/') {
                lex->pos += 2;
                return;
            }
            lex->pos++;
        }
    }
}

static bool is_ident_start(char c)
{
    return isalpha((unsigned char)c) || c == '_' || c == '-';
}

static bool is_ident_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

static Token next_token(Lexer *lex)
{
    Token tok = {0};

    /* Skip whitespace, tracking if any was found */
    bool had_ws = false;
    while (lex->pos < lex->len) {
        char c = peek(lex);
        if (c == '/' && lex->pos + 1 < lex->len && lex->src[lex->pos + 1] == '*') {
            advance(lex);
            skip_comment(lex);
            had_ws = true;
        } else if (isspace((unsigned char)c)) {
            advance(lex);
            had_ws = true;
        } else {
            break;
        }
    }

    if (lex->pos >= lex->len) { tok.type = TOK_EOF; return tok; }

    char c = peek(lex);

    /* Significant whitespace (for descendant combinator) — only between
       selectors, not around punctuation. We return it, and the parser
       decides whether to use it. */
    if (had_ws && is_ident_start(c)) {
        /* Don't consume the ident yet; return WS token */
        tok.type = TOK_WS;
        tok.text[0] = ' ';
        tok.text[1] = '\0';
        return tok;
    }
    if (had_ws && (c == '.' || c == '#' || c == '*' || c == ':' ||
                   c == '[' || c == '+' || c == '~')) {
        tok.type = TOK_WS;
        tok.text[0] = ' ';
        tok.text[1] = '\0';
        return tok;
    }

    /* Custom-property name starts with `--` (only treated as such in
       declaration context — the property-name parser checks for this). */
    if (c == '-' && lex->pos + 1 < lex->len && lex->src[lex->pos + 1] == '-') {
        /* Lex as identifier so the parser can use lookup_property() and
           detect the `--` prefix uniformly. */
        int i = 0;
        while (i < 255 && (is_ident_char(peek(lex)) || peek(lex) == '-'))
            tok.text[i++] = advance(lex);
        tok.text[i] = '\0';
        tok.type = TOK_IDENT;
        return tok;
    }

    /* Hash (#color or #id) */
    if (c == '#') {
        advance(lex);
        int i = 0;
        while (i < 255 && isxdigit((unsigned char)peek(lex)))
            tok.text[i++] = advance(lex);
        tok.text[i] = '\0';
        tok.type = TOK_HASH;
        return tok;
    }

    /* Number / dimension; a '-' directly before a digit (or `.digit`) is the number's sign. */
    const char after_sign = lex->pos + 2 < lex->len ? lex->src[lex->pos + 2] : '\0';
    const bool negative = c == '-' && lex->pos + 1 < lex->len &&
        (isdigit((unsigned char)lex->src[lex->pos + 1]) ||
         (lex->src[lex->pos + 1] == '.' && isdigit((unsigned char)after_sign)));
    if (negative || isdigit((unsigned char)c) || (c == '.' && lex->pos + 1 < lex->len &&
        isdigit((unsigned char)lex->src[lex->pos + 1]))) {
        int i = 0;
        bool dot = false;
        if (negative) tok.text[i++] = advance(lex);
        while (i < 255) {
            char d = peek(lex);
            if (isdigit((unsigned char)d)) { tok.text[i++] = advance(lex); }
            else if (d == '.' && !dot) { dot = true; tok.text[i++] = advance(lex); }
            else break;
        }
        tok.text[i] = '\0';
        tok.number = (float)atof(tok.text);

        /* Check for unit */
        int u = 0;
        while (u < 15 && isalpha((unsigned char)peek(lex)))
            tok.unit[u++] = advance(lex);
        tok.unit[u] = '\0';

        /* Check for % */
        if (u == 0 && peek(lex) == '%') {
            tok.unit[0] = '%';
            tok.unit[1] = '\0';
            advance(lex);
        }

        tok.type = (tok.unit[0] != '\0') ? TOK_DIMENSION : TOK_NUMBER;
        return tok;
    }

    /* Identifier or function */
    if (is_ident_start(c)) {
        int i = 0;
        while (i < 255 && is_ident_char(peek(lex)))
            tok.text[i++] = advance(lex);
        tok.text[i] = '\0';

        /* Check for function: ident( */
        if (peek(lex) == '(') {
            advance(lex);
            tok.type = TOK_FUNCTION;
        } else {
            tok.type = TOK_IDENT;
        }
        return tok;
    }

    /* String */
    if (c == '"' || c == '\'') {
        char quote = advance(lex);
        int i = 0;
        while (i < 255 && peek(lex) != quote && peek(lex) != '\0')
            tok.text[i++] = advance(lex);
        tok.text[i] = '\0';
        if (peek(lex) == quote) advance(lex);
        tok.type = TOK_STRING;
        return tok;
    }

    /* Single character tokens */
    advance(lex);
    tok.text[0] = c;
    tok.text[1] = '\0';
    switch (c) {
        case ':': tok.type = TOK_COLON;     break;
        case ';': tok.type = TOK_SEMICOLON; break;
        case ',': tok.type = TOK_COMMA;     break;
        case '{': tok.type = TOK_LBRACE;    break;
        case '}': tok.type = TOK_RBRACE;    break;
        case '(': tok.type = TOK_LPAREN;    break;
        case ')': tok.type = TOK_RPAREN;    break;
        case '[': tok.type = TOK_LBRACKET;  break;
        case ']': tok.type = TOK_RBRACKET;  break;
        case '.': tok.type = TOK_DOT;       break;
        case '*': tok.type = TOK_STAR;      break;
        case '>': tok.type = TOK_GT;        break;
        case '+': tok.type = TOK_PLUS;      break;
        case '~': tok.type = TOK_TILDE;     break;
        case '!': tok.type = TOK_BANG;      break;
        case '@': tok.type = TOK_AT;        break;
        default:  tok.type = TOK_EOF;       break; /* unexpected char, skip */
    }
    return tok;
}

/* ============================================================
   TOKEN BUFFER — allows lookahead + ungetting
   ============================================================ */

#define TOK_BUF_SIZE 4

typedef struct {
    Lexer lex;
    Token buffer[TOK_BUF_SIZE];
    int   buf_count;
    /* Current stylesheet — needed by parse_value to intern var() names
       and by parse_declarations to hoist :root custom properties. */
    Ca_Stylesheet *ss;
    /* True while parsing declarations of a rule whose selector list is
       exactly `:root`. Custom properties are only hoisted then. */
    bool           in_root_rule;
    bool           allocation_failed;
} Parser;

static void parser_init(Parser *p, const char *src)
{
    lexer_init(&p->lex, src);
    p->buf_count    = 0;
    p->ss           = NULL;
    p->in_root_rule = false;
    p->allocation_failed = false;
}

static Token parser_next(Parser *p)
{
    if (p->buf_count > 0)
        return p->buffer[--p->buf_count];
    return next_token(&p->lex);
}

static Token parser_peek(Parser *p)
{
    Token t = parser_next(p);
    p->buffer[p->buf_count++] = t;
    return t;
}

static void parser_unget(Parser *p, Token t)
{
    if (p->buf_count < TOK_BUF_SIZE)
        p->buffer[p->buf_count++] = t;
}

static bool parser_expect(Parser *p, TokType type)
{
    Token t = parser_next(p);
    return t.type == type;
}

/* Skip WS tokens */
static void skip_ws(Parser *p)
{
    while (parser_peek(p).type == TOK_WS)
        parser_next(p);
}

/* ============================================================
   COLOR PARSING
   ============================================================ */

static uint32_t parse_hex_color(const char *hex)
{
    int len = (int)strlen(hex);
    uint32_t r = 0, g = 0, b = 0, a = 255;

    if (len == 3) {
        /* #RGB → #RRGGBB */
        sscanf(hex, "%1x%1x%1x", &r, &g, &b);
        r = r * 17; g = g * 17; b = b * 17;
    } else if (len == 4) {
        /* #RGBA */
        sscanf(hex, "%1x%1x%1x%1x", &r, &g, &b, &a);
        r = r * 17; g = g * 17; b = b * 17; a = a * 17;
    } else if (len == 6) {
        sscanf(hex, "%2x%2x%2x", &r, &g, &b);
    } else if (len == 8) {
        sscanf(hex, "%2x%2x%2x%2x", &r, &g, &b, &a);
    }

    return (r << 24) | (g << 16) | (b << 8) | a;
}

/* Named CSS colors — just the common ones */
static bool lookup_named_color(const char *name, uint32_t *out)
{
    struct { const char *n; uint32_t c; } colors[] = {
        { "transparent", 0x00000000 },
        { "black",       0x000000FF },
        { "white",       0xFFFFFFFF },
        { "red",         0xFF0000FF },
        { "green",       0x008000FF },
        { "blue",        0x0000FFFF },
        { "yellow",      0xFFFF00FF },
        { "cyan",        0x00FFFFFF },
        { "magenta",     0xFF00FFFF },
        { "orange",      0xFFA500FF },
        { "purple",      0x800080FF },
        { "pink",        0xFFC0CBFF },
        { "grey",        0x808080FF },
        { "gray",        0x808080FF },
        { "darkgray",    0xA9A9A9FF },
        { "darkgrey",    0xA9A9A9FF },
        { "lightgray",   0xD3D3D3FF },
        { "lightgrey",   0xD3D3D3FF },
        { "silver",      0xC0C0C0FF },
        { "navy",        0x000080FF },
        { "teal",        0x008080FF },
        { "maroon",      0x800000FF },
        { "olive",       0x808000FF },
        { "lime",        0x00FF00FF },
        { "aqua",        0x00FFFFFF },
        { "fuchsia",     0xFF00FFFF },
        { "coral",       0xFF7F50FF },
        { "tomato",      0xFF6347FF },
        { "gold",        0xFFD700FF },
        { "indigo",      0x4B0082FF },
        { "violet",      0xEE82EEFF },
        { "brown",       0xA52A2AFF },
        { "wheat",       0xF5DEB3FF },
        { "ivory",       0xFFFFF0FF },
        { "beige",       0xF5F5DCFF },
        { "linen",       0xFAF0E6FF },
        { "salmon",      0xFA8072FF },
        { "khaki",       0xF0E68CFF },
        { "plum",        0xDDA0DDFF },
        { "orchid",      0xDA70D6FF },
        { "tan",         0xD2B48CFF },
        { "crimson",     0xDC143CFF },
        { "turquoise",   0x40E0D0FF },
        { "steelblue",   0x4682B4FF },
        { "slategray",   0x708090FF },
        { "slategrey",   0x708090FF },
        { "skyblue",     0x87CEEBFF },
        { "royalblue",   0x4169E1FF },
        { "dodgerblue",  0x1E90FFFF },
        { "firebrick",   0xB22222FF },
        { "forestgreen", 0x228B22FF },
        { "seagreen",    0x2E8B57FF },
        { "darkblue",    0x00008BFF },
        { "darkgreen",   0x006400FF },
        { "darkred",     0x8B0000FF },
    };
    int count = (int)(sizeof(colors) / sizeof(colors[0]));

    /* Case-insensitive comparison */
    for (int i = 0; i < count; ++i) {
        if (strcasecmp(name, colors[i].n) == 0) {
            *out = colors[i].c;
            return true;
        }
    }
    return false;
}

/* Parse rgb(r,g,b) or rgba(r,g,b,a) — parser already consumed the function token */
static uint32_t parse_rgb_func(Parser *p, bool has_alpha)
{
    float vals[4] = { 0, 0, 0, 1.0f };
    int max_args = has_alpha ? 4 : 3;
    bool closed = false;

    for (int i = 0; i < max_args; ++i) {
        skip_ws(p);
        Token t = parser_next(p);
        if (t.type == TOK_NUMBER || t.type == TOK_DIMENSION)
            vals[i] = t.number;
        skip_ws(p);
        Token comma = parser_next(p);
        if (comma.type == TOK_RPAREN) { closed = true; break; }
    }

    /* The last argument's separator is the closing paren; only consume
       further when extra arguments precede it, so an enclosing function's
       paren (e.g. gradient stops) is never taken. */
    while (!closed) {
        Token t = parser_next(p);
        if (t.type == TOK_RPAREN || t.type == TOK_EOF) closed = true;
    }

    uint32_t r = (uint32_t)(vals[0] > 255 ? 255 : (vals[0] < 0 ? 0 : vals[0]));
    uint32_t g = (uint32_t)(vals[1] > 255 ? 255 : (vals[1] < 0 ? 0 : vals[1]));
    uint32_t b = (uint32_t)(vals[2] > 255 ? 255 : (vals[2] < 0 ? 0 : vals[2]));
    uint32_t a = (uint32_t)(vals[3] * 255.0f);
    if (a > 255) a = 255;

    return (r << 24) | (g << 16) | (b << 8) | a;
}

/* HSL -> RGB conversion. h: 0..360 degrees, s/l: 0..1 fractions. */
static void hsl_to_rgb(float h, float s, float l, float *r, float *g, float *b)
{
    /* Normalise hue into [0,360) */
    h = fmodf(h, 360.0f);
    if (h < 0) h += 360.0f;

    float c = (1.0f - fabsf(2.0f * l - 1.0f)) * s;
    float hp = h / 60.0f;
    float x  = c * (1.0f - fabsf(fmodf(hp, 2.0f) - 1.0f));
    float r1=0,g1=0,b1=0;
    if      (hp < 1) { r1 = c; g1 = x; }
    else if (hp < 2) { r1 = x; g1 = c; }
    else if (hp < 3) { g1 = c; b1 = x; }
    else if (hp < 4) { g1 = x; b1 = c; }
    else if (hp < 5) { r1 = x; b1 = c; }
    else             { r1 = c; b1 = x; }
    float m = l - c * 0.5f;
    *r = r1 + m; *g = g1 + m; *b = b1 + m;
}

/* Parse hsl(h, s%, l%) or hsla(...). */
static uint32_t parse_hsl_func(Parser *p, bool has_alpha)
{
    float h = 0, s = 0, l = 0, a = 1.0f;
    int max_args = has_alpha ? 4 : 3;
    float vals[4] = { 0, 0, 0, 1.0f };
    bool closed = false;

    for (int i = 0; i < max_args; ++i) {
        skip_ws(p);
        Token t = parser_next(p);
        if (t.type == TOK_NUMBER || t.type == TOK_DIMENSION) {
            vals[i] = t.number;
            /* Saturation / lightness are typically percentages; if the token
               carries a % unit it's already a percentage — we'll divide by
               100 below. Hue may carry `deg` which we treat as degrees. */
            if (i == 1 || i == 2) {
                if (t.type == TOK_DIMENSION && strcmp(t.unit, "%") == 0)
                    vals[i] /= 100.0f;
            }
        }
        skip_ws(p);
        Token comma = parser_next(p);
        if (comma.type == TOK_RPAREN) { closed = true; break; }
    }
    while (!closed) {
        Token tt = parser_next(p);
        if (tt.type == TOK_RPAREN || tt.type == TOK_EOF) closed = true;
    }

    h = vals[0]; s = vals[1]; l = vals[2]; a = has_alpha ? vals[3] : 1.0f;
    if (s < 0) s = 0; if (s > 1) s = 1;
    if (l < 0) l = 0; if (l > 1) l = 1;
    if (a < 0) a = 0; if (a > 1) a = 1;

    float rf, gf, bf;
    hsl_to_rgb(h, s, l, &rf, &gf, &bf);
    uint32_t r = (uint32_t)(rf * 255.0f + 0.5f); if (r > 255) r = 255;
    uint32_t g = (uint32_t)(gf * 255.0f + 0.5f); if (g > 255) g = 255;
    uint32_t b = (uint32_t)(bf * 255.0f + 0.5f); if (b > 255) b = 255;
    uint32_t ai = (uint32_t)(a * 255.0f + 0.5f); if (ai > 255) ai = 255;
    return (r << 24) | (g << 16) | (b << 8) | ai;
}

/* OKLCH -> linear sRGB -> gamma sRGB conversion. */
static uint32_t parse_oklch_func(Parser *p)
{
    float L = 0.0f, C = 0.0f, H = 0.0f, alpha = 1.0f;
    float vals[4] = {0, 0, 0, 1.0f};
    int idx = 0;
    bool after_slash = false;

    while (idx < 4) {
        skip_ws(p);
        Token t = parser_peek(p);
        if (t.type == TOK_RPAREN || t.type == TOK_EOF) { parser_next(p); break; }
        if (t.type == TOK_IDENT && strcmp(t.text, "/") == 0) {
            parser_next(p); after_slash = true; continue;
        }
        /* handle slash as operator */
        parser_next(p);
        if (t.type == TOK_NUMBER || t.type == TOK_DIMENSION) {
            if (after_slash) { alpha = t.number; if (t.type == TOK_DIMENSION && strcmp(t.unit, "%") == 0) alpha /= 100.0f; }
            else { vals[idx++] = t.number; if (t.type == TOK_DIMENSION && strcmp(t.unit, "%") == 0 && idx == 1) vals[idx-1] /= 100.0f; }
        } else if (t.type == TOK_SEMICOLON || t.type == TOK_COMMA) { continue; }
    }
    L = vals[0]; C = vals[1]; H = vals[2];
    if (alpha < 0) alpha = 0; if (alpha > 1) alpha = 1;

    float hr = H * 3.14159265358979323846f / 180.0f;
    float a_ok = C * cosf(hr);
    float b_ok = C * sinf(hr);

    /* OKLab -> linear sRGB via D65 matrix */
    float ll = L + 0.3963377774f * a_ok + 0.2158037573f * b_ok;
    float mm = L - 0.1055613458f * a_ok - 0.0638541728f * b_ok;
    float ss = L - 0.0894841775f * a_ok - 1.2914855480f * b_ok;
    ll = ll*ll*ll; mm = mm*mm*mm; ss = ss*ss*ss;

    float lr =  4.0767416621f*ll - 3.3077115913f*mm + 0.2309699292f*ss;
    float lg = -1.2684380046f*ll + 2.6097574011f*mm - 0.3413193965f*ss;
    float lb = -0.0041960863f*ll - 0.7034186147f*mm + 1.7076147010f*ss;

    /* Linear -> gamma sRGB */
    #define OKLCH_GAMMA(x) ((x) <= 0.0031308f ? (x)*12.92f : 1.055f*powf((x),1.0f/2.4f)-0.055f)
    float rf = OKLCH_GAMMA(lr); float gf = OKLCH_GAMMA(lg); float bf = OKLCH_GAMMA(lb);
    #undef OKLCH_GAMMA
    if (rf < 0) rf = 0; if (rf > 1) rf = 1;
    if (gf < 0) gf = 0; if (gf > 1) gf = 1;
    if (bf < 0) bf = 0; if (bf > 1) bf = 1;

    uint32_t r = (uint32_t)(rf*255.0f+0.5f);
    uint32_t g = (uint32_t)(gf*255.0f+0.5f);
    uint32_t b = (uint32_t)(bf*255.0f+0.5f);
    uint32_t ai= (uint32_t)(alpha*255.0f+0.5f);
    if (r>255) r=255; if (g>255) g=255; if (b>255) b=255; if (ai>255) ai=255;
    return (r<<24)|(g<<16)|(b<<8)|ai;
}

/* Blends two CSS colors with given percentage weight.
   color-mix(in sRGB, color1 p1%, color2 p2%) */
static uint32_t parse_color_mix_func(Parser *p)
{
    /* Skip "in <colorspace>," */
    int depth = 0;
    bool past_comma1 = false;
    uint32_t c1 = 0x000000FFu, c2 = 0xFFFFFFFFu;
    float p1 = 50.0f, p2 = 50.0f;
    int color_idx = 0;

    (void)depth;
    /* consume "in sRGB ," */
    skip_ws(p);
    Token colorspace = parser_next(p); /* 'in' */
    if (colorspace.type == TOK_IDENT && strcasecmp(colorspace.text, "in") == 0) {
        skip_ws(p);
        parser_next(p); /* e.g. 'sRGB' */
        skip_ws(p);
        Token comma = parser_next(p); /* comma */
        (void)comma;
    }
    past_comma1 = true;
    (void)past_comma1;

    /* Parse up to two color entries */
    while (color_idx < 2) {
        skip_ws(p);
        Token t = parser_peek(p);
        if (t.type == TOK_RPAREN || t.type == TOK_EOF) { parser_next(p); break; }

        uint32_t color = 0;
        bool got_color = false;

        if (t.type == TOK_HASH) {
            parser_next(p);
            color = parse_hex_color(t.text); got_color = true;
        } else if (t.type == TOK_FUNCTION) {
            parser_next(p);
            if      (strcasecmp(t.text, "rgb")  == 0) { color = parse_rgb_func(p, false); got_color = true; }
            else if (strcasecmp(t.text, "rgba") == 0) { color = parse_rgb_func(p, true);  got_color = true; }
            else if (strcasecmp(t.text, "hsl")  == 0) { color = parse_hsl_func(p, false); got_color = true; }
            else if (strcasecmp(t.text, "hsla") == 0) { color = parse_hsl_func(p, true);  got_color = true; }
            else if (strcasecmp(t.text, "oklch")== 0) { color = parse_oklch_func(p);      got_color = true; }
            else {
                int d = 1;
                while (d > 0) { Token tt = parser_next(p); if (tt.type == TOK_LPAREN || tt.type == TOK_FUNCTION) d++; else if (tt.type == TOK_RPAREN) d--; else if (tt.type == TOK_EOF) break; }
            }
        } else if (t.type == TOK_IDENT) {
            parser_next(p);
            if (!lookup_named_color(t.text, &color)) color = 0x000000FFu;
            got_color = true;
        } else {
            parser_next(p);
            continue;
        }

        /* optional percentage following the color */
        skip_ws(p);
        Token pk = parser_peek(p);
        float pct = (color_idx == 0) ? 50.0f : 50.0f;
        if (pk.type == TOK_DIMENSION && strcmp(pk.unit, "%") == 0) {
            parser_next(p);
            pct = pk.number;
        }

        if (got_color) {
            if (color_idx == 0) { c1 = color; p1 = pct; }
            else                { c2 = color; p2 = pct; }
            color_idx++;
        }

        skip_ws(p);
        pk = parser_peek(p);
        if (pk.type == TOK_COMMA) { parser_next(p); continue; }
        if (pk.type == TOK_RPAREN) { parser_next(p); break; }
    }

    /* consume ) if still open */
    Token t = parser_peek(p);
    if (t.type == TOK_RPAREN) parser_next(p);

    float total = p1 + p2;
    if (total <= 0) total = 100.0f;
    float w1 = p1 / total, w2 = p2 / total;

    float r = ((c1 >> 24) & 0xFF) * w1 + ((c2 >> 24) & 0xFF) * w2;
    float g = ((c1 >> 16) & 0xFF) * w1 + ((c2 >> 16) & 0xFF) * w2;
    float b = ((c1 >>  8) & 0xFF) * w1 + ((c2 >>  8) & 0xFF) * w2;
    float a = ( c1        & 0xFF) * w1 + ( c2        & 0xFF) * w2;

    #define CM_CLAMP(x) ((x) > 255 ? 255 : ((x) < 0 ? 0 : (uint32_t)((x)+0.5f)))
    return (CM_CLAMP(r) << 24) | (CM_CLAMP(g) << 16) | (CM_CLAMP(b) << 8) | CM_CLAMP(a);
    #undef CM_CLAMP
}

/* calc() — left-associative flat expression, returns pixel value. */
static float parse_calc_expr(Parser *p)
{
    float result = 0.0f;
    char op = '+';
    int depth = 1; /* we're already inside the first '(' */

    while (1) {
        skip_ws(p);
        Token t = parser_next(p);

        if (t.type == TOK_RPAREN || t.type == TOK_EOF) {
            depth--;
            if (depth <= 0) break;
        }
        if (t.type == TOK_LPAREN || t.type == TOK_FUNCTION) {
            depth++;
            float inner = parse_calc_expr(p);
            float term = inner;
            if      (op == '+') result += term;
            else if (op == '-') result -= term;
            else if (op == '*') result *= term;
            else if (op == '/' && inner != 0.0f) result /= inner;
            continue;
        }
        if (t.type == TOK_NUMBER || t.type == TOK_DIMENSION) {
            float v = t.number;
            if (t.type == TOK_DIMENSION) {
                if      (strcmp(t.unit, "em")  == 0) v *= 16.0f;
                else if (strcmp(t.unit, "rem") == 0) v *= 16.0f;
                else if (strcmp(t.unit, "vw")  == 0) v *= 19.2f;
                else if (strcmp(t.unit, "vh")  == 0) v *= 10.8f;
                else if (strcmp(t.unit, "pt")  == 0) v *= (96.0f/72.0f);
                else if (strcmp(t.unit, "cm")  == 0) v *= 37.795f;
                else if (strcmp(t.unit, "mm")  == 0) v *= 3.7795f;
                else if (strcmp(t.unit, "in")  == 0) v *= 96.0f;
            }
            if      (op == '+') result += v;
            else if (op == '-') result -= v;
            else if (op == '*') result *= v;
            else if (op == '/' && v != 0.0f) result /= v;
            else if (op == 0) result = v;
            op = 0;
            continue;
        }
        if (t.type == TOK_PLUS)  { op = '+'; continue; }
        if (t.type == TOK_MINUS || (t.type == TOK_IDENT && strcmp(t.text, "-") == 0)) { op = '-'; continue; }
        if (t.type == TOK_STAR)  { op = '*'; continue; }
        /* '/' would need a special token — skip unknown */
    }
    return result;
}

/* ============================================================
   STRING POOL (intern var-name strings in stylesheet)
   ============================================================ */

int ca_css_intern(Ca_Stylesheet *ss, const char *s)
{
    if (!ss || !s) return -1;
    int len = (int)strlen(s);
    /* Search for an existing copy. */
    int i = 0;
    while (i < ss->str_pool_used) {
        int rem = ss->str_pool_used - i;
        int sl  = (int)strnlen(ss->str_pool + i, rem);
        if (sl == len && strcmp(ss->str_pool + i, s) == 0)
            return i;
        i += sl + 1;
        if (sl == rem) break; /* shouldn't happen — pool always NUL-terminated */
    }
    if ((size_t)ss->str_pool_used > SIZE_MAX - (size_t)len - 1u ||
        !ca_dyn_array_resize(&ss->str_pool_storage,
                             (size_t)ss->str_pool_used + (size_t)len + 1u))
        return -1;
    ss->str_pool = ss->str_pool_storage.data;
    int offset = ss->str_pool_used;
    memcpy(ss->str_pool + offset, s, len + 1);
    ss->str_pool_used += len + 1;
    return offset;
}

const char *ca_css_str(const Ca_Stylesheet *ss, int offset)
{
    if (!ss || offset < 0 || offset >= ss->str_pool_used) return NULL;
    return ss->str_pool + offset;
}

bool ca_css_set_color_var(Ca_Stylesheet *ss, const char *name, uint32_t color)
{
    if (!ss || !name || strlen(name) >= CA_CSS_VAR_NAME_MAX) return false;
    Ca_CssValue value = { .type = CA_CSS_VAL_COLOR, .color = color };
    for (int i = 0; i < ss->var_count; ++i) {
        if (strcmp(ss->vars[i].name, name) == 0) {
            ss->vars[i].value = value;
            return true;
        }
    }
    Ca_CssVar variable = {0};
    snprintf(variable.name, sizeof(variable.name), "%s", name);
    variable.value = value;
    if (!ca_dyn_array_push(&ss->var_storage, &variable)) return false;
    ss->vars = ss->var_storage.data;
    ss->var_count = (int)ss->var_storage.count;
    return true;
}

/* ============================================================
   PROPERTY NAME LOOKUP
   ============================================================ */

static Ca_CssPropId lookup_property(const char *name)
{
    struct { const char *n; Ca_CssPropId id; } props[] = {
        { "width",                     CA_CSS_PROP_WIDTH },
        { "height",                    CA_CSS_PROP_HEIGHT },
        { "min-width",                 CA_CSS_PROP_MIN_WIDTH },
        { "max-width",                 CA_CSS_PROP_MAX_WIDTH },
        { "min-height",                CA_CSS_PROP_MIN_HEIGHT },
        { "max-height",                CA_CSS_PROP_MAX_HEIGHT },
        { "position",                  CA_CSS_PROP_POSITION },
        { "left",                      CA_CSS_PROP_LEFT },
        { "right",                     CA_CSS_PROP_RIGHT },
        { "top",                       CA_CSS_PROP_TOP },
        { "bottom",                    CA_CSS_PROP_BOTTOM },
        { "padding-top",               CA_CSS_PROP_PADDING_TOP },
        { "padding-right",             CA_CSS_PROP_PADDING_RIGHT },
        { "padding-bottom",            CA_CSS_PROP_PADDING_BOTTOM },
        { "padding-left",              CA_CSS_PROP_PADDING_LEFT },
        { "margin-top",                CA_CSS_PROP_MARGIN_TOP },
        { "margin-right",              CA_CSS_PROP_MARGIN_RIGHT },
        { "margin-bottom",             CA_CSS_PROP_MARGIN_BOTTOM },
        { "margin-left",               CA_CSS_PROP_MARGIN_LEFT },
        { "gap",                       CA_CSS_PROP_GAP },
        { "row-gap",                   CA_CSS_PROP_ROW_GAP },
        { "column-gap",                CA_CSS_PROP_COLUMN_GAP },
        { "display",                   CA_CSS_PROP_DISPLAY },
        { "flex-direction",            CA_CSS_PROP_FLEX_DIRECTION },
        { "flex-wrap",                 CA_CSS_PROP_FLEX_WRAP },
        { "align-items",               CA_CSS_PROP_ALIGN_ITEMS },
        { "align-self",                CA_CSS_PROP_ALIGN_SELF },
        { "align-content",             CA_CSS_PROP_ALIGN_CONTENT },
        { "justify-content",           CA_CSS_PROP_JUSTIFY_CONTENT },
        { "justify-self",              CA_CSS_PROP_JUSTIFY_SELF },
        { "flex-grow",                 CA_CSS_PROP_FLEX_GROW },
        { "flex-shrink",               CA_CSS_PROP_FLEX_SHRINK },
        { "flex-basis",                CA_CSS_PROP_FLEX_BASIS },
        { "order",                     CA_CSS_PROP_ORDER },
        { "background-color",          CA_CSS_PROP_BACKGROUND_COLOR },
        { "background",                CA_CSS_PROP_BACKGROUND },
        { "color",                     CA_CSS_PROP_COLOR },
        { "border-radius",             CA_CSS_PROP_BORDER_RADIUS },
        { "border-top-left-radius",    CA_CSS_PROP_BORDER_TOP_LEFT_RADIUS },
        { "border-top-right-radius",   CA_CSS_PROP_BORDER_TOP_RIGHT_RADIUS },
        { "border-bottom-right-radius",CA_CSS_PROP_BORDER_BOTTOM_RIGHT_RADIUS },
        { "border-bottom-left-radius", CA_CSS_PROP_BORDER_BOTTOM_LEFT_RADIUS },
        { "opacity",                   CA_CSS_PROP_OPACITY },
        { "visibility",                CA_CSS_PROP_VISIBILITY },
        { "font-size",                 CA_CSS_PROP_FONT_SIZE },
        { "font-weight",               CA_CSS_PROP_FONT_WEIGHT },
        { "font-style",                CA_CSS_PROP_FONT_STYLE },
        { "line-height",               CA_CSS_PROP_LINE_HEIGHT },
        { "letter-spacing",            CA_CSS_PROP_LETTER_SPACING },
        { "word-spacing",              CA_CSS_PROP_WORD_SPACING },
        { "text-align",                CA_CSS_PROP_TEXT_ALIGN },
        { "text-decoration",           CA_CSS_PROP_TEXT_DECORATION },
        { "text-decoration-style",     CA_CSS_PROP_TEXT_DECORATION_STYLE },
        { "text-decoration-color",     CA_CSS_PROP_TEXT_DECORATION_COLOR },
        { "text-transform",            CA_CSS_PROP_TEXT_TRANSFORM },
        { "white-space",               CA_CSS_PROP_WHITE_SPACE },
        { "overflow",                  CA_CSS_PROP_OVERFLOW },
        { "overflow-x",                CA_CSS_PROP_OVERFLOW_X },
        { "overflow-y",                CA_CSS_PROP_OVERFLOW_Y },
        { "transition-stretch",        CA_CSS_PROP_TRANSITION_STRETCH },
        { "border-width",              CA_CSS_PROP_BORDER_WIDTH },
        { "border-color",              CA_CSS_PROP_BORDER_COLOR },
        { "border-style",              CA_CSS_PROP_BORDER_STYLE },
        { "border-top-width",          CA_CSS_PROP_BORDER_TOP_WIDTH },
        { "border-top-color",          CA_CSS_PROP_BORDER_TOP_COLOR },
        { "border-top-style",          CA_CSS_PROP_BORDER_TOP_STYLE },
        { "border-right-width",        CA_CSS_PROP_BORDER_RIGHT_WIDTH },
        { "border-right-color",        CA_CSS_PROP_BORDER_RIGHT_COLOR },
        { "border-right-style",        CA_CSS_PROP_BORDER_RIGHT_STYLE },
        { "border-bottom-width",       CA_CSS_PROP_BORDER_BOTTOM_WIDTH },
        { "border-bottom-color",       CA_CSS_PROP_BORDER_BOTTOM_COLOR },
        { "border-bottom-style",       CA_CSS_PROP_BORDER_BOTTOM_STYLE },
        { "border-left-width",         CA_CSS_PROP_BORDER_LEFT_WIDTH },
        { "border-left-color",         CA_CSS_PROP_BORDER_LEFT_COLOR },
        { "border-left-style",         CA_CSS_PROP_BORDER_LEFT_STYLE },
        { "outline-width",             CA_CSS_PROP_OUTLINE_WIDTH },
        { "outline-color",             CA_CSS_PROP_OUTLINE_COLOR },
        { "outline-style",             CA_CSS_PROP_OUTLINE_STYLE },
        { "outline-offset",            CA_CSS_PROP_OUTLINE_OFFSET },
        { "box-shadow",                CA_CSS_PROP_BOX_SHADOW },
        { "shadow-offset-x",           CA_CSS_PROP_SHADOW_OFFSET_X },
        { "shadow-offset-y",           CA_CSS_PROP_SHADOW_OFFSET_Y },
        { "shadow-blur",               CA_CSS_PROP_SHADOW_BLUR },
        { "shadow-color",              CA_CSS_PROP_SHADOW_COLOR },
        { "glow-radius",               CA_CSS_PROP_GLOW_RADIUS },
        { "glow-color",                CA_CSS_PROP_GLOW_COLOR },
        { "z-index",                   CA_CSS_PROP_Z_INDEX },
        { "text-wrap",                 CA_CSS_PROP_TEXT_WRAP },
        { "text-overflow",             CA_CSS_PROP_TEXT_OVERFLOW },
        { "aspect-ratio",              CA_CSS_PROP_ASPECT_RATIO },
        { "box-sizing",                CA_CSS_PROP_BOX_SIZING },
        { "cursor",                    CA_CSS_PROP_CURSOR },
        { "pointer-events",            CA_CSS_PROP_POINTER_EVENTS },
        { "user-select",               CA_CSS_PROP_USER_SELECT },
        { "scroll-behavior",           CA_CSS_PROP_SCROLL_BEHAVIOR },
        { "scrollbar-width",            CA_CSS_PROP_SCROLLBAR_WIDTH },
        { "scrollbar-track-color",      CA_CSS_PROP_SCROLLBAR_TRACK_COLOR },
        { "scrollbar-thumb-color",      CA_CSS_PROP_SCROLLBAR_THUMB_COLOR },
        { "scrollbar-thumb-active-color", CA_CSS_PROP_SCROLLBAR_THUMB_ACTIVE_COLOR },
        { "scrollbar-radius",           CA_CSS_PROP_SCROLLBAR_RADIUS },
        { "scrollbar-track-border-width", CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_WIDTH },
        { "scrollbar-track-border-top-color", CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_TOP_COLOR },
        { "scrollbar-track-border-right-color", CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_RIGHT_COLOR },
        { "scrollbar-track-border-bottom-color", CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_BOTTOM_COLOR },
        { "scrollbar-track-border-left-color", CA_CSS_PROP_SCROLLBAR_TRACK_BORDER_LEFT_COLOR },
        { "scrollbar-thumb-border-width", CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_WIDTH },
        { "scrollbar-thumb-border-top-color", CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_TOP_COLOR },
        { "scrollbar-thumb-border-right-color", CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_RIGHT_COLOR },
        { "scrollbar-thumb-border-bottom-color", CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_BOTTOM_COLOR },
        { "scrollbar-thumb-border-left-color", CA_CSS_PROP_SCROLLBAR_THUMB_BORDER_LEFT_COLOR },
        { "backdrop-filter",            CA_CSS_PROP_BACKDROP_FILTER },
        { "mask-image",                 CA_CSS_PROP_MASK_IMAGE },
        { "backdrop-cutout",            CA_CSS_PROP_BACKDROP_CUTOUT },
        { "ambient-light",              CA_CSS_PROP_AMBIENT_LIGHT },
        { "-webkit-mask-image",         CA_CSS_PROP_MASK_IMAGE },
    };
    int count = (int)(sizeof(props) / sizeof(props[0]));
    for (int i = 0; i < count; ++i) {
        if (strcasecmp(name, props[i].n) == 0)
            return props[i].id;
    }
    return CA_CSS_PROP_NONE;
}

/* ============================================================
   KEYWORD LOOKUP
   ============================================================ */

typedef struct { const char *n; int val; } Ca_KwEntry;

static bool lookup_keyword(const char *name, Ca_CssPropId prop, int *out)
{
    Ca_KwEntry *tbl = NULL;
    int count = 0;

    /* display */
    static Ca_KwEntry display_kw[] = {
        { "flex",  CA_CSS_DISPLAY_FLEX },
        { "block", CA_CSS_DISPLAY_BLOCK },
        { "none",  CA_CSS_DISPLAY_NONE },
    };
    /* flex-direction */
    static Ca_KwEntry flexdir_kw[] = {
        { "row",            CA_CSS_FLEX_ROW },
        { "column",         CA_CSS_FLEX_COLUMN },
        { "row-reverse",    CA_CSS_FLEX_ROW_REVERSE },
        { "column-reverse", CA_CSS_FLEX_COLUMN_REVERSE },
    };
    /* flex-wrap */
    static Ca_KwEntry wrap_kw[] = {
        { "nowrap", CA_CSS_WRAP_NOWRAP },
        { "wrap",   CA_CSS_WRAP_WRAP },
    };
    /* align-items */
    static Ca_KwEntry align_kw[] = {
        { "flex-start", CA_CSS_ALIGN_FLEX_START },
        { "start",      CA_CSS_ALIGN_FLEX_START },
        { "center",     CA_CSS_ALIGN_CENTER },
        { "flex-end",   CA_CSS_ALIGN_FLEX_END },
        { "end",        CA_CSS_ALIGN_FLEX_END },
        { "stretch",    CA_CSS_ALIGN_STRETCH },
    };
    /* justify-content */
    static Ca_KwEntry justify_kw[] = {
        { "flex-start",     CA_CSS_ALIGN_FLEX_START },
        { "start",          CA_CSS_ALIGN_FLEX_START },
        { "center",         CA_CSS_ALIGN_CENTER },
        { "flex-end",       CA_CSS_ALIGN_FLEX_END },
        { "end",            CA_CSS_ALIGN_FLEX_END },
        { "space-between",  CA_CSS_ALIGN_SPACE_BETWEEN },
        { "space-around",   CA_CSS_ALIGN_SPACE_AROUND },
        { "space-evenly",   CA_CSS_ALIGN_SPACE_EVENLY },
    };
    /* overflow */
    static Ca_KwEntry overflow_kw[] = {
        { "visible", CA_CSS_OVERFLOW_VISIBLE },
        { "hidden",  CA_CSS_OVERFLOW_HIDDEN },
        { "scroll",  CA_CSS_OVERFLOW_SCROLL },
        { "auto",    CA_CSS_OVERFLOW_AUTO },
    };
    /* font-weight */
    static Ca_KwEntry fontweight_kw[] = {
        { "normal",  CA_CSS_FONT_WEIGHT_NORMAL },
        { "bold",    CA_CSS_FONT_WEIGHT_BOLD },
        { "lighter", CA_CSS_FONT_WEIGHT_LIGHTER },
        { "bolder",  CA_CSS_FONT_WEIGHT_BOLDER },
    };
    /* font-style */
    static Ca_KwEntry fontstyle_kw[] = {
        { "normal",  CA_CSS_FONT_STYLE_NORMAL },
        { "italic",  CA_CSS_FONT_STYLE_ITALIC },
        { "oblique", CA_CSS_FONT_STYLE_OBLIQUE },
    };
    /* text-align */
    static Ca_KwEntry textalign_kw[] = {
        { "left",    CA_CSS_TEXT_ALIGN_LEFT },
        { "center",  CA_CSS_TEXT_ALIGN_CENTER },
        { "right",   CA_CSS_TEXT_ALIGN_RIGHT },
        { "start",   CA_CSS_TEXT_ALIGN_START },
        { "end",     CA_CSS_TEXT_ALIGN_END },
        { "justify", CA_CSS_TEXT_ALIGN_JUSTIFY },
    };
    /* text-decoration */
    static Ca_KwEntry textdeco_kw[] = {
        { "none",         CA_CSS_TEXT_DECORATION_NONE },
        { "underline",    CA_CSS_TEXT_DECORATION_UNDERLINE },
        { "line-through", CA_CSS_TEXT_DECORATION_LINE_THROUGH },
        { "overline",     CA_CSS_TEXT_DECORATION_OVERLINE },
    };
    /* text-decoration-style */
    static Ca_KwEntry textdecostyle_kw[] = {
        { "solid",  CA_CSS_TEXT_DECORATION_STYLE_SOLID },
        { "double", CA_CSS_TEXT_DECORATION_STYLE_DOUBLE },
        { "dotted", CA_CSS_TEXT_DECORATION_STYLE_DOTTED },
        { "dashed", CA_CSS_TEXT_DECORATION_STYLE_DASHED },
        { "wavy",   CA_CSS_TEXT_DECORATION_STYLE_WAVY },
    };
    /* text-transform */
    static Ca_KwEntry texttrans_kw[] = {
        { "none",       CA_CSS_TEXT_TRANSFORM_NONE },
        { "uppercase",  CA_CSS_TEXT_TRANSFORM_UPPERCASE },
        { "lowercase",  CA_CSS_TEXT_TRANSFORM_LOWERCASE },
        { "capitalize", CA_CSS_TEXT_TRANSFORM_CAPITALIZE },
    };
    /* white-space */
    static Ca_KwEntry whitespace_kw[] = {
        { "normal",   CA_CSS_WHITE_SPACE_NORMAL },
        { "nowrap",   CA_CSS_WHITE_SPACE_NOWRAP },
        { "pre",      CA_CSS_WHITE_SPACE_PRE },
        { "pre-line", CA_CSS_WHITE_SPACE_PRE_LINE },
        { "pre-wrap", CA_CSS_WHITE_SPACE_PRE_WRAP },
    };
    /* visibility */
    static Ca_KwEntry visibility_kw[] = {
        { "visible",  CA_CSS_VISIBILITY_VISIBLE },
        { "hidden",   CA_CSS_VISIBILITY_HIDDEN },
        { "collapse", CA_CSS_VISIBILITY_COLLAPSE },
    };
    /* border-style */
    static Ca_KwEntry borderstyle_kw[] = {
        { "none",   CA_CSS_BORDER_NONE },
        { "solid",  CA_CSS_BORDER_SOLID },
        { "dashed", CA_CSS_BORDER_DASHED },
        { "dotted", CA_CSS_BORDER_DOTTED },
        { "double", CA_CSS_BORDER_DOUBLE },
        { "groove", CA_CSS_BORDER_GROOVE },
        { "ridge",  CA_CSS_BORDER_RIDGE },
        { "inset",  CA_CSS_BORDER_INSET },
        { "outset", CA_CSS_BORDER_OUTSET },
        { "hidden", CA_CSS_BORDER_HIDDEN },
    };
    /* box-sizing */
    static Ca_KwEntry boxsizing_kw[] = {
        { "content-box", CA_CSS_BOX_SIZING_CONTENT_BOX },
        { "border-box",  CA_CSS_BOX_SIZING_BORDER_BOX },
    };
    /* cursor */
    static Ca_KwEntry cursor_kw[] = {
        { "auto",       CA_CSS_CURSOR_AUTO },
        { "default",    CA_CSS_CURSOR_DEFAULT },
        { "pointer",    CA_CSS_CURSOR_POINTER },
        { "crosshair",  CA_CSS_CURSOR_CROSSHAIR },
        { "move",       CA_CSS_CURSOR_MOVE },
        { "text",       CA_CSS_CURSOR_TEXT },
        { "wait",       CA_CSS_CURSOR_WAIT },
        { "help",       CA_CSS_CURSOR_HELP },
        { "not-allowed",CA_CSS_CURSOR_NOT_ALLOWED },
        { "grab",       CA_CSS_CURSOR_GRAB },
        { "grabbing",   CA_CSS_CURSOR_GRABBING },
        { "ew-resize",  CA_CSS_CURSOR_EW_RESIZE },
        { "ns-resize",  CA_CSS_CURSOR_NS_RESIZE },
        { "nwse-resize",CA_CSS_CURSOR_NWSE_RESIZE },
        { "nesw-resize",CA_CSS_CURSOR_NESW_RESIZE },
        { "col-resize", CA_CSS_CURSOR_COL_RESIZE },
        { "row-resize", CA_CSS_CURSOR_ROW_RESIZE },
        { "none",       CA_CSS_CURSOR_NONE },
    };
    /* pointer-events */
    static Ca_KwEntry ptrevents_kw[] = {
        { "auto", CA_CSS_POINTER_EVENTS_AUTO },
        { "none", CA_CSS_POINTER_EVENTS_NONE },
    };
    /* text-overflow */
    static Ca_KwEntry textoverflow_kw[] = {
        { "clip",     0 },
        { "ellipsis", 1 },
    };
    /* user-select */
    static Ca_KwEntry usersel_kw[] = {
        { "auto", CA_CSS_USER_SELECT_AUTO },
        { "none", CA_CSS_USER_SELECT_NONE },
        { "text", CA_CSS_USER_SELECT_TEXT },
        { "all",  CA_CSS_USER_SELECT_ALL },
    };
    /* scroll-behavior */
    static Ca_KwEntry scrollbeh_kw[] = {
        { "auto",   CA_CSS_SCROLL_AUTO },
        { "smooth", CA_CSS_SCROLL_SMOOTH },
    };
    static Ca_KwEntry position_kw[] = {
        { "relative", CA_POSITION_RELATIVE },
        { "absolute", CA_POSITION_ABSOLUTE },
        { "fixed", CA_POSITION_FIXED },
    };

    switch (prop) {
        case CA_CSS_PROP_POSITION:
            tbl = position_kw; count = 3; break;
        case CA_CSS_PROP_DISPLAY:
            tbl = display_kw; count = 3; break;
        case CA_CSS_PROP_FLEX_DIRECTION:
            tbl = flexdir_kw; count = 4; break;
        case CA_CSS_PROP_FLEX_WRAP:
            tbl = wrap_kw; count = 2; break;
        case CA_CSS_PROP_ALIGN_ITEMS:
        case CA_CSS_PROP_ALIGN_SELF:
        case CA_CSS_PROP_ALIGN_CONTENT:
        case CA_CSS_PROP_JUSTIFY_SELF:
            tbl = align_kw; count = (int)(sizeof(align_kw)/sizeof(align_kw[0])); break;
        case CA_CSS_PROP_JUSTIFY_CONTENT:
            tbl = justify_kw; count = (int)(sizeof(justify_kw)/sizeof(justify_kw[0])); break;
        case CA_CSS_PROP_OVERFLOW:
        case CA_CSS_PROP_OVERFLOW_X:
        case CA_CSS_PROP_OVERFLOW_Y:
            tbl = overflow_kw; count = 4; break;
        case CA_CSS_PROP_TEXT_ALIGN:
            tbl = textalign_kw; count = (int)(sizeof(textalign_kw)/sizeof(textalign_kw[0])); break;
        case CA_CSS_PROP_FONT_WEIGHT:
            tbl = fontweight_kw; count = (int)(sizeof(fontweight_kw)/sizeof(fontweight_kw[0])); break;
        case CA_CSS_PROP_FONT_STYLE:
            tbl = fontstyle_kw; count = 3; break;
        case CA_CSS_PROP_TEXT_DECORATION:
            tbl = textdeco_kw; count = 4; break;
        case CA_CSS_PROP_TEXT_DECORATION_STYLE:
            tbl = textdecostyle_kw;
            count = (int)(sizeof(textdecostyle_kw) / sizeof(textdecostyle_kw[0]));
            break;
        case CA_CSS_PROP_TEXT_TRANSFORM:
            tbl = texttrans_kw; count = 4; break;
        case CA_CSS_PROP_WHITE_SPACE:
            tbl = whitespace_kw; count = 5; break;
        case CA_CSS_PROP_VISIBILITY:
            tbl = visibility_kw; count = 3; break;
        case CA_CSS_PROP_BORDER_STYLE:
        case CA_CSS_PROP_BORDER_TOP_STYLE:
        case CA_CSS_PROP_BORDER_RIGHT_STYLE:
        case CA_CSS_PROP_BORDER_BOTTOM_STYLE:
        case CA_CSS_PROP_BORDER_LEFT_STYLE:
        case CA_CSS_PROP_OUTLINE_STYLE:
            tbl = borderstyle_kw; count = (int)(sizeof(borderstyle_kw)/sizeof(borderstyle_kw[0])); break;
        case CA_CSS_PROP_BOX_SIZING:
            tbl = boxsizing_kw; count = 2; break;
        case CA_CSS_PROP_CURSOR:
            tbl = cursor_kw; count = (int)(sizeof(cursor_kw)/sizeof(cursor_kw[0])); break;
        case CA_CSS_PROP_POINTER_EVENTS:
            tbl = ptrevents_kw; count = 2; break;
        case CA_CSS_PROP_USER_SELECT:
            tbl = usersel_kw; count = 4; break;
        case CA_CSS_PROP_SCROLL_BEHAVIOR:
            tbl = scrollbeh_kw; count = 2; break;
        case CA_CSS_PROP_TEXT_WRAP:
            tbl = wrap_kw; count = 2; break;
        case CA_CSS_PROP_TEXT_OVERFLOW:
            tbl = textoverflow_kw; count = 2; break;
        default: return false;
    }

    for (int i = 0; i < count; ++i) {
        if (strcasecmp(name, tbl[i].n) == 0) {
            *out = tbl[i].val;
            return true;
        }
    }
    return false;
}

/* ============================================================
   PARSE A SINGLE VALUE
   ============================================================ */

static Ca_CssValue parse_value(Parser *p, Ca_CssPropId prop)
{
    Ca_CssValue val = {0};
    skip_ws(p);
    Token t = parser_next(p);

    if (t.type == TOK_HASH) {
        val.type  = CA_CSS_VAL_COLOR;
        val.color = parse_hex_color(t.text);
        return val;
    }

    if (t.type == TOK_FUNCTION) {
        if (strcasecmp(t.text, "rgb") == 0) {
            val.type  = CA_CSS_VAL_COLOR;
            val.color = parse_rgb_func(p, false);
            return val;
        }
        if (strcasecmp(t.text, "rgba") == 0) {
            val.type  = CA_CSS_VAL_COLOR;
            val.color = parse_rgb_func(p, true);
            return val;
        }
        if (strcasecmp(t.text, "hsl") == 0) {
            val.type  = CA_CSS_VAL_COLOR;
            val.color = parse_hsl_func(p, false);
            return val;
        }
        if (strcasecmp(t.text, "hsla") == 0) {
            val.type  = CA_CSS_VAL_COLOR;
            val.color = parse_hsl_func(p, true);
            return val;
        }
        if (strcasecmp(t.text, "oklch") == 0) {
            val.type  = CA_CSS_VAL_COLOR;
            val.color = parse_oklch_func(p);
            return val;
        }
        if (strcasecmp(t.text, "color-mix") == 0) {
            val.type  = CA_CSS_VAL_COLOR;
            val.color = parse_color_mix_func(p);
            return val;
        }
        if (strcasecmp(t.text, "calc") == 0 ||
            strcasecmp(t.text, "min")  == 0 ||
            strcasecmp(t.text, "max")  == 0 ||
            strcasecmp(t.text, "clamp") == 0) {
            val.type   = CA_CSS_VAL_PX;
            val.number = parse_calc_expr(p);
            return val;
        }
        if (strcasecmp(t.text, "var") == 0) {
            /* var(--name [, fallback]) */
            skip_ws(p);
            Token nm = parser_next(p);
            char varname[CA_CSS_VAR_NAME_MAX];
            varname[0] = '\0';
            if (nm.type == TOK_IDENT && nm.text[0] == '-' && nm.text[1] == '-') {
                snprintf(varname, sizeof(varname), "%s", nm.text);
            }
            /* Skip optional fallback; an unresolved variable produces no value. */
            int depth = 1;
            while (depth > 0) {
                Token tt = parser_next(p);
                if (tt.type == TOK_LPAREN || tt.type == TOK_FUNCTION) depth++;
                else if (tt.type == TOK_RPAREN) depth--;
                else if (tt.type == TOK_EOF) break;
            }
            int offset = -1;
            if (p->ss && varname[0]) {
                offset = ca_css_intern(p->ss, varname);
                if (offset < 0) p->allocation_failed = true;
            }
            val.type    = CA_CSS_VAL_VAR;
            val.keyword = offset;
            return val;
        }
        /* Unknown function — skip to closing paren */
        int depth = 1;
        while (depth > 0) {
            Token tt = parser_next(p);
            if (tt.type == TOK_LPAREN || tt.type == TOK_FUNCTION) depth++;
            else if (tt.type == TOK_RPAREN) depth--;
            else if (tt.type == TOK_EOF) break;
        }
        return val;
    }

    if (t.type == TOK_NUMBER) {
        val.type   = CA_CSS_VAL_PX;  /* unitless number = px */
        val.number = t.number;
        return val;
    }

    if (t.type == TOK_DIMENSION) {
        if (strcmp(t.unit, "%") == 0) {
            val.type   = CA_CSS_VAL_PERCENT;
            val.number = t.number;
        } else if (strcmp(t.unit, "em") == 0) {
            val.type   = CA_CSS_VAL_EM;
            val.number = t.number;
        } else if (strcmp(t.unit, "rem") == 0) {
            val.type   = CA_CSS_VAL_REM;
            val.number = t.number;
        } else if (strcmp(t.unit, "vw") == 0) {
            val.type   = CA_CSS_VAL_VW;
            val.number = t.number;
        } else if (strcmp(t.unit, "vh") == 0) {
            val.type   = CA_CSS_VAL_VH;
            val.number = t.number;
        } else if (strcmp(t.unit, "pt") == 0) {
            val.type   = CA_CSS_VAL_PX;
            val.number = t.number * (96.0f / 72.0f);
        } else if (strcmp(t.unit, "pc") == 0) {
            val.type   = CA_CSS_VAL_PX;
            val.number = t.number * 16.0f;
        } else if (strcmp(t.unit, "cm") == 0) {
            val.type   = CA_CSS_VAL_PX;
            val.number = t.number * 37.795f;
        } else if (strcmp(t.unit, "mm") == 0) {
            val.type   = CA_CSS_VAL_PX;
            val.number = t.number * 3.7795f;
        } else if (strcmp(t.unit, "in") == 0) {
            val.type   = CA_CSS_VAL_PX;
            val.number = t.number * 96.0f;
        } else {
            val.type   = CA_CSS_VAL_PX;
            val.number = t.number;
        }
        return val;
    }

    if (t.type == TOK_IDENT) {
        /* Property keywords win over generic values: overflow/cursor/
           pointer-events/user-select/scroll-behavior list "auto" as a
           keyword of their own, which CA_CSS_VAL_AUTO would discard. */
        int kw;
        if (lookup_keyword(t.text, prop, &kw)) {
            val.type    = CA_CSS_VAL_KEYWORD;
            val.keyword = kw;
            return val;
        }
        if (strcasecmp(t.text, "auto") == 0) {
            val.type = CA_CSS_VAL_AUTO;
            return val;
        }
        if (strcasecmp(t.text, "inherit") == 0) {
            val.type = CA_CSS_VAL_INHERIT;
            return val;
        }
        if (strcasecmp(t.text, "initial") == 0 ||
            strcasecmp(t.text, "unset")   == 0) {
            val.type = CA_CSS_VAL_INITIAL;
            return val;
        }
        if (strcasecmp(t.text, "currentColor") == 0 ||
            strcasecmp(t.text, "currentcolor") == 0) {
            val.type = CA_CSS_VAL_CURRENT_COLOR;
            return val;
        }
        /* Try named color */
        uint32_t color;
        if (lookup_named_color(t.text, &color)) {
            val.type  = CA_CSS_VAL_COLOR;
            val.color = color;
            return val;
        }
    }

    return val;
}

/* ============================================================
   PARSE DECLARATIONS
   ============================================================ */

static void add_decl(Ca_CssRule *rule, Ca_CssPropId prop, Ca_CssValue val)
{
    if (rule->allocation_failed) return;
    Ca_CssDecl declaration = {0};
    if (!ca_dyn_array_push(&rule->decl_storage, &declaration)) {
        rule->allocation_failed = true;
        return;
    }
    rule->decls = rule->decl_storage.data;
    rule->decl_count = (int)rule->decl_storage.count;
    Ca_CssDecl *d = &rule->decls[rule->decl_count - 1];
    d->prop      = prop;
    d->value     = val;
    d->important = false;
    d->var_name[0] = '\0';
}

static Ca_CssDecl *last_decl(Ca_CssRule *rule)
{
    if (rule->decl_count == 0) return NULL;
    return &rule->decls[rule->decl_count - 1];
}

/* If the trailing tokens are `! important`, mark recent decls (those added
   since `from_decl`) as important and return true. */
static bool consume_important(Parser *p, Ca_CssRule *rule, int from_decl)
{
    skip_ws(p);
    Token t = parser_peek(p);
    if (t.type != TOK_BANG) return false;
    parser_next(p);
    skip_ws(p);
    Token ident = parser_next(p);
    if (ident.type != TOK_IDENT || strcasecmp(ident.text, "important") != 0)
        return false;
    for (int i = from_decl; i < rule->decl_count; ++i)
        rule->decls[i].important = true;
    return true;
}

/* Parse a color stop token (hash, function, or named color keyword) and
   return its packed RRGGBBAA value.  Returns 0x000000FF (opaque black) on
   failure.  The parser position is advanced past the color token(s). */
static uint32_t parse_gradient_color_stop(Parser *p)
{
    skip_ws(p);
    Token t = parser_peek(p);
    if (t.type == TOK_HASH) {
        parser_next(p);
        return parse_hex_color(t.text);
    }
    if (t.type == TOK_FUNCTION) {
        parser_next(p);
        if (strcasecmp(t.text, "rgb")  == 0) return parse_rgb_func(p, false);
        if (strcasecmp(t.text, "rgba") == 0) return parse_rgb_func(p, true);
        if (strcasecmp(t.text, "hsl")  == 0) return parse_hsl_func(p, false);
        if (strcasecmp(t.text, "hsla") == 0) return parse_hsl_func(p, true);
        if (strcasecmp(t.text, "oklch") == 0) return parse_oklch_func(p);
        if (strcasecmp(t.text, "color-mix") == 0) return parse_color_mix_func(p);
        /* Unknown function — consume to closing paren */
        int depth = 1;
        while (depth > 0) {
            Token tt = parser_next(p);
            if (tt.type == TOK_FUNCTION || tt.type == TOK_LPAREN) depth++;
            else if (tt.type == TOK_RPAREN) depth--;
            else if (tt.type == TOK_EOF) break;
        }
        return 0x000000FFu;
    }
    if (t.type == TOK_IDENT) {
        /* Named color — shares the full table with every other named-color
           site in this file (see lookup_named_color above). */
        parser_next(p);
        uint32_t named = 0;
        if (lookup_named_color(t.text, &named)) return named;
        return 0x000000FFu;
    }
    return 0x000000FFu;
}

/* Skip past any position hints inside a gradient after a color stop
   (e.g., "red 20%" — we accept the stop color but ignore percentage hints). */
static void skip_gradient_stop_hints(Parser *p)
{
    skip_ws(p);
    Token t = parser_peek(p);
    if (t.type == TOK_NUMBER || (t.type == TOK_DIMENSION)) {
        parser_next(p); /* skip percentage / length hint */
    }
}

/**
 * Parses the optional direction of a linear-gradient() (`to <side>[ <side>]`
 * or an angle) and the comma after it.
 *
 * @param p     Parser positioned just after the function's '('.
 * @param angle Receives the angle in degrees (CSS: 0 = to top); untouched when no direction is written.
 */
static void parse_linear_direction(Parser *p, float *angle_out)
{
    float angle = *angle_out;
    skip_ws(p);
    Token t = parser_peek(p);
    if (t.type == TOK_IDENT && strcasecmp(t.text, "to") == 0) {
        parser_next(p); /* consume "to" */
        skip_ws(p);
        Token dir = parser_next(p);
        if (dir.type == TOK_IDENT) {
            if      (strcasecmp(dir.text, "bottom") == 0) angle = 180.0f;
            else if (strcasecmp(dir.text, "top")    == 0) angle = 0.0f;
            else if (strcasecmp(dir.text, "right")  == 0) angle = 90.0f;
            else if (strcasecmp(dir.text, "left")   == 0) angle = 270.0f;
            /* "to top right" etc. — peek for second direction word */
            skip_ws(p);
            Token dir2 = parser_peek(p);
            if (dir2.type == TOK_IDENT &&
                (strcasecmp(dir2.text, "top")    == 0 || strcasecmp(dir2.text, "bottom") == 0 ||
                 strcasecmp(dir2.text, "left")   == 0 || strcasecmp(dir2.text, "right")  == 0)) {
                parser_next(p); /* consume second direction, use approximate diagonal */
                if (strcasecmp(dir.text, "top") == 0 && strcasecmp(dir2.text, "right") == 0)  angle = 45.0f;
                else if (strcasecmp(dir.text, "bottom") == 0 && strcasecmp(dir2.text, "right") == 0) angle = 135.0f;
                else if (strcasecmp(dir.text, "bottom") == 0 && strcasecmp(dir2.text, "left") == 0)  angle = 225.0f;
                else if (strcasecmp(dir.text, "top") == 0 && strcasecmp(dir2.text, "left") == 0)     angle = 315.0f;
            }
        }
        skip_ws(p);
        t = parser_peek(p);
        if (t.type == TOK_COMMA) { parser_next(p); }
    } else if (t.type == TOK_DIMENSION || t.type == TOK_NUMBER) {
        /* Numeric angle like "45deg" or "0.5turn" */
        parser_next(p);
        angle = t.number;
        if (t.unit[0] && (strcasecmp(t.unit, "turn") == 0 || strcasecmp(t.unit, "turns") == 0))
            angle *= 360.0f;
        else if (t.unit[0] && strcasecmp(t.unit, "rad") == 0)
            angle *= (180.0f / 3.14159265f);
        else if (t.unit[0] && strcasecmp(t.unit, "grad") == 0)
            angle *= 0.9f;
        skip_ws(p);
        t = parser_peek(p);
        if (t.type == TOK_COMMA) parser_next(p);
    }
    *angle_out = angle;
}

/* Parse linear-gradient() or radial-gradient() and emit 5 declarations:
     CA_CSS_PROP_BACKGROUND       — start color (RRGGBBAA)
     CA_CSS_PROP_GRADIENT_COLOR2  — end color
     CA_CSS_PROP_GRADIENT_ANGLE   — degrees (linear) or 0 (radial)
     CA_CSS_PROP_GRADIENT_CX      — radial center x 0..1
     CA_CSS_PROP_GRADIENT_CY      — radial center y 0..1
   The draw_mode is encoded in the `keyword` field of BACKGROUND.
   Caller must have already consumed the function token (name without paren). */
static void parse_gradient_func(Parser *p, Ca_CssRule *rule, int is_radial)
{
    float angle = 180.0f; /* default: top→bottom */
    float cx = 0.5f, cy = 0.5f;

    skip_ws(p);
    Token t = parser_peek(p);

    if (!is_radial) {
        parse_linear_direction(p, &angle);
    } else {
        /* Radial: optional "circle at <cx> <cy>" prefix */
        if (t.type == TOK_IDENT && strcasecmp(t.text, "circle") == 0) {
            parser_next(p);
            skip_ws(p);
            Token at = parser_peek(p);
            if (at.type == TOK_IDENT && strcasecmp(at.text, "at") == 0) {
                parser_next(p);
                skip_ws(p);
                Token px = parser_next(p);
                if (px.type == TOK_NUMBER || px.type == TOK_DIMENSION)
                    cx = px.number / 100.0f; /* assume % */
                skip_ws(p);
                Token py = parser_peek(p);
                if (py.type == TOK_NUMBER || py.type == TOK_DIMENSION) {
                    parser_next(p);
                    cy = py.number / 100.0f;
                }
            }
            skip_ws(p);
            t = parser_peek(p);
            if (t.type == TOK_COMMA) parser_next(p);
        }
    }

    /* Parse first color stop */
    uint32_t color1 = parse_gradient_color_stop(p);
    skip_gradient_stop_hints(p);
    skip_ws(p);
    t = parser_peek(p);
    if (t.type == TOK_COMMA) parser_next(p);

    /* Parse second color stop (we support exactly two stops for now) */
    uint32_t color2 = parse_gradient_color_stop(p);
    skip_gradient_stop_hints(p);

    /* Skip any additional stops (consume until closing paren) */
    int depth = 1;
    while (depth > 0) {
        Token tt = parser_next(p);
        if (tt.type == TOK_FUNCTION || tt.type == TOK_LPAREN) depth++;
        else if (tt.type == TOK_RPAREN) depth--;
        else if (tt.type == TOK_EOF) break;
    }

    /* Emit declarations */
    Ca_CssValue bg   = {0}; bg.type = CA_CSS_VAL_COLOR; bg.color = color1;
    /* Encode draw mode in keyword field: 2=linear-gradient, 3=radial-gradient.
       These match Ca_DrawMode values defined in ca_internal.h without requiring
       a cross-layer include. */
    bg.keyword = is_radial ? 3 : 2;
    add_decl(rule, CA_CSS_PROP_BACKGROUND, bg);

    Ca_CssValue c2   = {0}; c2.type = CA_CSS_VAL_COLOR; c2.color = color2;
    add_decl(rule, CA_CSS_PROP_GRADIENT_COLOR2, c2);

    Ca_CssValue ang  = {0}; ang.type = CA_CSS_VAL_NUMBER; ang.number = angle;
    add_decl(rule, CA_CSS_PROP_GRADIENT_ANGLE, ang);

    Ca_CssValue gcx  = {0}; gcx.type = CA_CSS_VAL_NUMBER; gcx.number = cx;
    add_decl(rule, CA_CSS_PROP_GRADIENT_CX, gcx);

    Ca_CssValue gcy  = {0}; gcy.type = CA_CSS_VAL_NUMBER; gcy.number = cy;
    add_decl(rule, CA_CSS_PROP_GRADIENT_CY, gcy);
}

/* ============================================================
   MOTION: transition / animation declarations and @keyframes
   ============================================================ */

uint32_t ca_css_name_hash(const char *name)
{
    uint32_t hash = 2166136261u;
    for (const unsigned char *c = (const unsigned char *)name; c && *c; ++c) {
        hash ^= *c;
        hash *= 16777619u;
    }
    return hash ? hash : 1u;
}

typedef struct {
    int   kind;        /* Ca_Easing: 0 linear, 4 bezier */
    float bezier[4];
} EasingParse;

static const struct { const char *name; float p[4]; } k_easing_presets[] = {
    { "ease",             { 0.25f,  0.10f, 0.25f, 1.00f } },
    { "ease-in",          { 0.42f,  0.00f, 1.00f, 1.00f } },
    { "ease-out",         { 0.00f,  0.00f, 0.58f, 1.00f } },
    { "ease-in-out",      { 0.42f,  0.00f, 0.58f, 1.00f } },
    { "ease-in-back",     { 0.36f,  0.00f, 0.66f, -0.56f } },
    { "ease-out-back",    { 0.34f,  1.56f, 0.64f, 1.00f } },
    { "ease-in-out-back", { 0.68f, -0.60f, 0.32f, 1.60f } },
};

/** CSS `ease`, the default timing function. */
static EasingParse default_easing(void)
{
    EasingParse e = { 4, { 0.25f, 0.10f, 0.25f, 1.00f } };
    return e;
}

static Ca_EasingDef easing_def(const EasingParse *e)
{
    Ca_EasingDef d = { e->kind, { e->bezier[0], e->bezier[1], e->bezier[2], e->bezier[3] } };
    return d;
}

/** Whether `name` spells a timing-function keyword. */
static bool is_easing_keyword(const char *name)
{
    if (strcasecmp(name, "linear") == 0) return true;
    for (size_t i = 0; i < sizeof(k_easing_presets) / sizeof(k_easing_presets[0]); ++i)
        if (strcasecmp(name, k_easing_presets[i].name) == 0) return true;
    return false;
}

/**
 * Consumes one timing function (keyword or cubic-bezier()) at the cursor.
 *
 * @param p   Parser positioned on the candidate token.
 * @param out Receives the parsed function.
 * @return true when a timing function was consumed; nothing is consumed otherwise.
 */
static bool parse_easing(Parser *p, EasingParse *out)
{
    skip_ws(p);
    Token t = parser_peek(p);
    if (t.type == TOK_IDENT && is_easing_keyword(t.text)) {
        parser_next(p);
        if (strcasecmp(t.text, "linear") == 0) {
            *out = (EasingParse){0};
            return true;
        }
        for (size_t i = 0; i < sizeof(k_easing_presets) / sizeof(k_easing_presets[0]); ++i) {
            if (strcasecmp(t.text, k_easing_presets[i].name) != 0) continue;
            out->kind = 4;
            memcpy(out->bezier, k_easing_presets[i].p, sizeof(out->bezier));
        }
        return true;
    }
    if (t.type != TOK_FUNCTION || strcasecmp(t.text, "cubic-bezier") != 0) return false;
    parser_next(p);
    float v[4] = {0};
    bool closed = false;
    for (int i = 0; i < 4 && !closed; ++i) {
        skip_ws(p);
        Token n = parser_next(p);
        if (n.type == TOK_NUMBER || n.type == TOK_DIMENSION) v[i] = n.number;
        skip_ws(p);
        if (parser_next(p).type == TOK_RPAREN) closed = true;
    }
    while (!closed) {
        Token rest = parser_next(p);
        if (rest.type == TOK_RPAREN || rest.type == TOK_EOF) closed = true;
    }
    out->kind = 4;
    out->bezier[0] = fminf(fmaxf(v[0], 0.0f), 1.0f);
    out->bezier[1] = v[1];
    out->bezier[2] = fminf(fmaxf(v[2], 0.0f), 1.0f);
    out->bezier[3] = v[3];
    return true;
}

/** Reads a CSS time (`0.3s`, `250ms`) from a token. */
static bool token_time(const Token *t, float *seconds)
{
    if (t->type != TOK_DIMENSION) return false;
    if (strcasecmp(t->unit, "s") == 0) { *seconds = t->number; return true; }
    if (strcasecmp(t->unit, "ms") == 0) { *seconds = t->number / 1000.0f; return true; }
    return false;
}

/**
 * Maps a transition-property name to a property id: a CA_CSS_PROP_*, one
 * of the CA_MOTION_GROUP_* shorthands, CA_MOTION_ALL, or 0 for `none` and
 * for names that animate nothing.
 */
static int motion_property_id(const char *name)
{
    if (strcasecmp(name, "all") == 0) return CA_MOTION_ALL;
    if (strcasecmp(name, "none") == 0) return 0;
    if (strcasecmp(name, "padding") == 0) return CA_MOTION_GROUP_PADDING;
    if (strcasecmp(name, "margin") == 0) return CA_MOTION_GROUP_MARGIN;
    if (strcasecmp(name, "border") == 0) return CA_MOTION_GROUP_BORDER;
    if (strcasecmp(name, "border-color") == 0) return CA_MOTION_GROUP_BORDER_COLOR;
    if (strcasecmp(name, "border-width") == 0) return CA_MOTION_GROUP_BORDER_WIDTH;
    if (strcasecmp(name, "background") == 0) return CA_MOTION_GROUP_BACKGROUND;
    return (int)lookup_property(name);
}

/* A growable list of equally sized items, interned into the motion pool when done. */
typedef struct {
    unsigned char *data;
    uint32_t       count, capacity;
    size_t         item_size;
    bool           failed;
} ItemBuf;

static ItemBuf item_buf(size_t item_size)
{
    return (ItemBuf){ .item_size = item_size };
}

static void item_push(ItemBuf *b, const void *item)
{
    if (b->failed) return;
    if (b->count == b->capacity) {
        const uint32_t capacity = b->capacity ? b->capacity * 2u : 4u;
        unsigned char *grown = realloc(b->data, b->item_size * capacity);
        if (!grown) { b->failed = true; return; }
        b->data = grown;
        b->capacity = capacity;
    }
    memcpy(b->data + (size_t)b->count * b->item_size, item, b->item_size);
    b->count++;
}

/** Interns the buffer as a pool list and releases it; 0 when empty or on failure. */
static uint32_t item_intern(ItemBuf *b, Ca_MotionListKind kind)
{
    const uint32_t handle = b->failed ? 0u : ca_motion_list_intern(kind, b->data, b->count);
    free(b->data);
    *b = item_buf(b->item_size);
    return handle;
}

static void emit_list(Ca_CssRule *rule, Ca_CssPropId prop, uint32_t handle)
{
    Ca_CssValue v = {0};
    v.type    = CA_CSS_VAL_NUMBER;
    v.keyword = (int)handle;
    add_decl(rule, prop, v);
}

/** True when the cursor is at the end of a list item (comma) or declaration. */
static bool at_item_boundary(Parser *p)
{
    skip_ws(p);
    Token t = parser_peek(p);
    return t.type == TOK_COMMA || t.type == TOK_SEMICOLON || t.type == TOK_RBRACE ||
           t.type == TOK_EOF || t.type == TOK_BANG;
}

/** Consumes the comma between list items; false at the end of the declaration. */
static bool next_list_item(Parser *p)
{
    skip_ws(p);
    if (parser_peek(p).type != TOK_COMMA) return false;
    parser_next(p);
    return true;
}


static uint32_t float_word(float f)
{
    uint32_t w;
    memcpy(&w, &f, sizeof(w));
    return w;
}

/** Adds a length token's value to a mask position: `%` to the percent part, anything else to px. */
static void mask_position_add(const Token *t, float sign, float *pct, float *px)
{
    if (t->type == TOK_DIMENSION && strcmp(t->unit, "%") == 0) { *pct += sign * t->number; return; }
    float v = t->number;
    if (t->type == TOK_DIMENSION) {
        if      (strcmp(t->unit, "em")  == 0 || strcmp(t->unit, "rem") == 0) v *= 16.0f;
        else if (strcmp(t->unit, "pt")  == 0) v *= 96.0f / 72.0f;
    }
    *px += sign * v;
}

/**
 * Parses one mask stop position: `<percent>`, `<length>`, `0`, or a
 * `calc()` sum of those.
 *
 * @param p   Parser positioned at the position token.
 * @param pct Receives the percent part.
 * @param px  Receives the px part.
 * @return true when a position was consumed.
 */
static bool parse_mask_position(Parser *p, float *pct, float *px)
{
    skip_ws(p);
    Token t = parser_peek(p);
    *pct = 0.0f; *px = 0.0f;
    if (t.type == TOK_NUMBER || t.type == TOK_DIMENSION) {
        parser_next(p);
        mask_position_add(&t, 1.0f, pct, px);
        return true;
    }
    if (t.type != TOK_FUNCTION || strcasecmp(t.text, "calc") != 0) return false;
    parser_next(p);
    float sign = 1.0f;
    for (;;) {
        skip_ws(p);
        Token term = parser_next(p);
        if (term.type == TOK_RPAREN || term.type == TOK_EOF) break;
        if (term.type == TOK_PLUS) sign = 1.0f;
        else if (term.type == TOK_MINUS || (term.type == TOK_IDENT && strcmp(term.text, "-") == 0)) sign = -1.0f;
        else if (term.type == TOK_NUMBER || term.type == TOK_DIMENSION) {
            mask_position_add(&term, sign, pct, px);
            sign = 1.0f;
        }
    }
    return true;
}

/**
 * Parses `mask-image` and emits its CA_CSS_PROP_MASK_IMAGE declaration.
 *
 * Supports `none` and `linear-gradient([angle | to side], stop, ...)` with
 * any number of stops; each stop is a colour (only its alpha matters) and
 * zero, one or two positions. Anything else leaves the mask unset.
 *
 * @param p    Parser positioned at the value.
 * @param rule Rule receiving the declaration.
 */
static void parse_mask_image(Parser *p, Ca_CssRule *rule)
{
    const int from = rule->decl_count;
    skip_ws(p);
    Token t = parser_peek(p);
    uint32_t handle = 0;
    if (t.type == TOK_FUNCTION && strcasecmp(t.text, "linear-gradient") == 0) {
        parser_next(p);
        float angle = 180.0f;
        parse_linear_direction(p, &angle);
        ItemBuf words = item_buf(sizeof(uint32_t));
        const uint32_t angle_word = float_word(angle);
        item_push(&words, &angle_word);
        uint32_t stops = 0;
        for (;;) {
            skip_ws(p);
            Token peek = parser_peek(p);
            if (peek.type == TOK_RPAREN || peek.type == TOK_EOF) { if (peek.type == TOK_RPAREN) parser_next(p); break; }
            const uint32_t color = parse_gradient_color_stop(p);
            const uint32_t alpha_word = float_word((float)(color & 0xFFu) / 255.0f);
            float pct, px;
            bool positioned = false;
            for (int n = 0; n < 2 && parse_mask_position(p, &pct, &px); ++n) {
                const uint32_t stop[3] = { float_word(pct), float_word(px), alpha_word };
                for (int k = 0; k < 3; ++k) item_push(&words, &stop[k]);
                ++stops;
                positioned = true;
            }
            if (!positioned) {
                const uint32_t stop[3] = { float_word(NAN), float_word(0.0f), alpha_word };
                for (int k = 0; k < 3; ++k) item_push(&words, &stop[k]);
                ++stops;
            }
            skip_ws(p);
            if (parser_peek(p).type == TOK_COMMA) parser_next(p);
        }
        if (stops >= 2u) handle = item_intern(&words, CA_MOTION_LIST_MASK_GRADIENT);
        else { free(words.data); }
    } else if (t.type == TOK_IDENT) {
        parser_next(p);
    }
    emit_list(rule, CA_CSS_PROP_MASK_IMAGE, handle);
    consume_important(p, rule, from);
    skip_ws(p);
    Token end = parser_peek(p);
    while (end.type != TOK_SEMICOLON && end.type != TOK_RBRACE && end.type != TOK_EOF) {
        parser_next(p);
        end = parser_peek(p);
    }
    if (end.type == TOK_SEMICOLON) parser_next(p);
}


/** Reads a length token as px (em/rem count as 16px); false when the next token is not a length. */
static bool parse_px_length(Parser *p, float *out)
{
    skip_ws(p);
    Token t = parser_peek(p);
    if (t.type != TOK_NUMBER && t.type != TOK_DIMENSION) return false;
    parser_next(p);
    float v = t.number;
    if (t.type == TOK_DIMENSION && (strcmp(t.unit, "em") == 0 || strcmp(t.unit, "rem") == 0)) v *= 16.0f;
    *out = v;
    return true;
}

/**
 * Parses `backdrop-cutout: <top> [<right> [<bottom> [<left>]]] [round <radius>]`
 * (margin-style shorthand for the insets) and emits its declaration.
 *
 * @param p    Parser positioned at the value.
 * @param rule Rule receiving the declaration.
 */
static void parse_backdrop_cutout(Parser *p, Ca_CssRule *rule)
{
    const int from = rule->decl_count;
    float inset[4] = { 0 }, radius = 0.0f;
    int count = 0;
    while (count < 4 && parse_px_length(p, &inset[count])) ++count;
    skip_ws(p);
    Token t = parser_peek(p);
    if (t.type == TOK_IDENT && strcasecmp(t.text, "round") == 0) {
        parser_next(p);
        parse_px_length(p, &radius);
    }
    uint32_t handle = 0;
    if (count > 0) {
        if (count == 1) inset[1] = inset[2] = inset[3] = inset[0];
        else if (count == 2) { inset[2] = inset[0]; inset[3] = inset[1]; }
        else if (count == 3) inset[3] = inset[1];
        const uint32_t words[5] = { float_word(inset[0]), float_word(inset[1]), float_word(inset[2]),
                                    float_word(inset[3]), float_word(radius) };
        handle = ca_motion_list_intern(CA_MOTION_LIST_BACKDROP_CUTOUT, words, 5);
    }
    emit_list(rule, CA_CSS_PROP_BACKDROP_CUTOUT, handle);
    consume_important(p, rule, from);
    skip_ws(p);
    Token end = parser_peek(p);
    while (end.type != TOK_SEMICOLON && end.type != TOK_RBRACE && end.type != TOK_EOF) {
        parser_next(p);
        end = parser_peek(p);
    }
    if (end.type == TOK_SEMICOLON) parser_next(p);
}


/**
 * Parses `ambient-light: <blur> <falloff> [<strength>]` and emits its declaration.
 *
 * `blur` is the Gaussian blur length in px, `falloff` the distance (px) over
 * which the spilled light fades to 1/e of its edge intensity (it never stops
 * abruptly), `strength` an intensity multiplier (default 1).
 *
 * @param p    Parser positioned at the value.
 * @param rule Rule receiving the declaration.
 */
static void parse_ambient_light(Parser *p, Ca_CssRule *rule)
{
    const int from = rule->decl_count;
    float v[3] = { 0.0f, 0.0f, 1.0f };
    int count = 0;
    while (count < 3 && parse_px_length(p, &v[count])) ++count;
    uint32_t handle = 0;
    if (count >= 2 && v[0] >= 0.0f && v[1] > 0.0f && v[2] >= 0.0f) {
        const uint32_t words[3] = { float_word(v[0]), float_word(v[1]), float_word(v[2]) };
        handle = ca_motion_list_intern(CA_MOTION_LIST_AMBIENT_LIGHT, words, 3);
    }
    emit_list(rule, CA_CSS_PROP_AMBIENT_LIGHT, handle);
    consume_important(p, rule, from);
    skip_ws(p);
    Token end = parser_peek(p);
    while (end.type != TOK_SEMICOLON && end.type != TOK_RBRACE && end.type != TOK_EOF) {
        parser_next(p);
        end = parser_peek(p);
    }
    if (end.type == TOK_SEMICOLON) parser_next(p);
}

/** Parses `transition: <property> <time> <timing> <delay>, ...` (any order within an item). */
static void parse_transition_shorthand(Parser *p, Ca_CssRule *rule)
{
    ItemBuf props = item_buf(sizeof(int)), durations = item_buf(sizeof(float));
    ItemBuf delays = item_buf(sizeof(float)), timings = item_buf(sizeof(Ca_EasingDef));
    do {
        int prop = CA_MOTION_ALL;
        float time[2] = {0, 0};
        int times = 0;
        EasingParse easing = default_easing();
        bool have_prop = false;
        while (!at_item_boundary(p)) {
            EasingParse e;
            if (parse_easing(p, &e)) { easing = e; continue; }
            Token t = parser_next(p);
            float seconds;
            if (token_time(&t, &seconds)) {
                if (times < 2) time[times++] = seconds;
            } else if (t.type == TOK_IDENT && !have_prop) {
                prop = motion_property_id(t.text);
                have_prop = true;
            }
        }
        const Ca_EasingDef def = easing_def(&easing);
        item_push(&props, &prop);
        item_push(&durations, &time[0]);
        item_push(&delays, &time[1]);
        item_push(&timings, &def);
    } while (next_list_item(p));
    emit_list(rule, CA_CSS_PROP_TRANSITION_PROPERTY, item_intern(&props, CA_MOTION_LIST_TRANSITION_PROPERTY));
    emit_list(rule, CA_CSS_PROP_TRANSITION_DURATION, item_intern(&durations, CA_MOTION_LIST_TRANSITION_DURATION));
    emit_list(rule, CA_CSS_PROP_TRANSITION_DELAY, item_intern(&delays, CA_MOTION_LIST_TRANSITION_DELAY));
    emit_list(rule, CA_CSS_PROP_TRANSITION_TIMING, item_intern(&timings, CA_MOTION_LIST_TRANSITION_TIMING));
}

/** Parses `animation: <name> <time> <timing> <delay> <count> <direction> <fill> <state>, ...`. */
static void parse_animation_shorthand(Parser *p, Ca_CssRule *rule)
{
    ItemBuf names = item_buf(sizeof(uint32_t)), durations = item_buf(sizeof(float));
    ItemBuf delays = item_buf(sizeof(float)), timings = item_buf(sizeof(Ca_EasingDef));
    ItemBuf counts = item_buf(sizeof(float)), directions = item_buf(sizeof(uint8_t));
    ItemBuf fills = item_buf(sizeof(uint8_t)), states = item_buf(sizeof(uint8_t));
    do {
        uint32_t name = 0;
        float time[2] = {0, 0};
        int times = 0;
        float iterations = 1.0f;
        uint8_t direction = 0, fill = 0, state = 0;
        EasingParse easing = default_easing();
        bool have_name = false;
        while (!at_item_boundary(p)) {
            EasingParse e;
            if (parse_easing(p, &e)) { easing = e; continue; }
            Token t = parser_next(p);
            float seconds;
            if (token_time(&t, &seconds)) {
                if (times < 2) time[times++] = seconds;
            } else if (t.type == TOK_NUMBER) {
                iterations = t.number;
            } else if (t.type == TOK_IDENT) {
                if (strcasecmp(t.text, "infinite") == 0) iterations = INFINITY;
                else if (strcasecmp(t.text, "normal") == 0) direction = 0;
                else if (strcasecmp(t.text, "reverse") == 0) direction = 1;
                else if (strcasecmp(t.text, "alternate") == 0) direction = 2;
                else if (strcasecmp(t.text, "alternate-reverse") == 0) direction = 3;
                else if (strcasecmp(t.text, "forwards") == 0) fill = 1;
                else if (strcasecmp(t.text, "backwards") == 0) fill = 2;
                else if (strcasecmp(t.text, "both") == 0) fill = 3;
                else if (strcasecmp(t.text, "running") == 0) state = 0;
                else if (strcasecmp(t.text, "paused") == 0) state = 1;
                else if (!have_name) {
                    name = strcasecmp(t.text, "none") == 0 ? 0u : ca_css_name_hash(t.text);
                    have_name = true;
                }
            }
        }
        const Ca_EasingDef def = easing_def(&easing);
        item_push(&names, &name);
        item_push(&durations, &time[0]);
        item_push(&delays, &time[1]);
        item_push(&timings, &def);
        item_push(&counts, &iterations);
        item_push(&directions, &direction);
        item_push(&fills, &fill);
        item_push(&states, &state);
    } while (next_list_item(p));
    emit_list(rule, CA_CSS_PROP_ANIMATION_NAME, item_intern(&names, CA_MOTION_LIST_ANIMATION_NAME));
    emit_list(rule, CA_CSS_PROP_ANIMATION_DURATION, item_intern(&durations, CA_MOTION_LIST_ANIMATION_DURATION));
    emit_list(rule, CA_CSS_PROP_ANIMATION_DELAY, item_intern(&delays, CA_MOTION_LIST_ANIMATION_DELAY));
    emit_list(rule, CA_CSS_PROP_ANIMATION_TIMING, item_intern(&timings, CA_MOTION_LIST_ANIMATION_TIMING));
    emit_list(rule, CA_CSS_PROP_ANIMATION_ITERATIONS, item_intern(&counts, CA_MOTION_LIST_ANIMATION_ITERATIONS));
    emit_list(rule, CA_CSS_PROP_ANIMATION_DIRECTION, item_intern(&directions, CA_MOTION_LIST_ANIMATION_DIRECTION));
    emit_list(rule, CA_CSS_PROP_ANIMATION_FILL, item_intern(&fills, CA_MOTION_LIST_ANIMATION_FILL));
    emit_list(rule, CA_CSS_PROP_ANIMATION_PLAY_STATE, item_intern(&states, CA_MOTION_LIST_ANIMATION_PLAY_STATE));
}

typedef enum {
    MOTION_NONE, MOTION_TRANSITION, MOTION_ANIMATION,
    MOTION_T_PROPERTY, MOTION_T_DURATION, MOTION_T_DELAY, MOTION_T_TIMING,
    MOTION_A_NAME, MOTION_A_DURATION, MOTION_A_DELAY, MOTION_A_TIMING,
    MOTION_A_COUNT, MOTION_A_DIRECTION, MOTION_A_FILL, MOTION_A_STATE,
} MotionDecl;

/** Parses one longhand's comma list and emits its single carrier declaration. */
static void parse_motion_longhand(Parser *p, Ca_CssRule *rule, MotionDecl kind)
{
    ItemBuf ints = item_buf(sizeof(int)), floats = item_buf(sizeof(float));
    ItemBuf easings = item_buf(sizeof(Ca_EasingDef)), hashes = item_buf(sizeof(uint32_t));
    ItemBuf bytes = item_buf(sizeof(uint8_t));
    do {
        skip_ws(p);
        if (at_item_boundary(p)) continue;
        EasingParse e;
        if ((kind == MOTION_T_TIMING || kind == MOTION_A_TIMING) && parse_easing(p, &e)) {
            const Ca_EasingDef def = easing_def(&e);
            item_push(&easings, &def);
            continue;
        }
        Token t = parser_next(p);
        float seconds = 0.0f;
        switch (kind) {
            case MOTION_T_PROPERTY: {
                const int prop = t.type == TOK_IDENT ? motion_property_id(t.text) : 0;
                item_push(&ints, &prop);
                break;
            }
            case MOTION_T_DURATION: case MOTION_T_DELAY: case MOTION_A_DURATION: case MOTION_A_DELAY:
                if (!token_time(&t, &seconds)) seconds = 0.0f;
                item_push(&floats, &seconds);
                break;
            case MOTION_T_TIMING: case MOTION_A_TIMING: {
                const EasingParse fallback = default_easing();
                const Ca_EasingDef def = easing_def(&fallback);
                item_push(&easings, &def);
                break;
            }
            case MOTION_A_NAME: {
                const uint32_t hash = t.type == TOK_IDENT && strcasecmp(t.text, "none") != 0
                                    ? ca_css_name_hash(t.text) : 0u;
                item_push(&hashes, &hash);
                break;
            }
            case MOTION_A_COUNT: {
                float n = 1.0f;
                if (t.type == TOK_NUMBER) n = t.number;
                else if (t.type == TOK_IDENT && strcasecmp(t.text, "infinite") == 0) n = INFINITY;
                item_push(&floats, &n);
                break;
            }
            case MOTION_A_DIRECTION: {
                const uint8_t d = t.type != TOK_IDENT ? 0 :
                    strcasecmp(t.text, "reverse") == 0 ? 1 :
                    strcasecmp(t.text, "alternate") == 0 ? 2 :
                    strcasecmp(t.text, "alternate-reverse") == 0 ? 3 : 0;
                item_push(&bytes, &d);
                break;
            }
            case MOTION_A_FILL: {
                const uint8_t f = t.type != TOK_IDENT ? 0 :
                    strcasecmp(t.text, "forwards") == 0 ? 1 :
                    strcasecmp(t.text, "backwards") == 0 ? 2 :
                    strcasecmp(t.text, "both") == 0 ? 3 : 0;
                item_push(&bytes, &f);
                break;
            }
            case MOTION_A_STATE: {
                const uint8_t paused = t.type == TOK_IDENT && strcasecmp(t.text, "paused") == 0;
                item_push(&bytes, &paused);
                break;
            }
            default: break;
        }
    } while (next_list_item(p));

    switch (kind) {
        case MOTION_T_PROPERTY:
            emit_list(rule, CA_CSS_PROP_TRANSITION_PROPERTY, item_intern(&ints, CA_MOTION_LIST_TRANSITION_PROPERTY)); break;
        case MOTION_T_DURATION:
            emit_list(rule, CA_CSS_PROP_TRANSITION_DURATION, item_intern(&floats, CA_MOTION_LIST_TRANSITION_DURATION)); break;
        case MOTION_T_DELAY:
            emit_list(rule, CA_CSS_PROP_TRANSITION_DELAY, item_intern(&floats, CA_MOTION_LIST_TRANSITION_DELAY)); break;
        case MOTION_T_TIMING:
            emit_list(rule, CA_CSS_PROP_TRANSITION_TIMING, item_intern(&easings, CA_MOTION_LIST_TRANSITION_TIMING)); break;
        case MOTION_A_NAME:
            emit_list(rule, CA_CSS_PROP_ANIMATION_NAME, item_intern(&hashes, CA_MOTION_LIST_ANIMATION_NAME)); break;
        case MOTION_A_DURATION:
            emit_list(rule, CA_CSS_PROP_ANIMATION_DURATION, item_intern(&floats, CA_MOTION_LIST_ANIMATION_DURATION)); break;
        case MOTION_A_DELAY:
            emit_list(rule, CA_CSS_PROP_ANIMATION_DELAY, item_intern(&floats, CA_MOTION_LIST_ANIMATION_DELAY)); break;
        case MOTION_A_TIMING:
            emit_list(rule, CA_CSS_PROP_ANIMATION_TIMING, item_intern(&easings, CA_MOTION_LIST_ANIMATION_TIMING)); break;
        case MOTION_A_COUNT:
            emit_list(rule, CA_CSS_PROP_ANIMATION_ITERATIONS, item_intern(&floats, CA_MOTION_LIST_ANIMATION_ITERATIONS)); break;
        case MOTION_A_DIRECTION:
            emit_list(rule, CA_CSS_PROP_ANIMATION_DIRECTION, item_intern(&bytes, CA_MOTION_LIST_ANIMATION_DIRECTION)); break;
        case MOTION_A_FILL:
            emit_list(rule, CA_CSS_PROP_ANIMATION_FILL, item_intern(&bytes, CA_MOTION_LIST_ANIMATION_FILL)); break;
        case MOTION_A_STATE:
            emit_list(rule, CA_CSS_PROP_ANIMATION_PLAY_STATE, item_intern(&bytes, CA_MOTION_LIST_ANIMATION_PLAY_STATE)); break;
        default: break;
    }
    free(ints.data); free(floats.data); free(easings.data); free(hashes.data); free(bytes.data);
}

/**
 * Parses a motion declaration whose property name has already been read
 * and whose ':' has been consumed.
 *
 * @param p    Parser positioned at the value.
 * @param rule Rule receiving the declarations.
 * @param name Property name as written.
 * @return true when `name` is a motion property (the declaration, through
 *         its ';', has been consumed); false to let the generic path run.
 */
static bool parse_motion_declaration(Parser *p, Ca_CssRule *rule, const char *name)
{
    static const struct { const char *name; MotionDecl kind; } names[] = {
        { "transition", MOTION_TRANSITION }, { "animation", MOTION_ANIMATION },
        { "transition-property", MOTION_T_PROPERTY }, { "transition-duration", MOTION_T_DURATION },
        { "transition-delay", MOTION_T_DELAY }, { "transition-timing-function", MOTION_T_TIMING },
        { "animation-name", MOTION_A_NAME }, { "animation-duration", MOTION_A_DURATION },
        { "animation-delay", MOTION_A_DELAY }, { "animation-timing-function", MOTION_A_TIMING },
        { "animation-iteration-count", MOTION_A_COUNT }, { "animation-direction", MOTION_A_DIRECTION },
        { "animation-fill-mode", MOTION_A_FILL }, { "animation-play-state", MOTION_A_STATE },
    };
    MotionDecl kind = MOTION_NONE;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (strcasecmp(name, names[i].name) == 0) kind = names[i].kind;
    if (kind == MOTION_NONE) return false;

    const int from = rule->decl_count;
    if (kind == MOTION_TRANSITION) parse_transition_shorthand(p, rule);
    else if (kind == MOTION_ANIMATION) parse_animation_shorthand(p, rule);
    else parse_motion_longhand(p, rule, kind);
    consume_important(p, rule, from);
    skip_ws(p);
    Token end = parser_peek(p);
    while (end.type != TOK_SEMICOLON && end.type != TOK_RBRACE && end.type != TOK_EOF) {
        parser_next(p);
        end = parser_peek(p);
    }
    if (end.type == TOK_SEMICOLON) parser_next(p);
    return true;
}

static void parse_declarations(Parser *p, Ca_CssRule *rule)
{
    /* Already consumed '{'. Parse until '}'. */
    while (1) {
        skip_ws(p);
        Token t = parser_peek(p);
        if (t.type == TOK_RBRACE || t.type == TOK_EOF) {
            parser_next(p);
            break;
        }

        /* Property name */
        t = parser_next(p);
        if (t.type != TOK_IDENT) {
            /* Skip to next ';' or '}' */
            while (t.type != TOK_SEMICOLON && t.type != TOK_RBRACE && t.type != TOK_EOF)
                t = parser_next(p);
            if (t.type == TOK_RBRACE) break;
            continue;
        }

        char prop_name[64];
        snprintf(prop_name, sizeof(prop_name), "%s", t.text);

        /* Expect ':' */
        skip_ws(p);
        if (!parser_expect(p, TOK_COLON)) {
            /* Skip to ';' or '}' */
            while (1) {
                t = parser_next(p);
                if (t.type == TOK_SEMICOLON || t.type == TOK_RBRACE || t.type == TOK_EOF) break;
            }
            if (t.type == TOK_RBRACE) break;
            continue;
        }

        /* Custom property: --name : value;
           Only hoisted to the stylesheet's vars table when inside :root. */
        if (prop_name[0] == '-' && prop_name[1] == '-' && prop_name[2] != '\0') {
            Ca_CssValue val = parse_value(p, CA_CSS_PROP_NONE);
            if (p->in_root_rule && p->ss) {
                Ca_CssVar variable = {0};
                if (!ca_dyn_array_push(&p->ss->var_storage, &variable)) {
                    p->allocation_failed = true;
                    continue;
                }
                p->ss->vars = p->ss->var_storage.data;
                p->ss->var_count = (int)p->ss->var_storage.count;
                Ca_CssVar *v = &p->ss->vars[p->ss->var_count - 1];
                snprintf(v->name, sizeof(v->name), "%s", prop_name);
                v->value = val;
            }
            skip_ws(p);
            t = parser_peek(p);
            if (t.type == TOK_BANG) { /* allow `!important` */ parser_next(p); skip_ws(p); Token ii = parser_next(p); (void)ii; skip_ws(p); t = parser_peek(p); }
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        Ca_CssPropId prop_id = lookup_property(prop_name);

        /* `background` shorthand: either a solid color or a gradient function.
           When a gradient function is detected, emit 5 declarations via
           parse_gradient_func. Otherwise promote to background-color. */
        if (prop_id == CA_CSS_PROP_BACKGROUND) {
            skip_ws(p);
            Token pk = parser_peek(p);
            if (pk.type == TOK_FUNCTION &&
                (strcasecmp(pk.text, "linear-gradient") == 0 ||
                 strcasecmp(pk.text, "radial-gradient") == 0)) {
                parser_next(p); /* consume function token (name without paren) */
                int is_radial = (strcasecmp(pk.text, "radial-gradient") == 0);
                int from = rule->decl_count;
                parse_gradient_func(p, rule, is_radial);
                consume_important(p, rule, from);
            } else {
                /* Solid color — treat as background-color */
                int from = rule->decl_count;
                Ca_CssValue val = parse_value(p, CA_CSS_PROP_BACKGROUND_COLOR);
                add_decl(rule, CA_CSS_PROP_BACKGROUND_COLOR, val);
                consume_important(p, rule, from);
            }
            skip_ws(p);
            t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* `text-decoration`: any combination of underline / line-through /
           overline (e.g. "underline line-through"), stored as a
           CA_TEXT_DECORATION_* flag set in a NUMBER value, optionally with a
           line style (e.g. "underline wavy") and colour ("underline red"),
           which are emitted as text-decoration-style / -color declarations.
           "none" clears all lines; unknown tokens drop the declaration. */
        if (prop_id == CA_CSS_PROP_TEXT_DECORATION) {
            int from = rule->decl_count;
            Ca_CssValue val = {0};
            val.type = CA_CSS_VAL_NUMBER;
            unsigned flags = 0u;
            int line_style = -1;
            Ca_CssValue line_color = {0};
            bool valid = true;
            bool any = false;
            while (1) {
                skip_ws(p);
                Token pk = parser_peek(p);
                if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE ||
                    pk.type == TOK_EOF || pk.type == TOK_BANG)
                    break;
                uint32_t named = 0u;
                if (pk.type == TOK_HASH || pk.type == TOK_FUNCTION ||
                    (pk.type == TOK_IDENT &&
                     (lookup_named_color(pk.text, &named) ||
                      strcasecmp(pk.text, "currentColor") == 0))) {
                    line_color = parse_value(p, CA_CSS_PROP_TEXT_DECORATION_COLOR);
                    if (line_color.type != CA_CSS_VAL_COLOR &&
                        line_color.type != CA_CSS_VAL_CURRENT_COLOR)
                        valid = false;
                    any = true;
                    continue;
                }
                Token tok = parser_next(p);
                int kw = 0;
                any = true;
                if (tok.type == TOK_IDENT && strcasecmp(tok.text, "inherit") == 0) {
                    val.type = CA_CSS_VAL_INHERIT;
                } else if (tok.type == TOK_IDENT &&
                           (strcasecmp(tok.text, "initial") == 0 ||
                            strcasecmp(tok.text, "unset") == 0)) {
                    flags = 0u;
                } else if (tok.type == TOK_IDENT &&
                           lookup_keyword(tok.text, CA_CSS_PROP_TEXT_DECORATION_STYLE, &kw)) {
                    line_style = kw;
                } else if (tok.type == TOK_IDENT &&
                           lookup_keyword(tok.text, prop_id, &kw)) {
                    switch (kw) {
                    case CA_CSS_TEXT_DECORATION_UNDERLINE:    flags |= CA_TEXT_DECORATION_UNDERLINE; break;
                    case CA_CSS_TEXT_DECORATION_LINE_THROUGH: flags |= CA_TEXT_DECORATION_LINE_THROUGH; break;
                    case CA_CSS_TEXT_DECORATION_OVERLINE:     flags |= CA_TEXT_DECORATION_OVERLINE; break;
                    default:                                  flags = 0u; break;
                    }
                } else {
                    valid = false;
                }
            }
            if (valid && any) {
                val.number = (float)flags;
                add_decl(rule, prop_id, val);
                if (line_style >= 0) {
                    Ca_CssValue style_val = {0};
                    style_val.type    = CA_CSS_VAL_KEYWORD;
                    style_val.keyword = line_style;
                    add_decl(rule, CA_CSS_PROP_TEXT_DECORATION_STYLE, style_val);
                }
                if (line_color.type != CA_CSS_VAL_NONE)
                    add_decl(rule, CA_CSS_PROP_TEXT_DECORATION_COLOR, line_color);
                consume_important(p, rule, from);
            }
            skip_ws(p);
            t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* `border` shorthand: border: <width> [<style>] <color>;
           We retain border-width + border-color (border-style is ignored). */
        if (strcasecmp(prop_name, "border") == 0) {
            int from = rule->decl_count;
            bool got_width = false, got_color = false;
            while (1) {
                skip_ws(p);
                Token pk = parser_peek(p);
                if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE || pk.type == TOK_EOF || pk.type == TOK_BANG)
                    break;
                Ca_CssValue bv = parse_value(p, CA_CSS_PROP_NONE);
                if (bv.type == CA_CSS_VAL_COLOR ||
                    (bv.type == CA_CSS_VAL_VAR && !got_color)) {
                    add_decl(rule, CA_CSS_PROP_BORDER_COLOR, bv);
                    got_color = true;
                } else if ((bv.type == CA_CSS_VAL_PX || bv.type == CA_CSS_VAL_NUMBER) && !got_width) {
                    add_decl(rule, CA_CSS_PROP_BORDER_WIDTH, bv);
                    got_width = true;
                }
                /* Other tokens (style keywords like 'solid') are ignored. */
            }
            consume_important(p, rule, from);
            skip_ws(p);
            t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* Per-side border shorthands: border-{top|right|bottom|left}: <width> <color> */
        {
            Ca_CssPropId side_w = CA_CSS_PROP_NONE, side_c = CA_CSS_PROP_NONE;
            if      (strcasecmp(prop_name, "border-top")    == 0) { side_w = CA_CSS_PROP_BORDER_TOP_WIDTH;    side_c = CA_CSS_PROP_BORDER_TOP_COLOR;    }
            else if (strcasecmp(prop_name, "border-right")  == 0) { side_w = CA_CSS_PROP_BORDER_RIGHT_WIDTH;  side_c = CA_CSS_PROP_BORDER_RIGHT_COLOR;  }
            else if (strcasecmp(prop_name, "border-bottom") == 0) { side_w = CA_CSS_PROP_BORDER_BOTTOM_WIDTH; side_c = CA_CSS_PROP_BORDER_BOTTOM_COLOR; }
            else if (strcasecmp(prop_name, "border-left")   == 0) { side_w = CA_CSS_PROP_BORDER_LEFT_WIDTH;   side_c = CA_CSS_PROP_BORDER_LEFT_COLOR;   }
            if (side_w != CA_CSS_PROP_NONE) {
                int from = rule->decl_count;
                bool got_width = false, got_color = false;
                while (1) {
                    skip_ws(p);
                    Token pk = parser_peek(p);
                    if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE || pk.type == TOK_EOF || pk.type == TOK_BANG)
                        break;
                    Ca_CssValue bv = parse_value(p, CA_CSS_PROP_NONE);
                    if ((bv.type == CA_CSS_VAL_COLOR) && !got_color) {
                        add_decl(rule, side_c, bv); got_color = true;
                    } else if ((bv.type == CA_CSS_VAL_PX || bv.type == CA_CSS_VAL_NUMBER) && !got_width) {
                        add_decl(rule, side_w, bv); got_width = true;
                    }
                }
                consume_important(p, rule, from);
                skip_ws(p);
                t = parser_peek(p);
                if (t.type == TOK_SEMICOLON) parser_next(p);
                continue;
            }
        }

        /* Handle shorthand 'padding' and 'margin' */
        if (strcasecmp(prop_name, "padding") == 0 || strcasecmp(prop_name, "margin") == 0) {
            bool is_padding = (strcasecmp(prop_name, "padding") == 0);
            Ca_CssPropId top    = is_padding ? CA_CSS_PROP_PADDING_TOP    : CA_CSS_PROP_MARGIN_TOP;
            Ca_CssPropId right  = is_padding ? CA_CSS_PROP_PADDING_RIGHT  : CA_CSS_PROP_MARGIN_RIGHT;
            Ca_CssPropId bottom = is_padding ? CA_CSS_PROP_PADDING_BOTTOM : CA_CSS_PROP_MARGIN_BOTTOM;
            Ca_CssPropId left   = is_padding ? CA_CSS_PROP_PADDING_LEFT   : CA_CSS_PROP_MARGIN_LEFT;

            Ca_CssValue vals[4] = {0};
            int val_count = 0;

            while (val_count < 4) {
                skip_ws(p);
                Token pk = parser_peek(p);
                if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE || pk.type == TOK_EOF)
                    break;
                vals[val_count++] = parse_value(p, CA_CSS_PROP_NONE);
            }

            /* CSS shorthand: 1→all, 2→v h, 3→t h b, 4→t r b l */
            Ca_CssValue vt, vr, vb, vl;
            if (val_count == 1) {
                vt = vr = vb = vl = vals[0];
            } else if (val_count == 2) {
                vt = vb = vals[0]; vr = vl = vals[1];
            } else if (val_count == 3) {
                vt = vals[0]; vr = vl = vals[1]; vb = vals[2];
            } else {
                vt = vals[0]; vr = vals[1]; vb = vals[2]; vl = vals[3];
            }

            add_decl(rule, top, vt);
            add_decl(rule, right, vr);
            add_decl(rule, bottom, vb);
            add_decl(rule, left, vl);

            /* Consume trailing ';' */
            skip_ws(p);
            t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* Handle shorthand 'overflow' */
        if (prop_id == CA_CSS_PROP_OVERFLOW) {
            Ca_CssValue val = parse_value(p, CA_CSS_PROP_OVERFLOW);
            add_decl(rule, CA_CSS_PROP_OVERFLOW_X, val);
            add_decl(rule, CA_CSS_PROP_OVERFLOW_Y, val);

            skip_ws(p);
            t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        if (prop_id == CA_CSS_PROP_MASK_IMAGE) { parse_mask_image(p, rule); continue; }
        if (prop_id == CA_CSS_PROP_BACKDROP_CUTOUT) { parse_backdrop_cutout(p, rule); continue; }
        if (prop_id == CA_CSS_PROP_AMBIENT_LIGHT) { parse_ambient_light(p, rule); continue; }

        /* Motion: `transition` / `animation` shorthands and their longhands. */
        if (parse_motion_declaration(p, rule, prop_name)) continue;
        /* box-shadow shorthand: [inset] offset-x offset-y [blur] [spread] [color]
           We ignore spread. Emits two decls:
             Decl A (keyword=0): type=COLOR, color=shadow color, keyword packs
                                 offset_x (upper 16 bits) and offset_y (lower 16 bits) as int16.
             Decl B (keyword=1, or 3 for `inset`): type=NUMBER, number=blur radius. */
        if (prop_id == CA_CSS_PROP_BOX_SHADOW) {
            float offset_x = 0.0f, offset_y = 0.0f, blur = 0.0f;
            uint32_t color = 0x00000080;
            int nums_seen = 0;
            float nums[3] = {0};
            bool inset = false;

            while (1) {
                skip_ws(p);
                Token pk = parser_peek(p);
                if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE || pk.type == TOK_EOF) break;

                if (pk.type == TOK_HASH) {
                    parser_next(p);
                    color = parse_hex_color(pk.text);
                } else if (pk.type == TOK_FUNCTION) {
                    parser_next(p);
                    if (strcasecmp(pk.text, "rgb") == 0)
                        color = parse_rgb_func(p, false);
                    else if (strcasecmp(pk.text, "rgba") == 0)
                        color = parse_rgb_func(p, true);
                    else {
                        int depth = 1;
                        while (depth > 0) {
                            Token tt = parser_next(p);
                            if (tt.type == TOK_LPAREN || tt.type == TOK_FUNCTION) depth++;
                            else if (tt.type == TOK_RPAREN) depth--;
                            else if (tt.type == TOK_EOF) break;
                        }
                    }
                } else if (pk.type == TOK_IDENT) {
                    parser_next(p);
                    uint32_t named;
                    if (strcasecmp(pk.text, "inset") == 0)
                        inset = true;
                    else if (lookup_named_color(pk.text, &named))
                        color = named;
                    /* other unknown keywords are skipped */
                } else if ((pk.type == TOK_DIMENSION || pk.type == TOK_NUMBER) && nums_seen < 3) {
                    parser_next(p);
                    nums[nums_seen++] = pk.number;
                } else {
                    parser_next(p);
                }
            }

            if (nums_seen >= 2) {
                offset_x = nums[0];
                offset_y = nums[1];
                blur     = (nums_seen >= 3) ? nums[2] : 0.0f;
            }

            int ox = (int)offset_x;
            int oy = (int)offset_y;
            if (ox >  32767) ox =  32767; if (ox < -32768) ox = -32768;
            if (oy >  32767) oy =  32767; if (oy < -32768) oy = -32768;

            int from = rule->decl_count;
            Ca_CssValue va = {0};
            va.type    = CA_CSS_VAL_COLOR;
            va.color   = color;
            va.keyword = (int)(((uint32_t)(uint16_t)(int16_t)ox << 16) |
                                ((uint32_t)(uint16_t)(int16_t)oy & 0xFFFF));
            add_decl(rule, CA_CSS_PROP_BOX_SHADOW, va);

            Ca_CssValue vb = {0};
            vb.type    = CA_CSS_VAL_NUMBER;
            vb.number  = blur;
            vb.keyword = inset ? 3 : 1;
            add_decl(rule, CA_CSS_PROP_BOX_SHADOW, vb);
            consume_important(p, rule, from);

            skip_ws(p);
            t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* translate: <x> [<y>] (CSS Transforms Level 2) */
        if (strcasecmp(prop_name, "translate") == 0) {
            int from = rule->decl_count;
            Ca_CssValue x = parse_value(p, CA_CSS_PROP_TRANSLATE_X);
            Ca_CssValue y = {0};
            skip_ws(p);
            Token next = parser_peek(p);
            bool has_y = next.type != TOK_SEMICOLON && next.type != TOK_RBRACE && next.type != TOK_EOF &&
                         next.type != TOK_BANG;
            if (has_y) y = parse_value(p, CA_CSS_PROP_TRANSLATE_Y);
            else y = (Ca_CssValue){.type = x.type, .number = 0.0f};
            add_decl(rule, CA_CSS_PROP_TRANSLATE_X, x);
            add_decl(rule, CA_CSS_PROP_TRANSLATE_Y, y);
            consume_important(p, rule, from);
            skip_ws(p); t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* gap shorthand: gap: <row-gap> [<column-gap>] */
        if (strcasecmp(prop_name, "gap") == 0) {
            int from = rule->decl_count;
            Ca_CssValue v1 = parse_value(p, CA_CSS_PROP_ROW_GAP);
            skip_ws(p);
            Token pk = parser_peek(p);
            if (pk.type != TOK_SEMICOLON && pk.type != TOK_RBRACE && pk.type != TOK_EOF && pk.type != TOK_BANG) {
                Ca_CssValue v2 = parse_value(p, CA_CSS_PROP_COLUMN_GAP);
                add_decl(rule, CA_CSS_PROP_ROW_GAP, v1);
                add_decl(rule, CA_CSS_PROP_COLUMN_GAP, v2);
            } else {
                add_decl(rule, CA_CSS_PROP_GAP, v1);
                add_decl(rule, CA_CSS_PROP_ROW_GAP, v1);
                add_decl(rule, CA_CSS_PROP_COLUMN_GAP, v1);
            }
            consume_important(p, rule, from);
            skip_ws(p); t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* border-radius shorthand: border-radius: <tl> [<tr> [<br> [<bl>]]] [/ <vert>] */
        if (strcasecmp(prop_name, "border-radius") == 0) {
            int from = rule->decl_count;
            Ca_CssValue h[4] = {0}; int hcount = 0;

            while (hcount < 4) {
                skip_ws(p);
                Token pk = parser_peek(p);
                if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE || pk.type == TOK_EOF || pk.type == TOK_BANG) break;
                /* slash separates horizontal from vertical — treat as end for simplicity (average later) */
                if (pk.type == TOK_IDENT && strcmp(pk.text, "/") == 0) { parser_next(p); break; }
                h[hcount++] = parse_value(p, CA_CSS_PROP_BORDER_RADIUS);
            }
            /* Skip vertical part if present */
            while (1) {
                skip_ws(p);
                Token pk = parser_peek(p);
                if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE || pk.type == TOK_EOF || pk.type == TOK_BANG) break;
                parser_next(p);
            }

            Ca_CssValue tl, tr, br, bl;
            if (hcount == 0) { Ca_CssValue z = {0}; tl=tr=br=bl=z; }
            else if (hcount == 1) { tl=tr=br=bl=h[0]; }
            else if (hcount == 2) { tl=br=h[0]; tr=bl=h[1]; }
            else if (hcount == 3) { tl=h[0]; tr=bl=h[1]; br=h[2]; }
            else                  { tl=h[0]; tr=h[1]; br=h[2]; bl=h[3]; }

            add_decl(rule, CA_CSS_PROP_BORDER_RADIUS, tl); /* uniform fallback */
            add_decl(rule, CA_CSS_PROP_BORDER_TOP_LEFT_RADIUS,     tl);
            add_decl(rule, CA_CSS_PROP_BORDER_TOP_RIGHT_RADIUS,    tr);
            add_decl(rule, CA_CSS_PROP_BORDER_BOTTOM_RIGHT_RADIUS, br);
            add_decl(rule, CA_CSS_PROP_BORDER_BOTTOM_LEFT_RADIUS,  bl);
            consume_important(p, rule, from);
            skip_ws(p); t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* outline shorthand: outline: <width> [<style>] [<color>] */
        if (strcasecmp(prop_name, "outline") == 0) {
            int from = rule->decl_count;
            bool got_w = false, got_c = false;
            while (1) {
                skip_ws(p);
                Token pk = parser_peek(p);
                if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE || pk.type == TOK_EOF || pk.type == TOK_BANG) break;
                Ca_CssValue ov = parse_value(p, CA_CSS_PROP_NONE);
                if (ov.type == CA_CSS_VAL_COLOR && !got_c) {
                    add_decl(rule, CA_CSS_PROP_OUTLINE_COLOR, ov); got_c = true;
                } else if ((ov.type == CA_CSS_VAL_PX || ov.type == CA_CSS_VAL_NUMBER) && !got_w) {
                    add_decl(rule, CA_CSS_PROP_OUTLINE_WIDTH, ov); got_w = true;
                }
            }
            consume_important(p, rule, from);
            skip_ws(p); t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* flex shorthand: flex: none | auto | <grow> [<shrink> [<basis>]] */
        if (strcasecmp(prop_name, "flex") == 0 && prop_id == CA_CSS_PROP_NONE) {
            int from = rule->decl_count;
            skip_ws(p);
            Token pk = parser_peek(p);
            if (pk.type == TOK_IDENT &&
                (strcasecmp(pk.text, "none") == 0 || strcasecmp(pk.text, "auto") == 0)) {
                parser_next(p);
                bool is_auto = (strcasecmp(pk.text, "auto") == 0);
                Ca_CssValue gv = {0}, sv = {0};
                gv.type = CA_CSS_VAL_NUMBER; gv.number = is_auto ? 1.0f : 0.0f;
                sv.type = CA_CSS_VAL_NUMBER; sv.number = is_auto ? 1.0f : 0.0f;
                add_decl(rule, CA_CSS_PROP_FLEX_GROW, gv);
                add_decl(rule, CA_CSS_PROP_FLEX_SHRINK, sv);
            } else {
                Ca_CssValue vals[3] = {0}; int vc = 0;
                while (vc < 3) {
                    skip_ws(p);
                    pk = parser_peek(p);
                    if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE || pk.type == TOK_EOF || pk.type == TOK_BANG) break;
                    vals[vc++] = parse_value(p, CA_CSS_PROP_NONE);
                }
                if (vc >= 1) { Ca_CssValue gv = vals[0]; gv.type = CA_CSS_VAL_NUMBER; add_decl(rule, CA_CSS_PROP_FLEX_GROW,   gv); }
                if (vc >= 2) { Ca_CssValue sv = vals[1]; sv.type = CA_CSS_VAL_NUMBER; add_decl(rule, CA_CSS_PROP_FLEX_SHRINK, sv); }
                if (vc >= 3) add_decl(rule, CA_CSS_PROP_FLEX_BASIS, vals[2]);
            }
            consume_important(p, rule, from);
            skip_ws(p); t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* flex-flow shorthand: flex-flow: <direction> [<wrap>] */
        if (strcasecmp(prop_name, "flex-flow") == 0) {
            int from = rule->decl_count;
            Ca_CssValue dv = parse_value(p, CA_CSS_PROP_FLEX_DIRECTION);
            add_decl(rule, CA_CSS_PROP_FLEX_DIRECTION, dv);
            skip_ws(p);
            Token pk = parser_peek(p);
            if (pk.type != TOK_SEMICOLON && pk.type != TOK_RBRACE && pk.type != TOK_EOF && pk.type != TOK_BANG) {
                Ca_CssValue wv = parse_value(p, CA_CSS_PROP_FLEX_WRAP);
                add_decl(rule, CA_CSS_PROP_FLEX_WRAP, wv);
            }
            consume_important(p, rule, from);
            skip_ws(p); t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* place-items shorthand: place-items: <align-items> [<justify-items>] */
        if (strcasecmp(prop_name, "place-items") == 0) {
            int from = rule->decl_count;
            Ca_CssValue av = parse_value(p, CA_CSS_PROP_ALIGN_ITEMS);
            add_decl(rule, CA_CSS_PROP_ALIGN_ITEMS, av);
            skip_ws(p);
            Token pk = parser_peek(p);
            if (pk.type != TOK_SEMICOLON && pk.type != TOK_RBRACE && pk.type != TOK_EOF && pk.type != TOK_BANG)
                parser_next(p); /* consume justify-items (not stored, not in our model) */
            consume_important(p, rule, from);
            skip_ws(p); t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* place-content shorthand: place-content: <align-content> [<justify-content>] */
        if (strcasecmp(prop_name, "place-content") == 0) {
            int from = rule->decl_count;
            Ca_CssValue av = parse_value(p, CA_CSS_PROP_ALIGN_CONTENT);
            add_decl(rule, CA_CSS_PROP_ALIGN_CONTENT, av);
            skip_ws(p);
            Token pk = parser_peek(p);
            if (pk.type != TOK_SEMICOLON && pk.type != TOK_RBRACE && pk.type != TOK_EOF && pk.type != TOK_BANG) {
                Ca_CssValue jv = parse_value(p, CA_CSS_PROP_JUSTIFY_CONTENT);
                add_decl(rule, CA_CSS_PROP_JUSTIFY_CONTENT, jv);
            }
            consume_important(p, rule, from);
            skip_ws(p); t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* backdrop-filter: blur(Xpx) — extract the px value from blur() */
        if (prop_id == CA_CSS_PROP_BACKDROP_FILTER) {
            int from = rule->decl_count;
            float blur_px = 0.0f;
            skip_ws(p);
            Token pk = parser_peek(p);
            if (pk.type == TOK_FUNCTION && strcasecmp(pk.text, "blur") == 0) {
                parser_next(p); /* consume "blur(" */
                skip_ws(p);
                Token vt = parser_next(p);
                if (vt.type == TOK_DIMENSION || vt.type == TOK_NUMBER)
                    blur_px = vt.number;
                /* consume closing ')' */
                skip_ws(p);
                Token rp = parser_peek(p);
                if (rp.type == TOK_RPAREN) parser_next(p);
            }
            Ca_CssValue bv = {0};
            bv.type   = CA_CSS_VAL_NUMBER;
            bv.number = blur_px;
            add_decl(rule, CA_CSS_PROP_BACKDROP_FILTER, bv);
            consume_important(p, rule, from);
            skip_ws(p);
            t = parser_peek(p);
            if (t.type == TOK_SEMICOLON) parser_next(p);
            continue;
        }

        /* Normal property */
        if (prop_id != CA_CSS_PROP_NONE) {
            int from = rule->decl_count;
            Ca_CssValue val = parse_value(p, prop_id);
            add_decl(rule, prop_id, val);
            consume_important(p, rule, from);
        } else {
            /* Unknown property — skip value */
            while (1) {
                Token pk = parser_peek(p);
                if (pk.type == TOK_SEMICOLON || pk.type == TOK_RBRACE || pk.type == TOK_EOF) break;
                parser_next(p);
            }
        }

        /* Consume trailing ';' */
        skip_ws(p);
        t = parser_peek(p);
        if (t.type == TOK_SEMICOLON) parser_next(p);
    }
}

/* ============================================================
   PARSE SELECTORS
   ============================================================ */

/** Releases storage owned by one parsed simple selector. */
static void simple_selector_destroy(Ca_CssSimpleSel *selector)
{
    if (!selector) return;
    ca_dyn_array_destroy(&selector->class_storage);
    ca_dyn_array_destroy(&selector->pseudo_storage);
    selector->classes = NULL;
    selector->class_count = 0;
    selector->pseudos = NULL;
    selector->pseudo_count = 0;
}

/** Releases a selector chain and every simple selector it owns. */
static void selector_destroy(Ca_CssSelector *selector)
{
    if (!selector) return;
    for (size_t i = 0; i < selector->part_storage.count; ++i)
        simple_selector_destroy(&selector->parts[i]);
    ca_dyn_array_destroy(&selector->part_storage);
    selector->parts = NULL;
    selector->part_count = 0;
}

/** Releases all nested storage owned by a stylesheet rule. */
static void rule_destroy(Ca_CssRule *rule)
{
    if (!rule) return;
    for (size_t i = 0; i < rule->selector_storage.count; ++i)
        selector_destroy(&rule->selectors[i]);
    ca_dyn_array_destroy(&rule->selector_storage);
    ca_dyn_array_destroy(&rule->decl_storage);
    rule->selectors = NULL;
    rule->selector_count = 0;
    rule->decls = NULL;
    rule->decl_count = 0;
}

/** Parses one simple selector into failure-atomic growable storage. */
static bool parse_simple_selector(Parser *p, Ca_CssSimpleSel *sel)
{
    *sel = (Ca_CssSimpleSel){0};
    sel->class_storage =
        (Ca_DynArray)CA_DYN_ARRAY_INIT(char[CA_CSS_CLASS_NAME_MAX]);
    sel->pseudo_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssPseudo);

    Token t = parser_peek(p);

    /* Universal selector */
    if (t.type == TOK_STAR) {
        parser_next(p);
        sel->element[0] = '*';
        sel->element[1] = '\0';
    }
    /* Element name */
    else if (t.type == TOK_IDENT) {
        parser_next(p);
        snprintf(sel->element, sizeof(sel->element), "%s", t.text);
    }

    /* ID selector (#id) — TOK_HASH contains the text after '#' */
    while (parser_peek(p).type == TOK_HASH) {
        t = parser_next(p);
        /* Only take the first ID (CSS spec: multiple IDs are unusual) */
        if (sel->id[0] == '\0')
            snprintf(sel->id, CA_CSS_CLASS_NAME_MAX, "%s", t.text);
    }

    /* Class selectors (.foo.bar) — no whitespace between them */
    while (parser_peek(p).type == TOK_DOT) {
        parser_next(p); /* consume dot */
        t = parser_next(p);
        if (t.type == TOK_IDENT) {
            char class_name[CA_CSS_CLASS_NAME_MAX] = {0};
            snprintf(class_name, sizeof(class_name), "%s", t.text);
            if (!ca_dyn_array_push(&sel->class_storage, class_name)) {
                simple_selector_destroy(sel);
                return false;
            }
            sel->classes = sel->class_storage.data;
            sel->class_count = (int)sel->class_storage.count;
        }
    }

    /* Also allow ID after classes: div.foo#bar */
    while (parser_peek(p).type == TOK_HASH) {
        t = parser_next(p);
        if (sel->id[0] == '\0')
            snprintf(sel->id, CA_CSS_CLASS_NAME_MAX, "%s", t.text);
    }

    /* Pseudo-classes (:hover, :focus, :nth-child(...), :not(...) ...) */
    while (parser_peek(p).type == TOK_COLON) {
        parser_next(p);
        Token ptok = parser_next(p);
        if (ptok.type != TOK_IDENT && ptok.type != TOK_FUNCTION) break;

        Ca_CssPseudo parsed_pseudo = {0};
        Ca_CssPseudo *ps = &parsed_pseudo;

        if (ptok.type == TOK_FUNCTION) {
            if (strcasecmp(ptok.text, "nth-child") == 0 ||
                strcasecmp(ptok.text, "nth-last-child") == 0) {
                ps->kind = (strcasecmp(ptok.text, "nth-child") == 0)
                            ? CA_CSS_PSEUDO_NTH_CHILD
                            : CA_CSS_PSEUDO_NTH_LAST_CHILD;
                /* Parse An+B, odd, even */
                skip_ws(p);
                Token arg = parser_next(p);
                ps->a = 0; ps->b = 0;
                if (arg.type == TOK_IDENT) {
                    if (strcasecmp(arg.text, "odd") == 0)       { ps->a = 2; ps->b = 1; }
                    else if (strcasecmp(arg.text, "even") == 0) { ps->a = 2; ps->b = 0; }
                    else if (strcasecmp(arg.text, "n") == 0)    { ps->a = 1; ps->b = 0; }
                    else {
                        /* Forms like "2n", "2n+1", "-n+3" embedded in ident */
                        const char *s = arg.text;
                        int sign = 1;
                        if (*s == '-') { sign = -1; s++; }
                        else if (*s == '+') { s++; }
                        int num = 0; bool has_num = false;
                        while (*s >= '0' && *s <= '9') { num = num*10 + (*s - '0'); has_num = true; s++; }
                        if (*s == 'n' || *s == 'N') {
                            ps->a = sign * (has_num ? num : 1);
                            s++;
                            /* optional +/-B */
                            while (*s == ' ') s++;
                            int bsign = 1;
                            if (*s == '+') s++;
                            else if (*s == '-') { bsign = -1; s++; }
                            int bnum = 0;
                            while (*s == ' ') s++;
                            while (*s >= '0' && *s <= '9') { bnum = bnum*10 + (*s - '0'); s++; }
                            ps->b = bsign * bnum;
                        } else if (has_num) {
                            ps->a = 0;
                            ps->b = sign * num;
                        }
                    }
                } else if (arg.type == TOK_NUMBER || arg.type == TOK_DIMENSION) {
                    /* e.g. "3" or "2n" lexed as dimension with unit "n" */
                    if (arg.type == TOK_DIMENSION &&
                        (strcasecmp(arg.unit, "n") == 0)) {
                        ps->a = (int)arg.number;
                        /* Peek for trailing +B/-B */
                        skip_ws(p);
                        Token sgn = parser_peek(p);
                        if (sgn.type == TOK_PLUS || sgn.type == TOK_MINUS) {
                            parser_next(p);
                            int bsign = (sgn.type == TOK_MINUS) ? -1 : 1;
                            Token bn = parser_next(p);
                            if (bn.type == TOK_NUMBER || bn.type == TOK_DIMENSION)
                                ps->b = bsign * (int)bn.number;
                        }
                    } else {
                        ps->a = 0;
                        ps->b = (int)arg.number;
                    }
                }
                /* Consume rest until ) */
                int depth = 1;
                while (depth > 0) {
                    Token tt = parser_next(p);
                    if (tt.type == TOK_LPAREN || tt.type == TOK_FUNCTION) depth++;
                    else if (tt.type == TOK_RPAREN) depth--;
                    else if (tt.type == TOK_EOF) break;
                }
            } else if (strcasecmp(ptok.text, "not") == 0) {
                ps->kind = CA_CSS_PSEUDO_NOT;
                /* Parse a single simple selector inside :not(...) */
                skip_ws(p);
                Token a = parser_peek(p);
                /* element */
                if (a.type == TOK_IDENT) {
                    parser_next(p);
                    snprintf(ps->not_element, sizeof(ps->not_element), "%s", a.text);
                } else if (a.type == TOK_STAR) {
                    parser_next(p);
                    ps->not_element[0] = '*'; ps->not_element[1] = '\0';
                }
                /* id / classes / inner pseudo (single) */
                while (1) {
                    Token b = parser_peek(p);
                    if (b.type == TOK_HASH) {
                        parser_next(p);
                        if (ps->not_id[0] == '\0')
                            snprintf(ps->not_id, sizeof(ps->not_id), "%s", b.text);
                    } else if (b.type == TOK_DOT) {
                        parser_next(p);
                        Token cls = parser_next(p);
                        if (cls.type == TOK_IDENT && ps->not_class[0] == '\0')
                            snprintf(ps->not_class, sizeof(ps->not_class), "%s", cls.text);
                    } else if (b.type == TOK_COLON) {
                        parser_next(p);
                        Token inner = parser_next(p);
                        if (inner.type == TOK_IDENT) {
                            if      (strcasecmp(inner.text, "hover")    == 0) ps->not_pseudo = CA_CSS_PSEUDO_HOVER;
                            else if (strcasecmp(inner.text, "active")   == 0) ps->not_pseudo = CA_CSS_PSEUDO_ACTIVE;
                            else if (strcasecmp(inner.text, "focus")    == 0) ps->not_pseudo = CA_CSS_PSEUDO_FOCUS;
                            else if (strcasecmp(inner.text, "disabled") == 0) ps->not_pseudo = CA_CSS_PSEUDO_DISABLED;
                            else if (strcasecmp(inner.text, "enabled")  == 0) ps->not_pseudo = CA_CSS_PSEUDO_ENABLED;
                            else if (strcasecmp(inner.text, "checked")  == 0) ps->not_pseudo = CA_CSS_PSEUDO_CHECKED;
                        }
                    } else break;
                }
                /* Consume rest until ) */
                int depth = 1;
                while (depth > 0) {
                    Token tt = parser_next(p);
                    if (tt.type == TOK_LPAREN || tt.type == TOK_FUNCTION) depth++;
                    else if (tt.type == TOK_RPAREN) depth--;
                    else if (tt.type == TOK_EOF) break;
                }
            } else {
                /* Unknown functional pseudo \u2014 skip */
                int depth = 1;
                while (depth > 0) {
                    Token tt = parser_next(p);
                    if (tt.type == TOK_LPAREN || tt.type == TOK_FUNCTION) depth++;
                    else if (tt.type == TOK_RPAREN) depth--;
                    else if (tt.type == TOK_EOF) break;
                }
                continue; /* don't store */
            }
            if (!ca_dyn_array_push(&sel->pseudo_storage, ps)) {
                simple_selector_destroy(sel);
                return false;
            }
        } else {
            /* Simple identifier pseudo */
            if      (strcasecmp(ptok.text, "hover")        == 0) ps->kind = CA_CSS_PSEUDO_HOVER;
            else if (strcasecmp(ptok.text, "active")       == 0) ps->kind = CA_CSS_PSEUDO_ACTIVE;
            else if (strcasecmp(ptok.text, "focus")        == 0) ps->kind = CA_CSS_PSEUDO_FOCUS;
            else if (strcasecmp(ptok.text, "focus-within") == 0) ps->kind = CA_CSS_PSEUDO_FOCUS_WITHIN;
            else if (strcasecmp(ptok.text, "disabled")     == 0) ps->kind = CA_CSS_PSEUDO_DISABLED;
            else if (strcasecmp(ptok.text, "enabled")      == 0) ps->kind = CA_CSS_PSEUDO_ENABLED;
            else if (strcasecmp(ptok.text, "checked")      == 0) ps->kind = CA_CSS_PSEUDO_CHECKED;
            else if (strcasecmp(ptok.text, "first-child")  == 0) ps->kind = CA_CSS_PSEUDO_FIRST_CHILD;
            else if (strcasecmp(ptok.text, "last-child")   == 0) ps->kind = CA_CSS_PSEUDO_LAST_CHILD;
            else if (strcasecmp(ptok.text, "only-child")   == 0) ps->kind = CA_CSS_PSEUDO_ONLY_CHILD;
            else if (strcasecmp(ptok.text, "first-of-type")== 0) ps->kind = CA_CSS_PSEUDO_FIRST_OF_TYPE;
            else if (strcasecmp(ptok.text, "last-of-type") == 0) ps->kind = CA_CSS_PSEUDO_LAST_OF_TYPE;
            else if (strcasecmp(ptok.text, "root")         == 0) ps->kind = CA_CSS_PSEUDO_ROOT;
            else if (strcasecmp(ptok.text, "empty")        == 0) ps->kind = CA_CSS_PSEUDO_EMPTY;
            else continue; /* unknown \u2014 don't store */
            if (!ca_dyn_array_push(&sel->pseudo_storage, ps)) {
                simple_selector_destroy(sel);
                return false;
            }
        }
        sel->pseudos = sel->pseudo_storage.data;
        sel->pseudo_count = (int)sel->pseudo_storage.count;
    }
    return true;
}

/** Parses and appends one owned simple-selector part to a selector chain. */
static bool selector_append_part(Parser *p, Ca_CssSelector *selector,
                                 Ca_CssCombinator combinator)
{
    Ca_CssSimpleSel part;
    if (!parse_simple_selector(p, &part))
        return false;
    part.combinator = combinator;
    if (!ca_dyn_array_push(&selector->part_storage, &part)) {
        simple_selector_destroy(&part);
        return false;
    }
    selector->parts = selector->part_storage.data;
    selector->part_count = (int)selector->part_storage.count;
    return true;
}

/** Parses a compound selector chain into growable owned storage. */
static bool parse_selector(Parser *p, Ca_CssSelector *sel)
{
    *sel = (Ca_CssSelector){0};
    sel->part_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssSimpleSel);
    if (!selector_append_part(p, sel, CA_CSS_COMB_NONE))
        return false;

    while (true) {
        Token t = parser_peek(p);
        Ca_CssCombinator combinator;

        if (t.type == TOK_GT || t.type == TOK_PLUS || t.type == TOK_TILDE) {
            parser_next(p);
            skip_ws(p);
            combinator = t.type == TOK_GT ? CA_CSS_COMB_CHILD :
                         t.type == TOK_PLUS ? CA_CSS_COMB_NEXT_SIBLING :
                                              CA_CSS_COMB_SUBSEQ_SIBLING;
        } else if (t.type == TOK_WS) {
            parser_next(p);
            Token next = parser_peek(p);
            if (next.type == TOK_GT || next.type == TOK_PLUS || next.type == TOK_TILDE) {
                parser_next(p);
                skip_ws(p);
                combinator = next.type == TOK_GT ? CA_CSS_COMB_CHILD :
                             next.type == TOK_PLUS ? CA_CSS_COMB_NEXT_SIBLING :
                                                    CA_CSS_COMB_SUBSEQ_SIBLING;
            } else if (next.type == TOK_IDENT || next.type == TOK_DOT ||
                       next.type == TOK_STAR || next.type == TOK_HASH ||
                       next.type == TOK_COLON) {
                combinator = CA_CSS_COMB_DESCENDANT;
            } else {
                break;
            }
        } else {
            break;
        }

        if (!selector_append_part(p, sel, combinator)) {
            selector_destroy(sel);
            return false;
        }
    }
    return true;
}

/** Parses a comma-separated selector list with owned nested storage. */
static bool parse_selector_list(Parser *p, Ca_CssRule *rule)
{
    rule->selector_count = 0;
    while (true) {
        Ca_CssSelector selector;
        if (!parse_selector(p, &selector))
            return false;
        if (!ca_dyn_array_push(&rule->selector_storage, &selector)) {
            selector_destroy(&selector);
            return false;
        }
        rule->selectors = rule->selector_storage.data;
        rule->selector_count = (int)rule->selector_storage.count;

        skip_ws(p);
        Token t = parser_peek(p);
        if (t.type != TOK_COMMA)
            return true;
        parser_next(p);
        skip_ws(p);
    }
}

/* ============================================================
   AT-RULES (@media, @font-face, @import, @keyframes, etc.)
   ============================================================
   None are implemented — no responsive breakpoints, no custom fonts,
   no animations. Real-world stylesheets almost universally contain at
   least one at-rule, so the only correctness-preserving behavior for
   an unimplemented one is to skip exactly its own syntactic extent and
   keep parsing the rest of the stylesheet, never to treat it as a fatal
   parse error — see ca_css_parse's dispatch on TOK_AT below and the
   comment on TOK_AT's definition for why this matters (previously,
   hitting the first '@' anywhere in a stylesheet silently truncated
   parsing of everything after it). */

/* Skips one at-rule, already positioned just after the '@'. Handles
   both statement-style ("@import url(x.css);" — ends at the next
   top-level ';') and block-style ("@media (...) { .a { color: red; } }"
   — ends at the matching '}', tracking nested brace depth so a
   selector block's own '{'/'}' inside the at-rule doesn't end the skip
   early). Uses the token stream (not raw characters) so strings/
   comments the tokenizer already understands are respected — a '{' or
   ';' inside a quoted string never miscounts. */
static void skip_at_rule(Parser *p)
{
    /* Consume tokens up to (and including) whichever comes first: the
       ';' that ends a statement-style at-rule with no block at all, or
       the '{' that opens this at-rule's own block. */
    int depth = 0;
    for (;;) {
        Token t = parser_peek(p);
        if (t.type == TOK_EOF) return;
        if (t.type == TOK_SEMICOLON && depth == 0) {
            parser_next(p);
            return;
        }
        if (t.type == TOK_LBRACE) {
            parser_next(p);
            depth = 1;
            break;
        }
        parser_next(p);
    }

    /* Now skip the block body, tracking nested braces (a @media block
       contains full selector rules, each with their own '{'/'}'). */
    while (depth > 0) {
        Token t = parser_next(p);
        if (t.type == TOK_EOF) return;
        if (t.type == TOK_LBRACE) depth++;
        else if (t.type == TOK_RBRACE) depth--;
    }
}

/* ============================================================
   @keyframes
   ============================================================ */

/** Frees one keyframes block and everything it owns. */
static void keyframes_destroy(Ca_CssKeyframes *kf)
{
    Ca_CssKeyframe *frames = kf->frame_storage.data;
    for (size_t i = 0; i < kf->frame_storage.count; ++i)
        ca_dyn_array_destroy(&frames[i].decl_storage);
    ca_dyn_array_destroy(&kf->frame_storage);
    kf->frames = NULL;
    kf->frame_count = 0;
}

/** Parses a keyframe selector list (`from`, `to`, `40%`, comma separated) into offsets. */
static void parse_keyframe_selectors(Parser *p, ItemBuf *offsets)
{
    for (;;) {
        skip_ws(p);
        Token t = parser_next(p);
        float offset = -1.0f;
        if (t.type == TOK_IDENT && strcasecmp(t.text, "from") == 0) offset = 0.0f;
        else if (t.type == TOK_IDENT && strcasecmp(t.text, "to") == 0) offset = 1.0f;
        else if (t.type == TOK_DIMENSION && strcmp(t.unit, "%") == 0 &&
                 t.number >= 0.0f && t.number <= 100.0f) offset = t.number / 100.0f;
        if (offset >= 0.0f) item_push(offsets, &offset);
        skip_ws(p);
        if (parser_peek(p).type != TOK_COMMA) return;
        parser_next(p);
    }
}

/**
 * Parses the body of `@keyframes name { ... }`, positioned just after the
 * `keyframes` keyword, and stores the block on the stylesheet. A block
 * with a name already defined replaces it.
 *
 * @param p  Parser; consumes through the block's closing brace.
 * @param ss Stylesheet receiving the block.
 * @return false on allocation failure.
 */
static bool parse_keyframes_block(Parser *p, Ca_Stylesheet *ss)
{
    skip_ws(p);
    Token name = parser_next(p);
    skip_ws(p);
    if ((name.type != TOK_IDENT && name.type != TOK_STRING) || parser_next(p).type != TOK_LBRACE) {
        skip_at_rule(p);
        return true;
    }

    Ca_CssKeyframes block = {0};
    block.name_hash = ca_css_name_hash(name.text);
    block.frame_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssKeyframe);
    for (;;) {
        skip_ws(p);
        Token t = parser_peek(p);
        if (t.type == TOK_RBRACE || t.type == TOK_EOF) {
            parser_next(p);
            break;
        }
        ItemBuf offsets = item_buf(sizeof(float));
        parse_keyframe_selectors(p, &offsets);
        skip_ws(p);
        if (parser_next(p).type != TOK_LBRACE) {
            free(offsets.data);
            continue;
        }

        Ca_CssRule stops = {0};
        stops.decl_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssDecl);
        parse_declarations(p, &stops);
        bool ok = !offsets.failed;
        for (uint32_t o = 0; o < offsets.count && ok; ++o) {
            Ca_CssKeyframe frame = {0};
            memcpy(&frame.offset, offsets.data + (size_t)o * sizeof(float), sizeof(float));
            frame.decl_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssDecl);
            for (int d = 0; d < stops.decl_count && ok; ++d) {
                const Ca_CssDecl *decl = &stops.decls[d];
                if (decl->prop == CA_CSS_PROP_ANIMATION_TIMING) {
                    uint32_t n = 0;
                    const Ca_EasingDef *e = ca_motion_list_items((uint32_t)decl->value.keyword, &n);
                    frame.has_timing = e && n > 0;
                    if (frame.has_timing) {
                        frame.timing_kind = e[0].kind;
                        memcpy(frame.timing_bezier, e[0].bezier, sizeof(frame.timing_bezier));
                    }
                } else if (decl->prop < CA_CSS_PROP_TRANSITION_PROPERTY ||
                           decl->prop > CA_CSS_PROP_ANIMATION_PLAY_STATE) {
                    ok = ca_dyn_array_push(&frame.decl_storage, decl);
                }
            }
            frame.decls = frame.decl_storage.data;
            frame.decl_count = (int)frame.decl_storage.count;
            /* Keep stops ordered by offset; equal offsets stay in source order. */
            size_t at = block.frame_storage.count;
            while (ok && at > 0 && ((Ca_CssKeyframe *)block.frame_storage.data)[at - 1].offset > frame.offset) --at;
            if (ok) ok = ca_dyn_array_insert(&block.frame_storage, at, &frame, 1);
            if (!ok) ca_dyn_array_destroy(&frame.decl_storage);
        }
        free(offsets.data);
        ca_dyn_array_destroy(&stops.decl_storage);
        if (!ok) {
            keyframes_destroy(&block);
            return false;
        }
    }
    block.frames = block.frame_storage.data;
    block.frame_count = (int)block.frame_storage.count;

    for (int i = 0; i < ss->keyframes_count; ++i) {
        if (ss->keyframes[i].name_hash != block.name_hash) continue;
        keyframes_destroy(&ss->keyframes[i]);
        ss->keyframes[i] = block;
        return true;
    }
    if (!ca_dyn_array_push(&ss->keyframes_storage, &block)) {
        keyframes_destroy(&block);
        return false;
    }
    ss->keyframes = ss->keyframes_storage.data;
    ss->keyframes_count = (int)ss->keyframes_storage.count;
    return true;
}

const Ca_CssKeyframes *ca_css_find_keyframes(const Ca_Stylesheet *ss, uint32_t name_hash)
{
    if (!ss || !name_hash) return NULL;
    for (int i = 0; i < ss->keyframes_count; ++i)
        if (ss->keyframes[i].name_hash == name_hash) return &ss->keyframes[i];
    return NULL;
}

/* ============================================================
   INLINE DECLARATIONS (style="..." attributes)
   ============================================================ */

/**
 * Parses a bare declaration list (no selector, no surrounding braces —
 * exactly the text of an HTML style="..." attribute) into a Ca_CssRule
 * holding only decls (selector_count stays 0). Reuses parse_declarations
 * unmodified by synthesizing a trailing '}' the parser expects: the
 * Parser is positioned at the start of decl_text as if '{' had already
 * been consumed, and parse_declarations naturally stops at EOF the same
 * way it stops at a real '}' (both are checked in its loop condition),
 * so no literal brace needs to be added to the text at all.
 *
 * out_rule  Zero this before calling. On return, out_rule->decls/
 *           decl_count hold the parsed declarations (both NULL/0 if
 *           decl_text is NULL/empty/unparseable) — free with
 *           rule_destroy when done.
 */
static void parse_inline_declarations(const char *decl_text, Ca_CssRule *out_rule)
{
    memset(out_rule, 0, sizeof(*out_rule));
    out_rule->decl_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssDecl);
    if (!decl_text || decl_text[0] == '\0') return;

    Parser p;
    parser_init(&p, decl_text);
    p.ss = NULL;             /* no stylesheet — var() won't resolve, see
                                 ca_css_apply_inline's own doc comment */
    p.in_root_rule = false;  /* custom properties are never hoisted from
                                 an inline style */

    parse_declarations(&p, out_rule);
}

void ca_css_apply_inline(const char *decl_text, Ca_ResolvedStyle *out)
{
    if (!decl_text || decl_text[0] == '\0') return;

    Ca_CssRule rule;
    parse_inline_declarations(decl_text, &rule);

    for (int d = 0; d < rule.decl_count; ++d) {
        const Ca_CssDecl *decl = &rule.decls[d];
        /* important has no extra meaning inside an inline style (there is
           nothing for it to out-rank — inline already wins over every
           selector-based rule) — applied unconditionally, in source
           order, same as any other single-origin decl list.

           var() is NOT resolved here (unlike the normal stylesheet
           cascade, which resolves it against the stylesheet's :root
           custom properties via resolve_value) — an inline style has no
           stylesheet of its own to hold custom-property definitions, and
           threading the page's actual author stylesheet through just for
           this would need a real Ca_Stylesheet* parameter this function
           doesn't take. var() inside style="..." is rare in practice;
           falls through as CA_CSS_VAL_NONE (skipped) rather than crashing
           or applying garbage. */
        if (decl->value.type == CA_CSS_VAL_NONE ||
            decl->value.type == CA_CSS_VAL_VAR) continue;
        ca_style_apply_one_declaration(out, decl->prop, &decl->value);
    }

    rule_destroy(&rule);
}

/* ============================================================
   PARSE STYLESHEET
   ============================================================ */

Ca_Stylesheet *ca_css_parse(const char *css_text)
{
    if (!css_text) return NULL;

    Ca_Stylesheet *ss = (Ca_Stylesheet *)CA_CALLOC(1, sizeof(Ca_Stylesheet));
    if (!ss) return NULL;
    ss->ref_count = 1u;
    ss->rule_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssRule);
    ss->var_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssVar);
    ss->str_pool_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(char);
    ss->keyframes_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssKeyframes);
    ss->pos_dep_class_storage =
        (Ca_DynArray)CA_DYN_ARRAY_INIT(char[CA_CSS_CLASS_NAME_MAX]);

    Parser p;
    parser_init(&p, css_text);
    p.ss = ss;

    int order = 0;

    while (1) {
        skip_ws(&p);
        Token t = parser_peek(&p);
        if (t.type == TOK_EOF) break;

        if (t.type == TOK_AT) {
            parser_next(&p); /* consume '@' */
            skip_ws(&p);
            Token keyword = parser_peek(&p);
            if (keyword.type == TOK_IDENT &&
                (strcasecmp(keyword.text, "keyframes") == 0 ||
                 strcasecmp(keyword.text, "-webkit-keyframes") == 0)) {
                parser_next(&p);
                if (!parse_keyframes_block(&p, ss)) {
                    ca_css_destroy(ss);
                    return NULL;
                }
                continue;
            }
            skip_at_rule(&p);
            continue;
        }

        Ca_CssRule parsed_rule = {0};
        parsed_rule.selector_storage =
            (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssSelector);
        parsed_rule.decl_storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_CssDecl);
        Ca_CssRule *rule = &parsed_rule;

        /* Parse selector list */
        if (!parse_selector_list(&p, rule)) {
            rule_destroy(rule);
            ca_css_destroy(ss);
            return NULL;
        }

        /* Detect :root rule (any selector whose only part is :root). */
        p.in_root_rule = false;
        for (int si = 0; si < rule->selector_count; ++si) {
            Ca_CssSelector *s = &rule->selectors[si];
            if (s->part_count == 1 &&
                s->parts[0].element[0] == '\0' &&
                s->parts[0].id[0] == '\0' &&
                s->parts[0].class_count == 0 &&
                s->parts[0].pseudo_count == 1 &&
                s->parts[0].pseudos[0].kind == CA_CSS_PSEUDO_ROOT) {
                p.in_root_rule = true;
                break;
            }
        }

        /* Expect '{' */
        skip_ws(&p);
        t = parser_peek(&p);
        if (t.type != TOK_LBRACE) {
            /* Error — skip to next '{' or EOF */
            while (t.type != TOK_LBRACE && t.type != TOK_EOF) {
                parser_next(&p);
                t = parser_peek(&p);
            }
            if (t.type == TOK_EOF) {
                rule_destroy(rule);
                break;
            }
        }
        parser_next(&p); /* consume '{' */

        /* Parse declarations */
        parse_declarations(&p, rule);
        if (rule->allocation_failed || p.allocation_failed) {
            rule_destroy(rule);
            ca_css_destroy(ss);
            return NULL;
        }

        rule->source_order = order++;
        if (!ca_dyn_array_push(&ss->rule_storage, rule)) {
            rule_destroy(rule);
            ca_css_destroy(ss);
            return NULL;
        }
        ss->rules = ss->rule_storage.data;
        ss->rule_count = (int)ss->rule_storage.count;
    }

    ca_style_classify_position_dependent(ss);
    return ss;
}

Ca_Stylesheet *ca_css_retain(Ca_Stylesheet *ss)
{
    if (!ss || ss->ref_count == UINT32_MAX) return NULL;
    ss->ref_count++;
    return ss;
}

void ca_css_destroy(Ca_Stylesheet *ss)
{
    if (!ss) return;
    if (ss->ref_count > 1u) {
        ss->ref_count--;
        return;
    }
    for (size_t i = 0; i < ss->rule_storage.count; ++i)
        rule_destroy(&ss->rules[i]);
    ca_dyn_array_destroy(&ss->rule_storage);
    for (int i = 0; i < ss->keyframes_count; ++i)
        keyframes_destroy(&ss->keyframes[i]);
    ca_dyn_array_destroy(&ss->keyframes_storage);
    ca_dyn_array_destroy(&ss->var_storage);
    ca_dyn_array_destroy(&ss->str_pool_storage);
    ca_dyn_array_destroy(&ss->pos_dep_class_storage);
    CA_FREE(ss);
}
