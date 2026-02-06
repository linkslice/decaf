#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <dbus/dbus.h>

int idle=0, system_sleep=0, display=0, verbose=0;
int timeout=0, watch_pid=0;
pid_t pid_to_watch=0;
time_t start_time;
int done=0;

/* systemd inhibitors - using file descriptors */
typedef struct { 
    int active; 
    char *name; 
    int fd; 
} inhibitor_t;

#define MAX_INHIBITORS 4
inhibitor_t inhibitors[MAX_INHIBITORS];
sd_bus *system_bus = NULL;

/* Display inhibitor tracking */
typedef struct {
    int active;
    char *service;
    unsigned int cookie;
} display_inhibitor_t;

display_inhibitor_t display_inh = {0};
DBusConnection *session_bus = NULL;

/* --- Environment Detection --- */
const char* detect_desktop_environment() {
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    const char *session = getenv("DESKTOP_SESSION");
    
    if (desktop) {
        if (strstr(desktop, "GNOME")) return "gnome";
        if (strstr(desktop, "KDE")) return "kde";
        if (strstr(desktop, "XFCE")) return "xfce";
        if (strstr(desktop, "MATE")) return "mate";
        if (strstr(desktop, "Cinnamon")) return "cinnamon";
    }
    
    if (session) {
        if (strstr(session, "gnome")) return "gnome";
        if (strstr(session, "kde")) return "kde";
        if (strstr(session, "xfce")) return "xfce";
        if (strstr(session, "mate")) return "mate";
    }
    
    return "generic";
}

/* --- Systemd Inhibitors (FIXED) --- */
void acquire_systemd_inhibitor(const char *what, const char *who, const char *why, const char *mode) {
    int r;
    sd_bus_message *reply = NULL;
    int fd = -1;
    
    /* Connect to system bus if not already connected */
    if (!system_bus) {
        r = sd_bus_default_system(&system_bus);
        if (r < 0) {
            fprintf(stderr, "decaf: cannot connect to system bus: %s\n", strerror(-r));
            return;
        }
    }
    
    /* Call the Manager interface, not Session interface! */
    r = sd_bus_call_method(
        system_bus,
        "org.freedesktop.login1",           /* service */
        "/org/freedesktop/login1",          /* object path - MANAGER, not session */
        "org.freedesktop.login1.Manager",   /* interface - MANAGER */
        "Inhibit",                          /* method */
        NULL,                               /* error */
        &reply,                             /* reply */
        "ssss",                             /* signature: what, who, why, mode */
        what, who, why, mode
    );
    
    if (r < 0) {
        fprintf(stderr, "decaf: failed to acquire %s inhibitor: %s\n", what, strerror(-r));
        return;
    }
    
    /* Read the file descriptor from the reply */
    r = sd_bus_message_read(reply, "h", &fd);
    if (r < 0) {
        fprintf(stderr, "decaf: failed to read fd for %s inhibitor: %s\n", what, strerror(-r));
        sd_bus_message_unref(reply);
        return;
    }
    
    sd_bus_message_unref(reply);
    
    /* Store the inhibitor */
    for (int i = 0; i < MAX_INHIBITORS; i++) {
        if (!inhibitors[i].active) {
            inhibitors[i].active = 1;
            inhibitors[i].name = strdup(what);
            inhibitors[i].fd = fd;
            if (verbose) {
                fprintf(stderr, "decaf: acquired %s inhibitor (fd=%d)\n", what, fd);
            }
            return;
        }
    }
    
    /* No space to store, close the fd */
    close(fd);
    fprintf(stderr, "decaf: warning - no space to store %s inhibitor\n", what);
}

/* --- Display Inhibition (Multi-environment) --- */

