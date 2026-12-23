/* Ludport C client (see LICENSE): PSP Wi-Fi bring-up. See ludport_psp.h. */
#include "ludport_psp.h"

#ifdef __PSP__
#include <pspkernel.h>
#include <pspnet.h>
#include <pspnet_apctl.h>
#include <pspnet_inet.h>
#include <pspnet_resolver.h>
#include <psputility.h>
#include <psputility_netparam.h>
#include <pspiofilemgr.h>
#include <string.h>
#include <pspwlan.h>

static int net_started = 0;
static volatile int last_state = 0, last_error = 0, handler_id = -1;

/* apctl reports why a connection failed only through a handler. */
static void on_apctl(int old_state, int new_state, int event, int error, void *arg) {
    (void)old_state;
    (void)new_state;
    (void)event;
    (void)arg;
    if (error != 0) last_error = error;
}

int ludport_psp_net_init(void) {
    int state;
    if (net_started) return LUDPORT_PSP_OK;
    /* Single results are not checked: a module or library the game already started answers with an error but works.
     * Whether the network answers in the end is what counts. */
    sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
    sceUtilityLoadNetModule(PSP_NET_MODULE_INET);
    sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024);
    sceNetInetInit();
    /* gethostbyname needs the resolver started; PPSSPP doesn't check, a real PSP does. */
    sceNetResolverInit();
    sceNetApctlInit(0x8000, 48);
    if (sceNetApctlGetState(&state) != 0) return LUDPORT_PSP_NET_FAILED; /* too little memory, say: the next call tries again */
    handler_id = sceNetApctlAddHandler(on_apctl, NULL);
    net_started = 1;
    return LUDPORT_PSP_OK;
}

int ludport_psp_wifi_connected(void) {
    int state = 0;
    return net_started && sceNetApctlGetState(&state) == 0 && state == PSP_NET_APCTL_STATE_GOT_IP;
}

int ludport_psp_wifi_switch_on(void) { return sceWlanGetSwitchState() != 0; }

void ludport_psp_wifi_disconnect(void) {
    if (net_started) sceNetApctlDisconnect();
}

int ludport_psp_wifi_wait_disconnected(int timeout_ms, volatile int *keep_going) {
    int state = 0, waited, quiet = 0;
    if (!net_started) return 0;
    for (waited = 0; waited < timeout_ms; waited += 50) {
        if (keep_going && !*keep_going) return -1;
        if (sceNetApctlGetState(&state) != 0) return -1;
        /* The state can still say "disconnected" from before a connection that was just being started, so it must
         * stay that way for a while. */
        quiet = state == PSP_NET_APCTL_STATE_DISCONNECTED ? quiet + 50 : 0;
        if (quiet >= 500) return 0;
        sceKernelDelayThread(50 * 1000);
    }
    return -1;
}

int ludport_psp_wifi_connect(int connection, int timeout_ms, volatile int *keep_going) {
    int state = 0, highest = 0, waited = 0, err;
    last_state = 0;
    last_error = 0;
    if (sceWlanGetSwitchState() == 0) return LUDPORT_PSP_WLAN_OFF;
    err = ludport_psp_net_init();
    if (err != LUDPORT_PSP_OK) return err;
    if (sceNetApctlGetState(&state) != 0) return LUDPORT_PSP_NET_FAILED;
    if (state == PSP_NET_APCTL_STATE_GOT_IP) return LUDPORT_PSP_OK;
    if ((err = sceNetApctlConnect(connection)) != 0) {
        last_error = err;
        return LUDPORT_PSP_NO_CONNECTION;
    }
    while (waited < timeout_ms) {
        if (keep_going && !*keep_going) return LUDPORT_PSP_CANCELLED;
        if ((err = sceNetApctlGetState(&state)) != 0) {
            last_error = err;
            break;
        }
        last_state = state;
        if (state == PSP_NET_APCTL_STATE_GOT_IP) return LUDPORT_PSP_OK;
        /* A real PSP stays "disconnected" for a while as the radio starts, so that only counts as a failure
         * after the connection got further and then dropped back (wrong password, access point gone). */
        if (state > highest) highest = state;
        if (highest > PSP_NET_APCTL_STATE_DISCONNECTED && state == PSP_NET_APCTL_STATE_DISCONNECTED) break;
        sceKernelDelayThread(50 * 1000);
        waited += 50;
    }
    last_state = highest;
    sceNetApctlDisconnect();
    /* Let it really leave before anything connects again (up to 5 s). */
    for (waited = 0; waited < 5000; waited += 50) {
        if (sceNetApctlGetState(&state) != 0 || state == PSP_NET_APCTL_STATE_DISCONNECTED) break;
        sceKernelDelayThread(50 * 1000);
    }
    return LUDPORT_PSP_NO_CONNECTION;
}

