#ifndef P2PP_EVENT_LOOP_H
#define P2PP_EVENT_LOOP_H

#include <stdint.h>
#include <sys/epoll.h>

#define P2PP_EV_READ  EPOLLIN
#define P2PP_EV_WRITE EPOLLOUT

typedef void (*p2pp_fd_event_cb)(int fd, uint32_t events, void *userdata);

typedef struct p2pp_event_loop p2pp_event_loop_t;

p2pp_event_loop_t *p2pp_event_loop_create(void);
void p2pp_event_loop_destroy(p2pp_event_loop_t *loop);

int p2pp_event_loop_add(p2pp_event_loop_t *loop, int fd, uint32_t events,
                        p2pp_fd_event_cb cb, void *userdata);
int p2pp_event_loop_mod(p2pp_event_loop_t *loop, int fd, uint32_t events);
int p2pp_event_loop_del(p2pp_event_loop_t *loop, int fd);

int p2pp_event_loop_run(p2pp_event_loop_t *loop, int timeout_ms);
void p2pp_event_loop_stop(p2pp_event_loop_t *loop);

int p2pp_event_loop_get_fd(p2pp_event_loop_t *loop);

#endif
