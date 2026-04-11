/*
 ============================================================================
 Name        : hev-socks5-worker.c
 Author      : Heiher <r@hev.cc>
 Copyright   : Copyright (c) 2017 - 2024 hev
 Description : Socks5 Worker
 ============================================================================
 */

#include <string.h>
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <hev-sys.h>
#include <stdatomic.h>

#include <hev-task.h>
#include <hev-task-io.h>
#include <hev-task-io-socket.h>
#include <hev-memory-allocator.h>

#include "hev-misc.h"
#include "hev-compat.h"
#include "hev-config.h"
#include "hev-config-const.h"
#include "hev-logger.h"
#include "hev-compiler.h"
#include "hev-socks5-session.h"

#include "hev-socks5-worker.h"

typedef struct _HevSocks5WorkerTaskData HevSocks5WorkerTaskData;

struct _HevSocks5WorkerTaskData
{
    HevSocks5Worker *worker;
    int fd;
};

enum
{
    SYNC_SEND = 1 << 0,
    SYNC_WAIT = 1 << 1,
    SYNC_STOP = 1 << 2,
    SYNC_LOAD = 1 << 3,
    SYNC_SENT_S = 1 << 4,
    SYNC_SENT_R = 1 << 5,
};

struct _HevSocks5Worker
{
    int fds[HEV_CONFIG_MAX_LISTEN_ADDRESSES];
    unsigned int fd_count;
    int event_fds[2];

    int run;
    atomic_int tsync;

    HevTask *task_event;
    HevTask *task_workers[HEV_CONFIG_MAX_LISTEN_ADDRESSES];
    HevSocks5WorkerTaskData task_datas[HEV_CONFIG_MAX_LISTEN_ADDRESSES];
    HevList session_set;
    HevSocks5Authenticator *auth_curr;
    HevSocks5Authenticator *auth_next;
};

static int
task_io_yielder (HevTaskYieldType type, void *data)
{
    HevSocks5Worker *self = data;

    hev_task_yield (type);

    return READ_ONCE (self->run) ? 0 : -1;
}

static void
hev_socks5_worker_load (HevSocks5Worker *self)
{
    atomic_intptr_t *ptr;
    intptr_t prev;

    LOG_D ("%p works worker load", self);

    ptr = (atomic_intptr_t *)&self->auth_next;
    prev = atomic_exchange_explicit (ptr, 0, memory_order_relaxed);
    if (!prev)
        return;

    if (self->auth_curr)
        hev_object_unref (HEV_OBJECT (self->auth_curr));

    self->auth_curr = HEV_SOCKS5_AUTHENTICATOR (prev);
}

static void
hev_socks5_session_task_entry (void *data)
{
    HevSocks5Session *s = data;
    HevSocks5Worker *self = s->data;

    hev_socks5_session_run (s);

    hev_list_del (&self->session_set, &s->node);
    hev_object_unref (HEV_OBJECT (s));
}

static void
hev_socks5_worker_task_entry (void *data)
{
    HevSocks5WorkerTaskData *tdata = data;
    HevTask *task = hev_task_self ();
    HevSocks5Worker *self = tdata->worker;
    HevListNode *node;
    int stack_size;
    int fd = tdata->fd;

    LOG_D ("socks5 worker task run");

    hev_task_add_fd (task, fd, POLLIN);
    stack_size = hev_config_get_misc_task_stack_size ();

    for (;;) {
        HevSocks5Session *s;
        HevTask *task;
        int nfd;

        nfd = hev_task_io_socket_accept (fd, NULL, NULL, task_io_yielder, self);
        if (nfd == -1) {
            int err = errno;

            LOG_E ("socks5 proxy accept");
            /* Out of resources: let sessions run and release them. */
            if (err == EMFILE || err == ENFILE || err == ENOBUFS ||
                err == ENOMEM) {
                hev_task_sleep (100);
                if (!READ_ONCE (self->run))
                    break;
            }
            continue;
        } else if (nfd < 0) {
            break;
        }

        s = hev_socks5_session_new (nfd);
        if (!s) {
            hev_task_io_close (nfd);
            continue;
        }

        task = hev_task_new (stack_size);
        if (!task) {
            hev_object_unref (HEV_OBJECT (s));
            continue;
        }

        if (self->auth_curr)
            hev_socks5_server_set_auth (HEV_SOCKS5_SERVER (s), self->auth_curr);

        s->task = task;
        s->data = self;
        hev_list_add_tail (&self->session_set, &s->node);
        hev_task_run (task, hev_socks5_session_task_entry, s);
    }

    node = hev_list_first (&self->session_set);
    for (; node; node = hev_list_node_next (node)) {
        HevSocks5Session *s;

        s = container_of (node, HevSocks5Session, node);
        hev_socks5_session_terminate (s);
    }

    hev_task_del_fd (task, fd);
}

static void
hev_socks5_event_task_entry (void *data)
{
    HevTask *task = hev_task_self ();
    HevSocks5Worker *self = data;
    unsigned int i;
    int res;

    LOG_D ("socks5 event task run");

    hev_task_add_fd (task, self->event_fds[0], POLLIN);

    res = atomic_fetch_and (&self->tsync, ~SYNC_LOAD);
    if (res & SYNC_LOAD)
        hev_socks5_worker_load (self);

    for (;;) {
        char val;

        res = hev_task_io_read (self->event_fds[0], &val, sizeof (val), NULL,
                                NULL);
        if (res < sizeof (val))
            continue;

        if (val == 'r') {
            atomic_fetch_and (&self->tsync, ~SYNC_SENT_R);
            hev_socks5_worker_load (self);
        } else {
            atomic_fetch_and (&self->tsync, ~SYNC_SENT_S);
            break;
        }
    }

    WRITE_ONCE (self->run, 0);
    for (i = 0; i < self->fd_count; i++)
        hev_task_wakeup (self->task_workers[i]);

    hev_task_del_fd (task, self->event_fds[0]);
}

