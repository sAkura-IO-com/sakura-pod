#include "host.h"
#include "core/audio/audio_mixer.h"
#include "freertos/task.h"

/* Only public service APIs are used here. The independently instantiated real
 * mixer is a transport oracle (the separate pipeline suite tests its DSP).
 * Sink captures verify exact data, not log text or just successful API returns. */
static void init(void)
{
    host_setup();
    CHECK(audio_service_init(30) == ESP_OK);
}
static audio_stream_t open_stream(unsigned rate, unsigned channels, audio_usage_t usage,
                                  audio_session_t session)
{
    audio_stream_config_t c = {.sample_rate = rate, .channels = channels,
                               .usage = usage, .session = session};
    audio_stream_t id = 0;
    CHECK(audio_service_open(&c, &id) == ESP_OK && id != 0);
    return id;
}
static audio_stream_status_t state(audio_stream_t id)
{
    audio_stream_status_t s;
    CHECK(audio_service_stream_status(id, &s) == ESP_OK);
    return s;
}
static audio_system_status_t status(void)
{
    audio_system_status_t s;
    audio_service_status(&s);
    return s;
}
static void fill(int16_t *p, size_t frames, unsigned channels, int left, int right)
{
    for (size_t i = 0; i < frames; ++i) {
        p[i * channels] = left;
        if (channels == 2) p[i * channels + 1] = right;
    }
}
static void write_all(audio_stream_t id, const int16_t *p, size_t frames)
{
    size_t written = 0;
    CHECK(audio_service_write(id, p, frames, 1000, &written) == ESP_OK);
    CHECK(written == frames);
}
static void exact(size_t start, const int16_t *expected, size_t frames)
{
    int16_t *actual = malloc(frames * 2 * sizeof(*actual)); CHECK(actual);
    host_capture(start, frames, actual);
    for (size_t i = 0; i < frames * 2; ++i) {
        if (actual[i] != expected[i]) {
            fprintf(stderr, "frame=%zu channel=%zu got=%d expected=%d\n",
                    start + i / 2, i % 2, actual[i], expected[i]);
            CHECK(actual[i] == expected[i]);
        }
    }
    free(actual);
}

static unsigned mono_output(size_t start, int value, bool beep)
{
    size_t n = host_sink().captured - start;
    int16_t *pcm = malloc((n ? n : 1) * 2 * sizeof(*pcm)); CHECK(pcm);
    host_capture(start, n, pcm);
    int threshold = 1000;
    unsigned count = 0;
    for (size_t i = 0; i < n; ++i) {
        CHECK(pcm[2 * i] == pcm[2 * i + 1]);
        if (beep) { if (abs(pcm[2 * i]) > threshold) ++count; }
        else {
            CHECK(pcm[2 * i] == 0 || pcm[2 * i] == value);
            if (pcm[2 * i] == value) ++count;
        }
    }
    free(pcm);
    return count;
}

enum operation { WRITE, DRAIN, SHUTDOWN, PAUSE, FLUSH, CLOSE };
typedef struct {
    pthread_t thread;
    atomic_bool done;
    enum operation op;
    audio_stream_t id;
    const int16_t *pcm;
    size_t frames, written;
    uint32_t timeout;
    esp_err_t result;
} async_t;
static void *async_entry(void *ptr)
{
    async_t *a = ptr;
    if (a->op == WRITE) a->result = audio_service_write(a->id, a->pcm, a->frames, a->timeout, &a->written);
    else if (a->op == DRAIN) a->result = audio_service_drain(a->id, a->timeout);
    else if (a->op == PAUSE) a->result = audio_service_pause(a->id);
    else if (a->op == FLUSH) a->result = audio_service_flush(a->id);
    else if (a->op == CLOSE) a->result = audio_service_close(a->id);
    else a->result = audio_service_shutdown(a->timeout);
    atomic_store(&a->done, true); host_signal();
    return NULL;
}
static void launch(async_t *a) { atomic_init(&a->done, false); CHECK(!pthread_create(&a->thread, NULL, async_entry, a)); }
static void join_result(async_t *a, esp_err_t expected)
{
    WAIT_MS(atomic_load(&a->done), a->timeout + 300);
    CHECK(!pthread_join(a->thread, NULL));
    if (a->result != expected) {
        host_dump();
        fprintf(stderr, "op=%d stream=%u result=0x%x expected=0x%x written=%zu\n",
                a->op, a->id, a->result, expected, a->written);
    }
    CHECK(a->result == expected);
}

