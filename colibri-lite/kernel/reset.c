/* Colibri Lite -- resetting the PC ("factory reset").

   Everything of the users goes: all accounts and their files (/users),
   installed apps, settings, the password, saved WiFi networks, the log and
   the crash reports. Colibri itself stays: the kernel, the system programs,
   fonts, wallpapers and drivers. The system apps (Files, Terminal ...) are
   put back from the rescue copy, so they are as new. Then the PC restarts
   and the setup runs, like on the first day.

   Who may: the Settings (with the sudo password), and the emergency console
   -- there also when the PC is locked after too many wrong passwords and no
   tries are left: then a reset is the only way out (and it is safe, because
   everything of the old user is gone). */

/* empty a folder (the folder itself stays) */
static void reset_empty(Node *dir) {
    while (dir->child) {
        Node *c = dir->child;
        if (c->is_dir) reset_empty(c);
        if (node_delete(c) < 0) break;              /* should not happen: stop instead of looping */
    }
}

void system_reset(void) {
    if (CFG_ARMED) { klog("Reset: refused -- an armed device is reset only by its owners (a new card)"); return; }
    static const char *dirs[] = {"/documents", "/downloads", "/users", "/system/crashes"};
    /* ... and the device's identity: whoever resets it gets a NEW device (new control key, new SSH
       key) that the owners no longer recognise -- not the old one with its keys */
    static const char *files[] = {"/system/settings.db", "/system/settings.bak", "/system/sudo.key", "/system/users.key",
                                  "/system/wifi.txt", "/system/log.txt", "/system/nls.state",
                                  "/system/control/device.key", "/system/control/device.pub", "/system/control/counters", "/system/control/silence",
                                  "/system/ssh/host.key", "/system/vault-owners.conf"};
    Node *n;
    klog("Reset: erasing everything of the user -- Colibri itself stays");
    vault_forget_required();                        /* these files go on purpose */
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        if ((n = node_find(dirs[i])) && n->is_dir) reset_empty(n);
    for (unsigned i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        if ((n = node_find(files[i])) && !n->is_dir) node_delete(n);
    if ((n = node_find("/system/autostart.txt"))) { node_truncate(n, 0); files_changed(n); }
    prefs_reset();                                  /* the settings in memory too */
    r_restore(2);                                   /* the system apps as new (saves on the stick) */
    if (fat_on) fat_flush();
    klog("Reset: done -- restarting");
    if (fat_on) fat_flush();
    reboot();
}
