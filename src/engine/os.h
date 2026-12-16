/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The few operating system services the engine shares between Windows and
 * POSIX: threads, a mutex, a monotonic clock, the computer's name.
 * Implemented in os.c with Win32 or pthreads.
 */
#ifndef DS_OS_H
#define DS_OS_H

#include <stddef.h>
#include <stdint.h>

typedef struct ds_mutex ds_mutex;
typedef struct ds_thread ds_thread;

ds_mutex *ds_mutex_new(void);
void ds_mutex_lock(ds_mutex *m);
void ds_mutex_unlock(ds_mutex *m);
void ds_mutex_free(ds_mutex *m);

/* Starts fn(arg) on a new thread; NULL on failure. */
ds_thread *ds_thread_start(void (*fn)(void *), void *arg);
void ds_thread_join(ds_thread *t); /* waits and frees */

uint64_t ds_now_ms(void); /* monotonic milliseconds */
void ds_sleep_ms(int ms);

/* The computer's name as UTF-8 ("DESKTOP-1234", "debian"); "PC" if
 * unknown. */
void ds_host_name(char *out, size_t n);

#endif