static void four_producers(void)
{
    init();
    const unsigned rates[] = {48000, 8000, 22050, 44100};
    const unsigned channels[] = {2, 1, 2, 1};
    int16_t pcm[4][8192];
    audio_stream_t ids[4];
    async_t producers[4] = {0};
    audio_mixer_t *oracle = audio_mixer_create(); CHECK(oracle);
    for (unsigned i = 0; i < 4; ++i) {
        audio_stream_config_t c = {.sample_rate = rates[i], .channels = channels[i], .usage = AUDIO_USAGE_MEDIA};
        ids[i] = open_stream(rates[i], channels[i], AUDIO_USAGE_MEDIA, 0);
        fill(pcm[i], 4096, channels[i], (i + 1) * 800, -(int)(i + 1) * 400);
        CHECK(audio_mixer_open(oracle, i, &c) == ESP_OK);
        CHECK(audio_mixer_write(oracle, i, pcm[i], 4096) == 4096);
        producers[i] = (async_t){.op = WRITE, .id = ids[i], .pcm = pcm[i], .frames = 4096, .timeout = 2000};
        launch(&producers[i]);
    }
    for (unsigned i = 0; i < 4; ++i) {
        join_result(&producers[i], ESP_OK);
        CHECK(producers[i].written == 4096 && state(ids[i]).accepted_frames == 4096);
    }
    audio_stream_t extra;
    audio_stream_config_t c = {.sample_rate = 48000, .channels = 2};
    CHECK(audio_service_open(&c, &extra) == ESP_ERR_NO_MEM);
    host_sink_autocomplete(true);
    host_sink_max_write(137); /* actual partial-write offset/retry path */
    host_sink_grant(1024);
    host_release_renderer();
    WAIT(host_sink().captured == 1024 && host_sink().blocked > 0);
    /* The third 512-frame render is staged at the blocked sink. Pause/close
     * cannot retract it; only subsequent renders must exclude those sources. */
    int16_t expected[2560 * 2];
    for (unsigned i = 0; i < 3; ++i) CHECK(audio_mixer_render(oracle, expected + i * 1024, 512, NULL));
    exact(0, expected, 1024);
    async_t pause = {.op = PAUSE, .id = ids[1], .timeout = 1200};
    async_t close = {.op = CLOSE, .id = ids[3], .timeout = 1200};
    launch(&pause); launch(&close);
    WAIT(atomic_load(&host_mutex_waiters) >= 2);
    REMAINS(!atomic_load(&pause.done) && !atomic_load(&close.done), 30);
    host_sink_grant(512);
    join_result(&pause, ESP_OK); join_result(&close, ESP_OK);
    CHECK(host_sink().captured == 1536);
    CHECK(!audio_service_media_blocked() && !state(ids[0]).paused && !state(ids[2]).paused);
    audio_mixer_pause(oracle, 1, true); audio_mixer_close(oracle, 3);
    uint64_t paused_rendered = state(ids[1]).rendered_frames;
    for (unsigned i = 3; i < 5; ++i) CHECK(audio_mixer_render(oracle, expected + i * 1024, 512, NULL));
    host_sink_grant(1024);
    WAIT(host_sink().captured == 2560);
    exact(0, expected, 2560);
    CHECK(expected[1000] != 0 && expected[4000] != 0);
    CHECK(state(ids[1]).paused && state(ids[1]).rendered_frames == paused_rendered);
    CHECK(state(ids[0]).rendered_frames >= 2560 && state(ids[2]).rendered_frames > 500);
    CHECK(status().streams == 3 && status().route == AUDIO_ROUTE_WIRED);
    CHECK(atomic_load(&host_power_on) >= 1 && audio_service_needs_performance());
    host_sink_grant(16384);
    for (unsigned i = 0; i < 3; ++i) CHECK(audio_service_close(ids[i]) == ESP_OK);
    audio_mixer_destroy(oracle);
}
static void test_four_producers_wired(void) { four_producers(); }

