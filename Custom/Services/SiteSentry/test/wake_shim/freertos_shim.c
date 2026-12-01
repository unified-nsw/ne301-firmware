/* SiteSentry fork, host tests only (us-v4.3.1-8): FreeRTOS calls on pthreads. See FreeRTOS.h. */
#define _GNU_SOURCE
#include "FreeRTOS.h"
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>

static uint64_t mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static uint64_t g_t0;

TickType_t xTaskGetTickCount(void)
{
    if (!g_t0) g_t0 = mono_us() - 1000000u;   /* never 0, as on a camera that has run a while */
    return (TickType_t)((mono_us() - g_t0) / 1000u);
}

static void deadline(struct timespec *ts, TickType_t ticks)
{
    clock_gettime(CLOCK_REALTIME, ts);
    uint64_t ns = (uint64_t)ts->tv_nsec + (uint64_t)ticks * 1000000u;
    ts->tv_sec += (time_t)(ns / 1000000000u);
    ts->tv_nsec = (long)(ns % 1000000000u);
}

/* ---------- tasks ---------- */

struct shim_task {
    pthread_t th;
    TaskFunction_t fn;
    void *arg;
};

static void *task_main(void *p)
{
    struct shim_task *t = (struct shim_task *)p;
    t->fn(t->arg);
    return NULL;
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, configSTACK_DEPTH_TYPE depth, void *arg,
                       UBaseType_t prio, TaskHandle_t *out)
{
    (void)name; (void)prio;
    struct shim_task *t = (struct shim_task *)calloc(1, sizeof(*t));
    if (!t) return pdFALSE;
    t->fn = fn;
    t->arg = arg;
    pthread_attr_t a;
    pthread_attr_init(&a);
    /* the camera's stack size (depth words of 4 bytes), or the platform minimum */
    size_t bytes = (size_t)depth * 4u;
    if (bytes < 65536u) bytes = 65536u;
    pthread_attr_setstacksize(&a, bytes);
    int r = pthread_create(&t->th, &a, task_main, t);
    pthread_attr_destroy(&a);
    if (r != 0) { free(t); return pdFALSE; }
    *out = t;
    return pdPASS;
}

void vTaskDelete(TaskHandle_t t)
{
    if (!t) pthread_exit(NULL);
    /* the MQTT client's task has returned by now (it is stopped first) */
    pthread_join(t->th, NULL);
    free(t);
}

void vTaskDelay(TickType_t ticks)
{
    usleep((useconds_t)ticks * 1000u);
}

int osDelay(uint32_t ticks)
{
    usleep((useconds_t)ticks * 1000u);
    return 0;
}

/* ---------- mutexes: recursive, as on the camera (ThreadX mutexes; tx_freertos.c says so). The TLS
 * layer relies on it: ms_network_connect() holds tx_lock while the handshake sends through
 * ms_network_base_send(), which takes tx_lock again in the same task. ---------- */

struct shim_sem {
    pthread_mutex_t m;
    pthread_cond_t c;
    pthread_t owner;
    int count;
};

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    struct shim_sem *s = (struct shim_sem *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    pthread_mutex_init(&s->m, NULL);
    pthread_cond_init(&s->c, NULL);
    return s;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks)
{
    struct timespec ts;
    if (ticks != portMAX_DELAY) deadline(&ts, ticks);
    pthread_t me = pthread_self();
    pthread_mutex_lock(&s->m);
    while (s->count > 0 && !pthread_equal(s->owner, me)) {
        if (ticks == portMAX_DELAY) pthread_cond_wait(&s->c, &s->m);
        else if (pthread_cond_timedwait(&s->c, &s->m, &ts) == ETIMEDOUT) break;
    }
    BaseType_t ok = pdFALSE;
    if (s->count == 0 || pthread_equal(s->owner, me)) {
        s->owner = me;
        s->count++;
        ok = pdTRUE;
    }
    pthread_mutex_unlock(&s->m);
    return ok;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    pthread_mutex_lock(&s->m);
    BaseType_t ok = pdFALSE;
    if (s->count > 0 && pthread_equal(s->owner, pthread_self())) {
        if (--s->count == 0) pthread_cond_signal(&s->c);
        ok = pdTRUE;
    }
    pthread_mutex_unlock(&s->m);
    return ok;
}

void vSemaphoreDelete(SemaphoreHandle_t s)
{
    if (!s) return;
    pthread_mutex_destroy(&s->m);
    pthread_cond_destroy(&s->c);
    free(s);
}

/* ---------- event groups ---------- */

struct shim_group {
    pthread_mutex_t m;
    pthread_cond_t c;
    EventBits_t bits;
};

EventGroupHandle_t xEventGroupCreate(void)
{
    struct shim_group *g = (struct shim_group *)calloc(1, sizeof(*g));
    if (!g) return NULL;
    pthread_mutex_init(&g->m, NULL);
    pthread_cond_init(&g->c, NULL);
    return g;
}

EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t bits)
{
    pthread_mutex_lock(&g->m);
    g->bits |= bits;
    EventBits_t now = g->bits;
    pthread_cond_broadcast(&g->c);
    pthread_mutex_unlock(&g->m);
    return now;
}

EventBits_t xEventGroupClearBits(EventGroupHandle_t g, EventBits_t bits)
{
    pthread_mutex_lock(&g->m);
    EventBits_t before = g->bits;
    g->bits &= ~bits;
    pthread_mutex_unlock(&g->m);
    return before;
}

EventBits_t xEventGroupWaitBits(EventGroupHandle_t g, EventBits_t bits, BaseType_t clear, BaseType_t all, TickType_t ticks)
{
    struct timespec ts;
    if (ticks != portMAX_DELAY) deadline(&ts, ticks);
    pthread_mutex_lock(&g->m);
    for (;;) {
        EventBits_t have = g->bits & bits;
        bool met = all ? (have == bits) : (have != 0);
        if (met) {
            EventBits_t ret = g->bits;
            if (clear) g->bits &= ~bits;
            pthread_mutex_unlock(&g->m);
            return ret;
        }
        if (ticks == 0) break;
        if (ticks == portMAX_DELAY) pthread_cond_wait(&g->c, &g->m);
        else if (pthread_cond_timedwait(&g->c, &g->m, &ts) == ETIMEDOUT) break;
    }
    EventBits_t ret = g->bits;
    pthread_mutex_unlock(&g->m);
    return ret;
}

void vEventGroupDelete(EventGroupHandle_t g)
{
    if (!g) return;
    pthread_mutex_destroy(&g->m);
    pthread_cond_destroy(&g->c);
    free(g);
}

/* ---------- the RNG ---------- */

RNG_HandleTypeDef hrng;

int HAL_RNG_GenerateRandomNumber(RNG_HandleTypeDef *h, uint32_t *out)
{
    (void)h;
    static FILE *f;
    if (!f) f = fopen("/dev/urandom", "rb");
    if (!f || fread(out, sizeof(*out), 1, f) != 1) return 1;
    return HAL_OK;
}
