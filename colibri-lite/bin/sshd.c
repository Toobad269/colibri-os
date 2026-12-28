/* sshd -- the SSH service: sign in to this device from another computer.

   The kernel starts it when the device starts, and again if it ends (a service, like netd).
   Settings: /system/ssh/sshd.conf (read again every 10 seconds):
       on yes|no            no: the port stays closed
       port 22
       password no|yes      no (the default): only keys. Wrong passwords count for the whole
                            device (lock times, the lockdown of the console) -- keys are safer.
   A user's keys: one "ssh-ed25519 AAAA... comment" line each in
       /users/NAME/documents/.ssh/authorized_keys   (for them: /documents/.ssh/authorized_keys)
   The device's own key is made on the first start: /system/ssh/host.key (only this service
   may read it), its public half in /system/ssh/host.pub -- compare its fingerprint
   (ssh-keygen -l /system/ssh/host.pub) with what the other computer shows the first time.

   What a signed-in person gets: the shell, as that user -- with that user's rights, never
   more (sudo asks for the password like at the device). No port forwarding, no agent, no X11.
   During a lockdown nobody signs in, and every session ends. */
#include "sshproto.h"
#include <sys/wait.h>
#include "common.h"

#define MAX_CONN     4
#define AUTH_SECONDS 60
#define HELLO_SECONDS 15                   /* versions and key exchange */
#define AUTH_TRIES   6
#define CONF         "/system/ssh/sshd.conf"

typedef struct {
    int on, port, password;
} Conf;

typedef struct {
    Ssh *s;
    int used, hello_done, authed, user, tries;
    char name[40];
    unsigned ip;
    long started;
    /* the one session (channel) */
    int ch_open, ch_peer, started_shell, pty;
    uint32_t peer_window, peer_max, my_used;
    int pid, fd_in, fd_out, fd_err, out_done, err_done, exited, code, closing;
    char line[1024]; int line_n, esc;
} Conn;

static Conn conns[MAX_CONN];
static Conf conf;
static uint8_t host_secret[64], host_pub[32];


static void read_conf(Conf *c) {
    FILE *f = fopen(CONF, "r");
    char line[200];
    c->on = 1; c->port = 22; c->password = 0;
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char k[32], v[64];
        if (line[0] == '#' || sscanf(line, "%31s %63s", k, v) != 2) continue;
        if (!strcmp(k, "on")) c->on = !strcmp(v, "yes");
        else if (!strcmp(k, "port") && atoi(v) > 0 && atoi(v) < 65536) c->port = atoi(v);
        else if (!strcmp(k, "password")) c->password = !strcmp(v, "yes");
    }
    fclose(f);
}

static void host_key(void) {
    char fp[64], line[200];
    FILE *f;
    mkdir("/system/ssh", 0755);
    if (!ssh_load_secret(SSH_HOST_KEY, host_secret, host_pub)) {
        if (!ssh_make_secret(SSH_HOST_KEY, 0, 0, 0) || !ssh_load_secret(SSH_HOST_KEY, host_secret, host_pub)) {
            fprintf(stderr, "SSH: cannot make the host key -- not starting\n");
            exit(1);
        }
        fprintf(stderr, "SSH: made this device's host key\n");
    }
    ssh_pub_line(host_pub, "colibri-host", line, sizeof(line));
    if ((f = fopen(SSH_HOST_PUB, "w"))) { fprintf(f, "%s\n", line); fclose(f); }
    ssh_fingerprint(host_pub, fp);
    fprintf(stderr, "SSH: host key %s\n", fp);
}


/* --- the person's program ---------------------------------------------------------------------- */
static void end_child(Conn *c) {
    if (c->pid > 0 && !c->exited) c_kill(c->pid);
    if (c->fd_in >= 0) close(c->fd_in);
    if (c->fd_out >= 0) close(c->fd_out);
    if (c->fd_err >= 0) close(c->fd_err);
    c->fd_in = c->fd_out = c->fd_err = -1;
}