static void test_stalled_sink_safety(void)
{
    init();
    audio_stream_t first = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    audio_stream_t second = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    int16_t pcm[2048]; fill(pcm, 1024, 2, 1234, -1234);
    write_all(first, pcm, 1024); write_all(second, pcm, 1024);
    uint32_t epoch = audio_service_intent_epoch();
    host_release_renderer();
    WAIT(host_sink().blocked > 0);
    async_t pause = {.op = PAUSE, .id = first, .timeout = 1200};
    launch(&pause);
    WAIT(audio_service_media_blocked());
    join_result(&pause, ESP_OK);
    CHECK(audio_service_intent_epoch() != epoch);
    CHECK(state(first).paused && state(second).paused && state(second).interrupted);
    CHECK(host_sink().captured == 0);
    audio_stream_t late = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    CHECK(state(late).paused && state(late).interrupted);
    CHECK(audio_service_close(first) == ESP_OK);
    CHECK(audio_service_close(second) == ESP_OK);
    CHECK(audio_service_close(late) == ESP_OK);
}

static void cancellation(unsigned op)
{
    init();
    int16_t old[8192 * 2], fresh[512 * 2];
    fill(old, 8192, 2, 9000, -7000); fill(fresh, 512, 2, -321, 654);
    audio_stream_t id = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    write_all(id, old, 4096);
    async_t writer = {.op = WRITE, .id = id, .pcm = old, .frames = 8192, .timeout = 2000};
    launch(&writer);
    WAIT(atomic_load(&host_binary_waiters) == 1);
    CHECK(!atomic_load(&writer.done) && state(id).buffered_frames == 4096);
    audio_stream_t old_id = id;
    if (op == 0) CHECK(audio_service_pause(id) == ESP_OK);
    else if (op == 1) CHECK(audio_service_flush(id) == ESP_OK);
    else {
        CHECK(audio_service_close(id) == ESP_OK);
        id = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
        CHECK(id != old_id && (id & 255) == (old_id & 255));
    }
    join_result(&writer, ESP_ERR_INVALID_STATE);
    CHECK(writer.written == 0);
    if (op == 0) {
        CHECK(state(id).paused);
        CHECK(audio_service_flush(id) == ESP_OK);
        CHECK(audio_service_resume(id) == ESP_OK);
    }
    CHECK(state(id).accepted_frames == 0 && state(id).buffered_frames == 0);
    if (op == 2) {
        size_t n = 100;
        CHECK(audio_service_write(old_id, old, 10, 100, &n) == ESP_ERR_INVALID_STATE && n == 0);
        CHECK(audio_service_pause(old_id) == ESP_ERR_INVALID_STATE);
        CHECK(audio_service_close(old_id) == ESP_ERR_INVALID_STATE);
    }
    write_all(id, fresh, 512);
    host_sink_grant(512); host_release_renderer();
    WAIT(host_sink().captured == 512);
    exact(0, fresh, 512);
    CHECK(state(id).accepted_frames == 512);
    CHECK(audio_service_close(id) == ESP_OK);
}
static void test_cancel_pause(void) { cancellation(0); }
static void test_cancel_flush(void) { cancellation(1); }
static void test_cancel_close_reuse(void) { cancellation(2); }

