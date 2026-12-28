/* Colibri Lite -- users: several people on one device.

   Every user has a name, a password (or none), rights and folders of their
   own: /users/<name>/documents and /downloads. A program always
   opens "/documents" -- the kernel turns that into the folder of whoever is
   signed in (users_translate), so no program has to know about users.

   Rights (C_RIGHT_...):
     sudo   may use sudo: change the system, manage
            users. Their password is what sudo, the emergency console and
            the reset ask for.
     login  may sign in (off = the account is switched off, its files stay).
   There is always at least one user with both, so the PC can never be
   locked away from everyone.

   Other users' folders: only with sudo (an administrator may look in).

   Stored in /system/users.key: per user the name, the rights and the
   fingerprint of the password (sudo.c) -- never the password itself.
   Older sticks had one password in /system/sudo.key: it becomes the first
   user, and the files in /documents and /downloads move into that
   user's folders. */
#include "kernel.h"

#define USERS_FILE "/system/users.key"
#define OLD_KEY_FILE "/system/sudo.key"
#define MAX_USERS 8

typedef struct {
    char name[32];
    u32 rights;
    u32 has_pw;
    u8 pad[8];
    u8 salt[16], fp[32];
} UserRec;                                  /* 96 bytes each in the file */

#define PW_ARGON2 2                         /* UserRec.pad[0]: the fingerprint is Argon2id (else old SHA-256) */
static UserRec users[MAX_USERS];
static int user_n;
static int cur_user = -1;                   /* signed in; -1 = no users yet (setup) */
static const char *own_folders[] = {"documents", "downloads"};
#define OWN_FOLDERS 2


static void users_save(void) {
    Node *n = node_find(USERS_FILE);
    if (!n) n = node_create(USERS_FILE, 0);
    if (!n) return;
    node_truncate(n, 0);
    node_write(n, 0, (const u8 *)users, (u64)user_n * sizeof(UserRec));
    files_changed(n);
    if (fat_on) fat_flush();                    /* accounts: on the stick at once, not a minute later */
}

/* /users/<name>/documents ... exist */
static void make_folders(int i) {
    char p[96];
    if (!node_find("/users")) node_create("/users", 1);
    format(p, sizeof(p), "/users/%s", users[i].name);
    if (!node_find(p)) node_create(p, 1);
    for (int k = 0; k < OWN_FOLDERS; k++) {
        format(p, sizeof(p), "/users/%s/%s", users[i].name, own_folders[k]);
        if (!node_find(p)) node_create(p, 1);
    }
}

/* What is still in the shared /documents (from before there were users, or
   from the setup) moves into the signed-in user's folder. */
static void move_loose_files(void) {
    char to[192];
    if (cur_user < 0) return;
    for (int k = 0; k < OWN_FOLDERS; k++) {
        char from[32];
        Node *d;
        format(from, sizeof(from), "/%s", own_folders[k]);
        d = node_find(from);
        while (d && d->child) {
            Node *c = d->child;
            format(to, sizeof(to), "/users/%s/%s/%s", users[cur_user].name, own_folders[k], c->name);
            if (node_find(to) || node_rename(c, to) < 0) break;         /* there already: leave it */
        }
    }
}

static void set_current(int i) {
    cur_user = i;
    if (i < 0) return;
    prefs_set_int("system.last_user", C_PREF_INT, i);
    prefs_set("system.user_name", C_PREF_TEXT, users[i].name, (int)strlen(users[i].name) + 1);
}

static int add_record(const char *name, u32 rights) {
    if (user_n >= MAX_USERS) return -1;
    memset(&users[user_n], 0, sizeof(UserRec));
    format(users[user_n].name, sizeof(users[user_n].name), "%s", name);
    users[user_n].rights = rights;
    return user_n++;
}

static void first_user_name(char *out, int max) {
    int type;
    if (prefs_get("system.user_name", &type, out, max) < 0 || type != C_PREF_TEXT || !out[0]) format(out, max, "Colibri");
    for (char *c = out; *c; c++) if (*c == '/' || *c == '\\' || *c == ':') *c = '_';   /* a folder name */
}

/* After the setup (or on a stick from before users existed): the first user. */
void users_ensure(void) {
    char name[32];
    Node *old;
    if (user_n || !prefs_get_int("system.setup_done", 0) || nls_locked()) return;   /* locked: no new account */
    /* only to carry an old stick's password over -- never an account without one (S1: the
       accounts file deleted, the owners opened the vault: that must not give sudo away) */
    if (!(old = node_find_trusted(OLD_KEY_FILE)) || old->size != 48 || vault_lost(USERS_FILE) || vault_requires(USERS_FILE)) return;
    first_user_name(name, sizeof(name));
    add_record(name, C_RIGHT_SUDO | C_RIGHT_LOGIN);
    memcpy(users[0].salt, old->data, 16);                  /* the old password stays the same */
    memcpy(users[0].fp, old->data + 16, 32);
    users[0].has_pw = 1;
    node_delete(old);
    users_save();
    make_folders(0);
    set_current(0);
    move_loose_files();
    klog("Users: first user \"%s\" made", name);
}

