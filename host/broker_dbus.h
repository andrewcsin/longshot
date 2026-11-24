/* (longshot) The broker's filter of the session bus (host/broker_dbus.c, host/dbus_proxy.h;
   docs/dev/reference/sandbox.md#the-session-bus). In the broker process only. */
#pragma once
#include <stddef.h>

/* (the broker, for BROKER_DBUS_PROXY) the filter's socket made and its thread started, once: 1 with the socket's path in out
   (the same path at every later call), 0 when there is no session bus to filter (DBUS_SESSION_BUS_ADDRESS has no unix
   socket, no XDG_RUNTIME_DIR of this user's) or it failed */
int hos_broker_dbus_start(char *out, size_t cap);