/* pspkit-usbnet (github.com/chriopter/pspkit-usbnet) puts the network on the USB cable and shows up in scans as this
 * access point. Its "usbnet:" device answers PROBE (3) with 1 when the gateway on the computer is there; without the
 * plugin the call fails, and nothing changes. */
#define USBNET_SSID "Hi-Speed USB"
#define USBNET_PROBE 3

static int usb_gateway_there(void) {
    unsigned int ms = 6000; /* it answers as soon as it knows, usually in one to two seconds */
    return sceIoDevctl("usbnet:", USBNET_PROBE, &ms, sizeof(ms), NULL, 0) == 1;
}

static int is_usb_connection(int i) {
    netData ssid;
    memset(&ssid, 0, sizeof(ssid));
    if (sceUtilityGetNetParam(i, PSP_NETPARAM_SSID, &ssid) != 0) return 0;
    return strncmp(ssid.asString, USBNET_SSID, sizeof(ssid.asString)) == 0;
}

int ludport_psp_wifi_connect_any(int timeout_ms, volatile int *keep_going, int *used) {
    int i, err = LUDPORT_PSP_NO_CONNECTION, usb = 0;
    if (used) *used = 0;
    last_state = 0;
    last_error = 0;
    if (ludport_psp_wifi_connected()) return LUDPORT_PSP_OK;
    if ((err = ludport_psp_net_init()) != LUDPORT_PSP_OK) return err;
    err = LUDPORT_PSP_NO_CONNECTION;
    for (i = 1; i <= 10 && !usb; i++)
        if (sceUtilityCheckNetParam(i) == 0 && is_usb_connection(i)) usb = i;
    /* Without an answering gateway the USB connection can't get an address, so it is skipped. */
    if (usb && usb_gateway_there()) {
        err = ludport_psp_wifi_connect(usb, timeout_ms, keep_going);
        if (err == LUDPORT_PSP_OK && used) *used = usb;
        if (err == LUDPORT_PSP_OK || err == LUDPORT_PSP_CANCELLED) return err;
    }
    for (i = 1; i <= 10; i++) {
        if (i == usb || sceUtilityCheckNetParam(i) != 0) continue;
        err = ludport_psp_wifi_connect(i, timeout_ms, keep_going);
        if (err == LUDPORT_PSP_OK && used) *used = i;
        if (err == LUDPORT_PSP_OK || err == LUDPORT_PSP_CANCELLED || err == LUDPORT_PSP_WLAN_OFF) return err;
    }
    return err;
}

void ludport_psp_wifi_last_attempt(int *highest_state, int *error) {
    if (highest_state) *highest_state = last_state;
    if (error) *error = last_error;
}

void ludport_psp_net_term(void) {
    if (!net_started) return;
    sceNetApctlDisconnect();
    if (handler_id >= 0) sceNetApctlDelHandler(handler_id);
    handler_id = -1;
    sceNetApctlTerm();
    sceNetResolverTerm();
    sceNetInetTerm();
    sceNetTerm();
    net_started = 0;
}
#endif /* __PSP__ */

const char *ludport_psp_error_message(int err) {
    switch (err) {
    case LUDPORT_PSP_OK: return "Connected to Wi-Fi.";
    case LUDPORT_PSP_WLAN_OFF: return "Wi-Fi is off.";
    case LUDPORT_PSP_NET_FAILED: return "The PSP could not start its network.";
    case LUDPORT_PSP_NO_CONNECTION: return "Could not connect to Wi-Fi.";
    case LUDPORT_PSP_CANCELLED: return "Stopped connecting to Wi-Fi.";
    default: return "Wi-Fi did not start.";
    }
}

const char *ludport_psp_error_fix(int err) {
    switch (err) {
    case LUDPORT_PSP_OK: return "";
    case LUDPORT_PSP_WLAN_OFF: return "Turn on the WLAN switch on the side of the PSP, then start the game again.";
    case LUDPORT_PSP_NET_FAILED: return "Restart the PSP and start the game again.";
    case LUDPORT_PSP_NO_CONNECTION:
        return "Set up the Wi-Fi connection in Settings > Network Settings > Infrastructure Mode, then start the game again.";
    case LUDPORT_PSP_CANCELLED: return "";
    default: return "Restart the PSP and start the game again.";
    }
}