void users_init(void) {
    Node *n = node_find_trusted(USERS_FILE);
    int last;
    user_n = 0;
    if (n && n->size >= sizeof(UserRec)) {
        user_n = (int)(n->size / sizeof(UserRec));
        if (user_n > MAX_USERS) user_n = MAX_USERS;
        memcpy(users, n->data, (u64)user_n * sizeof(UserRec));
        for (int i = 0; i < user_n; i++) users[i].name[31] = 0;
        vault_require(USERS_FILE);              /* from now on it may never go missing (also older sticks) */
    }
    if (!user_n) {
        Node *old = node_find_trusted(OLD_KEY_FILE);
        if (old && old->size == 48 && !prefs_get_int("system.setup_done", 0)) prefs_set_int("system.setup_done", C_PREF_INT, 1);
        users_ensure();
        if (!user_n) return;
    }
    for (int i = 0; i < user_n; i++) make_folders(i);
    last = (int)prefs_get_int("system.last_user", 0);
    if (last < 0 || last >= user_n || !(users[last].rights & C_RIGHT_LOGIN)) last = 0;
    set_current(last);
    move_loose_files();
    klog("Users: %d, signed in: %s", user_n, users[cur_user].name);
}

int users_count(void) { return user_n; }
int users_current(void) { return cur_user; }
const char *users_name(int i) { return i >= 0 && i < user_n ? users[i].name : "nobody"; }
u32 users_rights(int i) { return i >= 0 && i < user_n ? users[i].rights : 0; }
int users_has_pw(int i) { return i >= 0 && i < user_n && users[i].has_pw; }
int users_find(const char *name) {
    for (int i = 0; i < user_n; i++) if (same_name(users[i].name, name)) return i;
    return -1;
}

/* Is there any password that protects sudo? (no = everything is open, like before a password was set) */
int users_sudo_protected(void) {
    for (int i = 0; i < user_n; i++) if ((users[i].rights & C_RIGHT_SUDO) && users[i].has_pw) return 1;
    return 0;
}

static void set_pw(int i, const char *pw);
static int pw_matches(int i, const char *pw) {
    u8 fp[32];
    int ok;
    if (!users[i].has_pw) return 0;
    if (users[i].pad[0] == PW_ARGON2) { if (pw_argon2(users[i].salt, pw, fp) < 0) return 0; }
    else pw_fingerprint(users[i].salt, pw, fp);
    ok = crypto_verify32(fp, users[i].fp) == 0;      /* the same time for every answer */
    crypto_wipe(fp, sizeof(fp));
    if (ok && users[i].pad[0] != PW_ARGON2) {        /* an old account (SHA-256): made as strong as new ones */
        set_pw(i, pw);
        klog("Users: %s's password now kept the stronger way (Argon2)", users[i].name);
    }
    return ok;
}

/* sudo: the password of the signed-in user, if they may use sudo -- or of
   any other user who may (like an administrator typing theirs) */
int users_sudo_password(int me, const char *pw) {
    if (me < 0) me = cur_user;
    if (me >= 0 && me < user_n && (users[me].rights & C_RIGHT_SUDO) && pw_matches(me, pw)) return 1;
    for (int i = 0; i < user_n; i++) if (i != me && (users[i].rights & C_RIGHT_SUDO) && pw_matches(i, pw)) return 1;
    return 0;
}

int users_login_password(int i, const char *pw) {
    if (i < 0 || i >= user_n) return 0;
    if (!users[i].has_pw) return 1;
    return pw_matches(i, pw);
}

static void set_pw(int i, const char *pw) {
    u8 salt[16], fp[32];
    if (!pw || !pw[0]) { users[i].has_pw = 0; memset(users[i].fp, 0, 32); users_save(); return; }
    random_bytes(salt, 16);
    if (pw_argon2(salt, pw, fp) < 0) { klog("Users: password for %s NOT changed (no memory)", users[i].name); return; }
    memcpy(users[i].salt, salt, 16);
    memcpy(users[i].fp, fp, 32);
    crypto_wipe(fp, sizeof(fp));
    users[i].pad[0] = PW_ARGON2;
    users[i].has_pw = 1;
    users_save();
    klog("Users: new password for %s", users[i].name);
}