static void live_cancellation(bool reuse)
{
    init();
    audio_stream_t id = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    int16_t old[8192 * 2], fresh[1024];
    fill(old, 8192, 2, 12000, -13000); fill(fresh, 512, 2, 345, -678);
    write_all(id, old, 4096);
    async_t writer = {.op = WRITE, .id = id, .pcm = old, .frames = 8192, .timeout = 2000};
    launch(&writer);
    WAIT(atomic_load(&host_binary_waiters) == 1);
    host_release_renderer(); /* sink gets no credit; renderer stages exactly 512 */
    WAIT(host_sink().blocked > 0 && state(id).rendered_frames == 512 &&
         state(id).buffered_frames == 4096 && atomic_load(&host_binary_waiters) == 1);
    CHECK(!atomic_load(&writer.done));
    audio_stream_t stale = id;
    /* A second same-stream producer exercises the writer mutex as well as the
     * first producer's binary space semaphore. Both stale calls must terminate. */
    async_t second = {.op = WRITE, .id = stale, .pcm = old, .frames = 64, .timeout = 2000};
    launch(&second);
    WAIT(atomic_load(&host_mutex_waiters) >= 1);
    async_t cancel = {.op = reuse ? CLOSE : FLUSH, .id = id, .timeout = 1200};
    launch(&cancel);
    WAIT(atomic_load(&host_mutex_waiters) >= 2);
    REMAINS(!atomic_load(&cancel.done), 30);
    host_sink_grant(512);
    join_result(&cancel, ESP_OK);
    CHECK(host_sink().captured == 512);
    if (reuse) {
        id = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
        CHECK(id != stale && (id & 255) == (stale & 255));
    }
    CHECK(!audio_service_media_blocked());
    join_result(&writer, ESP_ERR_INVALID_STATE);
    CHECK(writer.written == 512);
    join_result(&second, ESP_ERR_INVALID_STATE);
    CHECK(second.written == 0);
    CHECK(state(id).accepted_frames == 0 && state(id).submitted_frames == 0);
    write_all(id, fresh, 512);
    async_t drain = {.op = DRAIN, .id = id, .timeout = 1500}; launch(&drain);
    WAIT(state(id).draining);
    exact(0, old, 512); /* Old PCM completed before the cancellation returned. */
    host_sink_complete(512);
    REMAINS(!atomic_load(&drain.done) && state(id).submitted_frames == 0, 30);
    host_sink_grant(512);
    WAIT(host_sink().captured == 1024);
    exact(512, fresh, 512);
    host_sink_complete(1024);
    join_result(&drain, ESP_OK);
    CHECK(state(id).accepted_frames == 512 && state(id).submitted_frames == 512);
    CHECK(audio_service_close(id) == ESP_OK);
}
static void test_live_flush_receipt(void) { live_cancellation(false); }
static void test_live_close_reuse_receipt(void) { live_cancellation(true); }

typedef struct {
    pthread_t thread;
    audio_stream_t id;
    atomic_bool stop, done;
    atomic_uint writes;
} forever_t;
static void *forever_entry(void *ptr)
{
    forever_t *p = ptr;
    int16_t pcm[1024]; fill(pcm, 512, 2, 0, 111);
    while (!atomic_load(&p->stop)) {
        size_t n;
        esp_err_t err = audio_service_write(p->id, pcm, 512, 2000, &n);
        if (err != ESP_OK) { CHECK(atomic_load(&p->stop) && err == ESP_ERR_INVALID_STATE); break; }
        CHECK(n == 512); atomic_fetch_add(&p->writes, 1);
    }
    atomic_store(&p->done, true); host_signal(); return NULL;
}
static void partial_drain(bool fir)
{
    init();
    audio_stream_t tail = open_stream(fir ? 8000 : 48000, 1, AUDIO_USAGE_MEDIA, 0);
    audio_stream_t other = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    int16_t source[48], pcm[8192];
    for (unsigned i = 0; i < COUNT(source); ++i) source[i] = 17000;
    fill(pcm, 4096, 2, 0, 111);
    write_all(tail, source, fir ? 1 : 48); write_all(other, pcm, 4096);
    forever_t producer = {.id = other};
    CHECK(!pthread_create(&producer.thread, NULL, forever_entry, &producer));
    async_t drain = {.op = DRAIN, .id = tail, .timeout = 2000}; launch(&drain);
    WAIT(state(tail).draining && atomic_load(&host_binary_waiters) >= 2);
    host_sink_max_write(73); host_sink_grant(73); host_release_renderer();
    WAIT(host_sink().submitted == 73);
    host_sink_complete(73);
    REMAINS(!atomic_load(&drain.done), 35); /* partial chunk cannot complete receipt */
    CHECK(state(tail).submitted_frames == 0);
    host_sink_grant(439);
    WAIT(host_sink().submitted == 512);
    host_sink_complete(511);
    REMAINS(!atomic_load(&drain.done), 35); /* last output frame is still outstanding */
    host_sink_grant(512);
    WAIT(host_sink().submitted == 1024);
    host_sink_complete(512); /* other stream's receipt remains incomplete */
    join_result(&drain, ESP_OK);
    CHECK(host_sink().completed == 512 && host_sink().submitted == 1024);
    CHECK(state(tail).submitted_frames == (fir ? 1u : 48u));
    CHECK(state(other).buffered_frames > 0 && !state(other).paused && !state(other).draining);
    CHECK(atomic_load(&producer.writes) > 0 && !atomic_load(&producer.done));
    int16_t out[1024]; host_capture(0, 512, out);
    if (fir) {
        int peak = 0;
        for (unsigned i = 6; i < 192; ++i) if (abs(out[i * 2]) > peak) peak = abs(out[i * 2]);
        CHECK(peak > 10000); /* verifies actual FIR tail, not merely elapsed time */
    } else for (unsigned i = 0; i < 48; ++i) CHECK(out[i * 2] == 17000);
    atomic_store(&producer.stop, true); CHECK(audio_service_pause(other) == ESP_OK);
    WAIT(atomic_load(&producer.done)); CHECK(!pthread_join(producer.thread, NULL));
    CHECK(audio_service_close(other) == ESP_OK && audio_service_close(tail) == ESP_OK);
}
static void test_drain_partial_native(void) { partial_drain(false); }
static void test_drain_partial_fir_tail(void) { partial_drain(true); }