static void drop(Conn *c, const char *why) {
    char ip[24];
    if (!c->used) return;
    c_ip_to(c->ip, ip);
    if (c->s) {
        if (why) ssh_disconnect(c->s, 11, why);
        c_tcp_close(c->s->h);
        ssh_free(c->s);
    }
    end_child(c);
    if (c->authed) fprintf(stderr, "SSH: %s from %s signed out\n", c->name, ip);
    memset(c, 0, sizeof(*c));
    c->fd_in = c->fd_out = c->fd_err = -1;
}

static int start_child(Conn *c, const char *cmd) {
    int in[2], out[2], err[2];
    char home[96];
    const char *argv[3] = {"/system/bin/sh", "-c", cmd};
    CSpawn sp;
    if (pipe(in) < 0 || pipe(out) < 0 || pipe(err) < 0) return -1;
    snprintf(home, sizeof(home), "/users/%s/documents", c->name);
    memset(&sp, 0, sizeof(sp));
    sp.path = argv[0];
    sp.argv = argv;
    sp.argc = cmd ? 3 : 1;
    sp.fd_in = in[0];
    sp.fd_out = out[1];
    sp.fd_err = c->pty ? out[1] : err[1];          /* a terminal shows both together */
    sp.cwd = home;
    if (c_remote_login(3, (long)c->user, 0) < 0) return -1;   /* the next start is this user's */
    c->pid = c_spawn_ex(&sp);
    close(in[0]); close(out[1]); close(err[1]);
    if (c->pid < 0) { close(in[1]); close(out[0]); close(err[0]); return -1; }
    c->fd_in = in[1]; c->fd_out = out[0]; c->fd_err = err[0];
    if (c->pty) { close(c->fd_err); c->fd_err = -1; c->err_done = 1; }
    fcntl(c->fd_in, F_SETFL, O_NONBLOCK);
    fcntl(c->fd_out, F_SETFL, O_NONBLOCK);
    if (c->fd_err >= 0) fcntl(c->fd_err, F_SETFL, O_NONBLOCK);
    return 0;
}

static void send_data(Conn *c, int ext, const uint8_t *p, int n) {
    SshOut o;
    so_start(&o, ext ? SSH_MSG_CHANNEL_EXTENDED_DATA : SSH_MSG_CHANNEL_DATA);
    so_u32(&o, (uint32_t)c->ch_peer);
    if (ext) so_u32(&o, 1);
    so_string(&o, p, n);
    ssh_send(c->s, &o);
    c->peer_window -= (uint32_t)n;
}
static void echo(Conn *c, const char *t) { send_data(c, 0, (const uint8_t *)t, (int)strlen(t)); }

/* what the person typed: with a terminal (pty) this service is the line editor, like the console */
static void typed(Conn *c, const uint8_t *p, int n) {
    if (c->fd_in < 0) return;
    if (!c->pty) { write(c->fd_in, p, (size_t)n); return; }
    for (int i = 0; i < n; i++) {
        uint8_t ch = p[i];
        if (c->esc) { if (c->esc == 1 && ch == '[') c->esc = 2; else if (c->esc == 1 || (ch >= 0x40 && ch <= 0x7e)) c->esc = 0; continue; }
        if (ch == 0x1b) { c->esc = 1; continue; }                        /* arrow keys and such: not yet */
        if (ch == '\r' || ch == '\n') {
            echo(c, "\r\n");
            c->line[c->line_n++] = '\n';
            write(c->fd_in, c->line, (size_t)c->line_n);
            c->line_n = 0;
        } else if (ch == 0x7f || ch == 0x08) {
            if (c->line_n) { c->line_n--; echo(c, "\b \b"); }
        } else if (ch == 0x03) {                                         /* Ctrl+C */
            echo(c, "^C\r\n");
            c->line_n = 0;
            if (c_remote_login(4, (long)c->pid, 0) <= 0) write(c->fd_in, "\n", 1);   /* nothing running: a new prompt */
        } else if (ch == 0x04) {                                         /* Ctrl+D on an empty line: the end */
            if (!c->line_n) { close(c->fd_in); c->fd_in = -1; }
        } else if (ch == 0x15) {                                         /* Ctrl+U: the line away */
            while (c->line_n) { c->line_n--; echo(c, "\b \b"); }
        } else if ((ch >= 0x20 || ch == '\t') && c->line_n < (int)sizeof(c->line) - 2) {
            c->line[c->line_n++] = (char)ch;
            send_data(c, 0, &ch, 1);
        }
    }
}

