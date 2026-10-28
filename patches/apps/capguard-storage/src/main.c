#include <stdlib.h>
#include <string.h>
#include <sel4/sel4.h>
#include <sel4runtime.h>

#include <capguard_ipc.h>

/* capguard-storage: a simple in-memory filesystem service. Has ONLY
 * one capability - an endpoint to talk to capguard-shell. All file
 * data lives in this process's own memory, invisible to and
 * unreachable from every other component - shell, console, and
 * worker have no way to read storage's memory directly, only through
 * the narrow LS/CAT/WRITE protocol below. This is the SERVER side of
 * the storage protocol defined in capguard_ipc.h.
 *
 * MVP scope: fully in-memory, no persistence across reboots, no
 * directories, fixed small file count and size limits. */

#define STORAGE_MAX_FILES 8

typedef struct {
    int in_use;
    char name[STORAGE_MAX_NAME_LEN + 1];
    char content[STORAGE_MAX_CONTENT_LEN + 1];
    seL4_Word content_len;
} stored_file_t;

static stored_file_t files[STORAGE_MAX_FILES];

static stored_file_t *find_file(const char *name, seL4_Word name_len)
{
    for (int i = 0; i < STORAGE_MAX_FILES; i++) {
        if (files[i].in_use &&
            (seL4_Word) strlen(files[i].name) == name_len &&
            memcmp(files[i].name, name, name_len) == 0) {
            return &files[i];
        }
    }
    return NULL;
}

static stored_file_t *find_free_slot(void)
{
    for (int i = 0; i < STORAGE_MAX_FILES; i++) {
        if (!files[i].in_use) {
            return &files[i];
        }
    }
    return NULL;
}

static void handle_ls(void)
{
    char listing[STORAGE_MAX_LS_LEN + 1];
    size_t pos = 0;

    /* Sort by name (insertion sort over slot indices) so that ls output
     * is stable and independent of which slot a file happens to occupy. */
    int order[STORAGE_MAX_FILES];
    int n = 0;
    for (int i = 0; i < STORAGE_MAX_FILES; i++) {
        if (files[i].in_use) {
            order[n++] = i;
        }
    }
    for (int a = 1; a < n; a++) {
        int key = order[a];
        int b = a - 1;
        while (b >= 0 && strcmp(files[order[b]].name, files[key].name) > 0) {
            order[b + 1] = order[b];
            b--;
        }
        order[b + 1] = key;
    }

    for (int k = 0; k < n; k++) {
        int i = order[k];
        size_t name_len = strlen(files[i].name);
        /* +1 for a separating space, except before the first entry */
        size_t needed = name_len + (pos > 0 ? 1 : 0);
        if (pos + needed > STORAGE_MAX_LS_LEN) {
            break; /* listing would overflow the reply - stop here */
        }
        if (pos > 0) {
            listing[pos++] = ' ';
        }
        memcpy(&listing[pos], files[i].name, name_len);
        pos += name_len;
    }

    seL4_SetMR(0, (seL4_Word) pos);
    for (size_t i = 0; i < pos; i++) {
        seL4_SetMR(1 + i, (seL4_Word) listing[i]);
    }
}

static void handle_cat(seL4_Word req_len)
{
    seL4_Word name_len = seL4_GetMR(1);
    if (req_len < 2 || name_len > STORAGE_MAX_NAME_LEN || req_len < 2 + name_len) {
        seL4_SetMR(0, (seL4_Word) -1);
        return;
    }

    char name[STORAGE_MAX_NAME_LEN + 1];
    for (seL4_Word i = 0; i < name_len; i++) {
        name[i] = (char) seL4_GetMR(2 + i);
    }
    name[name_len] = '\0';

    stored_file_t *f = find_file(name, name_len);
    if (f == NULL) {
        seL4_SetMR(0, (seL4_Word) -1);
        return;
    }

    seL4_SetMR(0, f->content_len);
    for (seL4_Word i = 0; i < f->content_len; i++) {
        seL4_SetMR(1 + i, (seL4_Word) f->content[i]);
    }
}

