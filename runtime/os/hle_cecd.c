// SM3DL-nx: the StreetPass service (cecd:u) as files on the host. Nothing is ever exchanged with
// other consoles; this only keeps the game's StreetPass box (what it writes when you choose
// Activate) so that it finds it again at the next start instead of asking again.
//
// Layout follows the console's /CEC folder (3dbrew "CECD Services", "StreetPass"), kept in
// msr_save_dir + "_cec": MBoxList____ and, per box (the title id's low word, 8 hex digits),
// MBoxInfo____, MBoxData.NNN, InBox___/BoxInfo_____, OutBox__/BoxInfo_____ and
// OutBox__/OBIndex_____. The code is ours.
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir_(p) _mkdir(p)
#else
#include <unistd.h>
#define mkdir_(p) mkdir(p, 0777)
#endif
#include "hle.h"
#include "msr_log.h"
#include "msr_mem.h"

extern char msr_save_dir[512];

// result for a box file or folder that is not there (status level, summary not found, module
// CEC, description no data)
#define CEC_NOT_FOUND 0xC8810BF1u

enum { PATH_MBOX_LIST = 1, PATH_MBOX_INFO, PATH_INBOX_INFO, PATH_OUTBOX_INFO, PATH_OUTBOX_INDEX,
       PATH_INBOX_MSG, PATH_OUTBOX_MSG, PATH_ROOT_DIR = 10, PATH_MBOX_DIR, PATH_INBOX_DIR, PATH_OUTBOX_DIR,
       PATH_MBOX_DATA = 100 };
enum { OPEN_READ = 2, OPEN_WRITE = 4, OPEN_CREATE = 8 };

static struct { u32 id, type, option; char path[600]; int is_dir; } g_cur;
static u32 g_info_event, g_state_event;

// Host path for a path type of box `id`; returns 1 for a folder, 0 for a file, -1 unknown.
static int cec_path(u32 id, u32 type, char* out, int n) {
    char root[560];
    snprintf(root, sizeof root, "%s_cec", msr_save_dir);
    switch (type) {
    case PATH_MBOX_LIST:    snprintf(out, n, "%s/MBoxList____", root); return 0;
    case PATH_MBOX_INFO:    snprintf(out, n, "%s/%08x/MBoxInfo____", root, id); return 0;
    case PATH_INBOX_INFO:   snprintf(out, n, "%s/%08x/InBox___/BoxInfo_____", root, id); return 0;
    case PATH_OUTBOX_INFO:  snprintf(out, n, "%s/%08x/OutBox__/BoxInfo_____", root, id); return 0;
    case PATH_OUTBOX_INDEX: snprintf(out, n, "%s/%08x/OutBox__/OBIndex_____", root, id); return 0;
    case PATH_ROOT_DIR:     snprintf(out, n, "%s", root); return 1;
    case PATH_MBOX_DIR:     snprintf(out, n, "%s/%08x", root, id); return 1;
    case PATH_INBOX_DIR:    snprintf(out, n, "%s/%08x/InBox___", root, id); return 1;
    case PATH_OUTBOX_DIR:   snprintf(out, n, "%s/%08x/OutBox__", root, id); return 1;
    }
    if (type > PATH_MBOX_DATA && type < PATH_MBOX_DATA + 100) {
        snprintf(out, n, "%s/%08x/MBoxData.%03u", root, id, type - PATH_MBOX_DATA);
        return 0;
    }
    return -1;
}
static void msg_path(u32 id, int outbox, u32 msg_addr, u32 msg_size, char* out, int n) {
    char hex[40] = {0};
    for (u32 k = 0; k < msg_size && k < 8; k++) snprintf(hex + 2 * k, 3, "%02x", rd8(msg_addr + k));
    snprintf(out, n, "%s_cec/%08x/%s/_%s", msr_save_dir, id, outbox ? "OutBox__" : "InBox___", hex);
}
static int is_dir(const char* p) { struct stat st; return !stat(p, &st) && S_ISDIR(st.st_mode); }
static long file_size(const char* p) { struct stat st; return stat(p, &st) || S_ISDIR(st.st_mode) ? -1 : (long)st.st_size; }
static void make_dirs(const char* p) {   // every folder on the way to p, p included
    char t[600];
    snprintf(t, sizeof t, "%s", p);
    for (char* s = t + 1; *s; s++)
        if (*s == '/' && s[-1] != ':') { *s = 0; if (!is_dir(t)) mkdir_(t); *s = '/'; }
    if (!is_dir(t)) mkdir_(t);
}
static void parent_dirs(const char* file) {
    char t[600];
    snprintf(t, sizeof t, "%s", file);
    char* s = strrchr(t, '/');
    if (s) { *s = 0; make_dirs(t); }
}
static void remove_tree(const char* p) {
    if (!is_dir(p)) { remove(p); return; }
    DIR* d = opendir(p);
    if (d) {
        struct dirent* e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char c[700];
            snprintf(c, sizeof c, "%s/%s", p, e->d_name);
            remove_tree(c);
        }
        closedir(d);
    }
    rmdir(p);
}
static u32 read_into(const char* p, u32 dst, u32 size) {
    FILE* f = fopen(p, "rb");
    if (!f) return 0;
    u32 n = 0;
    u8 buf[4096];
    while (n < size) {
        size_t want = size - n < sizeof buf ? size - n : sizeof buf;
        size_t got = fread(buf, 1, want, f);
        for (size_t k = 0; k < got; k++) wr8(dst + n + (u32)k, buf[k]);
        n += (u32)got;
        if (got < want) break;
    }
    fclose(f);
    return n;
}
static int is_dir(const char* p);
// Every box folder under the CEC root gets its name ("%08x" of its id) in the list; 24 at most.
static void list_add_existing(const char* list) {
    u8 b[0x18C] = {0};
    FILE* f = fopen(list, "rb");
    if (f) { fread(b, 1, sizeof b, f); fclose(f); }
    b[0] = b[1] = 0x68; b[4] = 1;
    u32 num = b[8] | b[9] << 8 | b[10] << 16 | (u32)b[11] << 24;
    if (num > 24) num = 24;
    char root[560];
    snprintf(root, sizeof root, "%s_cec", msr_save_dir);
    DIR* d = opendir(root);
    if (!d) return;
    struct dirent* e;
    int changed = 0;
    while ((e = readdir(d))) {
        char full[700];
        snprintf(full, sizeof full, "%s/%s", root, e->d_name);
        if (strlen(e->d_name) != 8 || !is_dir(full)) continue;
        int have = 0;
        for (u32 k = 0; k < num; k++) if (!memcmp(b + 12 + 16 * k, e->d_name, 8)) have = 1;
        if (have || num >= 24) continue;
        memset(b + 12 + 16 * num, 0, 16);
        memcpy(b + 12 + 16 * num, e->d_name, 8);
        num++;
        changed = 1;
    }
    closedir(d);
    if (!changed) return;
    b[8] = (u8)num; b[9] = b[10] = b[11] = 0;
    f = fopen(list, "wb");
    if (f) { fwrite(b, 1, sizeof b, f); fclose(f); }
    msr_log("cecd: box list has %u boxes", num);
}