/* the signed-in user's own password (the setup: the first user is made here) */
void users_set_own_password(int me, const char *pw) {
    if (!user_n) {
        char name[32];
        first_user_name(name, sizeof(name));
        add_record(name, C_RIGHT_SUDO | C_RIGHT_LOGIN);
        make_folders(0);
        set_current(0);
        move_loose_files();          /* what lay in /documents before (e.g. apps put on the stick) is theirs now */
    }
    if (cur_user < 0) set_current(0);
    set_pw(me >= 0 && me < user_n ? me : cur_user, pw);
}

static int valid_name(const char *n) {
    int l = (int)strlen(n);
    if (l < 1 || l > 24) return 0;
    for (int i = 0; i < l; i++) {
        char c = n[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == ' '))
            return 0;
    }
    return n[0] != ' ' && n[l - 1] != ' ';
}

/* how many users may sign in and use sudo -- one of them must always stay */
static int keepers(int leave_out) {
    int k = 0;
    for (int i = 0; i < user_n; i++)
        if (i != leave_out && (users[i].rights & (C_RIGHT_SUDO | C_RIGHT_LOGIN)) == (C_RIGHT_SUDO | C_RIGHT_LOGIN)) k++;
    return k;
}

i64 users_add(const char *name, const char *pw, u32 rights) {
    int i;
    users_ensure();
    if (!valid_name(name)) return -C_EINVAL;
    if (users_find(name) >= 0) return -C_EEXIST;
    if (pw && pw[0] && strlen(pw) < PW_MIN) return -C_EINVAL;
    if ((i = add_record(name, rights & (C_RIGHT_SUDO | C_RIGHT_LOGIN))) < 0) return -C_ENOSPC;
    make_folders(i);
    if (pw && pw[0]) set_pw(i, pw);
    else users_save();
    klog("Users: %s added (%s)", name, (rights & C_RIGHT_SUDO) ? "may use sudo" : "no sudo");
    return 0;
}

static void remove_tree(Node *d) {
    while (d->child) {
        Node *c = d->child;
        if (c->is_dir) remove_tree(c);
        if (node_delete(c) < 0) return;
    }
}

i64 users_delete(const char *name, int files_too) {
    int i = users_find(name);
    char p[96];
    if (i < 0) return -C_ENOENT;
    if (i == cur_user) return -C_EBUSY;                         /* not the one who is signed in */
    if (!keepers(i)) return -C_EPERM;                           /* the last one who may sign in and use sudo */
    format(p, sizeof(p), "/users/%s", users[i].name);
    if (files_too) {
        Node *d = node_find(p);
        if (d) { remove_tree(d); node_delete(d); }
    }
    klog("Users: %s deleted%s", users[i].name, files_too ? " with all files" : " (files kept)");
    for (int k = i; k < user_n - 1; k++) users[k] = users[k + 1];
    user_n--;
    if (cur_user > i) cur_user--;
    prefs_set_int("system.last_user", C_PREF_INT, cur_user);
    users_save();
    return 0;
}

i64 users_set_rights(const char *name, u32 rights) {
    int i = users_find(name);
    u32 old;
    if (i < 0) return -C_ENOENT;
    old = users[i].rights;
    users[i].rights = rights & (C_RIGHT_SUDO | C_RIGHT_LOGIN);
    if (!keepers(-1)) { users[i].rights = old; return -C_EPERM; }
    if (i == cur_user && !(users[i].rights & C_RIGHT_LOGIN)) { users[i].rights = old; return -C_EBUSY; }
    users_save();
    klog("Users: rights of %s: sudo %s, sign in %s", users[i].name, (rights & C_RIGHT_SUDO) ? "yes" : "no",
         (rights & C_RIGHT_LOGIN) ? "yes" : "no");
    return 0;
}

i64 users_set_password(const char *name, const char *pw) {
    int i = users_find(name);
    if (i < 0) return -C_ENOENT;
    if (pw && pw[0] && strlen(pw) < PW_MIN) return -C_EINVAL;
    if (!(pw && pw[0]) && (users[i].rights & C_RIGHT_SUDO) && keepers(-1) <= 1 && users[i].has_pw) return -C_EPERM;  /* the last protecting one */
    set_pw(i, pw);
    return 0;
}

/* "/documents/x" -> "/users/<user>/documents/x" (also /downloads) */
void users_translate(char *path, int max, int user) {
    char t[400];
    if (user < 0 || user >= user_n) return;
    for (int k = 0; k < OWN_FOLDERS; k++) {
        int l = (int)strlen(own_folders[k]);
        if (path[0] == '/' && !memcmp(path + 1, own_folders[k], l) && (path[l + 1] == 0 || path[l + 1] == '/')) {
            format(t, sizeof(t), "/users/%s%s", users[user].name, path);
            format(path, max, "%s", t);
            return;
        }
    }
}