/* GNOME SessionManager uses signature (susu) instead of (ss) */
int try_gnome_inhibitor() {
    DBusError err;
    DBusMessage *msg, *reply;
    unsigned int cookie = 0;
    
    dbus_error_init(&err);
    
    if (!session_bus) {
        session_bus = dbus_bus_get(DBUS_BUS_SESSION, &err);
        if (!session_bus) {
            if (verbose) {
                fprintf(stderr, "decaf: cannot connect to session bus: %s\n", err.message);
            }
            dbus_error_free(&err);
            return 0;
        }
    }
    
    msg = dbus_message_new_method_call(
        "org.gnome.SessionManager",
        "/org/gnome/SessionManager",
        "org.gnome.SessionManager",
        "Inhibit");
    
    if (!msg) {
        if (verbose) {
            fprintf(stderr, "decaf: cannot create DBus message for GNOME SessionManager\n");
        }
        return 0;
    }
    
    /* GNOME signature: app_id (s), toplevel_xid (u), reason (s), flags (u) */
    const char *app = "decaf";
    dbus_uint32_t toplevel_xid = 0;  /* 0 means no specific window */
    const char *reason = "Prevent display sleep";
    dbus_uint32_t flags = 8;  /* 8 = inhibit idle (prevents screen blanking) */
    
    dbus_message_append_args(msg,
        DBUS_TYPE_STRING, &app,
        DBUS_TYPE_UINT32, &toplevel_xid,
        DBUS_TYPE_STRING, &reason,
        DBUS_TYPE_UINT32, &flags,
        DBUS_TYPE_INVALID);
    
    reply = dbus_connection_send_with_reply_and_block(session_bus, msg, 1000, &err);
    dbus_message_unref(msg);
    
    if (!reply) {
        if (verbose) {
            fprintf(stderr, "decaf: GNOME SessionManager inhibit failed: %s\n", err.message);
        }
        dbus_error_free(&err);
        return 0;
    }
    
    if (!dbus_message_get_args(reply, &err, DBUS_TYPE_UINT32, &cookie, DBUS_TYPE_INVALID)) {
        if (verbose) {
            fprintf(stderr, "decaf: cannot read cookie from GNOME SessionManager\n");
        }
        dbus_message_unref(reply);
        dbus_error_free(&err);
        return 0;
    }
    
    dbus_message_unref(reply);
    
    display_inh.active = 1;
    display_inh.service = strdup("org.gnome.SessionManager");
    display_inh.cookie = cookie;
    
    if (verbose) {
        fprintf(stderr, "decaf: acquired display inhibitor via GNOME SessionManager (cookie=%u)\n", cookie);
    }
    
    return 1;
}

/* Generic inhibitor for ScreenSaver and other services using (ss) signature */
int try_display_inhibitor(const char *service, const char *path, const char *interface) {
    DBusError err;
    DBusMessage *msg, *reply;
    unsigned int cookie = 0;
    
    dbus_error_init(&err);
    
    if (!session_bus) {
        session_bus = dbus_bus_get(DBUS_BUS_SESSION, &err);
        if (!session_bus) {
            if (verbose) {
                fprintf(stderr, "decaf: cannot connect to session bus: %s\n", err.message);
            }
            dbus_error_free(&err);
            return 0;
        }
    }
    
    /* Create the method call */
    msg = dbus_message_new_method_call(service, path, interface, "Inhibit");
    if (!msg) {
        if (verbose) {
            fprintf(stderr, "decaf: cannot create DBus message for %s\n", service);
        }
        return 0;
    }
    
    const char *app = "decaf";
    const char *reason = "Prevent display sleep";
    dbus_message_append_args(msg, 
        DBUS_TYPE_STRING, &app, 
        DBUS_TYPE_STRING, &reason, 
        DBUS_TYPE_INVALID);
    
    /* Send and wait for reply */
    reply = dbus_connection_send_with_reply_and_block(session_bus, msg, 1000, &err);
    dbus_message_unref(msg);
    
    if (!reply) {
        if (verbose) {
            fprintf(stderr, "decaf: %s inhibit failed: %s\n", service, err.message);
        }
        dbus_error_free(&err);
        return 0;
    }
    
    /* Get the cookie */
    if (!dbus_message_get_args(reply, &err, DBUS_TYPE_UINT32, &cookie, DBUS_TYPE_INVALID)) {
        if (verbose) {
            fprintf(stderr, "decaf: cannot read cookie from %s\n", service);
        }
        dbus_message_unref(reply);
        dbus_error_free(&err);
        return 0;
    }
    
    dbus_message_unref(reply);
    
    /* Success! Store it */
    display_inh.active = 1;
    display_inh.service = strdup(service);
    display_inh.cookie = cookie;
    
    if (verbose) {
        fprintf(stderr, "decaf: acquired display inhibitor via %s (cookie=%u)\n", service, cookie);
    }
    
    return 1;
}

