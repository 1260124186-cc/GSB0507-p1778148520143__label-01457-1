/*
 * 统一日志模块实现
 */
#include "logger.h"
#include <stdarg.h>
#include <time.h>
#include <string.h>
#include <pthread.h>

static log_level_t g_min_level = LOG_LEVEL_INFO;
static FILE *g_output = NULL;
static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;

static const char *level_names[] = {
    "DEBUG",
    "INFO ",
    "WARN ",
    "ERROR",
    "FATAL"
};

static const char *level_colors[] = {
    "\033[36m",  /* DEBUG: cyan */
    "\033[32m",  /* INFO:  green */
    "\033[33m",  /* WARN:  yellow */
    "\033[31m",  /* ERROR: red */
    "\033[35m"   /* FATAL: magenta */
};

static const char *color_reset = "\033[0m";

void logger_init(log_level_t min_level, FILE *output)
{
    g_min_level = min_level;
    g_output = output ? output : stderr;
}

void logger_set_level(log_level_t level)
{
    g_min_level = level;
}

/* 获取文件名（去除路径） */
static const char *get_filename(const char *path)
{
    const char *name = strrchr(path, '/');
    return name ? name + 1 : path;
}

void logger_log(log_level_t level, const char *file, int line, const char *fmt, ...)
{
    if (level < g_min_level) return;
    if (!g_output) g_output = stderr;

    /* 获取当前时间 */
    time_t now = time(NULL);
    struct tm tm_info;
    localtime_r(&now, &tm_info);

    char time_buf[32];
    strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", &tm_info);

    /* 线程安全输出 */
    pthread_mutex_lock(&g_log_mutex);

    /* 格式: [时间] [级别] [文件:行号] 消息 */
    fprintf(g_output, "%s[%s] [%s] [%s:%d]%s ",
            level_colors[level],
            time_buf,
            level_names[level],
            get_filename(file),
            line,
            color_reset);

    va_list args;
    va_start(args, fmt);
    vfprintf(g_output, fmt, args);
    va_end(args);

    fprintf(g_output, "\n");
    fflush(g_output);

    pthread_mutex_unlock(&g_log_mutex);
}