/* the program's output -> the other side, as far as its window allows */
static void pump(Conn *c, int *fd, int *done, int ext) {
    static uint8_t buf[SSH_CHUNK], crlf[SSH_CHUNK * 2];
    int room, n;
    if (*fd < 0 || *done) return;
    room = (int)(c->peer_window < c->peer_max ? c->peer_window : c->peer_max);
    if (room > SSH_CHUNK) room = SSH_CHUNK;
    if (c->pty) room /= 2;                              /* each \n may become \r\n */
    if (room < 1) return;
    n = (int)read(*fd, buf, (size_t)room);
    if (n == 0) { *done = 1; return; }
    if (n < 0) return;                                  /* nothing now */
    if (c->pty) {
        int m = 0;
        for (int i = 0; i < n; i++) { if (buf[i] == '\n') crlf[m++] = '\r'; crlf[m++] = buf[i]; }
        send_data(c, ext, crlf, m);
    } else send_data(c, ext, buf, n);
}

static void channel_reply(Conn *c, int want, int ok) {
    SshOut o;
    if (!want) return;
    so_start(&o, ok ? SSH_MSG_CHANNEL_SUCCESS : SSH_MSG_CHANNEL_FAILURE);
    so_u32(&o, (uint32_t)c->ch_peer);
    ssh_send(c->s, &o);
}

static void finish_channel(Conn *c) {
    SshOut o;
    if (c->closing) return;
    so_start(&o, SSH_MSG_CHANNEL_REQUEST);
    so_u32(&o, (uint32_t)c->ch_peer); so_cstr(&o, "exit-status"); so_u8(&o, 0); so_u32(&o, (uint32_t)c->code);
    ssh_send(c->s, &o);
    so_start(&o, SSH_MSG_CHANNEL_EOF); so_u32(&o, (uint32_t)c->ch_peer); ssh_send(c->s, &o);
    so_start(&o, SSH_MSG_CHANNEL_CLOSE); so_u32(&o, (uint32_t)c->ch_peer); ssh_send(c->s, &o);
    c->closing = 1;
}

/* --- signing in ---------------------------------------------------------------------------------- */
static int valid_name(const char *n) {
    if (!n[0] || strlen(n) > 24) return 0;
    for (; *n; n++) if (!((*n >= 'a' && *n <= 'z') || (*n >= 'A' && *n <= 'Z') || (*n >= '0' && *n <= '9') || *n == '-' || *n == '_' || *n == '.')) return 0;
    return 1;
}

/* is this key in the user's authorized_keys? */
static int key_allowed(const char *user, const uint8_t pub[32]) {
    char path[128], line[600];
    uint8_t k[32];
    FILE *f;
    int ok = 0;
    snprintf(path, sizeof(path), "/users/%s/documents/.ssh/authorized_keys", user);
    if (!(f = fopen(path, "r"))) return 0;
    while (!ok && fgets(line, sizeof(line), f))
        if (line[0] != '#' && ssh_parse_pub_line(line, k) && !crypto_verify32(k, pub)) ok = 1;
    fclose(f);
    return ok;
}

static void auth_fail(Conn *c) {
    SshOut o;
    so_start(&o, SSH_MSG_USERAUTH_FAILURE);
    so_cstr(&o, conf.password ? "publickey,password" : "publickey");
    so_u8(&o, 0);
    ssh_send(c->s, &o);
}

