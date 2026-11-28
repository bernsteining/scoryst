/**
 * scoryst_plugin — Typst plugin for music notation rendering via Verovio.
 *
 * Takes MusicXML (or other formats Verovio supports) as input,
 * returns SVG as output using the Typst wasm-minimal-protocol.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <emscripten.h>

/* Verovio C API (from verovio/tools/c_wrapper.h) */
extern "C" {
    void *vrvToolkit_constructorFromBinaryFonts(void);
    void vrvToolkit_destructor(void *toolkit);
    bool vrvToolkit_loadData(void *toolkit, const char *data);
    const char *vrvToolkit_renderToSVG(void *toolkit, int page_no, bool xmlDeclaration);
    bool vrvToolkit_setOptions(void *toolkit, const char *options);
    void vrvToolkit_resetOptions(void *toolkit);
    int vrvToolkit_getPageCount(void *toolkit);
    const char *vrvToolkit_fixSmuflText(void *toolkit, const char *svg);
    const char *vrvToolkit_getLog(void *toolkit);
    const char *vrvToolkit_getVersion(void *toolkit);
    const char *vrvToolkit_getMEI(void *toolkit, const char *options);
    const char *vrvToolkit_getHumdrum(void *toolkit);
    const char *vrvToolkit_renderToPAE(void *toolkit);
    const char *vrvToolkit_getAvailableOptions(void *toolkit);
    void enableLog(int level);
    void enableLogToBuffer(bool value);
}

/* Typst wasm-minimal-protocol imports */
extern "C" {
    __attribute__((import_module("typst_env")))
    __attribute__((import_name("wasm_minimal_protocol_send_result_to_host")))
    void wasm_minimal_protocol_send_result_to_host(const char *ptr, int len);

    __attribute__((import_module("typst_env")))
    __attribute__((import_name("wasm_minimal_protocol_write_args_to_buffer")))
    void wasm_minimal_protocol_write_args_to_buffer(char *ptr);
}

static void send_result(const char *s) {
    wasm_minimal_protocol_send_result_to_host(s, strlen(s));
}

/* Send "<prefix>. <verovio log>" as the plugin error, with the log flattened to
 * a single line so Typst shows a clean, readable message. */
static void send_error(const char *prefix, void *tk) {
    const char *log = vrvToolkit_getLog(tk);
    size_t plen = strlen(prefix);
    size_t llen = (log) ? strlen(log) : 0;
    char *msg = (char *)malloc(plen + llen + 4);
    if (!msg) { send_result(prefix); return; }

    size_t n = 0;
    memcpy(msg, prefix, plen);
    n = plen;
    if (llen) {
        msg[n++] = '.';
        msg[n++] = ' ';
        for (size_t i = 0; i < llen; i++) {
            char c = log[i];
            msg[n++] = (c == '\n' || c == '\r') ? ' ' : c;
        }
        while (n > 0 && msg[n - 1] == ' ') n--; // trim trailing spaces
    }
    msg[n] = '\0';
    send_result(msg);
    free(msg);
}

/* Static constructors (linker-synthesized). With --no-entry, emscripten only
 * runs them from the exported `_initialize`, which Typst never calls. Without
 * them every non-constant global stays zero-filled: Verovio's static option
 * value tables (Option::s_breaks, ...) are then broken std::maps, and
 * OptionIntMap::SetValue(string) walks garbage until it traps or hangs. */
extern "C" void __wasm_call_ctors(void);

static bool g_initialized = false;

static void ensure_initialized() {
    if (g_initialized) return;
    g_initialized = true;
    __wasm_call_ctors();
}

/* Fresh toolkit per render — eliminates state leaking between renders.
 * Binary font loading makes construction instant (no XML parsing). */
static void *g_toolkit = nullptr;

static void *get_toolkit() {
    ensure_initialized();
    if (g_toolkit) {
        vrvToolkit_destructor(g_toolkit);
    }
    g_toolkit = vrvToolkit_constructorFromBinaryFonts();
    enableLog(2);
    enableLogToBuffer(true);
    return g_toolkit;
}

/**
 * Split a contiguous argument buffer into NUL-terminated music and options strings.
 * The buffer is modified in-place. Returns pointers into buf.
 */
static void split_args(char *buf, int music_len, int options_len,
                       char **out_music, char **out_options) {
    memmove(buf + music_len + 1, buf + music_len, options_len);
    buf[music_len] = '\0';
    buf[music_len + 1 + options_len] = '\0';

    *out_music = buf;
    *out_options = buf + music_len + 1;
}

static bool load_music(void *tk, const char *music_data, const char *options,
                       int options_len) {
    if (options_len > 0) {
        vrvToolkit_setOptions(tk, options);
    }

    if (!music_data || music_data[0] == '\0') {
        send_result("scoryst: the input is empty — pass music notation to score()");
        return false;
    }

    if (!vrvToolkit_loadData(tk, music_data)) {
        send_error("scoryst: could not parse the input as music notation", tk);
        return false;
    }

    return true;
}

/**
 * render(music_data_len: i32, options_len: i32) -> i32
 */
extern "C" EMSCRIPTEN_KEEPALIVE
int render(int music_len, int options_len) {
    ensure_initialized();
    char *buf = (char *)malloc(music_len + options_len + 2);
    if (!buf) { send_result("allocation failed"); return 1; }

    wasm_minimal_protocol_write_args_to_buffer(buf);

    char *music_data, *options;
    split_args(buf, music_len, options_len, &music_data, &options);

    void *tk = get_toolkit();
    if (!tk) { send_result("failed to initialize verovio toolkit"); free(buf); return 1; }

    if (!load_music(tk, music_data, options, options_len)) { free(buf); return 1; }

    const char *svg = vrvToolkit_renderToSVG(tk, 1, false);
    if (!svg) { send_result("verovio failed to render SVG"); free(buf); return 1; }

    send_result(vrvToolkit_fixSmuflText(tk, svg));
    free(buf);
    return 0;
}

