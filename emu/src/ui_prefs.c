/*
 * SPDX-License-Identifier: MIT
 *
 * ui_prefs.c — Persistent User Preferences (prefs.scm), Recent Machines & ROM Library
 *
 * Pure C11 S-expression reader/writer with zero external dependencies.
 * Portable across Linux, macOS, and Windows (MinGW-w64).
 */

#include "emu_os.h"
#include "emu_io.h"
#include "ivory_ui_prefs.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <direct.h>
#else
#  include <sys/stat.h>
#  include <sys/types.h>
#endif

/* -------------------------------------------------------------------------- *
 * Internal String & Path Helpers                                             *
 * -------------------------------------------------------------------------- */

static void prefs_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1U;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool prefs_ascii_ieq(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool prefs_mkdir_one(const char *dir) {
    if (!dir || dir[0] == '\0') {
        return true;
    }
#if defined(_WIN32)
    if (_mkdir(dir) == 0 || errno == EEXIST) {
        return true;
    }
    DWORD attr = GetFileAttributesA(dir);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0U);
#else
    if (mkdir(dir, 0755) == 0 || errno == EEXIST) {
        return true;
    }
    struct stat st;
    return (stat(dir, &st) == 0) && S_ISDIR(st.st_mode);
#endif
}

static bool prefs_mkdir_p(const char *dir) {
    if (!dir || dir[0] == '\0') {
        return true;
    }
    char buf[1024];
    size_t len = strlen(dir);
    if (len >= sizeof(buf)) {
        return false;
    }
    memcpy(buf, dir, len + 1U);

    /* Strip trailing slashes (preserving root "/" or "C:\") */
    while (len > 1U && (buf[len - 1U] == '/' || buf[len - 1U] == '\\')) {
        if (len == 3U && buf[1] == ':') {
            break;
        }
        buf[--len] = '\0';
    }

    size_t start = 0U;
    if (buf[0] == '/' || buf[0] == '\\') {
        start = 1U;
    } else if (len >= 3U && isalpha((unsigned char)buf[0]) && buf[1] == ':' &&
               (buf[2] == '/' || buf[2] == '\\')) {
        start = 3U;
    }

    for (size_t i = start; i < len; i++) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char saved = buf[i];
            buf[i] = '\0';
            if (buf[0] != '\0' && !prefs_mkdir_one(buf)) {
                return false;
            }
            buf[i] = saved;
        }
    }
    return prefs_mkdir_one(buf);
}

static bool prefs_ensure_parent_dir(const char *file_path) {
    if (!file_path || file_path[0] == '\0') {
        return false;
    }
    const char *last_sep = NULL;
    for (const char *p = file_path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            last_sep = p;
        }
    }
    if (!last_sep || last_sep == file_path) {
        return true;
    }
    size_t dir_len = (size_t)(last_sep - file_path);
    if (dir_len == 2U && file_path[1] == ':') {
        return true; /* Drive root like C:\prefs.scm */
    }
    char parent[1024];
    if (dir_len >= sizeof(parent)) {
        return false;
    }
    memcpy(parent, file_path, dir_len);
    parent[dir_len] = '\0';
    return prefs_mkdir_p(parent);
}

static void prefs_derive_name_from_path(const char *path, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    out[0] = '\0';
    if (!path || path[0] == '\0') {
        return;
    }
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    if (base[0] == '\0') {
        base = path;
    }
    size_t len = strlen(base);
    if (len > 4U && prefs_ascii_ieq(base + len - 4U, ".scm")) {
        len -= 4U;
    }
    if (len >= cap) {
        len = cap - 1U;
    }
    memcpy(out, base, len);
    out[len] = '\0';
}

/* -------------------------------------------------------------------------- *
 * Enum <-> Symbol Name Mapping                                               *
 * -------------------------------------------------------------------------- */

