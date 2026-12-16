#include "fixes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define TABLE_CAPACITY (1u << 12) // slots; the table holds ~900 entries

typedef struct {
    char *typo; // NULL = empty slot
    char *replacement;
} Fix;

static Fix g_fixes[TABLE_CAPACITY];

static uint32_t hashTypo(const char *s) {
    // FNV-1a
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char*)s; *p; ++p) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

bool fixesInit(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "[autocorrect] can't read fixes table %s — continuing without it\n", path);
        return false;
    }
    char line[256];
    size_t count = 0;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#') continue;
        line[strcspn(line, "\r\n")] = '\0';
        char *space = strchr(line, ' ');
        if (!space || space == line || !space[1]) continue;
        *space = '\0';
        if (count + 1 >= TABLE_CAPACITY / 2) {
            fprintf(stderr, "[autocorrect] fixes table %s is too large — truncated\n", path);
            break;
        }
        uint32_t idx = hashTypo(line) & (TABLE_CAPACITY - 1);
        while (g_fixes[idx].typo && strcmp(g_fixes[idx].typo, line) != 0) {
            idx = (idx + 1) & (TABLE_CAPACITY - 1);
        }
        if (g_fixes[idx].typo) {
            free(g_fixes[idx].replacement); // later line wins
        } else {
            g_fixes[idx].typo = strdup(line);
            count++;
        }
        g_fixes[idx].replacement = strdup(space + 1);
    }
    fclose(f);
    return true;
}

void fixesFree(void) {
    for (uint32_t i = 0; i < TABLE_CAPACITY; ++i) {
        free(g_fixes[i].typo);
        free(g_fixes[i].replacement);
        g_fixes[i].typo = g_fixes[i].replacement = NULL;
    }
}

const char *fixesLookup(const char *typo) {
    uint32_t idx = hashTypo(typo) & (TABLE_CAPACITY - 1);
    while (g_fixes[idx].typo) {
        if (strcmp(g_fixes[idx].typo, typo) == 0) return g_fixes[idx].replacement;
        idx = (idx + 1) & (TABLE_CAPACITY - 1);
    }
    return NULL;
}