/**
 * render_page(music_data_len: i32, options_len: i32, page_str_len: i32) -> i32
 */
extern "C" EMSCRIPTEN_KEEPALIVE
int render_page(int music_len, int options_len, int page_str_len) {
    ensure_initialized();
    int total = music_len + options_len + page_str_len;
    char *buf = (char *)malloc(total + 3);
    if (!buf) { send_result("allocation failed"); return 1; }

    wasm_minimal_protocol_write_args_to_buffer(buf);

    char page_buf[16] = {0};
    if (page_str_len > 0 && page_str_len < 15) {
        memcpy(page_buf, buf + music_len + options_len, page_str_len);
    }
    int page = atoi(page_buf);
    if (page < 1) page = 1;

    char *music_data, *options;
    split_args(buf, music_len, options_len, &music_data, &options);

    void *tk = get_toolkit();
    if (!tk) { send_result("failed to initialize verovio toolkit"); free(buf); return 1; }

    if (!load_music(tk, music_data, options, options_len)) { free(buf); return 1; }

    int total_pages = vrvToolkit_getPageCount(tk);
    if (page > total_pages) {
        char msg[64];
        snprintf(msg, sizeof(msg), "page %d out of range (score has %d page%s)", page, total_pages, total_pages == 1 ? "" : "s");
        send_result(msg);
        free(buf);
        return 1;
    }

    const char *svg = vrvToolkit_renderToSVG(tk, page, false);
    if (!svg) { send_result("verovio failed to render SVG"); free(buf); return 1; }

    send_result(vrvToolkit_fixSmuflText(tk, svg));
    free(buf);
    return 0;
}

/**
 * page_count(music_data_len: i32, options_len: i32) -> i32
 */
extern "C" EMSCRIPTEN_KEEPALIVE
int page_count(int music_len, int options_len) {
    ensure_initialized();
    char *buf = (char *)malloc(music_len + options_len + 2);
    if (!buf) { send_result("allocation failed"); return 1; }

    wasm_minimal_protocol_write_args_to_buffer(buf);

    char *music_data, *options;
    split_args(buf, music_len, options_len, &music_data, &options);

    void *tk = get_toolkit();
    if (!tk) { send_result("failed to initialize verovio toolkit"); free(buf); return 1; }

    if (!load_music(tk, music_data, options, options_len)) { free(buf); return 1; }

    int count = vrvToolkit_getPageCount(tk);
    char result[16];
    int len = snprintf(result, sizeof(result), "%d", count);

    wasm_minimal_protocol_send_result_to_host(result, len);
    free(buf);
    return 0;
}

/**
 * version() -> i32
 * Sends the bundled Verovio version string (e.g. "6.3.0").
 */
extern "C" EMSCRIPTEN_KEEPALIVE
int version() {
    ensure_initialized();
    void *tk = get_toolkit();
    if (!tk) { send_result("failed to initialize verovio toolkit"); return 1; }
    send_result(vrvToolkit_getVersion(tk));
    return 0;
}

/**
 * available_options() -> i32
 * Sends Verovio's option catalogue as a JSON string.
 */
extern "C" EMSCRIPTEN_KEEPALIVE
int available_options() {
    ensure_initialized();
    void *tk = get_toolkit();
    if (!tk) { send_result("failed to initialize verovio toolkit"); return 1; }
    send_result(vrvToolkit_getAvailableOptions(tk));
    return 0;
}

/**
 * convert(music_data_len: i32, options_len: i32, fmt_len: i32) -> i32
 * Transcodes the input to another notation. fmt is one of: mei, humdrum, pae.
 */
extern "C" EMSCRIPTEN_KEEPALIVE
int convert(int music_len, int options_len, int fmt_len) {
    ensure_initialized();
    int total = music_len + options_len + fmt_len;
    char *buf = (char *)malloc(total + 3);
    if (!buf) { send_result("allocation failed"); return 1; }

    wasm_minimal_protocol_write_args_to_buffer(buf);

    // Capture the format selector (last segment) before split_args mutates the buffer.
    char fmt_buf[16] = {0};
    if (fmt_len > 0 && fmt_len < 15) {
        memcpy(fmt_buf, buf + music_len + options_len, fmt_len);
    }

    char *music_data, *options;
    split_args(buf, music_len, options_len, &music_data, &options);

    void *tk = get_toolkit();
    if (!tk) { send_result("failed to initialize verovio toolkit"); free(buf); return 1; }

    if (!load_music(tk, music_data, options, options_len)) { free(buf); return 1; }

    const char *out = nullptr;
    if (strcmp(fmt_buf, "mei") == 0) {
        out = vrvToolkit_getMEI(tk, "");
    } else if (strcmp(fmt_buf, "pae") == 0) {
        out = vrvToolkit_renderToPAE(tk);
    } else {
        char msg[80];
        snprintf(msg, sizeof(msg), "unsupported convert target '%s' (use \"mei\" or \"pae\")", fmt_buf);
        send_result(msg);
        free(buf);
        return 1;
    }

    if (!out) { send_result("verovio conversion failed"); free(buf); return 1; }
    send_result(out);
    free(buf);
    return 0;
}