HevSocks5Worker *
hev_socks5_worker_new (const int *fds, unsigned int fd_count)
{
    HevSocks5Worker *self;
    unsigned int i;
    int res;

    if (!fds || fd_count == 0 || fd_count > HEV_CONFIG_MAX_LISTEN_ADDRESSES)
        return NULL;

    self = hev_malloc0 (sizeof (HevSocks5Worker));
    if (!self)
        return NULL;

    LOG_D ("%p socks5 worker new", self);

    memset (self->fds, -1, sizeof (self->fds));
    self->fd_count = fd_count;
    self->event_fds[0] = -1;
    self->event_fds[1] = -1;

    res = hev_task_io_socket_socketpair (PF_LOCAL, SOCK_STREAM, 0,
                                         self->event_fds);
    if (res < 0) {
        LOG_E ("socks5 worker eventfd");
        goto exit;
    }

    self->task_event = hev_task_new (-1);
    if (!self->task_event) {
        LOG_E ("socks5 worker task event");
        goto exit;
    }

    for (i = 0; i < fd_count; i++) {
        self->task_workers[i] = hev_task_new (-1);
        if (!self->task_workers[i]) {
            LOG_E ("socks5 worker task worker");
            goto exit;
        }

        self->task_datas[i].worker = self;
        self->task_datas[i].fd = fds[i];
    }

    for (i = 0; i < fd_count; i++)
        self->fds[i] = fds[i];

    atomic_fetch_or (&self->tsync, SYNC_SEND);

    return self;

exit:
    hev_socks5_worker_destroy (self);
    return NULL;
}

void
hev_socks5_worker_destroy (HevSocks5Worker *self)
{
    unsigned int i;

    LOG_D ("%p works worker destroy", self);

retry:
    if (atomic_fetch_and (&self->tsync, ~SYNC_SEND) & SYNC_WAIT) {
        usleep (500);
        goto retry;
    }

    if (self->auth_curr)
        hev_object_unref (HEV_OBJECT (self->auth_curr));
    if (self->auth_next)
        hev_object_unref (HEV_OBJECT (self->auth_next));

    if (self->task_event)
        hev_task_unref (self->task_event);

    for (i = 0; i < self->fd_count; i++) {
        if (self->task_workers[i])
            hev_task_unref (self->task_workers[i]);
        if (self->fds[i] >= 0)
            hev_task_io_close (self->fds[i]);
    }

    if (self->event_fds[0] >= 0)
        hev_task_io_close (self->event_fds[0]);
    if (self->event_fds[1] >= 0)
        hev_task_io_close (self->event_fds[1]);

    hev_free (self);
}

void
hev_socks5_worker_start (HevSocks5Worker *self)
{
    unsigned int i;

    LOG_D ("%p works worker start", self);

    if (atomic_fetch_and (&self->tsync, ~SYNC_STOP) & SYNC_STOP)
        return;

    WRITE_ONCE (self->run, 1);
    hev_task_ref (self->task_event);
    hev_task_run (self->task_event, hev_socks5_event_task_entry, self);

    for (i = 0; i < self->fd_count; i++) {
        hev_task_ref (self->task_workers[i]);
        hev_task_run (self->task_workers[i], hev_socks5_worker_task_entry,
                      &self->task_datas[i]);
    }
}

static void
hev_socks5_worker_send (HevSocks5Worker *self, int type)
{
    char val;
    int sent;
    int res;

    switch (type) {
    case SYNC_STOP:
        sent = SYNC_SENT_S;
        val = 's';
        break;
    case SYNC_LOAD:
        sent = SYNC_SENT_R;
        val = 'r';
        break;
    default:
        return;
    }

retry:
    res = atomic_fetch_or (&self->tsync, SYNC_WAIT);
    if (res & SYNC_WAIT) {
        usleep (500);
        goto retry;
    }

    if (res & SYNC_SEND) {
        res = atomic_fetch_or (&self->tsync, sent);
        if (!(res & sent)) {
            res = hev_task_io_write (self->event_fds[1], &val, sizeof (val),
                                     hev_task_io_nowait, NULL);
            assert (res > 0 && "socks5 worker write event");
        }
    } else {
        atomic_fetch_or (&self->tsync, type);
    }

    atomic_fetch_and (&self->tsync, ~SYNC_WAIT);
}

void
hev_socks5_worker_stop (HevSocks5Worker *self)
{
    LOG_D ("%p works worker stop", self);

    hev_socks5_worker_send (self, SYNC_STOP);
}

void
hev_socks5_worker_reload (HevSocks5Worker *self)
{
    LOG_D ("%p works worker reload", self);

    hev_socks5_worker_send (self, SYNC_LOAD);
}

void
hev_socks5_worker_set_auth (HevSocks5Worker *self, HevSocks5Authenticator *auth)
{
    atomic_intptr_t *ptr;
    intptr_t prev;

    LOG_D ("%p works worker set auth", self);

    hev_object_ref (HEV_OBJECT (auth));

    if (self->auth_curr)
        ptr = (atomic_intptr_t *)&self->auth_next;
    else
        ptr = (atomic_intptr_t *)&self->auth_curr;

    prev = atomic_exchange (ptr, (intptr_t)auth);
    if (prev)
        hev_object_unref (HEV_OBJECT (prev));
}