// The box list is the service's: what is written gets its header (magic "hh", version 1), as the
// console's cecd does; the game then finds its own box name in it.
static int g_write_type;
static int write_from(const char* p, u32 src, u32 size) {
    parent_dirs(p);
    FILE* f = fopen(p, "wb");
    if (!f) return 0;
    u8 buf[4096];
    for (u32 n = 0; n < size;) {
        u32 c = size - n < sizeof buf ? size - n : (u32)sizeof buf;
        for (u32 k = 0; k < c; k++) buf[k] = rd8(src + n + k);
        if (n == 0 && g_write_type == PATH_MBOX_LIST && c >= 12) {
            buf[0] = 0x68; buf[1] = 0x68; buf[2] = buf[3] = 0;
            buf[4] = 1; buf[5] = buf[6] = buf[7] = 0;
        }
        if (n == 0 && (g_write_type == PATH_INBOX_INFO || g_write_type == PATH_OUTBOX_INFO) && c >= 8) {
            buf[0] = buf[1] = 0x62;   // box info: magic "bb" and its own size, as cecd keeps them
            buf[4] = (u8)size; buf[5] = (u8)(size >> 8); buf[6] = (u8)(size >> 16); buf[7] = (u8)(size >> 24);
        }
        fwrite(buf, 1, c, f);
        n += c;
    }
    fclose(f);
    if (g_write_type == PATH_MBOX_LIST) list_add_existing(p);
    return 1;
}

// Open: the session's current file or folder; the reply's word is its size.
static u32 cec_open(u32 id, u32 type, u32 option, u32* size) {
    g_cur.id = id; g_cur.type = type; g_cur.option = option;
    int dir = cec_path(id, type, g_cur.path, sizeof g_cur.path);
    g_cur.is_dir = dir == 1;
    *size = 0;
    if (dir < 0) return CEC_NOT_FOUND;
    if (dir == 1) {
        if (!is_dir(g_cur.path)) {
            if (!(option & OPEN_CREATE)) return CEC_NOT_FOUND;
            make_dirs(g_cur.path);
            if (type == PATH_MBOX_DIR) {
                char list[600];
                cec_path(id, PATH_MBOX_LIST, list, sizeof list);
                list_add_existing(list);
            }
        }
        return 0;
    }
    long n = file_size(g_cur.path);
    if (n < 0 && type == PATH_OUTBOX_INDEX) {   // the console makes the outbox's index with the outbox: magic "gg", no messages
        char dir[600];
        cec_path(id, PATH_OUTBOX_DIR, dir, sizeof dir);
        FILE* f = is_dir(dir) ? fopen(g_cur.path, "wb") : 0;
        if (f) {
            static const u8 empty[8] = {0x67, 0x67, 0, 0, 0, 0, 0, 0};
            fwrite(empty, 1, sizeof empty, f);
            fclose(f);
            n = sizeof empty;
        }
    }
    if (n < 0) return (option & (OPEN_WRITE | OPEN_CREATE)) ? 0 : CEC_NOT_FOUND;
    *size = (u32)n;
    return 0;
}

