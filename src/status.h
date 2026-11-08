#ifndef VADE_STATUS_H
#define VADE_STATUS_H

#include "doctor.h"

/*
 * What bare vade prints: where you stand, one line per part, each read from
 * the module that owns it, then the command to run next.
 *
 *   capture  doctor's verdict on the chain, and what log.db holds
 *   base     the entries the knowledge bases hold
 *   queue    what worth.h would draft first
 *   digest   this week's picks, looked at without pinning them
 *   quiz     the entries due
 *
 * Before there is a knowledge base or a capture, it shows the commands that
 * start vade on this machine instead. It writes nothing: log.db opens
 * read-only, and a missing log reads as empty.
 */
void status_print(const struct doctor_env *env, struct term *out);

#endif
