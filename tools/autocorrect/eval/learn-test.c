// learn-test: checks learn.c's rules against a fake clock in a scratch
// directory — the thresholds, the exclusions and the privacy property.
//
//   learn-test SCRATCH_DIR     (exit status = number of failed checks)
#include "../learn.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int64_t g_day = 20000;
static int64_t fakeToday(void) { return g_day; }

static const char *g_dir;
static int g_failed = 0;

static bool fileContains(const char *name, const char *needle) {
    char path[1100], line[512];
    snprintf(path, sizeof(path), "%s/%s", g_dir, name);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool found = false;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, needle)) { found = true; break; }
    }
    fclose(f);
    return found;
}

static void check(bool ok, const char *what) {
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_failed++;
}

// One sighting of `word` in a fresh text field.
static void typeInNewField(const char *word) {
    learnBeginField();
    learnObserveUnknown(word);
}

static void decide(const char *word, const char *action) {
    char path[1100];
    snprintf(path, sizeof(path), "%s/decisions.txt", g_dir);
    FILE *f = fopen(path, "a");
    fprintf(f, "%s\t%s\n", word, action);
    fclose(f);
    learnProcessDecisions();
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s SCRATCH_DIR\n", argv[0]);
        return 2;
    }
    g_dir = argv[1];
    learnToday = fakeToday;
    learnInit(g_dir);

    printf("repetition:\n");
    learnBeginField();
    learnObserveUnknown("trabeculotomy");
    learnObserveUnknown("trabeculotomy"); // same field: counted once
    typeInNewField("trabeculotomy");
    check(!fileContains("suggestions.tsv", "trabeculotomy"), "2 fields, 1 day: not yet");
    typeInNewField("trabeculotomy");
    check(!fileContains("suggestions.tsv", "trabeculotomy"), "3 fields, still 1 day: not yet");
    g_day++;
    typeInNewField("trabeculotomy");
    check(fileContains("suggestions.tsv", "trabeculotomy\trepeat"), "next day: suggested");

    for (int i = 0; i < 6; ++i) typeInNewField("teh");
    check(!fileContains("suggestions.tsv", "teh\t"), "6 times in one day: never suggested");

    printf("exclusions:\n");
    for (int i = 0; i < 4; ++i, g_day++) {
        typeInNewField("Kowalski");
        typeInNewField("ab12cd");
        typeInNewField("xq");
    }
    check(!fileContains("suggestions.tsv", "Kowalski"), "Capitalized words never tracked");
    check(!fileContains("suggestions.tsv", "ab12cd"), "words with digits never tracked");
    check(!fileContains("suggestions.tsv", "xq\t"), "words under 3 letters never tracked");

    printf("undo:\n");
    learnNoteUndo("rehemorrhage");
    check(fileContains("suggestions.tsv", "rehemorrhage\tundo"), "an undo is suggested straight away");

    printf("decisions:\n");
    decide("trabeculotomy", "added");
    check(!fileContains("suggestions.tsv", "trabeculotomy"), "added: removed from suggestions");
    decide("rehemorrhage", "never");
    check(!fileContains("suggestions.tsv", "rehemorrhage"), "never: removed from suggestions");
    learnNoteUndo("rehemorrhage");
    for (int i = 0; i < 4; ++i, g_day++) typeInNewField("rehemorrhage");
    check(!fileContains("suggestions.tsv", "rehemorrhage"), "never: not suggested again");

    learnNoteUndo("predilatation");
    decide("predilatation", "dismissed");
    check(!fileContains("suggestions.tsv", "predilatation"), "not now: removed from suggestions");
    typeInNewField("predilatation");
    g_day++;
    typeInNewField("predilatation");
    check(!fileContains("suggestions.tsv", "predilatation"), "not now: counting starts over");
    typeInNewField("predilatation");
    check(fileContains("suggestions.tsv", "predilatation\trepeat"), "not now: suggested again later");

    printf("privacy:\n");
    const char *const typed[] = { "trabeculotomy", "teh", "Kowalski", "rehemorrhage", "predilatation" };
    bool plain = false;
    for (size_t i = 0; i < sizeof(typed) / sizeof(typed[0]); ++i) {
        if (fileContains("learning.tsv", typed[i])) plain = true;
    }
    check(!plain, "learning.tsv holds no typed word in plain text");

    printf("persistence:\n");
    learnFree();
    learnInit(g_dir); // reload from disk with the same key
    typeInNewField("teh");
    g_day++;
    typeInNewField("teh");
    check(fileContains("suggestions.tsv", "teh\trepeat"), "counts survive a restart");

    learnFree();
    printf("%d failed\n", g_failed);
    return g_failed;
}
