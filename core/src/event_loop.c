#include "p2pp/event_loop.h"
#include "p2pp/log.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

#ifdef __linux__
#include <sys/epoll.h>
#define USE_EPOLL 1
#else
#include <poll.h>
#define USE_EPOLL 0
#endif

typedef struct {
    int fd;
    uint32_t events;
    p2pp_fd_event_cb cb;
    void *userdata;
} event_entry_t;

struct p2pp_event_loop {
#if USE_EPOLL
    int epfd;
    p2pp_fd_event_cb callbacks[1024];
    void *userdata[1024];
#else
    event_entry_t *entries;
    int count;
    int capacity;
#endif
    int running;
};

p2pp_event_loop_t *p2pp_event_loop_create(void)
{
    p2pp_event_loop_t *loop = calloc(1, sizeof(*loop));
    if (!loop) return NULL;

#if USE_EPOLL
    loop->epfd = epoll_create1(EPOLL_CLOEXEC);
    if (loop->epfd < 0) {
        free(loop);
        return NULL;
    }
#else
    loop->capacity = 64;
    loop->entries = calloc(loop->capacity, sizeof(event_entry_t));
    if (!loop->entries) {
        free(loop);
        return NULL;
    }
#endif

    return loop;
}

void p2pp_event_loop_destroy(p2pp_event_loop_t *loop)
{
    if (!loop) return;
#if USE_EPOLL
    close(loop->epfd);
#else
    free(loop->entries);
#endif
    free(loop);
}

int p2pp_event_loop_add(p2pp_event_loop_t *loop, int fd, uint32_t events,
                        p2pp_fd_event_cb cb, void *userdata)
{
#if USE_EPOLL
    if (fd < 0 || fd >= 1024) return -1;
    loop->callbacks[fd] = cb;
    loop->userdata[fd] = userdata;
    struct epoll_event ev = {0};
    ev.events = events;
    ev.data.fd = fd;
    if (epoll_ctl(loop->epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
        P2PP_ERROR("epoll_ctl ADD fd=%d: %s", fd, strerror(errno));
        return -1;
    }
    return 0;
#else
    if (loop->count >= loop->capacity) {
        loop->capacity *= 2;
        loop->entries = realloc(loop->entries,
                                loop->capacity * sizeof(event_entry_t));
    }
    event_entry_t *e = &loop->entries[loop->count++];
    e->fd = fd;
    e->events = events;
    e->cb = cb;
    e->userdata = userdata;
    return 0;
#endif
}

int p2pp_event_loop_mod(p2pp_event_loop_t *loop, int fd, uint32_t events)
{
#if USE_EPOLL
    struct epoll_event ev = {0};
    ev.events = events;
    ev.data.fd = fd;
    if (epoll_ctl(loop->epfd, EPOLL_CTL_MOD, fd, &ev) < 0) {
        P2PP_ERROR("epoll_ctl MOD fd=%d: %s", fd, strerror(errno));
        return -1;
    }
    return 0;
#else
    for (int i = 0; i < loop->count; i++) {
        if (loop->entries[i].fd == fd) {
            loop->entries[i].events = events;
            return 0;
        }
    }
    return -1;
#endif
}

int p2pp_event_loop_del(p2pp_event_loop_t *loop, int fd)
{
#if USE_EPOLL
    epoll_ctl(loop->epfd, EPOLL_CTL_DEL, fd, NULL);
    return 0;
#else
    for (int i = 0; i < loop->count; i++) {
        if (loop->entries[i].fd == fd) {
            loop->entries[i] = loop->entries[--loop->count];
            return 0;
        }
    }
    return -1;
#endif
}

int p2pp_event_loop_run(p2pp_event_loop_t *loop, int timeout_ms)
{
    loop->running = 1;

#if USE_EPOLL
    struct epoll_event events[64];
    int n = epoll_wait(loop->epfd, events, 64, timeout_ms);
    if (n < 0) {
        if (errno == EINTR) return 0;
        P2PP_ERROR("epoll_wait: %s", strerror(errno));
        return -1;
    }
    for (int i = 0; i < n; i++) {
        int fd = events[i].data.fd;
        uint32_t ev = events[i].events;
        if (fd >= 0 && fd < 1024 && loop->callbacks[fd]) {
            loop->callbacks[fd](fd, ev, loop->userdata[fd]);
        }
    }
    return n;
#else
    struct pollfd *pfds = calloc(loop->count, sizeof(struct pollfd));
    if (!pfds) return -1;
    for (int i = 0; i < loop->count; i++) {
        pfds[i].fd = loop->entries[i].fd;
        pfds[i].events = 0;
        if (loop->entries[i].events & 1) pfds[i].events |= POLLIN;
        if (loop->entries[i].events & 4) pfds[i].events |= POLLOUT;
    }
    int n = poll(pfds, loop->count, timeout_ms);
    if (n < 0) {
        free(pfds);
        if (errno == EINTR) return 0;
        return -1;
    }
    for (int i = 0; i < loop->count && n > 0; i++) {
        if (pfds[i].revents) {
            uint32_t ev = 0;
            if (pfds[i].revents & POLLIN) ev |= 1;
            if (pfds[i].revents & POLLOUT) ev |= 4;
            if (pfds[i].revents & (POLLERR | POLLHUP)) ev |= 8;
            loop->entries[i].cb(loop->entries[i].fd, ev,
                                loop->entries[i].userdata);
            n--;
        }
    }
    free(pfds);
    return 0;
#endif
}

void p2pp_event_loop_stop(p2pp_event_loop_t *loop)
{
    loop->running = 0;
}

int p2pp_event_loop_get_fd(p2pp_event_loop_t *loop)
{
#if USE_EPOLL
    return loop->epfd;
#else
    return -1;
#endif
}
