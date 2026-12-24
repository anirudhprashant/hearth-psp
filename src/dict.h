/* Hearth - offline dictionary lookup for the Books reader */
#ifndef DICT_H
#define DICT_H

/* Loads <g_data_dir>/dictionary.dat on first use. Returns 1 if ready. */
int dict_ready(void);

/* Looks up word (case-insensitive, simple morphology).
 * Returns 1 if found (definition copied to def, NUL-terminated, optional base headword),
 * 0 if not found, -1 if the dictionary is unavailable. */
int dict_lookup(const char *word, char *def, int def_sz, char *base, int base_sz);

/* Free the index (called when leaving the Books app). */
void dict_unload(void);

#endif