void acquire_display_inhibitor() {
    const char *desktop = detect_desktop_environment();
    
    if (verbose) {
        fprintf(stderr, "decaf: detected desktop environment: %s\n", desktop);
    }
    
    /* Try environment-specific inhibitors first */
    if (strcmp(desktop, "gnome") == 0 || strcmp(desktop, "cinnamon") == 0) {
        /* GNOME and Cinnamon use org.gnome.SessionManager with (susu) signature */
        if (try_gnome_inhibitor()) {
            return;
        }
    }
    
    if (strcmp(desktop, "kde") == 0) {
        /* KDE uses org.freedesktop.PowerManagement.Inhibit */
        if (try_display_inhibitor(
            "org.freedesktop.PowerManagement.Inhibit",
            "/org/freedesktop/PowerManagement/Inhibit",
            "org.freedesktop.PowerManagement.Inhibit")) {
            return;
        }
    }
    
    /* Try the generic freedesktop ScreenSaver interface */
    if (try_display_inhibitor(
        "org.freedesktop.ScreenSaver",
        "/org/freedesktop/ScreenSaver",
        "org.freedesktop.ScreenSaver")) {
        return;
    }
    
    /* Try XFCE/MATE power manager */
    if (try_display_inhibitor(
        "org.xfce.PowerManager",
        "/org/xfce/PowerManager",
        "org.xfce.PowerManager")) {
        return;
    }
    
    if (try_display_inhibitor(
        "org.mate.PowerManager",
        "/org/mate/PowerManager",
        "org.mate.PowerManager")) {
        return;
    }
    
    fprintf(stderr, "decaf: warning - could not acquire display inhibitor (no compatible service found)\n");
}

/* --- Cleanup --- */
void release_display_inhibitor() {
    if (!display_inh.active || !session_bus) return;
    
    DBusMessage *msg, *reply;
    DBusError err;
    
    dbus_error_init(&err);
    
    /* Determine the correct interface based on service */
    const char *interface = NULL;
    const char *path = NULL;
    
    if (strstr(display_inh.service, "gnome")) {
        interface = "org.gnome.SessionManager";
        path = "/org/gnome/SessionManager";
    } else if (strstr(display_inh.service, "PowerManagement")) {
        interface = "org.freedesktop.PowerManagement.Inhibit";
        path = "/org/freedesktop/PowerManagement/Inhibit";
    } else if (strstr(display_inh.service, "ScreenSaver")) {
        interface = "org.freedesktop.ScreenSaver";
        path = "/org/freedesktop/ScreenSaver";
    } else if (strstr(display_inh.service, "xfce")) {
        interface = "org.xfce.PowerManager";
        path = "/org/xfce/PowerManager";
    } else if (strstr(display_inh.service, "mate")) {
        interface = "org.mate.PowerManager";
        path = "/org/mate/PowerManager";
    }
    
    if (!interface) return;
    
    msg = dbus_message_new_method_call(display_inh.service, path, interface, "Uninhibit");
    if (msg) {
        dbus_message_append_args(msg, DBUS_TYPE_UINT32, &display_inh.cookie, DBUS_TYPE_INVALID);
        reply = dbus_connection_send_with_reply_and_block(session_bus, msg, 1000, &err);
        if (reply) dbus_message_unref(reply);
        dbus_message_unref(msg);
    }
    
    if (verbose) {
        fprintf(stderr, "decaf: released display inhibitor\n");
    }
    
    free(display_inh.service);
    display_inh.active = 0;
    display_inh.cookie = 0;
}

void release_inhibitors() {
    /* Release systemd inhibitors */
    for (int i = 0; i < MAX_INHIBITORS; i++) {
        if (inhibitors[i].active) {
            if (verbose) {
                fprintf(stderr, "decaf: releasing %s inhibitor (fd=%d)\n", 
                    inhibitors[i].name, inhibitors[i].fd);
            }
            close(inhibitors[i].fd);
            free(inhibitors[i].name);
            inhibitors[i].active = 0;
        }
    }
    
    /* Release display inhibitor */
    release_display_inhibitor();
    
    /* Clean up bus connections */
    if (system_bus) {
        sd_bus_unref(system_bus);
        system_bus = NULL;
    }
    
    if (session_bus) {
        dbus_connection_unref(session_bus);
        session_bus = NULL;
    }
}

/* --- Signal handlers --- */
void cleanup(int signo) { 
    if (verbose) fprintf(stderr, "decaf: caught signal %d, cleaning up...\n", signo);
    release_inhibitors(); 
    exit(0); 
}

