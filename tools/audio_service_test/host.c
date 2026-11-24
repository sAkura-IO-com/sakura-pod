#include "host.h"
#include <errno.h>
#include <stdarg.h>
#include <time.h>
#include "core/hardware/audio/audio.h"
#include "esp_heap_caps.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static pthread_mutex_t event_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t event_changed;
static pthread_once_t event_once = PTHREAD_ONCE_INIT;
atomic_uint host_binary_waiters;
atomic_uint host_mutex_waiters;
atomic_uint host_config_calls, host_config_flushes, host_config_volume;
atomic_uint host_power_on, host_power_off;

static void cond_init(pthread_cond_t *cond)
{
    pthread_condattr_t attr;
    CHECK(!pthread_condattr_init(&attr));
    CHECK(!pthread_condattr_setclock(&attr, CLOCK_MONOTONIC));
    CHECK(!pthread_cond_init(cond, &attr));
    CHECK(!pthread_condattr_destroy(&attr));
}
static void event_init(void) { cond_init(&event_changed); }
static struct timespec after_ms(uint32_t ms)
{
    struct timespec t;
    CHECK(!clock_gettime(CLOCK_MONOTONIC, &t));
    t.tv_sec += ms / 1000;
    t.tv_nsec += (long)(ms % 1000) * 1000000;
    if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; ++t.tv_sec; }
    return t;
}
int64_t esp_timer_get_time(void)
{
    struct timespec t;
    CHECK(!clock_gettime(CLOCK_MONOTONIC, &t));
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
void host_signal(void)
{
    pthread_once(&event_once, event_init);
    pthread_mutex_lock(&event_lock);
    pthread_cond_broadcast(&event_changed);
    pthread_mutex_unlock(&event_lock);
}
void host_wait_event(unsigned ms)
{
    pthread_once(&event_once, event_init);
    struct timespec deadline = after_ms(ms);
    pthread_mutex_lock(&event_lock);
    int r = pthread_cond_timedwait(&event_changed, &event_lock, &deadline);
    CHECK(!r || r == ETIMEDOUT);
    pthread_mutex_unlock(&event_lock);
}
_Noreturn void host_fail(const char *file, int line, const char *what)
{
    /* No service getter here: a failed fixture invariant may hold a service lock. */
    fprintf(stderr, "ASSERT %s:%d: %s\n", file, line, what);
    abort();
}
void host_log(const char *tag, const char *format, ...)
{
    va_list args;
    fprintf(stderr, "%s: ", tag);
    va_start(args, format); vfprintf(stderr, format, args); va_end(args);
    fputc('\n', stderr);
}
const char *esp_err_to_name(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return "ESP_OK";
    case ESP_ERR_TIMEOUT: return "ESP_ERR_TIMEOUT";
    case ESP_ERR_INVALID_STATE: return "ESP_ERR_INVALID_STATE";
    default: return "host ESP error";
    }
}
void *heap_caps_malloc(size_t n, unsigned caps)
{
    CHECK(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return malloc(n);
}
void *heap_caps_calloc(size_t n, size_t width, unsigned caps)
{
    CHECK(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return calloc(n, width);
}
void heap_caps_free(void *p) { free(p); }
size_t heap_caps_get_largest_free_block(unsigned caps)
{
    CHECK(caps == MALLOC_CAP_DMA);
    return 64 * 1024;
}
esp_err_t dsps_dotprod_f32(const float *a, const float *b, float *out, int n)
{
    float sum = 0;
    for (int i = 0; i < n; ++i) sum += a[i] * b[i];
    *out = sum;
    return ESP_OK;
}

static SemaphoreHandle_t sem_init(StaticSemaphore_t *s, bool mutex, bool dynamic)
{
    memset(s, 0, sizeof(*s));
    CHECK(!pthread_mutex_init(&s->lock, NULL)); cond_init(&s->changed);
    s->count = mutex; s->is_mutex = mutex; s->dynamic = dynamic;
    return s;
}
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *s) { return sem_init(s, true, false); }
SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    StaticSemaphore_t *s = malloc(sizeof(*s));
    return s ? sem_init(s, true, true) : NULL;
}
SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    StaticSemaphore_t *s = malloc(sizeof(*s));
    return s ? sem_init(s, false, true) : NULL;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks)
{
    CHECK(s);
    struct timespec deadline = after_ms(ticks);
    pthread_mutex_lock(&s->lock);
    while (!s->count) {
        if (!ticks) { pthread_mutex_unlock(&s->lock); return pdFALSE; }
        ++s->waiters;
        atomic_fetch_add(s->is_mutex ? &host_mutex_waiters : &host_binary_waiters, 1);
        host_signal();
        int r = ticks == portMAX_DELAY ? pthread_cond_wait(&s->changed, &s->lock) :
            pthread_cond_timedwait(&s->changed, &s->lock, &deadline);
        atomic_fetch_sub(s->is_mutex ? &host_mutex_waiters : &host_binary_waiters, 1);
        --s->waiters;
        CHECK(!r || r == ETIMEDOUT);
        if (r == ETIMEDOUT && !s->count) { pthread_mutex_unlock(&s->lock); return pdFALSE; }
    }
    s->count = 0;
    if (s->is_mutex) s->owner = pthread_self();
    pthread_mutex_unlock(&s->lock);
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    CHECK(s);
    pthread_mutex_lock(&s->lock);
    if (s->is_mutex) CHECK(!s->count && pthread_equal(s->owner, pthread_self()));
    bool was_full = s->count != 0;
    s->count = 1;
    pthread_cond_signal(&s->changed);
    pthread_mutex_unlock(&s->lock);
    return was_full ? pdFALSE : pdTRUE;
}
void vSemaphoreDelete(SemaphoreHandle_t s)
{
    CHECK(!s->waiters);
    pthread_mutex_destroy(&s->lock); pthread_cond_destroy(&s->changed);
    if (s->dynamic) free(s);
}