static void ignore_command(const audio_session_event_t *event, void *ctx) { (void)event; (void)ctx; }
static void gate(void)
{
    init();
    audio_session_t session = audio_service_session_register(ignore_command, NULL); CHECK(session);
    audio_stream_t a = open_stream(48000, 2, AUDIO_USAGE_MEDIA, session);
    audio_stream_t b = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    int16_t pcm[4096]; fill(pcm, 2048, 2, 5000, -4000);
    write_all(a, pcm, 2048); write_all(b, pcm, 2048);
    host_sink_grant(512); host_release_renderer();
    WAIT(host_sink().captured == 512 && host_sink().blocked > 0);
    unsigned stops = host_sink().stops;
    audio_service_interrupt();
    WAIT(host_sink().stops > stops);
    CHECK(audio_service_media_blocked());
    CHECK(state(a).paused && state(a).interrupted && state(b).paused && state(b).interrupted);
    audio_stream_t fresh = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    CHECK(state(fresh).paused && state(fresh).interrupted);
    size_t n;
    CHECK(audio_service_write(a, pcm, 1, 50, &n) == ESP_ERR_INVALID_STATE && n == 0);
    CHECK(audio_service_write(b, pcm, 1, 50, &n) == ESP_ERR_INVALID_STATE && n == 0);
    CHECK(audio_service_write(fresh, pcm, 1, 50, &n) == ESP_ERR_INVALID_STATE && n == 0);
    size_t baseline = host_sink().captured;
    audio_stream_t system = open_stream(48000, 2, AUDIO_USAGE_SYSTEM, 0);
    fill(pcm, 512, 2, 777, 777); write_all(system, pcm, 512);
    host_sink_autocomplete(true); host_sink_grant(1024);
    WAIT(mono_output(baseline, 777, false) == 512);
    /* Every post-fence sample has been checked: no old asymmetric MEDIA. */
    size_t tone_start = host_sink().captured;
    CHECK(audio_service_beep(1000, 10, false) == ESP_OK);
    host_sink_grant(1536);
    WAIT(mono_output(tone_start, 0, true) > 100);
    CHECK(state(a).paused && state(b).paused && state(fresh).paused);
    CHECK(audio_service_close(a) == ESP_OK && audio_service_close(b) == ESP_OK);
    CHECK(audio_service_close(fresh) == ESP_OK && audio_service_close(system) == ESP_OK);
    audio_service_session_unregister(session);
}
static void test_interrupt_gate(void) { gate(); }

static void test_resume_only_target(void)
{
    init();
    audio_stream_t a = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    audio_stream_t b = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    int16_t pa[1024], pb[1024]; fill(pa, 512, 2, 1234, -4321); fill(pb, 512, 2, 7000, 7000);
    write_all(a, pa, 512); write_all(b, pb, 512);
    audio_service_interrupt();
    audio_stream_t c = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    CHECK(state(a).interrupted && state(b).interrupted && state(c).interrupted);
    CHECK(audio_service_resume(a) == ESP_OK);
    CHECK(!state(a).paused && !state(a).interrupted && !audio_service_media_blocked());
    CHECK(state(b).paused && state(b).interrupted && state(c).paused && state(c).interrupted);
    host_sink_grant(512); host_release_renderer();
    WAIT(host_sink().captured == 512); exact(0, pa, 512);
    CHECK(state(b).rendered_frames == 0 && state(c).accepted_frames == 0);
    CHECK(audio_service_close(a) == ESP_OK && audio_service_close(b) == ESP_OK && audio_service_close(c) == ESP_OK);
}

