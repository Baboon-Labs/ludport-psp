#include "ludport_room.h"

#include <string.h>

void ludport_room_init(ludport_room *r, int format) {
    memset(r, 0, sizeof(*r));
    r->me = r->leader = -1;
    r->format = format;
}

int ludport_room_find(const ludport_room *r, const char *id) {
    int i;
    if (!id || !id[0]) return -1;
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++)
        if (r->players[i].used && strcmp(r->players[i].id, id) == 0) return i;
    return -1;
}

int ludport_room_same_format(const ludport_room *r) { return r->format != 0 && r->format == r->room_format; }

/* An id as the server gives it; "" when it is missing or too long to compare. */
static void read_id(ludport_value value, char *out, size_t size) {
    char whole[80];
    out[0] = '\0';
    if (ludport_as_text(value, whole, sizeof(whole)) == 0 && strlen(whole) < size) strcpy(out, whole);
}

static void read_host(ludport_room *r, ludport_value host) {
    if (host.p) read_id(host, r->host, sizeof(r->host));
}

/* Takes the player at `order` out of the order: everybody behind moves up. */
static void close_order(ludport_room *r, int order) {
    int i;
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++)
        if (r->players[i].used && r->players[i].order > order) r->players[i].order--;
}

static int listed(const ludport_room *r) {
    int i, n = 0;
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++) n += r->players[i].used;
    return n;
}

static void free_place(ludport_room *r, int i) {
    r->players[i].used = 0;
    r->left |= 1u << i;
    r->fresh &= ~(1u << i);
}

/* A place for a new player. A place that was free before this message goes first, so data for the one who just left is
 * not overwritten sooner than needed. at: where in the order. */
static int take_place(ludport_room *r, const char *id, int at) {
    ludport_room_player *p;
    int i, found = -1;
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++)
        if (!r->players[i].used && (found < 0 || (r->left & 1u << found && !(r->left & 1u << i)))) found = i;
    if (found < 0) return -1;
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++)
        if (r->players[i].used && r->players[i].order >= at) r->players[i].order++;
    p = &r->players[found];
    strcpy(p->id, id);
    p->name[0] = '\0';
    p->used = 1;
    p->away = 0;
    p->order = (unsigned char)at;
    p->visit++;
    r->fresh |= 1u << found;
    return found;
}

static void read_name(ludport_room_player *p, ludport_value name) {
    if (name.p) ludport_as_text(name, p->name, sizeof(p->name));
}

static void on_welcome(ludport_room *r, const ludport_message *m) {
    ludport_player p = {0};
    uint32_t here = 0;
    char you[sizeof(r->players[0].id)];
    long number;
    int i, order = 0;
    read_id(ludport_get(m->data, "you"), you, sizeof(you));
    r->same_seat = r->me >= 0 && r->players[r->me].used && strcmp(r->players[r->me].id, you) == 0;
    r->joins++;
    r->unlisted = 0;
    r->host[0] = '\0';
    read_host(r, ludport_get(m->data, "host"));
    if (ludport_as_text(ludport_get(m->data, "room"), r->code, sizeof(r->code)) != 0) r->code[0] = '\0';
    r->room_format = ludport_as_int(ludport_get(m->data, "format"), &number) == 0 && number > 0 && number < 65536 ? (int)number : 0;
    r->seats = ludport_as_int(ludport_get(ludport_get(m->data, "limits"), "maxPlayers"), &number) == 0 && number > 0 && number < 10000
                   ? (int)number : 0;
    /* First who is gone, so that their places can be given to others. */
    while (ludport_next_player(m, &p)) {
        i = ludport_room_find(r, p.id);
        if (i >= 0) here |= 1u << i;
    }
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++) {
        if (r->players[i].used && !(here & 1u << i)) free_place(r, i);
        else if (r->players[i].used) r->players[i].order = 255; /* set below */
    }
    memset(&p, 0, sizeof(p));
    while (ludport_next_player(m, &p)) {
        i = ludport_room_find(r, p.id);
        if (i < 0) i = strlen(p.id) < sizeof(r->players[0].id) - 1 && p.id[0] ? take_place(r, p.id, LUDPORT_ROOM_PLAYERS) : -1;
        if (i < 0) {
            r->unlisted++;
            continue;
        }
        r->players[i].order = (unsigned char)order++;
        r->players[i].away = 0; /* the server says "away" again when that is news */
        read_name(&r->players[i], p.name);
    }
    r->me = ludport_room_find(r, you);
}

static void find_leader(ludport_room *r) {
    int i, first = -1, host = ludport_room_find(r, r->host);
    if (host < 0)
        for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++)
            if (r->players[i].used && !r->players[i].away && (first < 0 || r->players[i].order < r->players[first].order)) first = i;
    r->leader = host >= 0 ? host : first;
}

int ludport_room_on_message(ludport_room *r, const ludport_message *m) {
    char id[sizeof(r->players[0].id)];
    int leader = r->leader, i, changed = 1;
    r->left = r->fresh = 0;
    if (strcmp(m->type, "welcome") == 0) {
        on_welcome(r, m);
    } else if (r->me < 0) {
        return 0;
    } else if (strcmp(m->type, "joined") == 0) {
        ludport_value player = ludport_get(m->data, "player");
        long at;
        int last = listed(r);
        read_id(ludport_get(player, "id"), id, sizeof(id));
        /* `at`: they were here before me, and didn't fit in the welcome. */
        if (ludport_as_int(ludport_get(m->data, "at"), &at) != 0 || at < 0 || at > last) at = last;
        i = ludport_room_find(r, id);
        if (i < 0) i = id[0] ? take_place(r, id, (int)at) : -1;
        if (i < 0) r->unlisted++;
        else read_name(&r->players[i], ludport_get(player, "name"));
        read_host(r, ludport_get(m->data, "host"));
    } else if (strcmp(m->type, "left") == 0) {
        read_id(ludport_get(m->data, "player"), id, sizeof(id));
        i = ludport_room_find(r, id);
        if (i >= 0 && i != r->me) {
            free_place(r, i);
            close_order(r, r->players[i].order);
        } else if (i < 0 && r->unlisted > 0) {
            r->unlisted--;
        }
        read_host(r, ludport_get(m->data, "host"));
    } else if (strcmp(m->type, "away") == 0 || strcmp(m->type, "back") == 0) {
        read_id(ludport_get(m->data, "player"), id, sizeof(id));
        i = ludport_room_find(r, id);
        if (i >= 0) r->players[i].away = strcmp(m->type, "away") == 0;
    } else if (strcmp(m->type, "host") == 0) {
        read_host(r, ludport_get(m->data, "host"));
    } else {
        changed = 0;
    }
    if (!changed) return 0;
    r->count = listed(r) + r->unlisted;
    find_leader(r);
    if (strcmp(m->type, "host") == 0 && leader == r->leader) return 0;
    r->changes++;
    return 1;
}