struct host_task {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    void (*fn)(void *);
    void *arg;
    unsigned notifications;
    char name[32];
};
static _Thread_local TaskHandle_t current_task;
static pthread_mutex_t start_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t start_changed = PTHREAD_COND_INITIALIZER;
static bool renderer_released;
void host_release_renderer(void)
{
    pthread_mutex_lock(&start_lock);
    renderer_released = true;
    pthread_cond_broadcast(&start_changed);
    pthread_mutex_unlock(&start_lock);
}
bool host_is_renderer(void) { return current_task && !strcmp(current_task->name, "audio_out"); }
static void *task_entry(void *ptr)
{
    TaskHandle_t task = ptr;
    current_task = task;
    if (host_is_renderer()) {
        pthread_mutex_lock(&start_lock);
        while (!renderer_released) pthread_cond_wait(&start_changed, &start_lock);
        pthread_mutex_unlock(&start_lock);
    }
    task->fn(task->arg);
    return NULL;
}
BaseType_t xTaskCreatePinnedToCore(void (*fn)(void *), const char *name,
    uint32_t stack, void *arg, UBaseType_t priority, TaskHandle_t *out, BaseType_t core)
{
    (void)stack; (void)priority; (void)core;
    TaskHandle_t task = calloc(1, sizeof(*task));
    if (!task) return pdFALSE;
    task->fn = fn; task->arg = arg;
    snprintf(task->name, sizeof(task->name), "%s", name);
    pthread_mutex_init(&task->lock, NULL); cond_init(&task->changed);
    *out = task;
    CHECK(!pthread_create(&task->thread, NULL, task_entry, task));
    CHECK(!pthread_detach(task->thread));
    return pdPASS;
}
void vTaskDelete(TaskHandle_t task) { CHECK(!pthread_cancel(task->thread)); }
TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    /* Test-side pthread producers/main/shutdown callers are distinct RTOS tasks
     * too. Returning NULL for all of them would fabricate owner collisions. */
    if (!current_task) {
        current_task = calloc(1, sizeof(*current_task)); CHECK(current_task);
        current_task->thread = pthread_self();
        pthread_mutex_init(&current_task->lock, NULL); cond_init(&current_task->changed);
        snprintf(current_task->name, sizeof(current_task->name), "host_caller");
    }
    return current_task;
}
void xTaskNotifyGive(TaskHandle_t task)
{
    CHECK(task);
    pthread_mutex_lock(&task->lock);
    if (task->notifications != UINT32_MAX) ++task->notifications;
    pthread_cond_signal(&task->changed);
    pthread_mutex_unlock(&task->lock);
}
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks)
{
    TaskHandle_t task = current_task; CHECK(task);
    struct timespec deadline = after_ms(ticks);
    pthread_mutex_lock(&task->lock);
    while (!task->notifications && ticks) {
        int r = ticks == portMAX_DELAY ? pthread_cond_wait(&task->changed, &task->lock) :
            pthread_cond_timedwait(&task->changed, &task->lock, &deadline);
        CHECK(!r || r == ETIMEDOUT);
        if (r == ETIMEDOUT) break;
    }
    unsigned result = task->notifications;
    if (result) task->notifications = clear ? 0 : result - 1;
    pthread_mutex_unlock(&task->lock);
    return result;
}
void vTaskDelay(TickType_t ticks)
{
    struct timespec t = {.tv_sec = ticks / 1000, .tv_nsec = (long)(ticks % 1000) * 1000000};
    while (nanosleep(&t, &t) && errno == EINTR) {}
}

