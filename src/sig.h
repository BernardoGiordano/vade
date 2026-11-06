#ifndef VADE_SIG_H
#define VADE_SIG_H

#include <stddef.h>

/*
 * Command signatures. A signature keeps the tool, its subcommand and the set
 * of flags, and discards every value:
 *
 *   git merge --no-ff main             coarse git:merge      fine git:merge:--no-ff
 *   tshark -r cap.pcap -Y 'http.host'  coarse tshark         fine tshark::-Y,-r
 *   docker compose up -d --build       coarse docker:compose-up
 *                                      fine   docker:compose-up:--build,-d
 */

struct sig {
    char *tool;
    char *coarse;
    char *fine;
};

/* Derive the signature of one simple command. argv[0] is the tool. */
void sig_derive(const char *const *argv, size_t argc, struct sig *out);
void sig_free(struct sig *s);

/*
 * How a command hands control to another one. Offsets are relative to argv:
 *
 *   sudo -u bob git pull     self_end 0     next 3
 *   xargs -n1 rm             self_end 2     next 2
 *   python -m pip install    self_end 0     next 2
 *   bash -lc 'make test'     self_end 0     next 2   script, script_end 3
 *   ssh host uptime          self_end 2     next 2   script, script_end 3
 *   git status               self_end 2     next 2
 */
struct unwrap {
    size_t self_end;   /* argv[0..self_end) is an invocation of its own; 0 when transparent */
    size_t next;       /* where the inner command starts; argc when there is none */
    size_t script_end; /* with script set, argv[next..script_end) joined is a shell script */
    int script;
};

void sig_unwrap(const char *const *argv, size_t argc, struct unwrap *u);

/* Whether tool is too basic to queue for an entry: cd, echo, export and the like. */
int sig_trivial(const char *tool);

/* Basename of a command word: "/usr/bin/git" -> "git". */
const char *sig_basename(const char *word);

/* NAME=value with a valid shell identifier as NAME. */
int sig_is_assignment(const char *word);

/* Normalized flag name, or 0 when word is not a flag. Writes at most cap bytes. */
int sig_flag(const char *word, char *out, size_t cap);

#endif
