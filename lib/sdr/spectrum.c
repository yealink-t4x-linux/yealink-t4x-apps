/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * spectrum: the store of spectrum rows that a service fills and a waterfall
 * draws. See sdr.h. A service writes rows under s->lock; a screen reads
 * under it. Initialised shared, the lock works across processes, so the
 * store can sit in memory one process maps for another.
 */
#include <string.h>
#include "sdr.h"

int sdr_spectrum_init(sdr_spectrum *s, int shared)
{
    pthread_mutexattr_t a;
    if (!s) return -1;
    if (pthread_mutexattr_init(&a)) return -1;
    if (shared) pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
    int r = pthread_mutex_init(&s->lock, &a);
    pthread_mutexattr_destroy(&a);
    if (r) return -1;
    s->bins = 0;
    s->bin_hz = 0.0;
    s->center_hz = 0;
    s->span_hz = 0;
    s->head = 0;
    s->have = 0;
    s->serial = 0;
    s->config_ok = 0;
    s->error[0] = 0;
    memset(s->rows, 0, sizeof s->rows);
    s->cur_valid = 0;
    s->cur_count = 0;
    memset(s->cur, 0, sizeof s->cur);
    return 0;
}

void sdr_spectrum_reset(sdr_spectrum *s)
{
    pthread_mutex_lock(&s->lock);
    s->config_ok = 0; s->have = 0; s->head = 0; s->bins = 0;
    s->center_hz = 0; s->span_hz = 0; s->bin_hz = 0;
    pthread_mutex_unlock(&s->lock);
}
