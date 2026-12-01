#ifndef VADE_SIG_H
#define VADE_SIG_H

#include <stddef.h>

struct strlist;

/*
 * Command signatures. A signature keeps the tool, its subcommand and the set
 * of flags, and discards every value:
 *
 *   git merge --no-ff main             coarse git:merge      fine git:merge:--no-ff
 *   tshark -r cap.pcap -Y 'http.host'  coarse tshark         fine tshark::-Y,-r
 *   docker compose up -d --build       coarse docker:compose-up
 *                                      fine   docker:compose-up:--build,-d
 *
 * One operation has one signature, however it is spelled:
 *
 *   ls -la, ls -al, ls -l -a           fine ls::-a,-l
 *   tar -xzf a, tar xzf a              fine tar::-f,-x,-z
 *   git log -5, git log -n 10          fine git:log:-n
 *   git -C /x --no-pager status        fine git:status
 *   kubectl get pods -n prod           fine kubectl:get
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
 * Whether a command can sign as sig. sig is spelled out as a command, with
 * its subcommand and each flag a word, and signed again; *spelled gets that
 * command and *fine what it signs as:
 *
 *   tar::-f,-t,-z   tar -f -t -z         tar::-f,-t,-z   yes
 *   tar::-tzf       tar -tzf             tar::-f,-t,-z   no
 *   head::-5        head -5              head::-n        no
 *   make:deploy     make deploy          make            no
 */
int sig_reachable(const char *sig, char **spelled, char **fine);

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

/*
 * The next command a tool runs from its own options, at or after word from.
 * Its words are argv[*start..*end). Returns 0 when there are no more:
 *
 *   find . -exec grep -l x {} ; -print     start 3, end 7
 */
int sig_embedded(const char *const *argv, size_t argc, size_t from, size_t *start, size_t *end);

/* Add the canonical flags one word spells for the tool in coarse: -la adds -a and -l. */
void sig_word_flags(const char *coarse, const char *word, struct strlist *out);

/* Whether tool is a shell builtin with nothing to explain: cd, echo, export and the like. */
int sig_trivial(const char *tool);

/*
 * Whether an experienced developer already knows this fine signature, so it
 * never earns an entry unasked: git:status, ls::-a,-l, but not git:log:--follow.
 */
int sig_everyday(const char *coarse, const char *fine);

/* Add the flags a fine signature lists: tshark::-Y,-r adds -Y and -r. */
void sig_flags(const char *fine, struct strlist *out);

/* Basename of a command word: "/usr/bin/git" -> "git". */
const char *sig_basename(const char *word);

/*
 * Whether the n bytes at word open NAME=value, NAME[key]=value or either with
 * +=, NAME being a valid shell identifier.
 */
int sig_assignment(const char *word, size_t n);
int sig_is_assignment(const char *word);

/* Normalized flag name, or 0 when word is not a flag. Writes at most cap bytes. */
int sig_flag(const char *word, char *out, size_t cap);

#endif
