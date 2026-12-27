#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// The person's own words in the language being typed, and the folder its
// learning files are in (libs/plugins/plugins/personal_words.hpp).

// Turns to `locale`'s. False when its folder can't be made: no own words then.
bool personalOpen(const char *locale);
const char *personalDir(void);                 // "" without one
const char *const *personalLists(void);        // NULL-terminated paths, as of the last personalOpen()/personalTake()
bool personalAdd(const char *word);
bool personalChanged(void);                    // any of the lists, since the last personalTake()
void personalTake(void);

#ifdef __cplusplus
}
#endif
