// Unit tests for wl_data_device selection-offer polling on Wayland compositors without
// ext/zwlr data-control (included by tests/perf_audio_linux_test.c).
#include "wl_clip_offer.h"

extern void os_lin_wl_offer_register(const OsLinWlOfferOps *ops, void *ctx);

typedef struct {
    int    fd;
    size_t total;
    bool   hold_open;
    int    hold_ms;
} MockOfferWriterArg;

static void *mock_offer_writer_main(void *arg) {
    MockOfferWriterArg *wa = (MockOfferWriterArg *)arg;
    if (wa->hold_open) {
        sleep_ms(wa->hold_ms);
        close(wa->fd);
        free(wa);
        return NULL;
    }
    uint8_t chunk[65536];
    memset(chunk, 0x42, sizeof(chunk));
    chunk[0] = 0x89; chunk[1] = 'P'; chunk[2] = 'N'; chunk[3] = 'G';
    size_t sent = 0;
    while (sent < wa->total) {
        size_t step = wa->total - sent;
        if (step > sizeof(chunk)) step = sizeof(chunk);
        ssize_t w = write(wa->fd, chunk, step);
        if (w > 0) { sent += (size_t)w; continue; }
        if (w < 0 && errno == EINTR) continue;
        // Reader closed pipe early (e.g. oversize guard triggered EPIPE).
        break;
    }
    close(wa->fd);
    free(wa);
    return NULL;
}

typedef struct {
    OsLinWlOfferSnap snap;
    const uint8_t   *text_data;
    size_t           text_len;
    const uint8_t   *png_data;
    size_t           png_len;
    size_t           stream_png_len; // >0 streams from a helper thread (for >16 MiB test)
    bool             stall;          // holds dup'd write_fd open past timeout without writing
    int              receive_calls;
    char             last_mime[64];
    pthread_t        last_th;
    bool             has_th;
} MockWlOffer;

static void mock_offer_join(MockWlOffer *m) {
    if (m->has_th) {
        pthread_join(m->last_th, NULL);
        m->has_th = false;
    }
}

static bool mock_offer_snapshot(void *ctx, OsLinWlOfferSnap *out) {
    MockWlOffer *m = (MockWlOffer *)ctx;
    *out = m->snap;
    return true;
}

