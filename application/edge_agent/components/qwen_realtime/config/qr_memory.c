// SPDX-License-Identifier: Apache-2.0
#include "qr_profile_memory.h"
#include "lua/qr_time.h"

#include <math.h>
#include <string.h>

// SplitMix64's bijective finalizer. IDs are opaque selectors, never proof of
// authorization. The owner checks the current slot, revision and turn token.
static uint64_t mix(uint64_t n)
{
    n = (n ^ (n >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    n = (n ^ (n >> 27)) * UINT64_C(0x94d049bb133111eb);
    return n ^ (n >> 31);
}

bool qr_memory_id(const qr_profile_t *p, unsigned slot, unsigned index, char out[QR_MEMORY_ID_CAP])
{
    if (!out) return false;
    out[0] = 0;
    if (!p || !p->revision || !slot || slot > QR_PROFILE_COUNT ||
        index >= QR_MEMORY_COUNT || !p->people[slot - 1].memories[index].text[0]) return false;
    // Two words retain the full 64-bit revision and distinct slot/position.
    uint64_t position = ((uint64_t)slot << 8) | index;
    uint64_t a = mix(p->revision + mix(position));
    uint64_t b = mix(a ^ position);
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 16; ++i) {
        out[15 - i] = hex[a & 15];
        out[31 - i] = hex[b & 15];
        a >>= 4;
        b >>= 4;
    }
    out[32] = 0;
    return true;
}

static double retention(const qr_memory_t *m, int64_t now)
{
    if (m->permanent || !m->last_seen_at || now <= m->last_seen_at) return 1.0;
    return exp(-(double)(now - m->last_seen_at) / (3600.0 * m->stability_h));
}

unsigned qr_memory_percent(const qr_memory_t *m)
{
    return (unsigned)(100.0 * retention(m, qr_time_now()) + 0.5);
}

bool qr_memory_prune(qr_profile_t *p)
{
    int64_t now = qr_time_now();
    if (!now) return false;
    bool changed = false;
    for (unsigned i = 0; i < QR_PROFILE_COUNT; ++i) {
        for (unsigned j = 0; j < QR_MEMORY_COUNT; ++j) {
            qr_memory_t *m = &p->people[i].memories[j];
            if (m->text[0] && retention(m, now) < 0.20) {
                memset(m, 0, sizeof(*m));
                changed = true;
            }
        }
    }
    return changed;
}

bool qr_memory_parse(qr_memory_request_t *req, const char *op, const char *id, const char *text)
{
    if (!op) return false;
    if (!strcmp(op, "record")) req->op = QR_MEMORY_RECORD;
    else if (!strcmp(op, "reinforce")) req->op = QR_MEMORY_REINFORCE;
    else if (!strcmp(op, "pin")) req->op = QR_MEMORY_PIN;
    else if (!strcmp(op, "update")) req->op = QR_MEMORY_UPDATE;
    else if (!strcmp(op, "delete")) req->op = QR_MEMORY_DELETE;
    else if (!strcmp(op, "clear_all")) req->op = QR_MEMORY_CLEAR_ALL;
    else return false;

    bool by_id = req->op == QR_MEMORY_UPDATE || req->op == QR_MEMORY_DELETE ||
                 req->op == QR_MEMORY_REINFORCE || (req->op == QR_MEMORY_PIN && id);
    bool by_text = req->op == QR_MEMORY_RECORD || req->op == QR_MEMORY_UPDATE ||
                   (req->op == QR_MEMORY_PIN && !id);
    if (by_id != !!id || by_text != !!text) return false;
    if (id && (strlen(id) != QR_MEMORY_ID_CAP - 1 || id[strspn(id, "0123456789abcdef")])) return false;
    if (text && !qr_profile_memory_text(text, req->text)) return false;
    if (id) strcpy(req->id, id);
    return true;
}

// Count whole UTF-8 characters, not the common lead bytes of Chinese text.
// A single rolling LCS row keeps comparison bounded even on a full slot.
static unsigned characters(const char *s, uint8_t offsets[QR_MEMORY_BYTES + 1])
{
    unsigned n = 0, i = 0;
    for (; s[i]; ++i) if ((s[i] & 0xc0) != 0x80) offsets[n++] = i;
    offsets[n] = i;
    return n;
}

static unsigned overlap(const char *a, const char *b)
{
    if (!strcmp(a, b)) return 100;
    uint8_t x[QR_MEMORY_BYTES + 1], y[QR_MEMORY_BYTES + 1], row[QR_MEMORY_BYTES + 1] = {0};
    unsigned na = characters(a, x), nb = characters(b, y);
    unsigned longest = na > nb ? na : nb;
    if (na * 5 < longest * 4 || nb * 5 < longest * 4) return 0;
    for (unsigned i = 0; i < na; ++i) {
        unsigned len = x[i + 1] - x[i], prev = 0;
        for (unsigned j = 0; j < nb; ++j) {
            unsigned above = row[j + 1];
            if (len == (unsigned)(y[j + 1] - y[j]) && !memcmp(a + x[i], b + y[j], len)) {
                row[j + 1] = prev + 1;
            } else if (row[j] > above) {
                row[j + 1] = row[j];
            }
            prev = above;
        }
    }
    return 100 * row[nb] / longest;
}

static void reinforce(qr_memory_t *m, int64_t now)
{
    if (now) {
        if (!m->created_at) m->created_at = now;
        m->last_seen_at = now;
    }
    if (m->recall_count < UINT16_MAX) ++m->recall_count;
    m->stability_h = m->recall_count == 2 ? 72 : m->recall_count == 3 ? 168 : 720;
    if (m->recall_count >= 5) m->permanent = true;
}

bool qr_memory_edit(qr_profile_t *p, unsigned slot, const qr_memory_request_t *req, unsigned *changed)
{
    if (!slot || slot > QR_PROFILE_COUNT) return false;
    qr_memory_t *items = p->people[slot - 1].memories;
    if (req->op == QR_MEMORY_CLEAR_ALL) {
        memset(items, 0, sizeof(p->people[0].memories));
        if (changed) *changed = 0;
        return true;
    }
    int64_t now = qr_time_now();
    qr_memory_t *target = NULL, *free_row = NULL, *weakest = NULL;
    double lowest = 2;
    unsigned best = 79;
    for (unsigned i = 0; i < QR_MEMORY_COUNT; ++i) {
        qr_memory_t *m = &items[i];
        if (!m->text[0]) {
            if (!free_row) free_row = m;
            continue;
        }
        if (req->id[0]) {
            char id[QR_MEMORY_ID_CAP];
            if (qr_memory_id(p, slot, i, id) && !strcmp(req->id, id)) {
                target = m;
                break;
            }
            continue;
        }
        unsigned score = overlap(req->text, m->text);
        if (score > best) {
            best = score;
            target = m;
            if (score == 100) break;
        }
        double r = retention(m, now);
        if (!m->permanent && r < lowest) {
            lowest = r;
            weakest = m;
        }
    }
    if (!target) {
        if (req->id[0] || !req->text[0]) return false;
        target = free_row ? free_row : weakest;
        if (!target) return false;
        memset(target, 0, sizeof(*target));
        strcpy(target->text, req->text);
        target->created_at = target->last_seen_at = now;
        target->recall_count = 1;
        target->stability_h = req->op == QR_MEMORY_AUTO ? 12 : 24;
    } else if (req->op == QR_MEMORY_DELETE) {
        memset(target, 0, sizeof(*target));
    } else if (req->op == QR_MEMORY_UPDATE) {
        memcpy(target->text, req->text, sizeof(target->text));
    } else if (req->op != QR_MEMORY_PIN || !req->id[0]) {
        reinforce(target, now);
    }
    if (req->op == QR_MEMORY_PIN) target->permanent = true;
    if (changed) *changed = (unsigned)(target - items) + 1;
    return qr_profile_valid(p);
}