static void auth_ok(Conn *c, int user, const char *how) {
    char ip[24];
    uint8_t b = SSH_MSG_USERAUTH_SUCCESS;
    c->authed = 1;
    c->user = user;
    ssh_send_raw(c->s, &b, 1);
    c_ip_to(c->ip, ip);
    fprintf(stderr, "SSH: %s signed in from %s (%s)\n", c->name, ip, how);
}

static void userauth(Conn *c) {
    SshIn i = si_of(c->s->msg + 1, c->s->msg_n - 1);
    char user[40], service[40], method[40];
    si_text(&i, user, sizeof(user));
    si_text(&i, service, sizeof(service));
    si_text(&i, method, sizeof(method));
    if (i.bad) { drop(c, "broken sign-in"); return; }
    if (++c->tries > AUTH_TRIES) { drop(c, "too many tries"); return; }
    if (strcmp(service, "ssh-connection") || !valid_name(user)) { auth_fail(c); return; }
    snprintf(c->name, sizeof(c->name), "%s", user);
    if (!strcmp(method, "publickey")) {
        int has_sig = si_u8(&i), an, bn, sn, uid;
        const uint8_t *alg = si_string(&i, &an), *blob = si_string(&i, &bn), *sigblob = has_sig ? si_string(&i, &sn) : 0;
        uint8_t pub[32];
        c->tries--;                                      /* asking "is this key fine?" is no try */
        if (i.bad || !ssh_is(alg, an, "ssh-ed25519") || !ssh_blob_key(blob, bn, pub)) { auth_fail(c); return; }
        uid = c_remote_login(2, (long)user, 0);
        if (uid < 0 || !key_allowed(user, pub)) {
            if (has_sig) c->tries++;
            if (!has_sig) {
                char fp[64], a[24];
                ssh_fingerprint(pub, fp); c_ip_to(c->ip, a);
                fprintf(stderr, "SSH: key %s for %s from %s not accepted (%s)\n", fp, user, a, uid < 0 ? "no such user, or no sign-in right" : "not in their authorized_keys");
            }
            auth_fail(c);
            return;
        }
        if (!has_sig) {
            SshOut o;
            so_start(&o, SSH_MSG_USERAUTH_PK_OK);
            so_string(&o, alg, an);
            so_string(&o, blob, bn);
            ssh_send(c->s, &o);
            return;
        }
        {
            SshOut *d = malloc(sizeof(SshOut));
            SshIn g = si_of(sigblob, sn);
            int gan, gn;
            const uint8_t *galg = si_string(&g, &gan), *sig = si_string(&g, &gn);
            int ok = d && ssh_auth_data(c->s, user, blob, bn, d) && !g.bad && ssh_is(galg, gan, "ssh-ed25519") && gn == 64 &&
                     !crypto_ed25519_check(sig, pub, d->b, (size_t)d->n);
            free(d);
            c->tries++;
            if (ok) auth_ok(c, uid, "key");
            else auth_fail(c);
        }
        return;
    }
    if (!strcmp(method, "password") && conf.password) {
        char pw[130];
        int change = si_u8(&i), r;
        si_text(&i, pw, sizeof(pw));
        if (i.bad || change) { memset(pw, 0, sizeof(pw)); auth_fail(c); return; }
        r = c_remote_login(1, (long)user, (long)pw);
        memset(pw, 0, sizeof(pw));
        if (r >= 0) { auth_ok(c, r, "password"); return; }
        if (r == -C_EACCES) { drop(c, "this device is locked"); return; }
        usleep(1500 * 1000);                             /* no fast guessing */
        auth_fail(c);
        return;
    }
    auth_fail(c);
}