static bool mock_offer_receive(void *ctx, uint64_t expected_gen, const char *mime, int write_fd) {
    MockWlOffer *m = (MockWlOffer *)ctx;
    if (m->snap.gen != expected_gen || !m->snap.has_offer || m->snap.overflow) return false;
    m->receive_calls++;
    snprintf(m->last_mime, sizeof(m->last_mime), "%s", mime);
    mock_offer_join(m);

    if (m->stall) {
        MockOfferWriterArg *wa = (MockOfferWriterArg *)calloc(1, sizeof(*wa));
        CHECK(wa != NULL);
        wa->fd = fcntl(write_fd, F_DUPFD_CLOEXEC, 0);
        CHECK(wa->fd >= 0);
        wa->hold_open = true;
        wa->hold_ms = OS_LIN_WL_OFFER_TEXT_TIMEOUT_MS + 200;
        CHECK(pthread_create(&m->last_th, NULL, mock_offer_writer_main, wa) == 0);
        m->has_th = true;
        return true;
    }

    // Require exact MIME spelling to match one of the offered lines, like a real source app.
    bool exact_offered = false;
    size_t mlen = strlen(mime);
    for (const char *p = m->snap.mimes; *p; ) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        if (llen == mlen && memcmp(p, mime, mlen) == 0) { exact_offered = true; break; }
        if (!nl) break;
        p = nl + 1;
    }
    if (!exact_offered) return false;

    bool is_png = clip_ascii_eq_ci(mime, mlen, "image/png");
    if (is_png && m->stream_png_len > 0) {
        MockOfferWriterArg *wa = (MockOfferWriterArg *)calloc(1, sizeof(*wa));
        CHECK(wa != NULL);
        wa->fd = fcntl(write_fd, F_DUPFD_CLOEXEC, 0);
        CHECK(wa->fd >= 0);
        wa->total = m->stream_png_len;
        CHECK(pthread_create(&m->last_th, NULL, mock_offer_writer_main, wa) == 0);
        m->has_th = true;
        return true;
    }

    const uint8_t *src = is_png ? m->png_data : m->text_data;
    size_t len = is_png ? m->png_len : m->text_len;
    size_t off = 0;
    while (src && off < len) {
        ssize_t w = write(write_fd, src + off, len - off);
        if (w > 0) { off += (size_t)w; continue; }
        if (w < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

static const OsLinWlOfferOps kMockWlOfferOps = {
    .snapshot = mock_offer_snapshot,
    .receive  = mock_offer_receive,
};

static void mock_offer_set(MockWlOffer *m, uint64_t gen, bool has_offer, bool overflow,
                           const char *mimes) {
    m->snap.gen = gen;
    m->snap.has_offer = has_offer;
    m->snap.overflow = overflow;
    snprintf(m->snap.mimes, sizeof(m->snap.mimes), "%s", mimes ? mimes : "");
    m->stream_png_len = 0;
    m->stall = false;
}

static void test_wl_data_device_offer_poll(const char *root) {
    // Ignore SIGPIPE so the oversize-PNG writer thread gets EPIPE cleanly.
    struct sigaction sa_ign = { 0 }, sa_old = { 0 };
    sa_ign.sa_handler = SIG_IGN;
    CHECK(sigaction(SIGPIPE, &sa_ign, &sa_old) == 0);

    char bin[256], imgs[256], logp[256], script[512];
    snprintf(bin, sizeof(bin), "%s/offerbin", root);
    snprintf(imgs, sizeof(imgs), "%s/offerimgs", root);
    snprintf(logp, sizeof(logp), "%s/offer_wlp.log", root);
    CHECK(mkdir(bin, 0700) == 0 && mkdir(imgs, 0700) == 0);

    snprintf(script, sizeof(script),
             "#!/bin/sh\n"
             "printf '%%s\\n' \"$*\" >> '%s'\n"
             "if [ \"$1\" = \"--list-types\" ]; then printf 'text/plain;charset=utf-8\\n'; exit 0; fi\n"
             "printf 'forced-wl-paste'\n", logp);
    write_script(bin, "wl-paste", script);

    const char *old_path_env = getenv("PATH");
    char old_path[1024];
    snprintf(old_path, sizeof(old_path), "%s", old_path_env ? old_path_env : "");
    setenv("PATH", bin, 1);
    setenv("WAYLAND_DISPLAY", "wayland-offer-test", 1);
    unsetenv("DISPLAY");
    unsetenv("SWITCHBLADE_WL_PASTE_POLL");

    g_test_gen = 0;
    g_test_exact = false;
    g_test_wl_no_dc = true;

    MockWlOffer m = { 0 };
    os_lin_wl_offer_register(&kMockWlOfferOps, &m);

    uint8_t buf[256], out[512];
    uint8_t png1[64] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    png1[19] = 12; png1[23] = 34; png1[30] = 0xAA;

    // 1. No offer yet (gen == 0): hidden startup clipboard_sync and polls skip wl-paste (0 spawns).
    unlink(logp);
    CHECK(switchblade_mac_clipboard_sync(1) == 1u);
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    CHECK(m.receive_calls == 0 && count_lines(logp) == 0);

    // 2. UTF-8 text offer: captured via pipe with 0 wl-paste spawns; repeat poll does not re-read.
    const char *t1 = "gnome-utf8-\xc3\xa9";
    m.text_data = (const uint8_t *)t1;
    m.text_len = strlen(t1);
    mock_offer_set(&m, 1, true, false, "text/plain\ntext/plain;charset=utf-8\n");
    uint64_t n = switchblade_mac_clipboard_poll(1, buf, sizeof(buf));
    CHECK(n == strlen(t1) && memcmp(buf, t1, n) == 0 && buf[n] == '\0');
    CHECK(strcmp(m.last_mime, "text/plain;charset=utf-8") == 0);
    CHECK(m.receive_calls == 1 && count_lines(logp) == 0);
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    CHECK(m.receive_calls == 1);

    // 3. Re-summon (new gen, identical text): deduplicated, no duplicate clip.
    mock_offer_set(&m, 2, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(m.receive_calls == 2 && count_lines(logp) == 0);

    // 4. New gen, new text: captured.
    const char *t2 = "second-copy";
    m.text_data = (const uint8_t *)t2;
    m.text_len = strlen(t2);
    mock_offer_set(&m, 3, true, false, "UTF8_STRING\n");
    n = switchblade_mac_clipboard_poll(1, buf, sizeof(buf));
    CHECK(n == strlen(t2) && memcmp(buf, t2, n) == 0);

    // 5. ISO-8859-1 STRING target converts to UTF-8.
    const uint8_t latin1[] = { 'c', 'a', 'f', 0xE9 };
    m.text_data = latin1;
    m.text_len = sizeof(latin1);
    mock_offer_set(&m, 4, true, false, "STRING\n");
    n = switchblade_mac_clipboard_poll(1, buf, sizeof(buf));
    CHECK(n == 5u && memcmp(buf, "caf\xc3\xa9", 5u) == 0);

    // 6. image/png offer (e.g. GNOME screenshot): captured, then deduplicated on repeat & re-summon.
    m.png_data = png1;
    m.png_len = sizeof(png1);
    mock_offer_set(&m, 5, true, false, "image/png\nTARGETS\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    n = switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out));
    CHECK(n > 0u && strstr((const char *)out, "\t12\t34\t64") != NULL);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    mock_offer_set(&m, 6, true, false, "image/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);

    // 7. Paired text + image/png: captures text, suppresses paired image fallback.
    uint8_t png2[64] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    png2[19] = 5; png2[23] = 6; png2[30] = 0xBB;
    m.png_data = png2; m.png_len = sizeof(png2);
    m.text_data = (const uint8_t *)"paired"; m.text_len = 6;
    mock_offer_set(&m, 7, true, false, "text/plain;charset=utf-8\nimage/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 6u);
    int rc_before = m.receive_calls;
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    CHECK(m.receive_calls == rc_before);

    // 8. Concealed / password-manager MIME types fail closed with zero receive calls.
    static const char *const kSecrets[] = {
        "text/plain;charset=utf-8\nx-kde-passwordManagerHint\n",
        "text/plain;charset=utf-8\napplication/x-kde-passwordManagerHint\n",
        "text/plain;charset=utf-8\nX-KDE-PASSWORDMANAGERHINT\n",
        "text/plain;charset=utf-8\napplication/X-Kde-PasswordManagerHint\n",
        "text/plain;charset=utf-8\norg.keepassxc.ClipboardEntry\n",
        "text/plain;charset=utf-8\nORG.KEEPASSXC.CLIPBOARDENTRY\n",
        "text/plain;charset=utf-8\ncom.agilebits.onepassword\n",
        "image/png\norg.nspasteboard.ConcealedType\n",
        "IMAGE/PNG\nOrg.NSPasteboard.ConcealedType\n",
    };
    for (size_t i = 0; i < sizeof(kSecrets) / sizeof(kSecrets[0]); i++) {
        rc_before = m.receive_calls;
        mock_offer_set(&m, 10u + i, true, false, kSecrets[i]);
        CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
        CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
        CHECK(m.receive_calls == rc_before);
    }

    // 9. MIME-list overflow fails closed with zero receive calls.
    rc_before = m.receive_calls;
    mock_offer_set(&m, 20, true, true, "text/plain;charset=utf-8\nimage/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    CHECK(m.receive_calls == rc_before);

    // 10. Truncated / oversize text (> cap - 1) is rejected and suppresses paired image/png.
    m.text_data = (const uint8_t *)"0123456789"; m.text_len = 10;
    mock_offer_set(&m, 21, true, false, "text/plain;charset=utf-8\nimage/png\n");
    uint8_t small[8];
    memset(small, 'X', sizeof(small));
    CHECK(switchblade_mac_clipboard_poll(1, small, sizeof(small)) == 0u && small[0] == '\0');
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    // Exact fit (cap - 1 == 10) succeeds.
    mock_offer_set(&m, 22, true, false, "text/plain;charset=utf-8\n");
    uint8_t exact[11];
    CHECK(switchblade_mac_clipboard_poll(1, exact, sizeof(exact)) == 10u &&
          memcmp(exact, "0123456789", 10u) == 0 && exact[10] == '\0');

    // 11. Oversize PNG (> 16 MiB) is rejected without hanging.
    mock_offer_set(&m, 23, true, false, "image/png\n");
    m.stream_png_len = (16u * 1024u * 1024u) + 4096u;
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    mock_offer_join(&m);

    // 12. selection(NULL) clears last hash so re-copying the same text afterward is captured.
    m.text_data = (const uint8_t *)"repeat-me"; m.text_len = 9;
    mock_offer_set(&m, 24, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 9u);
    mock_offer_set(&m, 25, false, false, "");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    mock_offer_set(&m, 26, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 9u);

    // 13. Empty EOF pipe (0 bytes) returns 0 cleanly and lets paired PNG record.
    m.text_data = (const uint8_t *)""; m.text_len = 0;
    mock_offer_set(&m, 27, true, false, "text/plain;charset=utf-8\nimage/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) > 0u);

    // 14. Wedged source app (open pipe, no bytes) times out cleanly within bounded time.
    mock_offer_set(&m, 28, true, false, "text/plain;charset=utf-8\n");
    m.stall = true;
    uint64_t t_start = os_lin_mono_ns();
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    uint64_t elapsed_ms = (os_lin_mono_ns() - t_start) / 1000000uLL;
    CHECK(elapsed_ms >= (uint64_t)(OS_LIN_WL_OFFER_TEXT_TIMEOUT_MS - 50) && elapsed_ms < 2500uLL);
    mock_offer_join(&m);

    // 15. clipboard_sync with an active offer seeds hash without spawning wl-paste.
    m.text_data = (const uint8_t *)"already-here"; m.text_len = 12;
    mock_offer_set(&m, 29, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_sync(1) == 1u);
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    mock_offer_set(&m, 30, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(count_lines(logp) == 0);

    // 16. Blur (gen == 0) skips reading while unfocused and preserves text and PNG dedup hashes.
    m.text_data = (const uint8_t *)"keep-on-blur"; m.text_len = 12;
    mock_offer_set(&m, 31, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 12u);
    rc_before = m.receive_calls;
    mock_offer_set(&m, 0, false, false, "");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    CHECK(m.receive_calls == rc_before);
    mock_offer_set(&m, 32, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);

    uint8_t png3[64] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    png3[19] = 7; png3[23] = 8; png3[30] = 0xCC;
    m.png_data = png3; m.png_len = sizeof(png3);
    mock_offer_set(&m, 33, true, false, "image/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) > 0u);
    rc_before = m.receive_calls;
    mock_offer_set(&m, 0, false, false, "");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    CHECK(m.receive_calls == rc_before);
    mock_offer_set(&m, 34, true, false, "image/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    // By contrast, selection(NULL) (gen > 0, has_offer == false) clears the PNG dedup hash.
    mock_offer_set(&m, 35, false, false, "");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    mock_offer_set(&m, 36, true, false, "image/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) > 0u);

    // 17. Mixed-case MIME matching preserves exact offered spelling on receive() and sync().
    m.text_data = (const uint8_t *)"mixed-text"; m.text_len = 10;
    mock_offer_set(&m, 37, true, false, "TEXT/PLAIN\ntext/plain; charset=UTF-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 10u);
    CHECK(strcmp(m.last_mime, "text/plain; charset=UTF-8") == 0);

    uint8_t png4[64] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    png4[19] = 9; png4[23] = 10; png4[30] = 0xDD;
    m.png_data = png4; m.png_len = sizeof(png4);
    mock_offer_set(&m, 38, true, false, "image/PNG\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) > 0u);
    CHECK(strcmp(m.last_mime, "image/PNG") == 0);

    uint8_t png5[64] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    png5[19] = 11; png5[23] = 12; png5[30] = 0xEE;
    m.png_data = png5; m.png_len = sizeof(png5);
    mock_offer_set(&m, 39, true, false, "IMAGE/PNG\n");
    CHECK(switchblade_mac_clipboard_sync(1) == 1u);
    CHECK(strcmp(m.last_mime, "IMAGE/PNG") == 0);
    mock_offer_set(&m, 40, true, false, "IMAGE/PNG\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);

    // 18. Resuming history after oversize text or oversize PNG (including re-copying prior items).
    m.text_data = (const uint8_t *)"prev"; m.text_len = 4;
    mock_offer_set(&m, 41, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 4u);
    m.text_data = (const uint8_t *)"0123456789abcdef"; m.text_len = 16;
    mock_offer_set(&m, 42, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, small, sizeof(small)) == 0u);
    m.text_data = (const uint8_t *)"prev"; m.text_len = 4;
    mock_offer_set(&m, 43, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 4u);

    // Prior PNG -> paired (oversize text + other PNG) -> re-copy prior PNG.
    m.png_data = png1; m.png_len = sizeof(png1);
    mock_offer_set(&m, 44, true, false, "image/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) > 0u);
    m.text_data = (const uint8_t *)"0123456789abcdef"; m.text_len = 16;
    m.png_data = png2; m.png_len = sizeof(png2);
    mock_offer_set(&m, 45, true, false, "text/plain;charset=utf-8\nimage/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, small, sizeof(small)) == 0u);
    rc_before = m.receive_calls;
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    CHECK(m.receive_calls == rc_before);
    m.png_data = png1; m.png_len = sizeof(png1);
    mock_offer_set(&m, 46, true, false, "image/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) > 0u);

    // Oversize PNG -> immediately re-copy prior PNG (inside 2s backoff) -> oversize PNG -> small text.
    mock_offer_set(&m, 47, true, false, "image/png\n");
    m.stream_png_len = (16u * 1024u * 1024u) + 4096u;
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    mock_offer_join(&m);
    m.png_data = png1; m.png_len = sizeof(png1);
    mock_offer_set(&m, 48, true, false, "image/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) > 0u);

    mock_offer_set(&m, 49, true, false, "image/png\n");
    m.stream_png_len = (16u * 1024u * 1024u) + 4096u;
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    mock_offer_join(&m);
    m.text_data = (const uint8_t *)"after-big-png"; m.text_len = 13;
    mock_offer_set(&m, 50, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 13u);

    // Oversize text -> paired (empty text + PNG) where poll_image runs before poll_text.
    m.text_data = (const uint8_t *)"0123456789abcdef"; m.text_len = 16;
    mock_offer_set(&m, 51, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, small, sizeof(small)) == 0u);
    m.text_data = (const uint8_t *)""; m.text_len = 0;
    m.png_data = png2; m.png_len = sizeof(png2);
    mock_offer_set(&m, 52, true, false, "text/plain;charset=utf-8\nimage/png\n");
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) == 0u);
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) > 0u);

    // 19. No wl-paste on PATH and no DISPLAY: native offer path still works for sync, text, and PNG.
    char emptybin[256];
    snprintf(emptybin, sizeof(emptybin), "%s/emptybin", root);
    CHECK(mkdir(emptybin, 0700) == 0);
    setenv("PATH", emptybin, 1);
    unsetenv("DISPLAY");
    mock_offer_set(&m, 0, false, false, "");
    CHECK(switchblade_mac_clipboard_sync(1) == 1u);
    m.text_data = (const uint8_t *)"no-helper-text"; m.text_len = 14;
    mock_offer_set(&m, 53, true, false, "text/plain;charset=utf-8\n");
    n = switchblade_mac_clipboard_poll(1, buf, sizeof(buf));
    CHECK(n == 14u && memcmp(buf, "no-helper-text", 14u) == 0);
    m.png_data = png3; m.png_len = sizeof(png3);
    mock_offer_set(&m, 54, true, false, "image/png\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    CHECK(switchblade_mac_clipboard_poll_image(1, (const uint8_t *)imgs, strlen(imgs), out, sizeof(out)) > 0u);
    m.text_data = (const uint8_t *)"no-helper-sync"; m.text_len = 14;
    mock_offer_set(&m, 55, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_sync(1) == 1u);
    mock_offer_set(&m, 56, true, false, "text/plain;charset=utf-8\n");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    // Data-control compositor, unset WAYLAND_DISPLAY, and forced wl-paste stay off the offer path.
    m.text_data = (const uint8_t *)"ignored"; m.text_len = 7;
    mock_offer_set(&m, 57, true, false, "text/plain;charset=utf-8\n");
    rc_before = m.receive_calls;
    g_test_wl_no_dc = false;
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    g_test_wl_no_dc = true;
    unsetenv("WAYLAND_DISPLAY");
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    setenv("WAYLAND_DISPLAY", "wayland-offer-test", 1);
    setenv("SWITCHBLADE_WL_PASTE_POLL", "1", 1);
    CHECK(switchblade_mac_clipboard_poll(1, buf, sizeof(buf)) == 0u);
    unsetenv("SWITCHBLADE_WL_PASTE_POLL");
    CHECK(m.receive_calls == rc_before);
    setenv("PATH", bin, 1);
    CHECK(count_lines(logp) == 0);

    // 20. SWITCHBLADE_WL_PASTE_POLL=1 still uses wl-paste when explicitly requested.
    setenv("SWITCHBLADE_WL_PASTE_POLL", "1", 1);
    sleep_ms(135);
    n = switchblade_mac_clipboard_poll(1, buf, sizeof(buf));
    CHECK(n == 15u && memcmp(buf, "forced-wl-paste", 15u) == 0);
    CHECK(count_lines(logp) > 0);
    unsetenv("SWITCHBLADE_WL_PASTE_POLL");

    // 21. Even before an offer provider is registered, no_data_control sync skips spawning wl-paste.
    os_lin_wl_offer_register(NULL, NULL);
    unlink(logp);
    CHECK(switchblade_mac_clipboard_sync(1) == 1u);
    CHECK(count_lines(logp) == 0);
    g_test_wl_no_dc = false;
    unsetenv("WAYLAND_DISPLAY");
    if (old_path[0]) setenv("PATH", old_path, 1);
    (void)sigaction(SIGPIPE, &sa_old, NULL);
    printf("PASS test_wl_data_device_offer_poll\n");
}
