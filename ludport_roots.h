/* Ludport C client (see LICENSE): internal; the root certificates the secure connection trusts (PEM, NUL-terminated). */
#ifndef LUDPORT_ROOTS_H
#define LUDPORT_ROOTS_H

#ifdef __cplusplus
extern "C" {
#endif

/* Let's Encrypt (ISRG Root X1, X2, YE, YR): what Ludport's game server certificates chain to. */
extern const char ludport_roots_game[];
/* The above plus Google Trust Services and SSL.com, which Cloudflare uses for api.ludport.com. */
extern const char ludport_roots_api[];

#ifdef __cplusplus
}
#endif

#endif