static const char *scale_mode_to_sym(int mode) {
    switch (mode) {
    case 1:  return "linear";
    case 2:  return "integer";
    case 0:
    default: return "nearest";
    }
}

static bool scale_mode_from_atom(const char *atom, int *out) {
    if (prefs_ascii_ieq(atom, "nearest") || strcmp(atom, "0") == 0) {
        *out = 0;
        return true;
    }
    if (prefs_ascii_ieq(atom, "linear") || strcmp(atom, "1") == 0) {
        *out = 1;
        return true;
    }
    if (prefs_ascii_ieq(atom, "integer") || strcmp(atom, "2") == 0) {
        *out = 2;
        return true;
    }
    return false;
}

static const char *crt_mode_to_sym(int mode) {
    switch (mode) {
    case 1:  return "subtle";
    case 2:  return "authentic";
    case 0:
    default: return "off";
    }
}

static bool crt_mode_from_atom(const char *atom, int *out) {
    if (prefs_ascii_ieq(atom, "off") || strcmp(atom, "0") == 0) {
        *out = 0;
        return true;
    }
    if (prefs_ascii_ieq(atom, "subtle") || strcmp(atom, "1") == 0) {
        *out = 1;
        return true;
    }
    if (prefs_ascii_ieq(atom, "authentic") || strcmp(atom, "2") == 0) {
        *out = 2;
        return true;
    }
    return false;
}

static const char *release_hotkey_to_sym(int hk) {
    switch (hk) {
    case 1:  return "ralt";
    case 2:  return "ctrl-alt";
    case 3:  return "f12";
    case 4:  return "scrolllock";
    case 0:
    default: return "rctrl";
    }
}

static bool release_hotkey_from_atom(const char *atom, int *out) {
    if (prefs_ascii_ieq(atom, "rctrl") || strcmp(atom, "0") == 0) {
        *out = 0;
        return true;
    }
    if (prefs_ascii_ieq(atom, "ralt") || strcmp(atom, "1") == 0) {
        *out = 1;
        return true;
    }
    if (prefs_ascii_ieq(atom, "ctrl-alt") || strcmp(atom, "2") == 0) {
        *out = 2;
        return true;
    }
    if (prefs_ascii_ieq(atom, "f12") || strcmp(atom, "3") == 0) {
        *out = 3;
        return true;
    }
    if (prefs_ascii_ieq(atom, "scrolllock") || prefs_ascii_ieq(atom, "scroll-lock") ||
        strcmp(atom, "4") == 0) {
        *out = 4;
        return true;
    }
    return false;
}

/* -------------------------------------------------------------------------- *
 * Minimal Zero-Dependency S-Expression Reader                                *
 * -------------------------------------------------------------------------- */

typedef enum SexpTokKind {
    TOK_EOF = 0,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_STRING,
    TOK_ATOM
} SexpTokKind;

typedef struct SexpLexer {
    const char *src;
    size_t      len;
    size_t      pos;
} SexpLexer;

static void lex_skip_ws_and_comments(SexpLexer *lx) {
    while (lx->pos < lx->len) {
        unsigned char c = (unsigned char)lx->src[lx->pos];
        if (isspace(c)) {
            lx->pos++;
            continue;
        }
        if (c == ';') {
            while (lx->pos < lx->len && lx->src[lx->pos] != '\n') {
                lx->pos++;
            }
            continue;
        }
        break;
    }
}

