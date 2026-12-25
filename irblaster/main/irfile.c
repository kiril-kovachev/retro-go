/*
 * Flipper ".ir" file parser - see irfile.h.
 */
#include "irfile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <rg_system.h>

#define LINE_MAX 8192

static uint32_t parse_hex_le(const char *s)
{
    uint32_t v = 0;
    int shift = 0;
    while (*s && shift < 32)
    {
        while (*s == ' ' || *s == '\t') s++;
        if (!isxdigit((unsigned char)*s)) break;
        char *end;
        long b = strtol(s, &end, 16);
        v |= ((uint32_t)(b & 0xFF)) << shift;
        shift += 8;
        s = end;
    }
    return v;
}

static const char *after_colon(const char *line)
{
    const char *p = strchr(line, ':');
    if (!p) return "";
    p++;
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static void finalize(ir_file_t *f, ir_button_t *cur, bool *active)
{
    if (!*active || cur->name[0] == '\0' || f->count >= IR_MAX_BUTTONS)
    {
        *active = false;
        return;
    }
    if (cur->raw_len > 0)
        cur->proto = IR_RAW;
    if (cur->proto == IR_RAW)
        cur->usable = (cur->raw_len > 0);
    else
        cur->usable = (cur->proto == IR_NEC || cur->proto == IR_NECEXT ||
                       cur->proto == IR_SAMSUNG32 || cur->proto == IR_SIRC);
    f->buttons[f->count++] = *cur;
    *active = false;
}

bool ir_file_load(const char *path, ir_file_t *f)
{
    if (!path || !f)
        return false;

    memset(f, 0, sizeof(*f));

    // Title = file basename without directory or ".ir".
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    snprintf(f->title, sizeof(f->title), "%s", base);
    char *dot = strrchr(f->title, '.');
    if (dot) *dot = '\0';

    FILE *fp = fopen(path, "r");
    if (!fp)
    {
        RG_LOGE("Could not open %s", path);
        return false;
    }

    char *line = malloc(LINE_MAX);
    if (!line) { fclose(fp); return false; }

    ir_button_t cur;
    bool active = false;
    memset(&cur, 0, sizeof(cur));

    while (fgets(line, LINE_MAX, fp))
    {
        // Detect an over-long (truncated) line so we can drain its remainder.
        size_t len = strlen(line);
        bool truncated = (len == LINE_MAX - 1 && line[len - 1] != '\n');

        char *s = line;
        while (*s == ' ' || *s == '\t') s++;

        if (s[0] == '#')
        {
            finalize(f, &cur, &active);
            memset(&cur, 0, sizeof(cur));
        }
        else if (strncmp(s, "name:", 5) == 0)
        {
            if (active) { finalize(f, &cur, &active); memset(&cur, 0, sizeof(cur)); }
            snprintf(cur.name, sizeof(cur.name), "%s", after_colon(s));
            char *nl = strpbrk(cur.name, "\r\n");
            if (nl) *nl = '\0';
            cur.raw_off = f->pool_used;
            active = true;
        }
        else if (strncmp(s, "protocol:", 9) == 0)
        {
            cur.proto = ir_proto_from_string(after_colon(s));
        }
        else if (strncmp(s, "address:", 8) == 0)
        {
            cur.address = parse_hex_le(after_colon(s));
        }
        else if (strncmp(s, "command:", 8) == 0)
        {
            cur.command = parse_hex_le(after_colon(s));
        }
        else if (strncmp(s, "frequency:", 10) == 0)
        {
            cur.frequency = (uint32_t)strtoul(after_colon(s), NULL, 10);
        }
        else if (strncmp(s, "duty_cycle:", 11) == 0)
        {
            cur.duty = (int)(strtod(after_colon(s), NULL) * 100.0 + 0.5);
        }
        else if (strncmp(s, "data:", 5) == 0)
        {
            const char *p = after_colon(s);
            char *end;
            while (f->pool_used < IR_RAW_POOL)
            {
                long v = strtol(p, &end, 10);
                if (end == p) break;
                if (v < 0) v = 0;
                if (v > 65535) v = 65535;
                f->pool[f->pool_used++] = (uint16_t)v;
                cur.raw_len++;
                p = end;
            }
        }

        while (truncated)   // discard the rest of an over-long physical line
        {
            if (!fgets(line, LINE_MAX, fp)) break;
            size_t l2 = strlen(line);
            truncated = (l2 == LINE_MAX - 1 && line[l2 - 1] != '\n');
        }
    }
    finalize(f, &cur, &active);

    free(line);
    fclose(fp);
    RG_LOGI("Loaded %d buttons from %s", f->count, path);
    return f->count > 0;
}
