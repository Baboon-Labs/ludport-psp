/* What the test network calls in place of the session, in test_nettest.c only. */
#include "ludport_session.h"
int test_update(ludport_on_message cb, void *user);
int test_run(void (*job)(void *), void (*done)(void *), void *user);