static SexpTokKind lex_next(SexpLexer *lx, char *out, size_t cap) {
    if (out && cap > 0U) {
        out[0] = '\0';
    }
    lex_skip_ws_and_comments(lx);
    if (lx->pos >= lx->len) {
        return TOK_EOF;
    }

    char c = lx->src[lx->pos];
    if (c == '(') {
        lx->pos++;
        return TOK_LPAREN;
    }
    if (c == ')') {
        lx->pos++;
        return TOK_RPAREN;
    }
    if (c == '"') {
        lx->pos++;
        size_t w = 0U;
        while (lx->pos < lx->len) {
            char ch = lx->src[lx->pos++];
            if (ch == '"') {
                break;
            }
            if (ch == '\\' && lx->pos < lx->len) {
                char esc = lx->src[lx->pos++];
                switch (esc) {
                case 'n':  ch = '\n'; break;
                case 'r':  ch = '\r'; break;
                case 't':  ch = '\t'; break;
                case '\\': ch = '\\'; break;
                case '"':  ch = '"';  break;
                default:   ch = esc;  break;
                }
            }
            if (out && cap > 0U && w + 1U < cap) {
                out[w++] = ch;
            }
        }
        if (out && cap > 0U) {
            out[w] = '\0';
        }
        return TOK_STRING;
    }

    size_t w = 0U;
    while (lx->pos < lx->len) {
        unsigned char ch = (unsigned char)lx->src[lx->pos];
        if (isspace(ch) || ch == '(' || ch == ')' || ch == '"' || ch == ';') {
            break;
        }
        if (out && cap > 0U && w + 1U < cap) {
            out[w++] = (char)ch;
        }
        lx->pos++;
    }
    if (out && cap > 0U) {
        out[w] = '\0';
    }
    return TOK_ATOM;
}

static void lex_skip_value(SexpLexer *lx, SexpTokKind first_tok) {
    if (first_tok != TOK_LPAREN) {
        return;
    }
    int depth = 1;
    char scratch[64];
    while (depth > 0) {
        SexpTokKind tk = lex_next(lx, scratch, sizeof(scratch));
        if (tk == TOK_EOF) {
            break;
        }
        if (tk == TOK_LPAREN) {
            depth++;
        } else if (tk == TOK_RPAREN) {
            depth--;
        }
    }
}

static bool parse_bool_atom(const char *atom, bool *out) {
    if (prefs_ascii_ieq(atom, "#t") || prefs_ascii_ieq(atom, "true") || strcmp(atom, "1") == 0) {
        *out = true;
        return true;
    }
    if (prefs_ascii_ieq(atom, "#f") || prefs_ascii_ieq(atom, "false") || strcmp(atom, "0") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool parse_u32_atom(const char *atom, uint32_t *out) {
    if (!atom || atom[0] == '\0' || atom[0] == '-') {
        return false;
    }
    char *end = NULL;
    unsigned long v = strtoul(atom, &end, 10);
    if (!end || end == atom || *end != '\0') {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

/* -------------------------------------------------------------------------- *
 * S-Expression Writer Helper                                                 *
 * -------------------------------------------------------------------------- */

static bool write_escaped_string(FILE *fp, const char *s) {
    if (fputc('"', fp) == EOF) {
        return false;
    }
    if (s) {
        for (const char *p = s; *p != '\0'; p++) {
            unsigned char c = (unsigned char)*p;
            if (c == '\\') {
                if (fputs("\\\\", fp) == EOF) return false;
            } else if (c == '"') {
                if (fputs("\\\"", fp) == EOF) return false;
            } else if (c == '\n') {
                if (fputs("\\n", fp) == EOF) return false;
            } else if (c == '\r') {
                if (fputs("\\r", fp) == EOF) return false;
            } else if (c == '\t') {
                if (fputs("\\t", fp) == EOF) return false;
            } else if (c >= 0x20U) {
                if (fputc((int)c, fp) == EOF) return false;
            }
        }
    }
    return fputc('"', fp) != EOF;
}

/* -------------------------------------------------------------------------- *
 * Public API                                                                 *
 * -------------------------------------------------------------------------- */

void ui_prefs_init_defaults(UiUserPrefs *prefs) {
    if (!prefs) {
        return;
    }
    memset(prefs, 0, sizeof(*prefs));
    prefs->scale_mode = 0;          /* nearest (crisp B&W text) */
    prefs->crt_mode = 0;            /* off */
    prefs->release_hotkey = 0;      /* Right-Ctrl */
    prefs->large_font = false;
    prefs->overscan_trim = true;
    prefs->status_bar = true;
    prefs->audio_muted = false;
    prefs->audio_volume = 60U;
    prefs->clipboard_delay_ms = 20U;
    prefs->recent_count = 0U;
}

bool ui_prefs_default_path(char *buf, size_t cap) {
    if (!buf || cap < 2U) {
        return false;
    }
    buf[0] = '\0';

    const char *env_override = getenv("IVORY_PREFS_PATH");
    if (env_override && env_override[0] != '\0') {
        if (strlen(env_override) >= cap) {
            return false;
        }
        prefs_copy_str(buf, cap, env_override);
        return true;
    }

#if defined(_WIN32)
    const char *appdata = getenv("APPDATA");
    if (appdata && appdata[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s\\ivory-xl1200\\prefs.scm",
                         (int)(cap > 32U ? cap - 32U : 0U), appdata);
        return (n > 0 && (size_t)n < cap);
    }
    const char *profile = getenv("USERPROFILE");
    if (profile && profile[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s\\.config\\ivory-xl1200\\prefs.scm",
                         (int)(cap > 40U ? cap - 40U : 0U), profile);
        return (n > 0 && (size_t)n < cap);
    }
    prefs_copy_str(buf, cap, "prefs.scm");
    return true;
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s/Library/Application Support/ivory-xl1200/prefs.scm",
                         (int)(cap > 64U ? cap - 64U : 0U), home);
        return (n > 0 && (size_t)n < cap);
    }
    prefs_copy_str(buf, cap, "prefs.scm");
    return true;
#else
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s/ivory-xl1200/prefs.scm",
                         (int)(cap > 32U ? cap - 32U : 0U), xdg);
        return (n > 0 && (size_t)n < cap);
    }
    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s/.config/ivory-xl1200/prefs.scm",
                         (int)(cap > 40U ? cap - 40U : 0U), home);
        return (n > 0 && (size_t)n < cap);
    }
    prefs_copy_str(buf, cap, "prefs.scm");
    return true;