typedef struct {
    atomic_bool entered, release;
    atomic_uint calls[7];
    audio_stream_t target;
} callback_t;
static void blocked_callback(const audio_session_event_t *event, void *context)
{
    callback_t *c = context;
    audio_command_t command = event->command;
    CHECK(command <= AUDIO_COMMAND_INTERRUPTED);
    CHECK(!host_is_renderer());
    atomic_fetch_add(&c->calls[command], 1);
    if (command == AUDIO_COMMAND_NEXT) {
        atomic_store(&c->entered, true); host_signal();
        WAIT(atomic_load(&c->release));
    }
    if (command == AUDIO_COMMAND_PLAY && c->target) CHECK(audio_service_resume_at(c->target, event->epoch) == ESP_OK);
    host_signal();
}
static void test_command_epoch(void)
{
    init();
    callback_t cb = {0};
    audio_session_t session = audio_service_session_register(blocked_callback, &cb); CHECK(session);
    cb.target = open_stream(48000, 2, AUDIO_USAGE_MEDIA, session);
    audio_stream_t other = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    audio_service_session_activate(session);
    audio_service_session_command(AUDIO_COMMAND_NEXT);
    WAIT(atomic_load(&cb.entered)); /* callback holds control thread, NOT service mutex */
    audio_service_session_command(AUDIO_COMMAND_PAUSE); /* definitely queued at old epoch */
    audio_service_interrupt();
    CHECK(state(cb.target).paused && state(other).paused);
    audio_service_session_command(AUDIO_COMMAND_PLAY); /* definitely queued at new epoch */
    atomic_store(&cb.release, true); host_signal();
    WAIT(atomic_load(&cb.calls[AUDIO_COMMAND_PLAY]) == 1 && !state(cb.target).paused);
    WAIT(atomic_load(&cb.calls[AUDIO_COMMAND_INTERRUPTED]) == 1);
    CHECK(atomic_load(&cb.calls[AUDIO_COMMAND_PAUSE]) == 0);
    CHECK(atomic_load(&cb.calls[AUDIO_COMMAND_NEXT]) == 1);
    CHECK(state(other).paused && state(other).interrupted);
    CHECK(audio_service_close(cb.target) == ESP_OK && audio_service_close(other) == ESP_OK);
    audio_service_session_unregister(session); /* joins in-flight callback lifetime */
}

static void test_delayed_intent_epoch(void)
{
    init();
    audio_session_t session = audio_service_session_register(ignore_command, NULL); CHECK(session);
    audio_stream_t a = open_stream(48000, 2, AUDIO_USAGE_MEDIA, session);
    audio_stream_t b = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    uint32_t queued_epoch = audio_service_intent_epoch();
    audio_service_interrupt();
    CHECK(audio_service_intent_epoch() != queued_epoch);
    CHECK(state(a).paused && state(b).paused);
    /* Models a player task that already copied a callback before interruption,
     * not just a command still sitting in the service's own queue. */
    CHECK(audio_service_session_activate_at(session, queued_epoch) == ESP_ERR_INVALID_STATE);
    CHECK(audio_service_resume_at(a, queued_epoch) == ESP_ERR_INVALID_STATE);
    CHECK(audio_service_media_blocked() && state(a).paused && state(b).paused);
    uint32_t fresh_epoch = audio_service_intent_epoch();
    CHECK(audio_service_session_activate_at(session, fresh_epoch) == ESP_OK);
    CHECK(audio_service_resume_at(a, fresh_epoch) == ESP_OK);
    CHECK(!state(a).paused && state(b).paused && state(b).interrupted);
    CHECK(audio_service_close(a) == ESP_OK && audio_service_close(b) == ESP_OK);
    audio_service_session_unregister(session);
    host_release_renderer();
}