static void handle_write(seL4_Word req_len)
{
    seL4_Word name_len = seL4_GetMR(1);
    if (name_len == 0 || name_len > STORAGE_MAX_NAME_LEN) {
        seL4_SetMR(0, (seL4_Word) -1);
        return;
    }

    char name[STORAGE_MAX_NAME_LEN + 1];
    for (seL4_Word i = 0; i < name_len; i++) {
        name[i] = (char) seL4_GetMR(2 + i);
    }
    name[name_len] = '\0';

    seL4_Word content_len = seL4_GetMR(2 + name_len);
    if (req_len < 3 + name_len || content_len > STORAGE_MAX_CONTENT_LEN ||
        req_len < 3 + name_len + content_len) {
        seL4_SetMR(0, (seL4_Word) -1);
        return;
    }

    stored_file_t *f = find_file(name, name_len);
    if (f == NULL) {
        f = find_free_slot();
        if (f == NULL) {
            seL4_SetMR(0, (seL4_Word) -1); /* storage full */
            return;
        }
        f->in_use = 1;
        memcpy(f->name, name, name_len);
        f->name[name_len] = '\0';
    }

    for (seL4_Word i = 0; i < content_len; i++) {
        f->content[i] = (char) seL4_GetMR(3 + name_len + i);
    }
    f->content[content_len] = '\0';
    f->content_len = content_len;

    seL4_SetMR(0, 0);
}

static void handle_rm(seL4_Word req_len)
{
    seL4_Word name_len = seL4_GetMR(1);
    if (req_len < 2 || name_len == 0 || name_len > STORAGE_MAX_NAME_LEN ||
        req_len < 2 + name_len) {
        seL4_SetMR(0, (seL4_Word) -1);
        return;
    }

    char name[STORAGE_MAX_NAME_LEN + 1];
    for (seL4_Word i = 0; i < name_len; i++) {
        name[i] = (char) seL4_GetMR(2 + i);
    }
    name[name_len] = '\0';

    stored_file_t *f = find_file(name, name_len);
    if (f == NULL) {
        seL4_SetMR(0, (seL4_Word) -1);
        return;
    }
    memset(f, 0, sizeof(*f)); /* frees the slot and wipes the old content */
    seL4_SetMR(0, 0);
}

int main(int argc, char *argv[])
{
    if (argc < 2) {
        seL4_DebugPutString("capguard-storage: ERROR - no endpoint slot passed\n");
        return -1;
    }

    seL4_CPtr endpoint = (seL4_CPtr) strtoul(argv[1], NULL, 10);

    seL4_Word sender_badge;
    seL4_MessageInfo_t request_tag = seL4_Recv(endpoint, &sender_badge);

    while (1) {
        seL4_Word req_type = seL4_GetMR(0);
        seL4_Word req_len = seL4_MessageInfo_get_length(request_tag);
        seL4_Word reply_len = 1;

        if (sender_badge != CAPGUARD_BADGE_SHELL || req_len < 1) {
            seL4_SetMR(0, (seL4_Word) -1); /* unknown client or empty request */
        } else if (req_type == STORAGE_REQ_LS) {
            handle_ls();
            reply_len = 1 + seL4_GetMR(0);
        } else if (req_type == STORAGE_REQ_CAT) {
            handle_cat(req_len);
            reply_len = (seL4_GetMR(0) == (seL4_Word) -1) ? 1 : 1 + seL4_GetMR(0);
        } else if (req_type == STORAGE_REQ_WRITE) {
            handle_write(req_len);
            reply_len = 1;
        } else if (req_type == STORAGE_REQ_RM) {
            handle_rm(req_len);
            reply_len = 1;
        } else {
            seL4_SetMR(0, (seL4_Word) -1);
            reply_len = 1;
        }

        seL4_MessageInfo_t reply_tag = seL4_MessageInfo_new(0, 0, 0, reply_len);
        request_tag = seL4_ReplyRecv(endpoint, reply_tag, &sender_badge);
    }

    return 0;
}