#endif
}

bool ui_prefs_load(UiUserPrefs *prefs, const char *path_or_null) {
    if (!prefs) {
        return false;
    }
    ui_prefs_init_defaults(prefs);

    char resolved[1024];
    const char *path = path_or_null;
    if (!path || path[0] == '\0') {
        if (!ui_prefs_default_path(resolved, sizeof(resolved))) {
            return false;
        }
        path = resolved;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    int64_t fsz = emu_ftell64(fp);
    if (fsz <= 0 || fsz > (int64_t)(4U * 1024U * 1024U) || emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fclose(fp);
        return (fsz == 0);
    }

    size_t len = (size_t)fsz;
    char *buf = (char *)malloc(len + 1U);
    if (!buf) {
        fclose(fp);
        return false;
    }
    if (fread(buf, 1U, len, fp) != len) {
        free(buf);
        fclose(fp);
        return false;
    }
    buf[len] = '\0';
    fclose(fp);

    SexpLexer lx;
    lx.src = buf;
    lx.len = len;
    lx.pos = 0U;

    char tok[512];
    bool parsed_form = false;

    while (true) {
        SexpTokKind tk = lex_next(&lx, tok, sizeof(tok));
        if (tk == TOK_EOF) {
            break;
        }
        if (tk != TOK_LPAREN) {
            continue;
        }

        SexpTokKind head_tk = lex_next(&lx, tok, sizeof(tok));
        if (head_tk != TOK_ATOM || !prefs_ascii_ieq(tok, "define-user-prefs")) {
            if (head_tk != TOK_RPAREN && head_tk != TOK_EOF) {
                lex_skip_value(&lx, TOK_LPAREN);
            }
            continue;
        }

        parsed_form = true;
        while (true) {
            char key[128];
            SexpTokKind ktk = lex_next(&lx, key, sizeof(key));
            if (ktk == TOK_RPAREN || ktk == TOK_EOF) {
                break;
            }
            if (ktk != TOK_ATOM) {
                lex_skip_value(&lx, ktk);
                continue;
            }

            char val[512];
            SexpTokKind vtk = lex_next(&lx, val, sizeof(val));
            if (vtk == TOK_EOF || vtk == TOK_RPAREN) {
                break;
            }

            if (prefs_ascii_ieq(key, ":scale-mode")) {
                if (vtk == TOK_ATOM || vtk == TOK_STRING) {
                    int m = 0;
                    if (scale_mode_from_atom(val, &m)) {
                        prefs->scale_mode = m;
                    }
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":crt-mode")) {
                if (vtk == TOK_ATOM || vtk == TOK_STRING) {
                    int m = 0;
                    if (crt_mode_from_atom(val, &m)) {
                        prefs->crt_mode = m;
                    }
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":release-hotkey")) {
                if (vtk == TOK_ATOM || vtk == TOK_STRING) {
                    int hk = 0;
                    if (release_hotkey_from_atom(val, &hk)) {
                        prefs->release_hotkey = hk;
                    }
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":large-font")) {
                if (vtk == TOK_ATOM) {
                    bool b = false;
                    if (parse_bool_atom(val, &b)) prefs->large_font = b;
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":overscan-trim")) {
                if (vtk == TOK_ATOM) {
                    bool b = true;
                    if (parse_bool_atom(val, &b)) prefs->overscan_trim = b;
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":status-bar")) {
                if (vtk == TOK_ATOM) {
                    bool b = true;
                    if (parse_bool_atom(val, &b)) prefs->status_bar = b;
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":audio-muted")) {
                if (vtk == TOK_ATOM) {
                    bool b = false;
                    if (parse_bool_atom(val, &b)) prefs->audio_muted = b;
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":audio-volume")) {
                if (vtk == TOK_ATOM) {
                    uint32_t v = 60U;
                    if (parse_u32_atom(val, &v)) {
                        prefs->audio_volume = (v > 100U) ? 100U : v;
                    }
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":clipboard-delay-ms")) {
                if (vtk == TOK_ATOM) {
                    uint32_t v = 20U;
                    if (parse_u32_atom(val, &v)) {
                        if (v < 1U) v = 1U;
                        if (v > 500U) v = 500U;
                        prefs->clipboard_delay_ms = v;
                    }
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":default-rom-low")) {
                if (vtk == TOK_STRING) {
                    prefs_copy_str(prefs->default_rom_low, sizeof(prefs->default_rom_low), val);
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":default-rom-hi")) {
                if (vtk == TOK_STRING) {
                    prefs_copy_str(prefs->default_rom_hi, sizeof(prefs->default_rom_hi), val);
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":default-clean-rom")) {
                if (vtk == TOK_STRING) {
                    prefs_copy_str(prefs->default_clean_rom, sizeof(prefs->default_clean_rom), val);
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":default-kernel")) {
                if (vtk == TOK_STRING) {
                    prefs_copy_str(prefs->default_kernel, sizeof(prefs->default_kernel), val);
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":default-machines-dir")) {
                if (vtk == TOK_STRING) {
                    prefs_copy_str(prefs->default_machines_dir, sizeof(prefs->default_machines_dir), val);
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else if (prefs_ascii_ieq(key, ":recent-machines")) {
                if (vtk == TOK_LPAREN) {
                    prefs->recent_count = 0U;
                    while (true) {
                        char item_tok[512];
                        SexpTokKind itk = lex_next(&lx, item_tok, sizeof(item_tok));
                        if (itk == TOK_RPAREN || itk == TOK_EOF) {
                            break;
                        }
                        if (itk == TOK_LPAREN) {
                            char rpath[512] = {0};
                            char rname[128] = {0};
                            SexpTokKind ptk = lex_next(&lx, rpath, sizeof(rpath));
                            if (ptk == TOK_STRING) {
                                SexpTokKind ntk = lex_next(&lx, rname, sizeof(rname));
                                if (ntk == TOK_STRING) {
                                    /* Consume closing ')' of pair */
                                    char end_tok[32];
                                    SexpTokKind etk = lex_next(&lx, end_tok, sizeof(end_tok));
                                    if (etk != TOK_RPAREN && etk != TOK_EOF) {
                                        lex_skip_value(&lx, TOK_LPAREN);
                                    }
                                } else if (ntk != TOK_RPAREN && ntk != TOK_EOF) {
                                    lex_skip_value(&lx, TOK_LPAREN);
                                }
                                if (rpath[0] != '\0' && prefs->recent_count < UI_PREFS_MAX_RECENT) {
                                    UiRecentMachine *slot = &prefs->recent[prefs->recent_count++];
                                    prefs_copy_str(slot->path, sizeof(slot->path), rpath);
                                    if (rname[0] != '\0') {
                                        prefs_copy_str(slot->name, sizeof(slot->name), rname);
                                    } else {
                                        prefs_derive_name_from_path(rpath, slot->name, sizeof(slot->name));
                                    }
                                }
                            } else if (ptk != TOK_RPAREN && ptk != TOK_EOF) {
                                lex_skip_value(&lx, TOK_LPAREN);
                            }
                        }
                    }
                } else {
                    lex_skip_value(&lx, vtk);
                }
            } else {
                lex_skip_value(&lx, vtk);
            }
        }
    }

    free(buf);
    return parsed_form;
}

bool ui_prefs_save(const UiUserPrefs *prefs, const char *path_or_null) {
    if (!prefs) {
        return false;
    }

    char resolved[1024];
    const char *path = path_or_null;
    if (!path || path[0] == '\0') {
        if (!ui_prefs_default_path(resolved, sizeof(resolved))) {
            return false;
        }
        path = resolved;
    }

    if (!prefs_ensure_parent_dir(path)) {
        return false;
    }

    char tmp_path[1088];
    int nw = snprintf(tmp_path, sizeof(tmp_path), "%.*s.tmp.%u",
                      (int)(sizeof(tmp_path) - 24U), path, (unsigned)emu_pid());
    if (nw <= 0 || (size_t)nw >= sizeof(tmp_path)) {
        return false;
    }

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
        return false;
    }

    bool ok = true;
    ok = ok && (fprintf(fp, ";; Symbolics XL1200 Emulator — User Preferences\n") >= 0);
    ok = ok && (fprintf(fp, ";; Auto-generated by ivory-xl1200. Safe to edit by hand.\n") >= 0);
    ok = ok && (fprintf(fp, "(define-user-prefs\n") >= 0);
    ok = ok && (fprintf(fp, "  :scale-mode %s\n", scale_mode_to_sym(prefs->scale_mode)) >= 0);
    ok = ok && (fprintf(fp, "  :crt-mode %s\n", crt_mode_to_sym(prefs->crt_mode)) >= 0);
    ok = ok && (fprintf(fp, "  :release-hotkey %s\n", release_hotkey_to_sym(prefs->release_hotkey)) >= 0);
    ok = ok && (fprintf(fp, "  :large-font %s\n", prefs->large_font ? "#t" : "#f") >= 0);
    ok = ok && (fprintf(fp, "  :overscan-trim %s\n", prefs->overscan_trim ? "#t" : "#f") >= 0);
    ok = ok && (fprintf(fp, "  :status-bar %s\n", prefs->status_bar ? "#t" : "#f") >= 0);
    ok = ok && (fprintf(fp, "  :audio-muted %s\n", prefs->audio_muted ? "#t" : "#f") >= 0);
    ok = ok && (fprintf(fp, "  :audio-volume %u\n", (unsigned)(prefs->audio_volume > 100U ? 100U : prefs->audio_volume)) >= 0);
    ok = ok && (fprintf(fp, "  :clipboard-delay-ms %u\n", (unsigned)(prefs->clipboard_delay_ms > 0U ? prefs->clipboard_delay_ms : 20U)) >= 0);

    ok = ok && (fputs("  :default-rom-low ", fp) != EOF) &&
               write_escaped_string(fp, prefs->default_rom_low) && (fputc('\n', fp) != EOF);
    ok = ok && (fputs("  :default-rom-hi ", fp) != EOF) &&
               write_escaped_string(fp, prefs->default_rom_hi) && (fputc('\n', fp) != EOF);
    ok = ok && (fputs("  :default-clean-rom ", fp) != EOF) &&
               write_escaped_string(fp, prefs->default_clean_rom) && (fputc('\n', fp) != EOF);
    ok = ok && (fputs("  :default-kernel ", fp) != EOF) &&
               write_escaped_string(fp, prefs->default_kernel) && (fputc('\n', fp) != EOF);
    ok = ok && (fputs("  :default-machines-dir ", fp) != EOF) &&
               write_escaped_string(fp, prefs->default_machines_dir) && (fputc('\n', fp) != EOF);

    ok = ok && (fputs("  :recent-machines (\n", fp) != EOF);
    size_t count = prefs->recent_count;
    if (count > UI_PREFS_MAX_RECENT) {
        count = UI_PREFS_MAX_RECENT;
    }
    for (size_t i = 0U; i < count; i++) {
        if (prefs->recent[i].path[0] == '\0') {
            continue;
        }
        ok = ok && (fputs("    (", fp) != EOF) &&
                   write_escaped_string(fp, prefs->recent[i].path) &&
                   (fputc(' ', fp) != EOF) &&
                   write_escaped_string(fp, prefs->recent[i].name) &&
                   (fputs(")\n", fp) != EOF);
    }
    ok = ok && (fputs("  ))\n", fp) != EOF);

    if (fflush(fp) != 0) {
        ok = false;
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    if (!ok) {
        (void)emu_unlink_file(tmp_path);
        return false;
    }
    if (emu_atomic_replace(tmp_path, path) != 0) {
        (void)emu_unlink_file(tmp_path);
        return false;
    }
    return true;
}

void ui_prefs_add_recent(UiUserPrefs *prefs, const char *path, const char *name) {
    if (!prefs || !path || path[0] == '\0') {
        return;
    }

    char norm_name[128];
    if (name && name[0] != '\0') {
        prefs_copy_str(norm_name, sizeof(norm_name), name);
    } else {
        prefs_derive_name_from_path(path, norm_name, sizeof(norm_name));
    }

    size_t count = prefs->recent_count;
    if (count > UI_PREFS_MAX_RECENT) {
        count = UI_PREFS_MAX_RECENT;
    }

    /* Find existing entry by path for MRU promotion */
    size_t existing = count;
    for (size_t i = 0U; i < count; i++) {
        if (strcmp(prefs->recent[i].path, path) == 0) {
            existing = i;
            break;
        }
    }

    if (existing < count) {
        for (size_t i = existing; i > 0U; i--) {
            prefs->recent[i] = prefs->recent[i - 1U];
        }
    } else {
        size_t new_count = (count < UI_PREFS_MAX_RECENT) ? (count + 1U) : UI_PREFS_MAX_RECENT;
        for (size_t i = new_count - 1U; i > 0U; i--) {
            prefs->recent[i] = prefs->recent[i - 1U];
        }
        prefs->recent_count = new_count;
    }

    prefs_copy_str(prefs->recent[0].path, sizeof(prefs->recent[0].path), path);
    prefs_copy_str(prefs->recent[0].name, sizeof(prefs->recent[0].name), norm_name);
}

void ui_prefs_clear_recent(UiUserPrefs *prefs) {
    if (!prefs) {
        return;
    }
    memset(prefs->recent, 0, sizeof(prefs->recent));
    prefs->recent_count = 0U;
}