int svc_cecd(Ipc* q) {
    switch (q->cmd) {
    case 0x0001: {  // Open(box id, path type, option, pid) -> size
        u32 size, r = cec_open(ipc_get(q, 1), ipc_get(q, 2), ipc_get(q, 3), &size);
        msr_log("cecd: open %08X type %u option %X -> %08X, %u bytes", ipc_get(q, 1), ipc_get(q, 2), ipc_get(q, 3), r, size);
        if (r) { ipc_error(q, r); return 1; }
        u32 w[1] = {size};
        ipc_reply(q, w, 1);
        return 1;
    }
    case 0x0002: {  // Read(size, buffer) -> bytes read
        u32 size = ipc_get(q, 1), desc = ipc_get(q, 2), addr = ipc_get(q, 3);
        u32 n = g_cur.is_dir ? 0 : read_into(g_cur.path, addr, size);
        ipc_set(q, 0, IPC_HDR(0x0002, 2, 2));
        ipc_set(q, 1, 0); ipc_set(q, 2, n); ipc_set(q, 3, desc); ipc_set(q, 4, addr);
        return 1;
    }
    case 0x0005: {  // Write(size, buffer): the current file's whole contents
        u32 size = ipc_get(q, 1), desc = ipc_get(q, 2), addr = ipc_get(q, 3);
        g_write_type = (int)g_cur.type;
        if (!g_cur.is_dir && g_cur.path[0]) write_from(g_cur.path, addr, size);
        g_write_type = 0;
        msr_log("cecd: wrote %u bytes to box %08X type %u", size, g_cur.id, g_cur.type);
        ipc_set(q, 0, IPC_HDR(0x0005, 1, 2));
        ipc_set(q, 1, 0); ipc_set(q, 2, desc); ipc_set(q, 3, addr);
        return 1;
    }
    case 0x0003: case 0x0004: {  // ReadMessage(WithHMAC)(box id, outbox, id size, size, ..., message id, buffer)
        u32 id = ipc_get(q, 1), outbox = ipc_get(q, 2), msz = ipc_get(q, 3), size = ipc_get(q, 4);
        int hm = q->cmd == 0x0004;
        u32 mdesc = ipc_get(q, 5), maddr = ipc_get(q, 6);
        u32 bdesc = ipc_get(q, hm ? 9 : 7), baddr = ipc_get(q, hm ? 10 : 8);
        char p[700];
        msg_path(id, outbox, maddr, msz, p, sizeof p);
        u32 n = read_into(p, baddr, size);
        ipc_set(q, 0, IPC_HDR(q->cmd, 2, hm ? 6 : 4));
        ipc_set(q, 1, file_size(p) < 0 ? CEC_NOT_FOUND : 0); ipc_set(q, 2, n);
        ipc_set(q, 3, mdesc); ipc_set(q, 4, maddr);
        if (hm) { ipc_set(q, 5, ipc_get(q, 7)); ipc_set(q, 6, ipc_get(q, 8)); ipc_set(q, 7, bdesc); ipc_set(q, 8, baddr); }
        else { ipc_set(q, 5, bdesc); ipc_set(q, 6, baddr); }
        return 1;
    }
    case 0x0006: case 0x0007: {  // WriteMessage(WithHMAC)(box id, outbox, id size, size, ..., buffer, message id)
        u32 id = ipc_get(q, 1), outbox = ipc_get(q, 2), msz = ipc_get(q, 3), size = ipc_get(q, 4);
        int hm = q->cmd == 0x0007;
        u32 bdesc = ipc_get(q, 5), baddr = ipc_get(q, 6), mdesc = ipc_get(q, hm ? 9 : 7), maddr = ipc_get(q, hm ? 10 : 8);
        char p[700];
        msg_path(id, outbox, maddr, msz, p, sizeof p);
        write_from(p, baddr, size);
        ipc_set(q, 0, IPC_HDR(q->cmd, 1, hm ? 6 : 4));
        ipc_set(q, 1, 0); ipc_set(q, 2, bdesc); ipc_set(q, 3, baddr);
        if (hm) { ipc_set(q, 4, ipc_get(q, 7)); ipc_set(q, 5, ipc_get(q, 8)); ipc_set(q, 6, mdesc); ipc_set(q, 7, maddr); }
        else { ipc_set(q, 4, mdesc); ipc_set(q, 5, maddr); }
        return 1;
    }
    case 0x0008: {  // Delete(box id, path type, outbox, id size, message id)
        u32 id = ipc_get(q, 1), type = ipc_get(q, 2), outbox = ipc_get(q, 3), msz = ipc_get(q, 4);
        u32 desc = ipc_get(q, 5), addr = ipc_get(q, 6);
        char p[700];
        if (type == PATH_INBOX_MSG || type == PATH_OUTBOX_MSG) msg_path(id, outbox, addr, msz, p, sizeof p);
        else if (cec_path(id, type, p, sizeof p) < 0) p[0] = 0;
        if (p[0]) remove_tree(p);
        msr_log("cecd: delete box %08X type %u", id, type);
        ipc_set(q, 0, IPC_HDR(0x0008, 1, 2));
        ipc_set(q, 1, 0); ipc_set(q, 2, desc); ipc_set(q, 3, addr);
        return 1;
    }
    case 0x0009: {  // SetData(box id, size, option, buffer): nothing to keep
        u32 desc = ipc_get(q, 4), addr = ipc_get(q, 5);
        ipc_set(q, 0, IPC_HDR(0x0009, 1, 2));
        ipc_set(q, 1, 0); ipc_set(q, 2, desc); ipc_set(q, 3, addr);
        return 1;
    }
    case 0x000A: {  // ReadData(size, info type, param size, param, out): system settings StreetPass needs
        u32 size = ipc_get(q, 1), type = ipc_get(q, 2), pdesc = ipc_get(q, 4), paddr = ipc_get(q, 5), odesc = ipc_get(q, 6), oaddr = ipc_get(q, 7);
        for (u32 k = 0; k < size; k++) wr8(oaddr + k, 0);
        if (type == 1 && size >= 2) { wr8(oaddr, 0x7F); wr8(oaddr + 1, 0x7F); }   // user agreement version (cfg block D0000)
        if (type == 2 && size >= 1) wr8(oaddr, 1);                                  // user agreement accepted
        // type 3, parental controls: 0, none
        msr_log("cecd: read data type %u (%u bytes)", type, size);
        ipc_set(q, 0, IPC_HDR(0x000A, 1, 4));
        ipc_set(q, 1, 0); ipc_set(q, 2, pdesc); ipc_set(q, 3, paddr); ipc_set(q, 4, odesc); ipc_set(q, 5, oaddr);
        return 1;
    }
    case 0x000B: case 0x000C:  // Start, Stop
        ipc_reply(q, 0, 0);
        return 1;
    case 0x000E: {  // GetCecdState: idle
        u32 w[1] = {0};
        ipc_reply(q, w, 1);
        return 1;
    }
    case 0x000F: case 0x0010: {  // GetCecInfoEventHandle, GetChangeStateEventHandle
        u32* h = q->cmd == 0x000F ? &g_info_event : &g_state_event;
        if (!*h) *h = k_new(OBJ_EVENT, "cecd event");
        ipc_set(q, 0, IPC_HDR(q->cmd, 1, 2));
        ipc_set(q, 1, 0); ipc_set(q, 2, 0); ipc_set(q, 3, k_dup(*h));
        return 1;
    }
    case 0x0011: case 0x0012: {  // OpenAndWrite / OpenAndRead(size, box id, path type, option, pid, buffer)
        u32 size = ipc_get(q, 1), id = ipc_get(q, 2), type = ipc_get(q, 3), option = ipc_get(q, 4);
        u32 desc = ipc_get(q, 7), addr = ipc_get(q, 8), fsize;
        u32 r = cec_open(id, type, option | (q->cmd == 0x0011 ? OPEN_WRITE : 0), &fsize);
        u32 n = 0;
        if (!r && !g_cur.is_dir) {
            if (q->cmd == 0x0011) { g_write_type = (int)type; write_from(g_cur.path, addr, size); g_write_type = 0; }
            else n = read_into(g_cur.path, addr, size);
        }
        msr_log("cecd: open and %s box %08X type %u -> %08X", q->cmd == 0x0011 ? "write" : "read", id, type, r);
        if (q->cmd == 0x0011) {
            ipc_set(q, 0, IPC_HDR(0x0011, 1, 2));
            ipc_set(q, 1, r); ipc_set(q, 2, desc); ipc_set(q, 3, addr);
        } else {
            ipc_set(q, 0, IPC_HDR(0x0012, 2, 2));
            ipc_set(q, 1, r); ipc_set(q, 2, n); ipc_set(q, 3, desc); ipc_set(q, 4, addr);
        }
        return 1;
    }
    }
    return 0;
}
