/*
 * Ludport C client (see LICENSE): PSP Wi-Fi bring-up. Only for PSP builds (pspsdk); not needed on other devices.
 *
 * Connects to a Wi-Fi connection saved in Settings > Network Settings, so ludport_connect can reach the server.
 *
 *   int err = ludport_psp_wifi_connect(1, 30000, &running);
 *   if (err != LUDPORT_PSP_OK) show(ludport_psp_error_message(err), ludport_psp_error_fix(err));
 *
 * Link with -lpspwlan. Do not add pspnet, pspnet_inet, pspnet_apctl, pspnet_resolver or psputility to LIBS: the
 * pspsdk build (build.mak) and psp-gcc already link them, and listing them again puts their import stubs out of
 * order ("could not fixup imports"), after which every network call fails on the device.
 */
#ifndef LUDPORT_PSP_H
#define LUDPORT_PSP_H

#ifdef __cplusplus
extern "C" {
#endif

enum {
    LUDPORT_PSP_OK = 0,
    LUDPORT_PSP_WLAN_OFF = -1,      /* the WLAN switch on the side of the PSP is off */
    LUDPORT_PSP_NET_FAILED = -2,    /* the network modules could not be loaded or started */
    LUDPORT_PSP_NO_CONNECTION = -3, /* the saved connection did not get an IP address in time */
    LUDPORT_PSP_CANCELLED = -4      /* *keep_going became 0 while waiting */
};

/* Loads and starts the PSP network modules. Safe to call more than once, also if the game started some of them. Returns
 * LUDPORT_PSP_OK or LUDPORT_PSP_NET_FAILED; after a failure you can call it again. */
int ludport_psp_net_init(void);
/* Connects to saved Wi-Fi connection number `connection` (1 is the first in Settings > Network Settings) and waits up
 * to timeout_ms for an IP address. Calls ludport_psp_net_init first. keep_going may be NULL; if it points to a flag
 * that becomes 0 (for example your exit callback), the wait stops with LUDPORT_PSP_CANCELLED. */
int ludport_psp_wifi_connect(int connection, int timeout_ms, volatile int *keep_going);
/* Connects with whichever saved connection works, so players needn't pick one: first a "Hi-Speed USB" connection
 * when the pspkit-usbnet plugin's gateway answers over the USB cable, then every other saved connection in order,
 * each for up to timeout_ms. *used (may be NULL) gets the connection number that worked. Same errors as above. */
int ludport_psp_wifi_connect_any(int timeout_ms, volatile int *keep_going, int *used);
/* 1 if Wi-Fi is connected and has an IP address. */
int ludport_psp_wifi_connected(void);
/* 1 if the WLAN switch on the side of the PSP is on. */
int ludport_psp_wifi_switch_on(void);
/* Tells the PSP to leave the Wi-Fi connection, or to give up joining one, and returns at once. The network modules
 * stay loaded. */
void ludport_psp_wifi_disconnect(void);
/* After that: waits until the PSP has really left, so the next ludport_psp_wifi_connect doesn't fail. Returns 0, or -1
 * when it took too long or *keep_going became 0. */
int ludport_psp_wifi_wait_disconnected(int timeout_ms, volatile int *keep_going);

/* After ludport_psp_wifi_connect fails: the furthest Wi-Fi state it reached (PSP_NET_APCTL_STATE_*, 0 = never left
 * "disconnected") and the last PSP error code (0 = none), for logs and support. */
void ludport_psp_wifi_last_attempt(int *highest_state, int *error);
/* Disconnects and stops the network modules (optional; quitting the game does this too). */
void ludport_psp_net_term(void);

/* Plain-language text for an error above, and what the player can do about it. Never NULL. */
const char *ludport_psp_error_message(int err);
const char *ludport_psp_error_fix(int err);

#ifdef __cplusplus
}
#endif

#endif
