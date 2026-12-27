#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>


#ifdef __cplusplus
extern "C" {
#endif

#include "corrector.h"

#define IM_BRIDGE_MAX_EXTRA_DICS 8
#define IM_BRIDGE_MAX_CANDIDATES 9

typedef struct {
    char id[256];
    char locale[64];
    char freqPath[1024];
    char affPath[1024];
    char dicPath[1024];
    char fixesPath[1024];
    char keyboardPath[1024];
    char rulesPath[1024];
    char extraDics[IM_BRIDGE_MAX_EXTRA_DICS][1024];
    int extraDicCount;
    bool isDefault;
    bool hasCustomAutocorrect;
    bool hasWasm;
    bool hasCorrector; // the pack corrects by its own code (imBridgeCorrector())
} ImBridgeSource;

typedef struct {
    char text[128];
    char annotation[128];
} ImBridgeCandidate;

typedef struct {
    bool handled;
    bool hasCommit;
    char commit[1024];
    uint32_t deleteBefore;
    uint32_t deleteAfter;
    bool hasPreedit;
    char preedit[1024];
    uint32_t preeditCursorBegin;
    uint32_t preeditCursorEnd;
    uint32_t selected;
    ImBridgeCandidate candidates[IM_BRIDGE_MAX_CANDIDATES];
    int candidateCount;
} ImBridgeOutcome;

void imBridgeInit(void);
void imBridgeFree(void);

// Checks languages.json, plugins.json and the packages; returns true when the
// active source, its files or imeMode changed since the last check. Whatever
// else changed leaves a running WASM input method alone.
bool imBridgePollChanged(void);
// False once the active source's WASM input method failed and was let go of.
bool imBridgeWasmLive(void);
bool imBridgeExternalMode(void);
void imBridgeActiveSource(ImBridgeSource *out);

void imBridgeFocus(bool active, uint32_t hint, uint32_t purpose);
void imBridgeReset(void);
bool imBridgeKey(uint32_t sym, uint32_t mods, bool pressed, const char *utf8, ImBridgeOutcome *out);
bool imBridgeSurrounding(const char *text, uint32_t cursor, ImBridgeOutcome *out);
bool imBridgePick(uint32_t index, ImBridgeOutcome *out);

// The active pack's own corrector (sdk/wit/corrector.wit), once the
// dictionary is loaded: starts it if it isn't running, or stops it. False
// when there is none, or it can't run (a message says why).
bool imBridgeCorrector(bool on);
// Its answer (a CheckFn). Left as typed ("known") when it fails; failing
// again and again it is given up: imBridgeCorrectorLive() is false then, and
// imBridgeActiveSource() gives what our engine is to go by instead.
void imBridgeCheck(const CheckRequest *req, Verdict *v);
bool imBridgeCorrectorLive(void);

#ifdef __cplusplus
}
#endif
