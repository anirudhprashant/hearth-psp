/* Hearth – Native zero-lag TXT book reader */
#ifndef BOOKS_H
#define BOOKS_H

/* Cached count of readable .txt books in ms0:/BOOKS (or ef0:/BOOKS). */
int books_count(void);

/* Refresh the cached book list (call after USB/file changes). */
void books_rescan(void);

/* Title / file name of book i in the current scan (for search). "" if out of range. */
const char *books_title(int i);
const char *books_name(int i);

/* Ask the next books_run() to open this file directly (picked in Search).
 * Circle in the reader then returns to the book library screen. */
void books_request_open(const char *name);

/* Full-screen book reader. Always opens on the library screen (covers) first. */
void books_run(volatile int *running);

#endif