static void volume_setup(void)
{
    init();
    CHECK(audio_service_beep(1000, 10, false) == ESP_OK);
    host_release_renderer();
    WAIT(host_sink().ready && host_sink().volume == 30);
}
static void test_local_volume_persistence(void)
{
    volume_setup();
    CHECK(audio_service_set_volume(17) == ESP_OK);
    WAIT(audio_service_volume() == 17 && host_sink().volume == 17 && atomic_load(&host_config_calls) >= 1);
    WAIT(atomic_load(&host_config_flushes) >= 1);
    CHECK(atomic_load(&host_config_volume) == 17);
    CHECK(host_sink().volume_calls == 1);
    CHECK(audio_service_set_volume(200) == ESP_OK);
    WAIT(audio_service_volume() == 30 && host_sink().volume == 30 && atomic_load(&host_config_volume) == 30);
}

static void test_shutdown_waits_close(void)
{
    init();
    callback_t cb = {0};
    audio_session_t session = audio_service_session_register(blocked_callback, &cb); CHECK(session);
    audio_stream_t a = open_stream(48000, 2, AUDIO_USAGE_MEDIA, session);
    audio_stream_t b = open_stream(48000, 1, AUDIO_USAGE_SYSTEM, 0);
    int16_t pcm[1024]; fill(pcm, 512, 2, 300, -300); write_all(a, pcm, 512);
    host_sink_grant(512); host_release_renderer();
    WAIT(host_sink().captured == 512);
    async_t shutdown = {.op = SHUTDOWN, .timeout = 1500}; launch(&shutdown);
    WAIT(status().shutting_down && !host_sink().ready);
    WAIT(atomic_load(&cb.calls[AUDIO_COMMAND_STOP]) == 1);
    REMAINS(!atomic_load(&shutdown.done), 30);
    audio_stream_t denied;
    audio_stream_config_t c = {.sample_rate = 48000, .channels = 2, .usage = AUDIO_USAGE_SYSTEM};
    CHECK(audio_service_open(&c, &denied) == ESP_ERR_INVALID_STATE && denied == AUDIO_STREAM_INVALID);
    size_t n;
    CHECK(audio_service_write(b, pcm, 1, 50, &n) == ESP_ERR_INVALID_STATE && n == 0);
    CHECK(audio_service_resume(a) == ESP_ERR_INVALID_STATE);
    CHECK(audio_service_beep(1000, 10, false) == ESP_ERR_INVALID_STATE);
    CHECK(audio_service_session_register(ignore_command, NULL) == 0);
    CHECK(audio_service_close(a) == ESP_OK);
    REMAINS(!atomic_load(&shutdown.done), 20);
    CHECK(audio_service_close(b) == ESP_OK);
    join_result(&shutdown, ESP_OK);
    CHECK(status().streams == 0 && audio_service_media_blocked());
    CHECK(!audio_service_needs_performance() && atomic_load(&host_power_off) >= 1);
    audio_service_session_unregister(session);
}
static void test_shutdown_timeout(void)
{
    init(); host_release_renderer();
    audio_stream_t a = open_stream(48000, 2, AUDIO_USAGE_MEDIA, 0);
    int64_t before = esp_timer_get_time();
    /* Like the power manager, shutdown runs separately from the stream owner;
     * same-owner shutdown is deliberately rejected to prevent self-deadlock. */
    async_t shutdown = {.op = SHUTDOWN, .timeout = 60}; launch(&shutdown);
    join_result(&shutdown, ESP_ERR_TIMEOUT);
    CHECK(esp_timer_get_time() - before >= 50000 && esp_timer_get_time() - before < 500000);
    CHECK(audio_service_close(a) == ESP_OK);
    CHECK(audio_service_shutdown(300) == ESP_OK);
}

#define CASE(name) {#name, test_##name}
int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const struct { const char *name; void (*fn)(void); } cases[] = {
        CASE(four_producers_wired), CASE(stalled_sink_safety),
        CASE(cancel_pause), CASE(cancel_flush), CASE(cancel_close_reuse),
        CASE(live_flush_receipt), CASE(live_close_reuse_receipt),
        CASE(drain_partial_native), CASE(drain_partial_fir_tail),
        CASE(interrupt_gate), CASE(resume_only_target), CASE(command_epoch),
        CASE(delayed_intent_epoch), CASE(local_volume_persistence),
        CASE(shutdown_waits_close), CASE(shutdown_timeout),
    };
    for (unsigned i = 0; i < COUNT(cases); ++i) if (!strcmp(argv[1], cases[i].name)) {
        cases[i].fn();
        return 0;
    }
    fprintf(stderr, "Unknown case: %s\n", argv[1]); return 2;
}