/* --- after signing in ------------------------------------------------------------------------------ */
static void connection_msg(Conn *c) {
    SshIn i = si_of(c->s->msg + 1, c->s->msg_n - 1);
    SshOut o;
    int t = c->s->msg[0];
    switch (t) {
    case SSH_MSG_GLOBAL_REQUEST: {
        int l;
        si_string(&i, &l);
        if (si_u8(&i)) { uint8_t b = SSH_MSG_REQUEST_FAILURE; ssh_send_raw(c->s, &b, 1); }
        return;
    }
    case SSH_MSG_CHANNEL_OPEN: {
        int l;
        const uint8_t *type = si_string(&i, &l);
        uint32_t peer = si_u32(&i), win = si_u32(&i), maxp = si_u32(&i);
        if (i.bad || c->ch_open || !ssh_is(type, l, "session")) {
            so_start(&o, SSH_MSG_CHANNEL_OPEN_FAILURE);
            so_u32(&o, peer); so_u32(&o, 1); so_cstr(&o, "only one shell session; no forwarding"); so_cstr(&o, "");
            ssh_send(c->s, &o);
            return;
        }
        c->ch_open = 1; c->ch_peer = (int)peer; c->peer_window = win; c->peer_max = maxp > SSH_CHUNK ? SSH_CHUNK : maxp;
        so_start(&o, SSH_MSG_CHANNEL_OPEN_CONFIRMATION);
        so_u32(&o, peer); so_u32(&o, 0); so_u32(&o, SSH_WINDOW); so_u32(&o, SSH_CHUNK * 2);
        ssh_send(c->s, &o);
        return;
    }
    }
    if (!c->ch_open || si_u32(&i) != 0) return;          /* our one channel is number 0 */
    switch (t) {
    case SSH_MSG_CHANNEL_REQUEST: {
        char type[40], cmd[1024];
        int want;
        si_text(&i, type, sizeof(type));
        want = si_u8(&i);
        if (i.bad) { drop(c, "broken request"); return; }
        if (!strcmp(type, "pty-req")) { c->pty = !c->started_shell; channel_reply(c, want, 1); }
        else if (!strcmp(type, "shell") || !strcmp(type, "exec")) {
            cmd[0] = 0;
            if (!strcmp(type, "exec")) si_text(&i, cmd, sizeof(cmd));
            if (c->started_shell || i.bad || start_child(c, cmd[0] ? cmd : 0) < 0) { channel_reply(c, want, 0); return; }
            c->started_shell = 1;
            channel_reply(c, want, 1);
        } else channel_reply(c, want, 0);                /* env, subsystem (sftp), x11, agent: no */
        return;
    }
    case SSH_MSG_CHANNEL_DATA: {
        int n;
        const uint8_t *p = si_string(&i, &n);
        if (i.bad) return;
        typed(c, p, n);
        c->my_used += (uint32_t)n;
        if (c->my_used > SSH_WINDOW / 2) {
            so_start(&o, SSH_MSG_CHANNEL_WINDOW_ADJUST); so_u32(&o, (uint32_t)c->ch_peer); so_u32(&o, c->my_used);
            ssh_send(c->s, &o);
            c->my_used = 0;
        }
        return;
    }
    case SSH_MSG_CHANNEL_WINDOW_ADJUST: c->peer_window += si_u32(&i); return;
    case SSH_MSG_CHANNEL_EOF: if (c->fd_in >= 0) { close(c->fd_in); c->fd_in = -1; } return;
    case SSH_MSG_CHANNEL_CLOSE:
        if (!c->closing) { so_start(&o, SSH_MSG_CHANNEL_CLOSE); so_u32(&o, (uint32_t)c->ch_peer); ssh_send(c->s, &o); }
        drop(c, 0);
        return;
    }
}