struct host_queue {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    size_t capacity, width, head, count;
    unsigned char data[];
};
QueueHandle_t xQueueCreate(UBaseType_t capacity, UBaseType_t width)
{
    QueueHandle_t q = calloc(1, sizeof(*q) + capacity * width);
    if (!q) return NULL;
    q->capacity = capacity; q->width = width;
    pthread_mutex_init(&q->lock, NULL); cond_init(&q->changed);
    return q;
}
static BaseType_t queue_transfer(QueueHandle_t q, void *item, TickType_t ticks, bool send)
{
    struct timespec deadline = after_ms(ticks);
    pthread_mutex_lock(&q->lock);
    while (send ? q->count == q->capacity : q->count == 0) {
        if (!ticks) { pthread_mutex_unlock(&q->lock); return pdFALSE; }
        int r = ticks == portMAX_DELAY ? pthread_cond_wait(&q->changed, &q->lock) :
            pthread_cond_timedwait(&q->changed, &q->lock, &deadline);
        CHECK(!r || r == ETIMEDOUT);
        if (r == ETIMEDOUT) { pthread_mutex_unlock(&q->lock); return pdFALSE; }
    }
    if (send) {
        memcpy(q->data + ((q->head + q->count) % q->capacity) * q->width, item, q->width);
        ++q->count;
    } else {
        memcpy(item, q->data + q->head * q->width, q->width);
        q->head = (q->head + 1) % q->capacity; --q->count;
    }
    pthread_cond_broadcast(&q->changed);
    pthread_mutex_unlock(&q->lock);
    return pdTRUE;
}
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t ticks)
{ return queue_transfer(q, (void *)item, ticks, true); }
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks)
{ return queue_transfer(q, item, ticks, false); }
void vQueueDelete(QueueHandle_t q)
{ pthread_mutex_destroy(&q->lock); pthread_cond_destroy(&q->changed); free(q); }

/* Captures are never reset: watermarks are per start/flush epoch. Tests can
 * therefore detect stale or duplicated audio even across a sink reset. */