/* --- Timeout & PID watch --- */
void check_timeout() { 
    if (timeout > 0) { 
        time_t now = time(NULL); 
        if (difftime(now, start_time) >= timeout) {
            if (verbose) fprintf(stderr, "decaf: timeout reached\n");
            done = 1;
        }
    } 
}

void check_pid() { 
    if (watch_pid) { 
        if (kill(pid_to_watch, 0) != 0) {
            if (verbose) fprintf(stderr, "decaf: watched PID %d exited\n", pid_to_watch);
            done = 1;
        }
    } 
}

/* --- Help --- */
void print_usage() {
    printf("decaf - prevent system/display sleep\n\n");
    printf("Usage: decaf [options] [command]\n\n");
    printf("Options:\n");
    printf("  -i            Prevent idle sleep\n");
    printf("  -s            Prevent system sleep/suspend\n");
    printf("  -d            Prevent display sleep/blanking\n");
    printf("  -t <seconds>  Run for specified timeout\n");
    printf("  -w <pid>      Wait for PID to exit, then cleanup\n");
    printf("  -v            Verbose output\n");
    printf("  -h, --help    Show this help\n\n");
    printf("Examples:\n");
    printf("  decaf -i -s -d -t 60           # Keep awake for 60 seconds\n");
    printf("  decaf -i -s -d sleep 30        # Keep awake while command runs\n");
    printf("  decaf -v -d -w 12345           # Prevent display sleep until PID 12345 exits\n\n");
}

/* --- Main --- */
int main(int argc, char *argv[]) {
    start_time = time(NULL);
    
    int i = 1;
    char **command = NULL;
    
    /* Parse arguments */
    while (i < argc) {
        if (strcmp(argv[i], "-i") == 0) {
            idle = 1;
        } else if (strcmp(argv[i], "-s") == 0) {
            system_sleep = 1;
        } else if (strcmp(argv[i], "-d") == 0) {
            display = 1;
        } else if (strcmp(argv[i], "-v") == 0) {
            verbose = 1;
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            timeout = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-w") == 0 && i + 1 < argc) {
            watch_pid = 1;
            pid_to_watch = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        } else {
            /* Remaining args are the command */
            break;
        }
        i++;
    }
    
    if (i < argc) {
        command = &argv[i];
    }
    
    /* Validate options */
    if (!idle && !system_sleep && !display) {
        fprintf(stderr, "decaf: error - must specify at least one of -i, -s, or -d\n");
        print_usage();
        return 1;
    }
    
    /* Set up signal handlers */
    signal(SIGINT, cleanup);
    signal(SIGTERM, cleanup);
    signal(SIGHUP, cleanup);
    
    /* Acquire inhibitors */
    if (idle) {
        acquire_systemd_inhibitor("idle", "decaf", "Prevent idle sleep", "block");
    }
    
    if (system_sleep) {
        acquire_systemd_inhibitor("sleep", "decaf", "Prevent system suspend", "block");
    }
    
    if (display) {
        acquire_display_inhibitor();
    }
    
    /* Execute command or wait */
    if (command) {
        if (verbose) {
            fprintf(stderr, "decaf: executing command: %s\n", command[0]);
        }
        
        pid_t child = fork();
        if (child == 0) {
            /* Child process */
            execvp(command[0], command);
            perror("execvp");
            exit(1);
        } else if (child > 0) {
            /* Parent process - wait for child */
            while (!done) {
                int status;
                pid_t ret = waitpid(child, &status, WNOHANG);
                if (ret == child) {
                    if (verbose) {
                        if (WIFEXITED(status)) {
                            fprintf(stderr, "decaf: command exited with status %d\n", 
                                WEXITSTATUS(status));
                        } else if (WIFSIGNALED(status)) {
                            fprintf(stderr, "decaf: command killed by signal %d\n", 
                                WTERMSIG(status));
                        }
                    }
                    done = 1;
                }
                check_timeout();
                check_pid();
                usleep(500000); /* 0.5 second */
            }
        } else {
            perror("fork");
            cleanup(0);
            return 1;
        }
    } else {
        /* No command - just hold inhibitors */
        if (verbose) {
            fprintf(stderr, "decaf: holding inhibitors");
            if (timeout > 0) fprintf(stderr, " for %d seconds", timeout);
            if (watch_pid) fprintf(stderr, " until PID %d exits", pid_to_watch);
            fprintf(stderr, "\n");
        }
        
        while (!done) {
            check_timeout();
            check_pid();
            usleep(500000); /* 0.5 second */
        }
    }
    
    cleanup(0);
    return 0;
}