/* Another user's folder: only with sudo. 1 = not allowed */
int users_denied(const char *path, int sudo, int user) {
    char who[32];
    int n = 0;
    if (sudo || user < 0 || user >= user_n) return 0;
    if (!(path[0] == '/' && lower(path[1]) == 'u' && lower(path[2]) == 's' && lower(path[3]) == 'e' &&
          lower(path[4]) == 'r' && lower(path[5]) == 's' && path[6] == '/'))
        return 0;
    path += 7;
    while (path[n] && path[n] != '/' && n < 31) { who[n] = path[n]; n++; }
    who[n] = 0;
    return n && !same_name(who, users[user].name);
}

/* SYS_USERS: the list for the Settings and the commands */
i64 users_list(CUser *out, int max, int me) {
    int n = user_n < max ? user_n : max;
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(CUser));
        format(out[i].name, sizeof(out[i].name), "%s", users[i].name);
        out[i].rights = users[i].rights;
        out[i].has_password = (int)users[i].has_pw;
        out[i].current = i == (me >= 0 ? me : cur_user);   /* "who am I": the asking program's user */
    }
    return user_n;
}

/* --- Signing in on the console (Colibri Lite) -------------------------------
   Only /system/bin/login calls these (process.c checks that). Nobody is
   signed in until a name and its password match. */
static int signed_in;
int users_signed_in(void) { return signed_in; }

i64 users_sign_in(const char *name, const char *pw) {
    int i = users_find(name), r;
    if (sudo_locked_out()) return -C_EACCES;
    if (sudo_wait_seconds()) return sudo_wait_seconds();
    if (i < 0 || !(users[i].rights & C_RIGHT_LOGIN) || !users[i].has_pw) {
        u8 fp[32], salt[16] = {0};
        pw_argon2(salt, pw, fp);                      /* the same time as a real check: no hint which names exist */
        sudo_note_wrong();
        return -C_EPERM;
    }
    r = sudo_check_user(i, pw);
    if (r == -1) return sudo_wait_seconds() ? sudo_wait_seconds() : 2;
    if (r == -2) return -C_EACCES;
    if (r != 1) return -C_EPERM;
    set_current(i);
    signed_in = 1;
    klog("Users: %s signed in", users[i].name);
    return 0;
}

/* A sign-in from outside (SSH): the same checks and the same count of wrong
   passwords as at the device -- but nobody is signed in here by it. -> the user, or <0 */
int users_remote_check(const char *name, const char *pw) {
    int i = users_find(name), r;
    if (sudo_locked_out()) return -C_EACCES;
    if (sudo_wait_seconds()) return -C_EAGAIN;
    if (i < 0 || !(users[i].rights & C_RIGHT_LOGIN) || !users[i].has_pw) {
        u8 fp[32], salt[16] = {0};
        pw_argon2(salt, pw, fp);
        sudo_note_wrong();
        return -C_EPERM;
    }
    r = sudo_check_user(i, pw);
    if (r == -1) return -C_EAGAIN;
    if (r == -2) return -C_EACCES;
    return r == 1 ? i : -C_EPERM;
}
/* the user of this name, if they may sign in at all (the key was checked by sshd) */
int users_may_sign_in(const char *name) {
    int i = users_find(name);
    return i >= 0 && (users[i].rights & C_RIGHT_LOGIN) ? i : -C_EPERM;
}

void users_sign_out(void) {
    if (signed_in) klog("Users: %s signed out", users_name(cur_user));
    signed_in = 0;
    fat_flush();
}

/* the first start: the first account, with sudo, and signed in.
   by_owners: made over the control line (ctl send ... "users first NAME PASSWORD") -- the only
   way after the owners opened a vault whose accounts file was gone; nobody is signed in then. */
i64 users_first(const char *name, const char *pw, int by_owners) {
    if (user_n) return -C_EEXIST;
    if (vault_lost(USERS_FILE) && !by_owners) return -C_EACCES;
    if (by_owners && !vault_lost(USERS_FILE)) return -C_EPERM;
    if (vault_requires(USERS_FILE)) {             /* there were accounts: the file was deleted, not a new device */
        nls_lock("the accounts file is missing -- someone wants to start over");
        return -C_EPERM;
    }
    if (!valid_name(name)) return -C_EINVAL;
    if (!pw || strlen(pw) < PW_MIN) return -C_EINVAL;
    add_record(name, C_RIGHT_SUDO | C_RIGHT_LOGIN);
    make_folders(0);
    set_pw(0, pw);
    if (!users[0].has_pw) { user_n = 0; return -C_ENOMEM; }
    set_current(0);
    move_loose_files();
    prefs_set_int("system.setup_done", C_PREF_INT, 1);
    signed_in = !by_owners;
    vault_require(USERS_FILE);
    if (by_owners) vault_lost_done(USERS_FILE);
    fat_flush();
    klog("Users: first account \"%s\" made%s", name, by_owners ? " by the owners (control line)" : "");
    return 0;
}