#define CAPTURE_FRAMES 65536
static struct {
    sink_view_t view;
    size_t credits, max_write;
    bool auto_complete;
    int16_t pcm[CAPTURE_FRAMES * 2];
} sinks[SINK_COUNT];
static pthread_mutex_t sink_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sink_changed;
static pthread_t writer;
static bool have_writer;
static audio_bt_status_t bt_status;
static void owner(void)
{
    CHECK(host_is_renderer());
    if (!have_writer) { writer = pthread_self(); have_writer = true; }
    CHECK(pthread_equal(writer, pthread_self()));
}
void host_setup(void)
{
    cond_init(&sink_changed);
    for (unsigned i = 0; i < SINK_COUNT; ++i) {
        sinks[i].max_write = 512;
        sinks[i].view.epoch = 1;
    }
}
sink_view_t host_sink(int which)
{
    pthread_mutex_lock(&sink_lock);
    sink_view_t result = sinks[which].view;
    pthread_mutex_unlock(&sink_lock);
    return result;
}
void host_sink_grant(int which, size_t frames)
{
    pthread_mutex_lock(&sink_lock); sinks[which].credits += frames;
    pthread_cond_broadcast(&sink_changed); pthread_mutex_unlock(&sink_lock);
}
void host_sink_complete(int which, uint64_t watermark)
{
    pthread_mutex_lock(&sink_lock);
    CHECK(watermark >= sinks[which].view.completed && watermark <= sinks[which].view.submitted);
    sinks[which].view.completed = watermark;
    pthread_mutex_unlock(&sink_lock); host_signal();
}
void host_sink_max_write(int which, size_t frames)
{ pthread_mutex_lock(&sink_lock); sinks[which].max_write = frames; pthread_mutex_unlock(&sink_lock); }
void host_sink_autocomplete(int which, bool enabled)
{ pthread_mutex_lock(&sink_lock); sinks[which].auto_complete = enabled; pthread_mutex_unlock(&sink_lock); }
void host_capture(int which, size_t start, size_t frames, int16_t *out)
{
    pthread_mutex_lock(&sink_lock);
    CHECK(start + frames <= sinks[which].view.captured);
    memcpy(out, sinks[which].pcm + 2 * start, frames * 2 * sizeof(*out));
    pthread_mutex_unlock(&sink_lock);
}
void host_assert_quiet(int which, size_t start)
{
    pthread_mutex_lock(&sink_lock);
    for (size_t i = start * 2; i < sinks[which].view.captured * 2; ++i) CHECK(!sinks[which].pcm[i]);
    pthread_mutex_unlock(&sink_lock);
}
static esp_err_t sink_write(int which, const int16_t *pcm, size_t frames, uint32_t epoch, size_t *written)
{
    CHECK(pcm && written && frames <= 512);
    pthread_mutex_lock(&sink_lock); owner();
    if (which == BT && (!sinks[which].view.ready || epoch != sinks[which].view.epoch)) {
        *written = 0;
        pthread_mutex_unlock(&sink_lock);
        return ESP_ERR_INVALID_STATE; /* disconnect may race a renderer snapshot */
    }
    CHECK(sinks[which].view.ready);
    ++sinks[which].view.writes;
    if (!sinks[which].credits) {
        ++sinks[which].view.blocked; host_signal();
        struct timespec deadline = after_ms(2);
        int r = pthread_cond_timedwait(&sink_changed, &sink_lock, &deadline);
        CHECK(!r || r == ETIMEDOUT);
    }
    if (which == BT && (!sinks[which].view.ready || epoch != sinks[which].view.epoch)) {
        *written = 0;
        pthread_mutex_unlock(&sink_lock);
        return ESP_ERR_INVALID_STATE;
    }
    size_t n = frames;
    if (n > sinks[which].credits) n = sinks[which].credits;
    if (n > sinks[which].max_write) n = sinks[which].max_write;
    CHECK(sinks[which].view.captured + n <= CAPTURE_FRAMES);
    memcpy(sinks[which].pcm + sinks[which].view.captured * 2, pcm, n * 2 * sizeof(*pcm));
    sinks[which].view.captured += n; sinks[which].credits -= n;
    sinks[which].view.submitted += n;
    if (sinks[which].auto_complete && (which == WIRED || bt_status.streaming))
        sinks[which].view.completed = sinks[which].view.submitted;
    *written = n;
    pthread_mutex_unlock(&sink_lock); host_signal();
    return n == frames ? ESP_OK : ESP_ERR_TIMEOUT;
}
esp_err_t audio_wired_start(uint32_t rate, uint8_t volume)
{
    CHECK(rate == 32000 || rate == 44100 || rate == 48000);
    pthread_mutex_lock(&sink_lock); owner();
    CHECK(!sinks[WIRED].view.ready);
    sinks[WIRED].view.ready = true; ++sinks[WIRED].view.starts;
    sinks[WIRED].view.submitted = sinks[WIRED].view.completed = 0;
    sinks[WIRED].view.volume = volume;
    pthread_mutex_unlock(&sink_lock); host_signal();
    return ESP_OK;
}
esp_err_t audio_wired_write(const int16_t *pcm, size_t frames, uint32_t ms, size_t *written)
{ CHECK(ms <= 20); return sink_write(WIRED, pcm, frames, 0, written); }
void audio_wired_stop(void)
{
    pthread_mutex_lock(&sink_lock); owner();
    sinks[WIRED].view.ready = false; ++sinks[WIRED].view.stops;
    sinks[WIRED].view.submitted = sinks[WIRED].view.completed = 0;
    pthread_mutex_unlock(&sink_lock); host_signal();
}
esp_err_t audio_wired_volume(uint8_t volume)
{
    pthread_mutex_lock(&sink_lock); owner(); CHECK(sinks[WIRED].view.ready);
    sinks[WIRED].view.volume = volume; ++sinks[WIRED].view.volume_calls;
    pthread_mutex_unlock(&sink_lock); host_signal(); return ESP_OK;
}
uint64_t audio_wired_completed_frames(void) { CHECK(host_is_renderer()); return host_sink(WIRED).completed; }
uint64_t audio_wired_submitted_frames(void) { CHECK(host_is_renderer()); return host_sink(WIRED).submitted; }
bool audio_wired_ready(void) { CHECK(host_is_renderer()); return host_sink(WIRED).ready; }
static void bt_request(bool active)
{
    pthread_mutex_lock(&sink_lock); owner();
    if (active && !sinks[BT].view.requested) ++sinks[BT].view.requests;
    if (!active && sinks[BT].view.requested) ++sinks[BT].view.releases;
    sinks[BT].view.requested = active;
    pthread_mutex_unlock(&sink_lock); host_signal();
}
static esp_err_t bt_write(const int16_t *pcm, size_t frames, uint32_t epoch, size_t *written)
{ return sink_write(BT, pcm, frames, epoch, written); }
static uint32_t bt_flush(void)
{
    pthread_mutex_lock(&sink_lock); owner(); ++sinks[BT].view.flushes;
    sinks[BT].view.submitted = sinks[BT].view.completed = 0;
    uint32_t epoch = ++sinks[BT].view.epoch;
    pthread_mutex_unlock(&sink_lock); host_signal();
    return epoch;
}
static uint32_t bt_buffered(void)
{
    pthread_mutex_lock(&sink_lock);
    uint32_t frames = (uint32_t)(sinks[BT].view.submitted - sinks[BT].view.completed);
    pthread_mutex_unlock(&sink_lock);
    return frames;
}
static void bt_progress(audio_bt_progress_t *progress)
{
    CHECK(host_is_renderer() && progress);
    pthread_mutex_lock(&sink_lock);
    *progress = (audio_bt_progress_t){.epoch = sinks[BT].view.epoch,
                                    .consumed_frames = sinks[BT].view.completed};
    pthread_mutex_unlock(&sink_lock);
}
static void bt_volume(uint8_t volume)
{
    pthread_mutex_lock(&sink_lock); owner(); sinks[BT].view.volume = volume;
    ++sinks[BT].view.volume_calls;
    pthread_mutex_unlock(&sink_lock); host_signal();
}
void host_bt_register(void)
{
    const audio_bt_sink_t ops = {.request_stream = bt_request, .write = bt_write,
        .flush = bt_flush, .progress = bt_progress, .set_volume = bt_volume,
        .buffered_frames = bt_buffered};
    audio_service_register_bt(&ops);
}
void host_bt_status(bool connected, bool configured, bool streaming, uint32_t generation)
{
    bt_status = (audio_bt_status_t){.connected = connected, .configured = configured,
        .streaming = streaming, .sample_rate = 48000, .channels = 2,
        .absolute_volume = true, .generation = generation};
    pthread_mutex_lock(&sink_lock);
    /* The real bridge accepts PCM while configured, but only consumes after START. */
    sinks[BT].view.ready = connected && configured;
    if (sinks[BT].auto_complete && streaming)
        sinks[BT].view.completed = sinks[BT].view.submitted;
    pthread_mutex_unlock(&sink_lock);
    audio_service_bt_update(&bt_status);
}
void host_bt_auto_flush(void)
{
    pthread_mutex_lock(&sink_lock); ++sinks[BT].view.flushes;
    sinks[BT].view.submitted = sinks[BT].view.completed = 0;
    ++sinks[BT].view.epoch;
    pthread_mutex_unlock(&sink_lock); host_signal();
}
void config_store_set_volume_deferred(uint8_t volume)
{
    CHECK(current_task && !strcmp(current_task->name, "audio_ctrl"));
    atomic_store(&host_config_volume, volume); atomic_fetch_add(&host_config_calls, 1); host_signal();
}
void config_store_flush_pending(bool force)
{
    CHECK(!force && current_task && !strcmp(current_task->name, "audio_ctrl"));
    atomic_fetch_add(&host_config_flushes, 1); host_signal();
}
void power_service_set_audio_active(bool active)
{
    CHECK(host_is_renderer());
    atomic_fetch_add(active ? &host_power_on : &host_power_off, 1); host_signal();
}
void host_dump(void)
{
    for (int i = 0; i < SINK_COUNT; ++i) {
        sink_view_t s = host_sink(i);
        fprintf(stderr, "%s submitted=%llu completed=%llu captured=%llu epoch=%u starts=%u stops=%u flushes=%u\n",
            i == WIRED ? "wired" : "bt", (unsigned long long)s.submitted,
            (unsigned long long)s.completed, (unsigned long long)s.captured, s.epoch, s.starts, s.stops, s.flushes);
    }
}