static void serve(Conn *c) {
    int r = 0;
    if (!c->hello_done) {                           /* the greeting: never wait for it, the others go on */
        int h = ssh_hello_step(c->s, 0);
        if (h == 0 && now_s() - c->started > HELLO_SECONDS) { ssh_fail(c->s, "no greeting in time"); h = -1; }
        if (h < 0) {
            char a[24];
            c_ip_to(c->ip, a);
            fprintf(stderr, "SSH: %s: %s\n", a, c->s->err);
            drop(c, 0);
        }
        if (h <= 0) return;
        c->hello_done = 1;
    }
    while (c->used && (r = ssh_read(c->s, 0)) > 0) {
        int t = c->s->msg[0];
        if (!c->authed) {
            if (t == SSH_MSG_SERVICE_REQUEST) {
                SshIn i = si_of(c->s->msg + 1, c->s->msg_n - 1);
                char name[40];
                SshOut o;
                si_text(&i, name, sizeof(name));
                if (strcmp(name, "ssh-userauth")) { drop(c, "unknown service"); return; }
                so_start(&o, SSH_MSG_SERVICE_ACCEPT); so_cstr(&o, name); ssh_send(c->s, &o);
            } else if (t == SSH_MSG_USERAUTH_REQUEST) userauth(c);
            else { drop(c, "sign in first"); return; }
        } else connection_msg(c);
    }
    if (c->used && r < 0) drop(c, 0);
    if (!c->used) return;
    if (!c->authed && now_s() - c->started > AUTH_SECONDS) { drop(c, "too slow to sign in"); return; }
    if (c->started_shell && !c->closing) {
        pump(c, &c->fd_out, &c->out_done, 0);
        pump(c, &c->fd_err, &c->err_done, 1);
        if (!c->exited) {
            int st;
            if (waitpid(c->pid, &st, WNOHANG) == c->pid) { c->exited = 1; c->code = (st >> 8) & 255; }
        }
        if (c->exited && c->out_done && c->err_done) finish_channel(c);
    }
}

int main(int argc, char **argv) {
    int l = -1, port = 0;
    long checked = 0;
    cmd_start(argc, argv);
    if (getppid() > 0) { fail("runs by itself when the computer starts (settings: /system/ssh/sshd.conf); to sign in from here: ssh"); return 2; }
    for (int i = 0; i < MAX_CONN; i++) conns[i].fd_in = conns[i].fd_out = conns[i].fd_err = -1;
    host_key();
    for (;;) {
        int busy = 0;
        if (now_s() - checked >= 10 || !checked) {
            checked = now_s();
            read_conf(&conf);
            if (nls_locked()) {                                /* lockdown: nobody in, everyone out */
                for (int i = 0; i < MAX_CONN; i++) if (conns[i].used) drop(&conns[i], "this device went into lockdown");
                if (l >= 0) { c_tcp_close(l); l = -1; port = 0; }
            } else if (!conf.on) {
                if (l >= 0) { c_tcp_close(l); l = -1; port = 0; fprintf(stderr, "SSH: off (sshd.conf)\n"); }
            } else if (l < 0 || port != conf.port) {
                if (l >= 0) c_tcp_close(l);
                l = c_tcp_listen(conf.port);
                port = l >= 0 ? conf.port : 0;
                if (l >= 0) fprintf(stderr, "SSH: listening on port %d (%s)\n", port, conf.password ? "keys and passwords" : "keys only");
                else fprintf(stderr, "SSH: cannot listen on port %d\n", conf.port);
            }
        }
        if (l >= 0) {
            unsigned ip;
            int rport, h = c_tcp_accept(l, 0, &ip, &rport);
            if (h >= 0) {
                Conn *c = 0;
                for (int i = 0; i < MAX_CONN && !c; i++) if (!conns[i].used) c = &conns[i];
                if (!c) c_tcp_close(h);                      /* full */
                else {
                    memset(c, 0, sizeof(*c));
                    c->used = 1; c->ip = ip; c->started = now_s(); c->user = -1; c->pid = -1;
                    c->fd_in = c->fd_out = c->fd_err = -1;
                    c->s = ssh_new(h, 1);
                    if (!c->s) { c_tcp_close(h); c->used = 0; }
                    else {
                        memcpy(c->s->host_secret, host_secret, 64);
                        memcpy(c->s->host_pub, host_pub, 32);
                        if (ssh_hello_start(c->s) < 0) drop(c, 0);   /* the rest comes in serve(), step by step */
                    }
                }
            }
        }
        for (int i = 0; i < MAX_CONN; i++) if (conns[i].used) { busy = 1; serve(&conns[i]); }
        usleep(busy ? 2000 : 50000);
    }
}
